// Closed-loop host harness around the REAL power management task.
//
// Compiled from the repository, unmodified:
//   main/tasks/power_management_task.c      (the loop under test)
//   main/power/asic_init.c                  (asic_initialize)
//   components/asic/frequency_transition_bmXX.c (do_frequency_transition)
//   main/bitair/bitair_logic.c, bitair_power.c  (ramp helper, limiter, thermal)
//
// Modelled here (not firmware code):
//   - FreeRTOS: virtual time, 1 tick = 1 ms. vTaskDelay advances the clock and
//     runs the "rest of the system": the limiter poll every 500 ms and the
//     scripted events of a scenario.
//   - The chip: a PLL register (what the last frequency command programmed, 0
//     after a reset = never programmed), a reset line and the core rail.
//     ASIC_init() mirrors components/asic/bm1370.c: chip detect, then the one
//     and only frequency write: do_frequency_transition() (bm1370.c:317).
//   - Plant: core power = firmware's own bitair_predict_core_w (13.8 W at
//     600 MHz / 1150 mV, P ~ f V^2), so currents are model values.
//   - bitair.c glue (limiter_poll, bitair_power_apply_caps, the deferred-init
//     flag, bitair_overheat_recovery): transcribed from main/bitair/bitair.c
//     with the settings cache replaced by plain variables.
//   - app_main's cold-boot block: transcribed from main/main.c ("if
//     (system_init_ret == ESP_OK)"). Keep it in step with main.c. The boot
//     init ownership (bitair_boot_init_*) is the real code in bitair_logic.c.
//
// Each check prints "ok" or "VIOLATED". The exit code is 1 when any check is
// violated (STRICT=0 reports only, exit 0).
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "harness_stubs.h"
#include "asic_init.h"
#include "asic_reset.h"
#include "frequency_transition_bmXX.h"

// ---------------------------------------------------------------------------
// World state
// ---------------------------------------------------------------------------
static GlobalState G;
static int64_t now_ms;
static bool verbose;

static struct {
    float pll_mhz;     // programmed PLL frequency, 0 = reset default (never programmed since reset)
    bool in_reset;
    float rail_v;
    bool uart;
    int init_calls;    // ASIC_init() calls (one per asic_initialize attempt)
    int init_ok;
    float fault_gain;  // plant power multiplier (1 = healthy)
} chip;

static struct {
    uint16_t mv;
    float mhz;
    bool overheat;
} nvs;

static float g_chip_temp = 45.0f, g_vr_temp = 55.0f;
static int nvs_lag_ms;         // > 0: a stored frequency reaches the settings cache this much later
static float late_mhz;
static int64_t late_at_ms;
static bool asic_no_answer;    // the chip does not answer the init
static bool vcore_fails;       // the regulator refuses every new voltage (off still works)
static bool vcore_off_fails;   // it refuses the power off
static bool vcore_half;        // a refused voltage reaches the rail all the same (a later write of the set failed)
static int vcore_failed_sets, vcore_failed_offs;
static float peak_any;         // highest PLL frequency since world_reset
static float peak_while_refused; // highest PLL frequency while vcore_fails

// bitair glue state
static bitair_limiter_t s_lim;
static bitair_thermal_t s_thermal;
static uint32_t s_pm_seq;
static bitair_sample_age_t s_pm_age;
static bool s_init_deferred;
static int lim_events[16];

// app_main model
static int tasks_created;
static bool app_main_returned;

// metrics
static struct {
    int64_t last_sample_ms;
    int64_t max_sample_gap_ms;     // while the limiter counts the ASIC as running
    float max_input_a;
    int64_t ms_above_trip;
    int64_t ms_above_limit;
    // after the latest ASIC_initalized rising edge
    int edges;
    int64_t edge_ms;
    float edge_pll;                // frequency the init ramped to
    float peak_pll;
    float rail_at_peak;
    float min_pll;
    int64_t ms_above_edge;
    int64_t ms_below_edge;
    bool was_init;
    // voltage/frequency ordering
    float prev_rail;
    float worst_pll_at_rail_drop;  // highest PLL frequency seen at a moment the rail was lowered (while hashing)
    float rail_drop_to;
} m;

typedef struct {
    int64_t at_ms;
    void (*fn)(void);
    bool done;
} event_t;
static event_t *events;
static int n_events;
static bool in_event;

// ---------------------------------------------------------------------------
// Logging
// ---------------------------------------------------------------------------
void harness_log(char lvl, const char *tag, const char *fmt, ...)
{
    if (!verbose) return;
    va_list ap;
    va_start(ap, fmt);
    printf("    [%8.2f s] %c %s: ", now_ms / 1000.0, lvl, tag);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

// ---------------------------------------------------------------------------
// Plant
// ---------------------------------------------------------------------------
static float plant_core_w(void)
{
    if (chip.in_reset || chip.rail_v < 0.5f) return 0.0f;
    float f = chip.pll_mhz > 0.0f ? chip.pll_mhz : 50.0f;
    return bitair_predict_core_w(BITAIR_STOCK_REF_CORE_W, 600.0f, 1150.0f, f, chip.rail_v * 1000.0f) * chip.fault_gain;
}

static float plant_input_a(void)
{
    return bitair_input_a_from_core(plant_core_w(), 15.0f);
}

// ---------------------------------------------------------------------------
// bitair.c glue (transcribed, see header comment)
// ---------------------------------------------------------------------------
static void limiter_poll(int64_t now_us)
{
    PowerManagementModule *pm = &G.POWER_MANAGEMENT_MODULE;
    SystemModule *sys = &G.SYSTEM_MODULE;
    bool read_ok = true;
    bool fresh = bitair_sample_fresh(&s_pm_age, s_pm_seq, now_us, BITAIR_SAMPLE_MAX_AGE_US);
    bool running = G.ASIC_initalized && !sys->mining_paused && !sys->hardware_fault && !sys->pools_unavailable;
    bitair_input_est_t est;
    bitair_input_estimate(pm->core_voltage / 1000.0f, pm->current / 1000.0f, pm->voltage / 1000.0f, 15.0f,
                          read_ok && fresh, running, &est);
    bitair_lim_in_t in = {
        .now_us = now_us,
        .running = running,
        .req_mhz = nvs.mhz,
        .req_mv = nvs.mv,
        .est_valid = est.valid,
        .est_over_range = est.over_range,
        .input_a = est.input_a,
        .core_power_w = pm->power,
    };
    bitair_limiter_set_limits(&s_lim, BITAIR_INPUT_LIMIT_DEFAULT_MA, 28.0f);
    in.thermal_cap_mhz = s_thermal.cap_mhz;
    bitair_lim_event_t ev = bitair_limiter_update(&s_lim, &in);
    bitair_thermal_in_t th_in = {
        .now_us = now_us,
        .enabled = true,
        .running = running && fresh && !bitair_limiter_wants_pause(&s_lim),
        .req_mhz = in.req_mhz,
        .eff_mhz = bitair_limiter_effective_mhz(&s_lim, in.req_mhz),
        .chip_temp = pm->chip_temp_avg,
        .vr_temp = pm->vr_temp,
        .chip_limit_c = 67.0f,
        .core_power_w = pm->power,
        .power_limit_w = 28.0f,
    };
    bitair_thermal_update(&s_thermal, &th_in);
    if (ev != BITAIR_LIM_EV_NONE) {
        lim_events[ev]++;
        if (verbose) {
            printf("    [%8.2f s] limiter %s (%s) raw %.2f A avg %.2f A -> %.0f MHz\n", now_ms / 1000.0,
                   bitair_lim_event_name(ev), bitair_lim_why_name(s_lim.last_why), s_lim.raw_a, s_lim.avg_a,
                   bitair_caps_effective_mhz(&s_lim, &s_thermal, nvs.mhz));
        }
    }
}

void bitair_power_apply_caps(float *frequency_mhz, uint16_t *core_voltage_mv)
{
    float req = frequency_mhz ? *frequency_mhz : nvs.mhz;
    if (core_voltage_mv) *core_voltage_mv = bitair_caps_effective_mv(&s_lim, &s_thermal, req, *core_voltage_mv);
    if (frequency_mhz) *frequency_mhz = bitair_caps_effective_mhz(&s_lim, &s_thermal, req);
}

bool bitair_power_wants_pause(void)
{
    return bitair_limiter_wants_pause(&s_lim);
}

void bitair_pm_sample_done(void)
{
    s_pm_seq++;
    m.last_sample_ms = now_ms;
}

void bitair_set_init_deferred(void)
{
    s_init_deferred = true;
}

bool bitair_take_init_deferred(void)
{
    bool d = s_init_deferred;
    s_init_deferred = false;
    return d;
}

bool bitair_overheat_recovery(void)
{
    float f = 0.0f;
    uint16_t mv = 0;
    if (!bitair_overheat_recovery_setting(nvs.mhz, nvs.mv, &f, &mv)) return false;
    nvs_config_set_float(NVS_CONFIG_ASIC_FREQUENCY, f);   // reaches the cache nvs_lag_ms later
    nvs.mv = mv;
    return true;
}

// ---------------------------------------------------------------------------
// Firmware dependencies of the compiled files
// ---------------------------------------------------------------------------
uint16_t nvs_config_get_u16(NvsConfigKey key)
{
    return key == NVS_CONFIG_ASIC_VOLTAGE ? nvs.mv : 0;
}
float nvs_config_get_float(NvsConfigKey key)
{
    return key == NVS_CONFIG_ASIC_FREQUENCY ? nvs.mhz : 0.0f;
}
bool nvs_config_get_bool(NvsConfigKey key)
{
    return key == NVS_CONFIG_OVERHEAT_MODE ? nvs.overheat : false;
}
void nvs_config_set_u16(NvsConfigKey key, uint16_t v)
{
    if (key == NVS_CONFIG_ASIC_VOLTAGE) nvs.mv = v;
}
void nvs_config_set_float(NvsConfigKey key, float v)
{
    if (key != NVS_CONFIG_ASIC_FREQUENCY) return;
    if (nvs_lag_ms > 0) {
        late_mhz = v;
        late_at_ms = now_ms + nvs_lag_ms;
    } else {
        nvs.mhz = v;
    }
}
void nvs_config_set_bool(NvsConfigKey key, bool v)
{
    if (key == NVS_CONFIG_OVERHEAT_MODE) nvs.overheat = v;
}

esp_err_t VCORE_set_voltage(GlobalState *g, float v)
{
    (void)g;
    if (vcore_off_fails && v == 0.0f) {
        vcore_failed_offs++;
        return ESP_FAIL;
    }
    if (vcore_fails && v != 0.0f) {
        vcore_failed_sets++;
        if (vcore_half) chip.rail_v = v;
        return ESP_FAIL;
    }
    chip.rail_v = v;
    return ESP_OK;
}
int16_t VCORE_get_voltage_mv(GlobalState *g)
{
    (void)g;
    return (int16_t)lroundf(chip.rail_v * 1000.0f);
}
esp_err_t VCORE_check_fault(GlobalState *g)
{
    (void)g;
    return ESP_OK;
}
void Power_get_output(GlobalState *g, float *power_out, float *current_out)
{
    (void)g;
    float w = plant_core_w();
    *power_out = w + BITAIR_AXEOS_POWER_OFFSET_W;
    *current_out = chip.rail_v > 0.5f ? w / chip.rail_v * 1000.0f : 0.0f;
}
float Power_get_input_voltage(GlobalState *g)
{
    (void)g;
    return 5000.0f;
}
float Power_get_vreg_temp(GlobalState *g)
{
    (void)g;
    return g_vr_temp;
}
float Thermal_get_chip_temp(GlobalState *g)
{
    return g->ASIC_initalized ? g_chip_temp : -1.0f;
}
float Thermal_get_chip_temp2(GlobalState *g)
{
    (void)g;
    return -1.0f;
}
void Thermal_reset_diode_grace(void) {}

static float fake_send_hash_frequency(float f)
{
    // A frequency command only lands in a powered chip that is out of reset.
    if (!chip.in_reset && chip.rail_v >= 0.9f) chip.pll_mhz = f;
    return f;
}
void ASIC_set_frequency(GlobalState *g)
{
    do_frequency_transition(g, fake_send_hash_frequency);   // components/asic/asic.c:135
}
void ASIC_set_nonce_space(GlobalState *g)
{
    (void)g;
}
uint8_t ASIC_init(GlobalState *g)
{
    chip.init_calls++;
    if (asic_no_answer || chip.in_reset || chip.rail_v < 0.9f) return 0;      // no chip id answer
    do_frequency_transition(g, fake_send_hash_frequency);   // components/asic/bm1370.c:317
    chip.init_ok++;
    return 1;
}
int ASIC_set_max_baud(GlobalState *g)
{
    (void)g;
    return 1000000;
}
void clear_asic_chain_error(void) {}
const char *get_asic_chain_error(void)
{
    return NULL;
}
esp_err_t SERIAL_init(void)
{
    chip.uart = true;
    return ESP_OK;
}
void SERIAL_clear_buffer(void) {}
esp_err_t SERIAL_set_baud(int baud)
{
    (void)baud;
    return ESP_OK;
}
bool SERIAL_is_initialized(void)
{
    return chip.uart;
}
esp_err_t asic_reset(uint32_t low_ms, uint32_t release_ms)
{
    chip.in_reset = true;
    chip.pll_mhz = 0.0f;       // a reset drops the PLL back to its default
    vTaskDelay(low_ms);
    chip.in_reset = false;
    vTaskDelay(release_ms);
    return ESP_OK;
}
esp_err_t asic_hold_reset_low(void)
{
    chip.in_reset = true;
    chip.pll_mhz = 0.0f;
    return ESP_OK;
}
int uart_flush(int port)
{
    (void)port;
    return 0;
}
void suffixString(uint64_t val, char *buf, size_t bufsiz, int sigdigits)
{
    (void)sigdigits;
    snprintf(buf, bufsiz, "%llu", (unsigned long long)val);
}
void vTaskDelete(void *t)
{
    (void)t;
}

// ---------------------------------------------------------------------------
// Virtual time
// ---------------------------------------------------------------------------
static void world_tick(void)
{
    now_ms++;
    if (late_at_ms > 0 && now_ms >= late_at_ms) {
        nvs.mhz = late_mhz;
        late_at_ms = 0;
    }
    if (now_ms % (BITAIR_LIM_SAMPLE_US / 1000) == 0) limiter_poll(now_ms * 1000);

    bool running = G.ASIC_initalized && !G.SYSTEM_MODULE.mining_paused;
    if (running) {
        int64_t gap = now_ms - m.last_sample_ms;
        if (gap > m.max_sample_gap_ms) m.max_sample_gap_ms = gap;
    } else {
        m.last_sample_ms = now_ms;
    }
    if (chip.pll_mhz > peak_any) peak_any = chip.pll_mhz;
    if (vcore_fails && chip.pll_mhz > peak_while_refused) peak_while_refused = chip.pll_mhz;
    float a = plant_input_a();
    if (a > m.max_input_a) m.max_input_a = a;
    if (a > BITAIR_INPUT_TRIP_MA / 1000.0f) m.ms_above_trip++;
    if (a > BITAIR_INPUT_LIMIT_DEFAULT_MA / 1000.0f) m.ms_above_limit++;

    if (G.ASIC_initalized && !m.was_init) {
        m.edges++;
        m.edge_ms = now_ms;
        m.edge_pll = chip.pll_mhz;
        m.peak_pll = chip.pll_mhz;
        m.min_pll = chip.pll_mhz;
        m.rail_at_peak = chip.rail_v;
        m.ms_above_edge = 0;
        m.ms_below_edge = 0;
    }
    m.was_init = G.ASIC_initalized;
    if (G.ASIC_initalized) {
        if (chip.pll_mhz > m.peak_pll) {
            m.peak_pll = chip.pll_mhz;
            m.rail_at_peak = chip.rail_v;
        }
        if (chip.pll_mhz < m.min_pll) m.min_pll = chip.pll_mhz;
        if (chip.pll_mhz > m.edge_pll + 0.01f) m.ms_above_edge++;
        if (chip.pll_mhz < m.edge_pll - 0.01f) m.ms_below_edge++;
        if (chip.rail_v < m.prev_rail - 0.001f && chip.rail_v > 0.5f) {
            if (chip.pll_mhz > m.worst_pll_at_rail_drop) {
                m.worst_pll_at_rail_drop = chip.pll_mhz;
                m.rail_drop_to = chip.rail_v;
            }
        }
    }
    m.prev_rail = chip.rail_v;

    if (!in_event) {
        for (int i = 0; i < n_events; i++) {
            if (!events[i].done && now_ms >= events[i].at_ms) {
                events[i].done = true;
                in_event = true;
                events[i].fn();
                in_event = false;
            }
        }
    }
}

void vTaskDelay(TickType_t ticks)
{
    for (TickType_t i = 0; i < ticks; i++) world_tick();
}

// ---------------------------------------------------------------------------
// app_main cold-boot block, transcribed from main/main.c (Bitair,
// self-test not active, system_init_ret == ESP_OK)
// ---------------------------------------------------------------------------
// Split in two so a scenario can let the loop run while app_main is inside
// the block (enter = the decision, finish = the init and the rest).
static bool am_loop_did_init, am_held;

static void app_main_cold_boot_enter(void)
{
    am_loop_did_init = !bitair_boot_init_begin();
    am_held = am_loop_did_init || G.SYSTEM_MODULE.mining_paused || G.SYSTEM_MODULE.hardware_fault || bitair_power_wants_pause() ||
              bitair_boot_init_stopped();
}

static void app_main_cold_boot_finish(void)
{
    uint8_t chips = 0;
    if (am_loop_did_init) {
        // the power management task already initialised the chip
    } else if (am_held) {
        bitair_set_init_deferred();
    } else {
        POWER_MANAGEMENT_init_frequency(&G);
        chips = asic_initialize(&G, ASIC_INIT_COLD_BOOT, 0);
        if (chips == 0 && (G.SYSTEM_MODULE.mining_paused || G.SYSTEM_MODULE.hardware_fault || bitair_power_wants_pause() ||
                           bitair_boot_init_stopped())) {
            am_held = true;
            bitair_set_init_deferred();
        }
    }
    G.SYSTEM_MODULE.no_mining_tasks = chips == 0 && !am_held;
    bitair_boot_init_end();
    if (chips == 0 && !am_held) {
        app_main_returned = true;   // main.c "return": no mining tasks
        return;
    }
    tasks_created++;
}

static void app_main_cold_boot(void)
{
    app_main_cold_boot_enter();
    app_main_cold_boot_finish();
}

// ---------------------------------------------------------------------------
// Scenario plumbing
// ---------------------------------------------------------------------------
static int violations, checks_run;

static void check(bool ok, const char *what)
{
    printf("  %-9s %s\n", ok ? "ok" : "VIOLATED", what);
    checks_run++;
    if (!ok) violations++;
}

static void world_reset(float mhz, uint16_t mv)
{
    memset(&G, 0, sizeof(G));
    memset(&chip, 0, sizeof(chip));
    memset(&m, 0, sizeof(m));
    memset(lim_events, 0, sizeof(lim_events));
    now_ms = 0;
    chip.in_reset = true;       // app_main holds reset low first thing
    chip.fault_gain = 1.0f;
    nvs.mhz = mhz;
    nvs.mv = mv;
    peak_any = 0.0f;
    nvs.overheat = false;
    g_chip_temp = 45.0f;
    g_vr_temp = 55.0f;
    asic_no_answer = false;
    vcore_fails = false;
    vcore_off_fails = false;
    vcore_half = false;
    vcore_failed_sets = vcore_failed_offs = 0;
    peak_while_refused = 0.0f;
    G.DEVICE_CONFIG.bitair = true;
    G.DEVICE_CONFIG.family.asic_count = 1;
    G.DEVICE_CONFIG.family.asic.name = "BM1370";
    G.DEVICE_CONFIG.family.asic.small_core_count = 2040;
    G.DEVICE_CONFIG.family.asic.init_retry_attempts = 1;
    bitair_limiter_init(&s_lim, BITAIR_INPUT_LIMIT_DEFAULT_MA, 28.0f);
    bitair_thermal_init(&s_thermal);
    memset(&s_pm_age, 0, sizeof(s_pm_age));
    s_pm_seq = 0;
    s_init_deferred = false;
    bitair_boot_init_reset();
    tasks_created = 0;
    app_main_returned = false;
    in_event = false;
}

static void run(event_t *ev, int n)
{
    events = ev;
    n_events = n;
    for (int i = 0; i < n; i++) ev[i].done = false;
    POWER_MANAGEMENT_task(&G);      // returns when an event sets SELF_TEST_MODULE.is_finished
}

static void ev_finish(void) { G.SELF_TEST_MODULE.is_finished = true; }
static void ev_cold_boot(void) { app_main_cold_boot(); }
static void ev_pause(void) { G.SYSTEM_MODULE.mining_paused = true; }
static void ev_resume(void) { G.SYSTEM_MODULE.mining_paused = false; }
static void ev_hot(void) { g_chip_temp = 80.0f; }
static void ev_cool(void) { g_chip_temp = 50.0f; }
static void ev_vr_hot(void) { g_vr_temp = 110.0f; }
static void ev_vr_ok(void) { g_vr_temp = 55.0f; }
static void ev_low(void) { nvs.mhz = 525.0f; nvs.mv = 1175; }
static void ev_max(void) { nvs.mhz = 675.0f; nvs.mv = 1225; }
static void ev_freq_525(void) { nvs.mhz = 525.0f; }
static void ev_mv_1175(void) { nvs.mv = 1175; }
static void ev_mv_1225(void) { nvs.mv = 1225; }
static void ev_freq_675(void) { nvs.mhz = 675.0f; }
static void ev_patch_800(void) { nvs.mhz = 800.0f; }
static void ev_fault(void) { chip.fault_gain = 1.15f; }
static void ev_fan_fault(void) { G.SYSTEM_MODULE.hardware_fault = true; }
static void ev_fan_ok(void) { G.SYSTEM_MODULE.hardware_fault = false; }

// ---------------------------------------------------------------------------
// Scenarios
// ---------------------------------------------------------------------------

// A1. Upstream overheat (chip 80 C) at Max 675/1225 -> bitair_overheat_recovery
// writes the recovery point 525/1175 -> mining_start() brings the chip up at 525/1175.
// Expectation: the chip then stays at 525 MHz.
static void scenario_overheat_recovery(void)
{
    printf("\nA1. Overheat recovery from Max (675 MHz / 1225 mV) to the recovery point\n");
    world_reset(675.0f, 1225);
    event_t ev[] = {
        {1000, ev_cold_boot, false}, {60000, ev_hot, false}, {61000, ev_cool, false}, {160000, ev_finish, false},
    };
    run(ev, 4);
    printf("  restart #%d at %.1f s: init ramped to %.0f MHz at %.0f mV; afterwards peak %.2f MHz at %.0f mV, "
           "%lld ms above %.0f MHz; final %.0f MHz / %.0f mV\n",
           m.edges, m.edge_ms / 1000.0, m.edge_pll, nvs.mv * 1.0, m.peak_pll, m.rail_at_peak * 1000.0f,
           (long long)m.ms_above_edge, m.edge_pll, chip.pll_mhz, chip.rail_v * 1000.0f);
    check(nvs.mhz == 525.0f && nvs.mv == 1175, "overheat recovery wrote the recovery point (525 MHz / 1175 mV), not -100/-100");
    check(m.edge_pll == 525.0f, "mining_start() after the cool-down ramped the chip to the new setting");
    check(m.peak_pll <= m.edge_pll + 0.01f,
          "after the restart the chip never runs above the recovered setting (FINDING 1 when violated)");
}

// A2. Purifier Off while on Max, set to 525/1175 by hand while Off, then On.
static void scenario_off_preset_change(void)
{
    printf("\nA2. Off at Max, set to 525 MHz / 1175 mV while Off, then On\n");
    world_reset(675.0f, 1225);
    event_t ev[] = {
        {1000, ev_cold_boot, false}, {30000, ev_pause, false}, {45000, ev_low, false},
        {60000, ev_resume, false},   {110000, ev_finish, false},
    };
    run(ev, 5);
    printf("  resume at %.1f s: init ramped to %.0f MHz; afterwards peak %.2f MHz at %.0f mV, %lld ms above %.0f MHz\n",
           m.edge_ms / 1000.0, m.edge_pll, m.peak_pll, m.rail_at_peak * 1000.0f, (long long)m.ms_above_edge, m.edge_pll);
    check(m.peak_pll <= m.edge_pll + 0.01f,
          "after the resume the chip never runs above the new, lower setting (FINDING 1 when violated)");
}

// A3. Same, other direction: 525/1175 -> Max while Off.
static void scenario_off_preset_raise(void)
{
    printf("\nA3. Off at 525 MHz / 1175 mV, preset set to Max while Off, then On\n");
    world_reset(525.0f, 1175);
    event_t ev[] = {
        {1000, ev_cold_boot, false}, {30000, ev_pause, false}, {45000, ev_max, false},
        {60000, ev_resume, false},   {110000, ev_finish, false},
    };
    run(ev, 5);
    printf("  resume at %.1f s: init ramped to %.0f MHz; afterwards lowest %.2f MHz, %lld ms below %.0f MHz\n",
           m.edge_ms / 1000.0, m.edge_pll, m.min_pll, (long long)m.ms_below_edge, m.edge_pll);
    check(m.min_pll >= m.edge_pll - 0.01f,
          "after the resume the chip is not driven back down toward the old setting (FINDING 1 when violated)");
}

// A4. Control: Off and On with unchanged settings.
static void scenario_off_on_control(void)
{
    printf("\nA4. Control: Off then On, settings unchanged\n");
    world_reset(675.0f, 1225);
    event_t ev[] = {
        {1000, ev_cold_boot, false}, {30000, ev_pause, false}, {60000, ev_resume, false}, {110000, ev_finish, false},
    };
    run(ev, 4);
    check(m.edges == 2 && m.peak_pll == m.edge_pll && m.min_pll == m.edge_pll, "chip stays at the setting after the resume");
    check(chip.init_ok == 2 && tasks_created == 1, "one cold-boot init, one resume init, mining tasks created once");
}

// B1. Boot with the purifier Off, Wi-Fi comes up while still Off (the case the
// fix was written for): init deferred, tasks created, resume initialises.
static void scenario_boot_off_deferred(void)
{
    printf("\nB1. Boot while Off, Wi-Fi up while still Off, then On (the fixed case)\n");
    world_reset(600.0f, 1200);
    G.SYSTEM_MODULE.mining_paused = true;   // fan task: purifier_off_poll within 100 ms
    event_t ev[] = {
        {5000, ev_cold_boot, false}, {20000, ev_resume, false}, {70000, ev_finish, false},
    };
    run(ev, 3);
    check(tasks_created == 1 && !app_main_returned, "mining tasks exist although the cold-boot init was skipped");
    check(chip.init_calls == 1 && chip.init_ok == 1, "exactly one ASIC init (no double init)");
    check(G.ASIC_initalized && chip.pll_mhz == 600.0f && fabsf(chip.rail_v - 1.2f) < 0.001f, "chip runs the setting after the resume");
    check(!s_init_deferred, "deferred flag consumed");
}

// B2. Deferred init where the power management loop never saw the pause.
static void ev_pause_boot_resume(void)
{
    G.SYSTEM_MODULE.mining_paused = true;
    app_main_cold_boot();
    G.SYSTEM_MODULE.mining_paused = false;
}
static void scenario_boot_deferred_unseen(void)
{
    printf("\nB2. Pause seen only by app_main (released before the loop looked)\n");
    world_reset(600.0f, 1200);
    event_t ev[] = {{5000, ev_pause_boot_resume, false}, {60000, ev_finish, false}};
    run(ev, 2);
    check(tasks_created == 1 && chip.init_ok == 1 && G.ASIC_initalized && chip.pll_mhz == 600.0f,
          "third branch starts mining exactly once");
}

// B3. Boot while Off, the user switches the purifier on BEFORE Wi-Fi is up
// (router still booting after the same power cut). The power management loop
// resumes and initialises the ASIC by itself; later app_main reaches its
// cold-boot block, finds nothing paused and initialises again.
static void scenario_boot_off_on_before_wifi(void)
{
    printf("\nB3. Boot while Off, On before Wi-Fi is up, Wi-Fi up later\n");
    world_reset(600.0f, 1200);
    G.SYSTEM_MODULE.mining_paused = true;
    event_t ev[] = {
        {20000, ev_resume, false}, {60000, ev_cold_boot, false}, {120000, ev_finish, false},
    };
    run(ev, 3);
    printf("  ASIC inits: %d (ok %d). After app_main's cold-boot init: firmware believes %.0f MHz (actual_frequency), "
           "chip PLL register: %s\n",
           chip.init_calls, chip.init_ok, G.POWER_MANAGEMENT_MODULE.actual_frequency,
           chip.pll_mhz > 0.0f ? "programmed" : "NEVER PROGRAMMED since the reset (reset default)");
    check(chip.init_calls == 1, "the ASIC is initialised once (no second init on a running chip)");
    check(chip.pll_mhz == nvs.mhz, "the chip runs the configured frequency (FINDING 2 when violated)");
    check(tasks_created == 1 && !app_main_returned, "mining tasks created once");
}

// B4. Same without Off at boot: Off and On again while waiting for Wi-Fi.
static void scenario_boot_toggle_before_wifi(void)
{
    printf("\nB4. Normal boot, Off and On again before Wi-Fi is up\n");
    world_reset(600.0f, 1200);
    event_t ev[] = {
        {10000, ev_pause, false}, {25000, ev_resume, false}, {60000, ev_cold_boot, false}, {120000, ev_finish, false},
    };
    run(ev, 4);
    printf("  ASIC inits: %d. actual_frequency %.0f MHz, chip PLL %s\n", chip.init_calls,
           G.POWER_MANAGEMENT_MODULE.actual_frequency, chip.pll_mhz > 0.0f ? "programmed" : "NEVER PROGRAMMED since the reset");
    check(chip.pll_mhz == nvs.mhz, "the chip runs the configured frequency (FINDING 2 when violated)");
    check(chip.init_ok == 1 && tasks_created == 1 && !app_main_returned, "one ASIC init, mining tasks created once");
}

// B5. Off and On again while app_main is inside its cold-boot block (Wi-Fi
// just connected): the loop stops mining and must not start it again until
// app_main has left the block. app_main's init then finds the rail off, and
// must defer to the loop instead of giving up without mining tasks.
static int b5_inits_while_app_busy;
static void ev_app_enter(void) { app_main_cold_boot_enter(); }
static void ev_app_finish(void)
{
    b5_inits_while_app_busy = chip.init_calls;
    app_main_cold_boot_finish();
}
static void ev_app_finish_rail_off(void)
{
    asic_no_answer = true;
    app_main_cold_boot_finish();
    asic_no_answer = false;
}
static void scenario_toggle_during_app_block(void)
{
    printf("\nB5. Off and On again while app_main is in its cold-boot block\n");
    world_reset(600.0f, 1200);
    b5_inits_while_app_busy = -1;
    event_t ev[] = {
        {5000, ev_app_enter, false}, {6000, ev_pause, false}, {8000, ev_resume, false},
        {20000, ev_app_finish, false}, {80000, ev_finish, false},
    };
    run(ev, 5);
    printf("  ASIC inits: %d (ok %d), %d while app_main was in its block; chip PLL %.0f MHz\n", chip.init_calls, chip.init_ok,
           b5_inits_while_app_busy, chip.pll_mhz);
    check(b5_inits_while_app_busy == 0, "the loop waits while app_main is in its block (no concurrent init)");
    check(tasks_created == 1 && !app_main_returned, "mining tasks created although app_main's init found the rail off");
    check(chip.init_ok == 1 && G.ASIC_initalized && chip.pll_mhz == 600.0f && fabsf(chip.rail_v - 1.2f) < 0.001f,
          "the loop starts mining once app_main has left the block");
}

// B6. A fan fault is active when Wi-Fi connects (the loop switched the rail
// off) and clears a minute later: the mining tasks must exist by then.
static void scenario_boot_fan_fault(void)
{
    printf("\nB6. Fan fault before Wi-Fi is up, cleared a minute later\n");
    world_reset(600.0f, 1200);
    event_t ev[] = {
        {2000, ev_fan_fault, false}, {5000, ev_cold_boot, false}, {65000, ev_fan_ok, false}, {120000, ev_finish, false},
    };
    run(ev, 4);
    check(tasks_created == 1 && !app_main_returned, "mining tasks exist although the fault blocked the cold-boot init");
    check(chip.init_calls == 1 && chip.init_ok == 1 && G.ASIC_initalized && chip.pll_mhz == 600.0f,
          "one ASIC init, once the fault has cleared");

    // The fault starts while app_main is in its block, the loop has not stopped mining yet.
    world_reset(600.0f, 1200);
    event_t ev2[] = {
        {5000, ev_app_enter, false}, {6030, ev_fan_fault, false}, {6031, ev_app_finish_rail_off, false},
        {65000, ev_fan_ok, false}, {120000, ev_finish, false},
    };
    run(ev2, 5);
    check(tasks_created == 1 && !app_main_returned, "a fault during app_main's init defers it instead of giving up");
}

// C1. The ramp change itself: PATCH 400 -> 800 MHz at 1400 mV while mining.
static void scenario_ramp_up(void)
{
    printf("\nC1. PATCH frequency 400 -> 800 MHz at 1400 mV (the largest step the API accepts)\n");
    world_reset(400.0f, 1400);
    event_t ev[] = {{1000, ev_cold_boot, false}, {60000, ev_patch_800, false}, {400000, ev_finish, false}};
    run(ev, 3);
    printf("  longest gap between sensor refreshes while mining: %lld ms (stale after %lld ms)\n",
           (long long)m.max_sample_gap_ms, (long long)(BITAIR_SAMPLE_MAX_AGE_US / 1000));
    printf("  model input current: peak %.2f A, %.1f s above the 2.0 A limit, %.1f s above the 2.5 A trip level\n",
           m.max_input_a, m.ms_above_limit / 1000.0, m.ms_above_trip / 1000.0);
    printf("  limiter: %d step-downs, %d trips, %d sensor fallbacks; final %.0f MHz\n", lim_events[BITAIR_LIM_EV_STEP],
           lim_events[BITAIR_LIM_EV_TRIP], lim_events[BITAIR_LIM_EV_SENSOR_FALLBACK], chip.pll_mhz);
    check(m.max_sample_gap_ms <= BITAIR_SAMPLE_MAX_AGE_US / 1000, "readings stay fresh during the ramp (no blind interval)");
    check(m.ms_above_trip == 0, "model input current never above the 2.5 A trip level");
    check(lim_events[BITAIR_LIM_EV_SENSOR_FALLBACK] == 0, "no spurious sensor fallback from the ramp");
    check(lim_events[BITAIR_LIM_EV_STEP] > 0 && plant_input_a() <= 2.0f + 0.05f, "sustained limiter brings the input back to 2.0 A");
}

// C2. Switch Max -> 525/1175 while mining, frequency written first, the
// voltage write 20 ms later (preset_apply order after the fix).
static void scenario_preset_down_running(void)
{
    printf("\nC2. Max -> 525/1175 while mining (frequency write, then voltage write 20 ms later)\n");
    world_reset(675.0f, 1225);
    event_t ev[] = {
        {1000, ev_cold_boot, false}, {60000, ev_freq_525, false}, {60020, ev_mv_1175, false}, {90000, ev_finish, false},
    };
    run(ev, 4);
    printf("  rail lowered to %.0f mV when the chip was at %.2f MHz\n", m.rail_drop_to * 1000.0f, m.worst_pll_at_rail_drop);
    check(m.worst_pll_at_rail_drop <= 525.0f + 0.01f, "voltage only lowered once the frequency reached the new setting");
    check(chip.pll_mhz == 525.0f && fabsf(chip.rail_v - 1.175f) < 0.001f, "ends at 525 MHz / 1175 mV");
}

// C3. 525/1175 -> Max while mining: voltage first, then 25 MHz per pass.
static void scenario_preset_up_running(void)
{
    printf("\nC3. 525/1175 -> Max while mining (voltage write, then frequency write 20 ms later)\n");
    world_reset(525.0f, 1175);
    event_t ev[] = {
        {1000, ev_cold_boot, false}, {60000, ev_mv_1225, false}, {60020, ev_freq_675, false}, {90000, ev_finish, false},
    };
    run(ev, 4);
    check(chip.pll_mhz == 675.0f && fabsf(chip.rail_v - 1.225f) < 0.001f && m.max_sample_gap_ms <= 1500, "ends at Max, readings fresh");
}

// C4. Hard trip at 800 MHz / 1400 mV (plant fault +15 %): time for the
// per-pass ramp to reach the trip cap, against the 8 s settle time the
// escalation waits for.
static int64_t trip_ms, at_cap_ms;
static void scenario_trip_rampdown(void)
{
    printf("\nC4. Hard trip at 800 MHz / 1400 mV: ramp-down time with one 25 MHz step per pass\n");
    world_reset(800.0f, 1400);
    trip_ms = at_cap_ms = 0;
    event_t ev[] = {{1000, ev_cold_boot, false}, {26000, ev_fault, false}, {26001, ev_finish, false}};
    // run in slices so the trip and the arrival at the cap can be timed
    ev[2].at_ms = 90000;
    events = ev;
    n_events = 3;
    run(ev, 3);
    check(lim_events[BITAIR_LIM_EV_TRIP] == 1, "hard trip fired");
    check(lim_events[BITAIR_LIM_EV_PAUSE] == 0 && lim_events[BITAIR_LIM_EV_LATCH] == 0,
          "no escalation to a pause while the frequency was still ramping down");
    check(chip.pll_mhz <= BITAIR_LIM_TRIP_MHZ && fabsf(chip.rail_v - BITAIR_LIM_TRIP_MV / 1000.0f) < 0.001f, "ends at the trip cap 525 MHz / 1175 mV");
    printf("  input above the 2.5 A trip level for %.1f s in total (2 s hold + ramp-down)\n", m.ms_above_trip / 1000.0);
}

// D. The regulator refuses a new voltage for a while (an I2C error, or no
// VOUT_MODE yet): the loop has to set it again, without hammering the bus.
static void ev_vcore_bad(void) { vcore_fails = true; }
static void ev_vcore_ok(void) { vcore_fails = false; }
static void scenario_voltage_set_fails(void)
{
    printf("\nD1. The voltage set fails while a preset is raised, the regulator recovers after 5 s\n");
    world_reset(525.0f, 1175);
    event_t ev[] = {
        {1000, ev_cold_boot, false}, {59000, ev_vcore_bad, false}, {60000, ev_max, false},
        {65000, ev_vcore_ok, false}, {90000, ev_finish, false},
    };
    run(ev, 5);
    printf("  %d failed sets, ends at %.0f MHz / %.0f mV\n", vcore_failed_sets, chip.pll_mhz, chip.rail_v * 1000.0f);
    check(fabsf(chip.rail_v - 1.225f) < 0.001f && chip.pll_mhz == 675.0f, "the new voltage is set once the regulator accepts it");
    check(peak_while_refused == 525.0f, "the frequency doesn't rise before that");

    printf("\nD2. The same when the voltage is lowered\n");
    world_reset(675.0f, 1225);
    event_t ev2[] = {
        {1000, ev_cold_boot, false}, {59000, ev_vcore_bad, false}, {60000, ev_low, false},
        {70000, ev_vcore_ok, false}, {100000, ev_finish, false},
    };
    run(ev2, 5);
    check(fabsf(chip.rail_v - 1.175f) < 0.001f && chip.pll_mhz == 525.0f, "the lower voltage follows");

    printf("\nD3. A new voltage stays refused for 10 minutes\n");
    world_reset(600.0f, 1200);
    event_t ev3[] = {
        {1000, ev_cold_boot, false}, {60000, ev_vcore_bad, false}, {60001, ev_low, false}, {660000, ev_finish, false},
    };
    run(ev3, 4);
    printf("  %d tries in 10 minutes\n", vcore_failed_sets);
    check(vcore_failed_sets > 10 && vcore_failed_sets <= 70, "a refused voltage is tried again with a back-off");
    check(fabsf(chip.rail_v - 1.2f) < 0.001f, "the rail stays where it was");
}

// D4..D8. The frequency never goes above what the accepted voltage was set for.
static float d_mhz;
static void ev_vcore_dead(void) { vcore_fails = vcore_off_fails = true; }
static void ev_vcore_alive(void) { vcore_fails = vcore_off_fails = vcore_half = false; }
static void ev_vcore_half(void) { vcore_fails = vcore_half = true; }
static void ev_look_mhz(void) { d_mhz = chip.pll_mhz; }
static void ev_400_1400(void) { nvs.mhz = 400.0f; nvs.mv = 1400; }
static void ev_800_1400(void) { nvs.mhz = 800.0f; nvs.mv = 1400; }
static void scenario_frequency_waits_for_voltage(void)
{
    printf("\nD4. 500 MHz / 1000 mV to 800 / 1400 while every new voltage is refused, then 400 MHz / 1400 mV\n");
    world_reset(500.0f, 1000);
    event_t ev[] = {
        {1000, ev_cold_boot, false}, {59000, ev_vcore_bad, false}, {60000, ev_800_1400, false}, {660000, ev_look_mhz, false},
        {660001, ev_400_1400, false}, {680000, ev_finish, false},
    };
    run(ev, 6);
    printf("  highest %.0f MHz, %.0f MHz after 10 minutes, then %.0f MHz\n", peak_while_refused, d_mhz, chip.pll_mhz);
    check(peak_while_refused == 500.0f && d_mhz == 500.0f, "stays at the frequency of the accepted voltage");
    check(chip.pll_mhz == 400.0f && fabsf(chip.rail_v - 1.0f) < 0.001f, "a lower frequency is applied although the voltage is still refused");

    printf("\nD5. Off at 525 MHz / 1175 mV, Max set while Off, the regulator answers nothing until 60 s after On\n");
    world_reset(525.0f, 1175);
    event_t ev2[] = {
        {1000, ev_cold_boot, false}, {29000, ev_vcore_dead, false}, {30000, ev_pause, false}, {45000, ev_max, false},
        {60000, ev_resume, false},   {120000, ev_vcore_alive, false}, {260000, ev_finish, false},
    };
    run(ev2, 7);
    printf("  highest %.0f MHz while the rail was still at 1175 mV\n", peak_while_refused);
    check(peak_while_refused <= 525.0f, "the start doesn't ramp to the new frequency on the old voltage");
    check(G.ASIC_initalized && chip.pll_mhz == 675.0f && fabsf(chip.rail_v - 1.225f) < 0.001f, "mining starts at Max after that");

    printf("\nD6. A preset is raised half a second into the start after a pause, and its voltage is refused\n");
    world_reset(525.0f, 1175);
    event_t ev3[] = {
        {1000, ev_cold_boot, false}, {30000, ev_pause, false}, {60000, ev_resume, false}, {60500, ev_vcore_bad, false},
        {60501, ev_max, false}, {90000, ev_vcore_ok, false}, {120000, ev_finish, false},
    };
    run(ev3, 7);
    check(peak_while_refused <= 525.0f, "the start uses the frequency that goes with its voltage");
    check(chip.pll_mhz == 675.0f && fabsf(chip.rail_v - 1.225f) < 0.001f, "the new preset follows");

    printf("\nD7. Max set before Wi-Fi is up, its voltage is refused, then the init at boot and back to 525 MHz / 1175 mV\n");
    world_reset(525.0f, 1175);
    event_t ev4[] = {
        {3000, ev_vcore_bad, false}, {4000, ev_max, false}, {8000, ev_cold_boot, false}, {30000, ev_low, false},
        {40000, ev_look_mhz, false}, {41000, ev_vcore_ok, false}, {60000, ev_finish, false},
    };
    run(ev4, 7);
    check(tasks_created == 1 && peak_while_refused == 525.0f, "the init at boot keeps to the held frequency");
    check(d_mhz == 525.0f && chip.pll_mhz == 525.0f && fabsf(chip.rail_v - 1.175f) < 0.001f, "and the chip runs the last setting");

    printf("\nD8. A set that reports an error but reaches the rail\n");
    world_reset(525.0f, 1175);
    event_t ev5[] = {
        {1000, ev_cold_boot, false}, {59000, ev_vcore_half, false}, {60000, ev_max, false}, {63000, ev_vcore_alive, false},
        {63001, ev_low, false}, {90000, ev_finish, false},
    };
    run(ev5, 6);
    check(chip.pll_mhz == 525.0f && fabsf(chip.rail_v - 1.175f) < 0.001f, "raised, then back: the rail goes back too");
    world_reset(675.0f, 1225);
    event_t ev6[] = {
        {1000, ev_cold_boot, false}, {59000, ev_vcore_half, false}, {60000, ev_low, false}, {66000, ev_vcore_alive, false},
        {66001, ev_max, false}, {90000, ev_finish, false},
    };
    run(ev6, 6);
    check(chip.pll_mhz == 675.0f && fabsf(chip.rail_v - 1.225f) < 0.001f,
          "lowered, then back up: the voltage is set again");
}

// D9..D11. The regulator refuses the power off: it is tried again for as long as mining is stopped.
static bool d_rail_on, d_rail_off;
static void ev_off_bad(void) { vcore_off_fails = true; }
static void ev_off_ok(void) { vcore_off_fails = false; }
static void ev_look_rail_on(void) { d_rail_on = chip.rail_v > 1.0f; }
static void ev_look_rail_off(void) { d_rail_off = chip.rail_v == 0.0f; }
static void scenario_power_off_fails(void)
{
    printf("\nD9. The power off is refused at a pause, for a few seconds and then for an hour\n");
    world_reset(600.0f, 1200);
    event_t ev[] = {
        {1000, ev_cold_boot, false}, {29000, ev_off_bad, false}, {30000, ev_pause, false}, {45000, ev_look_rail_on, false},
        {45001, ev_off_ok, false},   {60000, ev_look_rail_off, false}, {61000, ev_resume, false}, {90000, ev_finish, false},
    };
    run(ev, 8);
    check(d_rail_on && d_rail_off, "the power goes off once the regulator accepts it");
    check(G.ASIC_initalized && chip.pll_mhz == 600.0f && fabsf(chip.rail_v - 1.2f) < 0.001f, "and the resume works as before");
    world_reset(600.0f, 1200);
    event_t ev2[] = {
        {1000, ev_cold_boot, false}, {29000, ev_off_bad, false}, {30000, ev_pause, false}, {3630000, ev_off_ok, false},
        {3695000, ev_look_rail_off, false}, {3700000, ev_finish, false},
    };
    run(ev2, 6);
    printf("  %d tries in an hour\n", vcore_failed_offs);
    check(vcore_failed_offs > 50 && vcore_failed_offs <= 70, "about once a minute, not a fast loop");
    check(d_rail_off, "and still off within a minute after an hour");

    printf("\nD10. The power off is refused at an overheat, the regulator stays hot\n");
    world_reset(600.0f, 1200);
    event_t ev3[] = {
        {1000, ev_cold_boot, false}, {29000, ev_off_bad, false}, {30000, ev_vr_hot, false}, {60000, ev_look_rail_on, false},
        {60001, ev_off_ok, false},   {70000, ev_look_rail_off, false}, {100000, ev_vr_ok, false}, {150000, ev_finish, false},
    };
    run(ev3, 8);
    check(d_rail_on && d_rail_off, "the power goes off during the cool-down");
    check(G.ASIC_initalized && chip.pll_mhz == 525.0f && fabsf(chip.rail_v - 1.175f) < 0.001f, "and mining restarts after it");

    printf("\nD11. A resume while the power off was still refused\n");
    world_reset(600.0f, 1200);
    event_t ev4[] = {
        {1000, ev_cold_boot, false}, {29000, ev_off_bad, false}, {30000, ev_pause, false}, {50000, ev_resume, false},
        {60000, ev_off_ok, false},   {200000, ev_finish, false},
    };
    run(ev4, 6);
    check(G.ASIC_initalized && chip.pll_mhz == 600.0f && fabsf(chip.rail_v - 1.2f) < 0.001f && m.edges == 2,
          "no late power off under the running chip");
}

// The text in miningStartIssue, "" when there is none.
static char s_issue[2][128];
static const char *issue(void) { return G.SYSTEM_MODULE.mining_start_issue ? G.SYSTEM_MODULE.mining_start_issue : ""; }
static void ev_issue_0(void) { snprintf(s_issue[0], sizeof(s_issue[0]), "%s", issue()); }
static void ev_issue_1(void) { snprintf(s_issue[1], sizeof(s_issue[1]), "%s", issue()); }
#define ISSUE_NO_CHIP "The mining chip did not answer. Trying again."
#define ISSUE_NO_POWER "The mining chip could not be powered. Trying again."
#define ISSUE_BOOT "The mining chip did not answer at power-up. Restart the unit to try again."

// E. mining_start() finds no chip: the loop used to call that running and
// never tried again. Now the power goes off again and it retries with a
// back-off, while every reason to stop still holds.
static int e_inits;
static bool e_rail_off;
static void ev_silent(void) { asic_no_answer = true; }
static void ev_answers(void) { asic_no_answer = false; }
static void ev_look(void) { e_inits = chip.init_calls; e_rail_off = chip.rail_v == 0.0f && chip.in_reset && !G.ASIC_initalized; }
static void ev_vr_warm(void) { g_vr_temp = 100.0f; }

static void scenario_resume_finds_no_chip(void)
{
    printf("\nE1. Resume while the chip doesn't answer, it answers again 60 s later\n");
    world_reset(600.0f, 1200);
    event_t ev[] = {
        {1000, ev_cold_boot, false}, {30000, ev_pause, false},   {40000, ev_silent, false}, {50000, ev_resume, false},
        {60000, ev_look, false},     {110000, ev_answers, false}, {200000, ev_finish, false},
    };
    run(ev, 7);
    printf("  %d ASIC inits in all, %d ten seconds after the resume\n", chip.init_calls, e_inits);
    check(e_inits == 2 && e_rail_off, "ASIC power is off and the chip in reset between the tries");
    check(G.ASIC_initalized && chip.pll_mhz == 600.0f && fabsf(chip.rail_v - 1.2f) < 0.001f, "mining starts at the setting by itself");
    check(G.SYSTEM_MODULE.asic_status == NULL, "the error message is gone after that");

    printf("\nE2. The chip stays silent for 2 hours\n");
    world_reset(600.0f, 1200);
    event_t ev2[] = {
        {1000, ev_cold_boot, false}, {30000, ev_pause, false}, {40000, ev_silent, false}, {50000, ev_resume, false},
        {7250000, ev_finish, false},
    };
    run(ev2, 5);
    printf("  %d tries\n", chip.init_calls - 1);
    check(chip.init_calls - 1 >= 20 && chip.init_calls - 1 <= 30, "about one try every 5 minutes, not a fast loop");
    check(G.SYSTEM_MODULE.asic_status != NULL && chip.init_ok == 1, "the error message stays");

    void (*const stops[][2])(void) = {{ev_pause, ev_resume}, {ev_fan_fault, ev_fan_ok}};
    for (int i = 0; i < 2; i++) {
        printf("\nE3. %s during the back-off, the chip would answer\n", i == 0 ? "Pause (purifier Off)" : "Fan fault");
        world_reset(600.0f, 1200);
        event_t ev3[] = {
            {1000, ev_cold_boot, false}, {30000, ev_pause, false},    {40000, ev_silent, false}, {50000, ev_resume, false},
            {60000, stops[i][0], false}, {61000, ev_answers, false},  {400000, ev_look, false},  {400001, stops[i][1], false},
            {410000, ev_finish, false},
        };
        run(ev3, 9);
        check(e_inits == 2 && e_rail_off, "no start while it lasts");
        check(G.ASIC_initalized && chip.init_calls == 3, "the start follows right after it");
    }
}

static void scenario_overheat_restart_finds_no_chip(void)
{
    printf("\nE4. The restart after an overheat finds no chip, and the regulator warms up again\n");
    world_reset(675.0f, 1225);
    event_t ev[] = {
        {1000, ev_cold_boot, false},  {60000, ev_vr_hot, false},   {61000, ev_vr_ok, false},  {80000, ev_silent, false},
        {120000, ev_vr_warm, false},  {121000, ev_answers, false}, {300000, ev_look, false},  {300001, ev_vr_ok, false},
        {330000, ev_finish, false},
    };
    run(ev, 9);
    check(e_inits == 2 && e_rail_off, "power stays off, and no retry while the regulator is at 100 C");
    check(G.ASIC_initalized && chip.init_calls == 3 && chip.pll_mhz == 525.0f && fabsf(chip.rail_v - 1.175f) < 0.001f,
          "a later start brings the chip up at the recovery point");
    check(!nvs.overheat && !G.SYSTEM_MODULE.overheat_mode, "and ends overheat mode");
}

// The API reports SYSTEM_MODULE.overheat_mode, "Disable Overheat Mode" clears the stored flag.
static bool o_stopping, o_cooling, o_waiting, o_cleared, o_paused;
static void ev_look_stopping(void) { o_stopping = G.SYSTEM_MODULE.overheat_mode; }
static void ev_look_cooling(void) { o_cooling = G.SYSTEM_MODULE.overheat_mode; }
static void ev_look_waiting(void) { o_waiting = G.SYSTEM_MODULE.overheat_mode; }
static void ev_look_cleared(void) { o_cleared = !G.SYSTEM_MODULE.overheat_mode; }
static void ev_look_paused(void) { o_paused = !G.SYSTEM_MODULE.overheat_mode; }
static void ev_overheat_reset(void) { nvs.overheat = false; }
static void ev_overheat_stored(void) { nvs.overheat = true; }
static void scenario_overheat_flag_while_stopped(void)
{
    printf("\nE7. Overheat mode is reset by the user while the restart is retried, and during a pause\n");
    world_reset(675.0f, 1225);
    event_t ev[] = {
        {1000, ev_cold_boot, false},   {60000, ev_vr_hot, false},          {61000, ev_look_stopping, false}, {61001, ev_vr_ok, false}, {80000, ev_look_cooling, false},
        {81000, ev_silent, false},     {110000, ev_look_waiting, false},   {110001, ev_overheat_reset, false},
        {111000, ev_look_cleared, false}, {120000, ev_finish, false},
    };
    run(ev, 10);
    check(o_stopping, "the flag shows at once, while the chip is still being stopped");
    check(o_cooling, "the flag shows during the cool-down");
    check(o_waiting && chip.init_calls == 2 && !G.ASIC_initalized, "and while the restart waits for its next try");
    check(o_cleared, "it goes away within a second of the reset");
    world_reset(600.0f, 1200);
    event_t ev2[] = {
        {1000, ev_cold_boot, false}, {20000, ev_overheat_stored, false}, {30000, ev_pause, false}, {40000, ev_overheat_reset, false},
        {41000, ev_look_paused, false}, {50000, ev_finish, false},
    };
    run(ev2, 6);
    check(o_paused, "the same during a pause");
}

static void scenario_deferred_init_finds_no_chip(void)
{
    printf("\nE5. Boot with mining paused, the deferred init finds no chip at first\n");
    world_reset(600.0f, 1200);
    asic_no_answer = true;
    event_t ev[] = {
        {5000, ev_pause_boot_resume, false}, {20000, ev_look, false}, {21000, ev_answers, false}, {60000, ev_finish, false},
    };
    run(ev, 4);
    check(e_inits == 1 && e_rail_off, "ASIC power is off until the retry");
    check(tasks_created == 1 && G.ASIC_initalized && chip.pll_mhz == 600.0f, "mining starts with the retry");
}

// E6. The cold-boot init found no chip: app_main returned without the mining
// tasks. A chip started later would run at full power without work.
static void scenario_failed_cold_boot(void)
{
    for (int i = 0; i < 2; i++) {
        printf("\nE6. Failed cold boot, then %s\n", i == 0 ? "a pause and a resume" : "an overheat");
        world_reset(600.0f, 1200);
        asic_no_answer = true;
        event_t ev[] = {
            {5000, ev_cold_boot, false}, {20000, ev_answers, false}, {30000, i == 0 ? ev_pause : ev_vr_hot, false},
            {40000, i == 0 ? ev_resume : ev_vr_ok, false}, {600000, ev_finish, false},
        };
        run(ev, 5);
        check(app_main_returned && tasks_created == 0, "app_main made no mining tasks");
        check(chip.init_calls == 1 && !G.ASIC_initalized && chip.rail_v == 0.0f && chip.in_reset,
              "the chip is never started without them, and its power is off");
    }
}

// E9. The API says why there is no hashing after a failed start.
static void scenario_start_issue(void)
{
    printf("\nE9. The start issue the API reports\n");
    world_reset(600.0f, 1200);
    event_t ev[] = {
        {1000, ev_cold_boot, false},  {29000, ev_issue_0, false}, {30000, ev_pause, false},    {40000, ev_silent, false},
        {49000, ev_issue_1, false},   {50000, ev_resume, false},  {200000, ev_finish, false},
    };
    run(ev, 7);
    check(s_issue[0][0] == '\0' && s_issue[1][0] == '\0', "none while mining runs, or during a pause");
    check(strcmp(issue(), ISSUE_NO_CHIP) == 0, "no chip: tells that it is tried again");
    world_reset(600.0f, 1200);
    event_t ev2[] = {
        {1000, ev_cold_boot, false},  {30000, ev_pause, false},    {40000, ev_silent, false},    {50000, ev_resume, false},
        {60000, ev_issue_0, false},   {70000, ev_pause, false},    {71000, ev_issue_1, false},   {80000, ev_answers, false},
        {90000, ev_resume, false},    {120000, ev_finish, false},
    };
    run(ev2, 10);
    check(s_issue[0][0] != '\0' && s_issue[1][0] == '\0', "gone when the user stops mining, nothing is tried then");
    check(G.ASIC_initalized && issue()[0] == '\0', "and none after a good start");
    world_reset(600.0f, 1200);
    event_t ev3[] = {
        {1000, ev_cold_boot, false}, {30000, ev_pause, false}, {40000, ev_vcore_bad, false}, {50000, ev_resume, false},
        {60000, ev_issue_0, false},  {61000, ev_vcore_ok, false}, {120000, ev_finish, false},
    };
    run(ev3, 7);
    check(strcmp(s_issue[0], ISSUE_NO_POWER) == 0 && issue()[0] == '\0', "a refused voltage has its own text, gone after a good start");
    world_reset(600.0f, 1200);
    asic_no_answer = true;
    event_t ev4[] = {
        {5000, ev_cold_boot, false}, {20000, ev_issue_0, false}, {30000, ev_pause, false}, {40000, ev_resume, false},
        {50000, ev_finish, false},
    };
    run(ev4, 5);
    check(strcmp(s_issue[0], ISSUE_BOOT) == 0 && strcmp(issue(), ISSUE_BOOT) == 0, "a failed cold boot asks for a restart");
}

// E8. An overheat before Wi-Fi is up: the loop has the ASIC power off when
// app_main reaches its cold-boot block. That is not a missing chip.
static void scenario_overheat_before_wifi(void)
{
    static const struct { const char *when; int64_t boot_ms, answers_ms; int inits; } C[] = {
        {"during the cool-down", 20000, 4000, 1},
        {"while the restart waits for its next try", 60000, 50000, 2},
        {"after the restart", 60000, 4000, 1},
    };
    for (int i = 0; i < 3; i++) {
        printf("\nE8. Overheat before Wi-Fi is up, app_main gets to its init %s\n", C[i].when);
        world_reset(600.0f, 1200);
        event_t ev[] = {
            {3000, ev_vr_hot, false}, {3500, ev_silent, false}, {4000, ev_vr_ok, false},
            {C[i].answers_ms, ev_answers, false}, {C[i].boot_ms, ev_cold_boot, false}, {200000, ev_finish, false},
        };
        run(ev, 6);
        check(tasks_created == 1 && !app_main_returned && !G.SYSTEM_MODULE.no_mining_tasks, "the mining tasks exist");
        check(G.ASIC_initalized && chip.pll_mhz == 525.0f && fabsf(chip.rail_v - 1.175f) < 0.001f, "mining runs at the recovery point");
        check(chip.init_calls == C[i].inits, "app_main doesn't try the chip without power, or start it a second time");
    }
}

// E10. Other boards: the reduced setting after an overheat is queued, the
// restart must wait until the settings cache has it.
static void scenario_overheat_other_board(void)
{
    printf("\nE10. Overheat on a board that isn't a Bitair, settings reach the cache 5 ms later\n");
    world_reset(625.0f, 1150);
    G.DEVICE_CONFIG.bitair = false;
    nvs_lag_ms = 5;
    event_t ev[] = {
        {1000, ev_cold_boot, false}, {60000, ev_vr_hot, false}, {61000, ev_vr_ok, false}, {160000, ev_finish, false},
    };
    run(ev, 4);
    nvs_lag_ms = 0;
    check(m.edges == 2 && m.edge_pll == 525.0f && chip.pll_mhz == 525.0f, "the restart ramps to the reduced frequency");
}

// E11. The regulator refuses the voltage from power-on until after Wi-Fi is up:
// no power is not a missing chip.
static void scenario_no_voltage_at_boot(void)
{
    printf("\nE11. The regulator refuses the voltage from power-on for 10 s, Wi-Fi is up after 5 s\n");
    world_reset(600.0f, 1200);
    event_t ev[] = {
        {100, ev_vcore_bad, false}, {5000, ev_cold_boot, false}, {10000, ev_vcore_ok, false}, {200000, ev_finish, false},
    };
    run(ev, 4);
    check(tasks_created == 1 && !G.SYSTEM_MODULE.no_mining_tasks, "the mining tasks exist");
    check(G.ASIC_initalized && chip.pll_mhz == 600.0f && fabsf(chip.rail_v - 1.2f) < 0.001f, "mining starts once the voltage is accepted");
    check(issue()[0] == '\0', "and no start issue is left");
}

// E12. Power cut or restart during an overheat cool-down: the stored flag is
// all that is left of it. It used to stay on, with the fan at Turbo, while the
// chip ran the setting that had overheated.
static bool o_left_early;
static void ev_look_left_early(void) { o_left_early = nvs.overheat; }
static void scenario_restart_during_cooldown(void)
{
    printf("\nE12. Restart during the cool-down of an overheat at 675 MHz / 1225 mV\n");
    world_reset(675.0f, 1225);
    nvs.overheat = true;
    event_t ev[] = {{5000, ev_cold_boot, false}, {20000, ev_look_left_early, false}, {60000, ev_finish, false}};
    run(ev, 3);
    check(G.ASIC_initalized && chip.pll_mhz == 525.0f && fabsf(chip.rail_v - 1.175f) < 0.001f, "mining runs at the recovery point");
    check(o_left_early && !nvs.overheat && !G.SYSTEM_MODULE.overheat_mode, "overheat mode ends by itself after the cool-down time");

    printf("\nE12b. The same with the purifier Off at boot, and with a regulator that is still hot\n");
    world_reset(675.0f, 1225);
    nvs.overheat = true;
    event_t ev2[] = {{100, ev_pause, false}, {5000, ev_cold_boot, false}, {60000, ev_finish, false}};
    run(ev2, 3);
    check(!G.ASIC_initalized && !nvs.overheat, "it ends while mining is stopped too");
    world_reset(675.0f, 1225);
    nvs.overheat = true;
    event_t ev3[] = {
        {100, ev_pause, false}, {200, ev_vr_warm, false}, {5000, ev_cold_boot, false}, {60000, ev_look_left_early, false},
        {61000, ev_vr_ok, false}, {70000, ev_finish, false},
    };
    run(ev3, 6);
    check(o_left_early && !nvs.overheat, "but not before the regulator has cooled down");

    printf("\nE12c. The lower setting reaches the settings cache 5 ms late\n");
    for (int boot_ms = 2000; boot_ms <= 10000; boot_ms += 1000) {
        world_reset(675.0f, 1225);
        nvs.overheat = true;
        nvs_lag_ms = 5;
        event_t ev4[] = {{boot_ms, ev_cold_boot, false}, {60000, ev_finish, false}};
        run(ev4, 2);
        nvs_lag_ms = 0;
        if (peak_any > 525.0f) break;
    }
    printf("  highest %.0f MHz\n", peak_any);
    check(peak_any == 525.0f, "the chip never runs above the recovery point");

    printf("\nE12d. Another overheat right after that restart, and its own restart finds no chip\n");
    world_reset(675.0f, 1225);
    nvs.overheat = true;
    event_t ev5[] = {
        {2000, ev_cold_boot, false}, {15000, ev_vr_hot, false}, {16000, ev_vr_ok, false}, {17000, ev_silent, false},
        {80000, ev_look_left_early, false}, {80001, ev_answers, false}, {200000, ev_finish, false},
    };
    run(ev5, 7);
    check(o_left_early, "overheat mode stays on until that one is over");
    check(!nvs.overheat && G.ASIC_initalized, "and ends with it");
}

int main(int argc, char **argv)
{
    verbose = argc > 1 && strcmp(argv[1], "-v") == 0;
    printf("Power management loop harness (real power_management_task.c, asic_init.c, frequency_transition_bmXX.c)\n");
    scenario_overheat_recovery();
    scenario_off_preset_change();
    scenario_off_preset_raise();
    scenario_off_on_control();
    scenario_boot_off_deferred();
    scenario_boot_deferred_unseen();
    scenario_boot_off_on_before_wifi();
    scenario_boot_toggle_before_wifi();
    scenario_toggle_during_app_block();
    scenario_boot_fan_fault();
    scenario_ramp_up();
    scenario_preset_down_running();
    scenario_preset_up_running();
    scenario_trip_rampdown();
    scenario_voltage_set_fails();
    scenario_frequency_waits_for_voltage();
    scenario_power_off_fails();
    scenario_resume_finds_no_chip();
    scenario_overheat_restart_finds_no_chip();
    scenario_overheat_flag_while_stopped();
    scenario_deferred_init_finds_no_chip();
    scenario_failed_cold_boot();
    scenario_overheat_before_wifi();
    scenario_start_issue();
    scenario_overheat_other_board();
    scenario_no_voltage_at_boot();
    scenario_restart_during_cooldown();
    printf("\npm_harness: %d check(s), %d violated\n", checks_run, violations);
    const char *strict = getenv("STRICT");
    return (strict != NULL && strict[0] == '0') ? 0 : (violations > 0);
}
