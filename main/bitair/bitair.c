#include <string.h>
#include <stdlib.h>
#include <math.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "esp_cpu.h"
#include "esp_rom_sys.h"
#include "esp_attr.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "driver/ledc.h"
#include "driver/i2c_master.h"

#include "global_state.h"
#include "nvs_config.h"
#include "i2c_bitaxe.h"
#include "thermal.h"
#include "adc.h"
#include "cjson_utils.h"
#include "bitair.h"
#include "bitair_settings.h"
#include "bitair_power.h"
#include "bitair_ota.h"
#include "bitair_ota_logic.h"
#include "bitair_lock.h"
#include "TPS546.h"
#ifdef CONFIG_HEATBIT_CLOUD
#include "heatbit_cloud.h"
#endif
#include "system.h"

static const char *TAG = "bitair";

#define BITAIR_GPIO_PURIFIER_IN   GPIO_NUM_40 // INPUT ONLY
#define BITAIR_GPIO_AIR_RX        GPIO_NUM_39
#define BITAIR_GPIO_LED           GPIO_NUM_41
#define BITAIR_VBUS_ADC_CHANNEL   5           // ADC1_CH5 = GPIO6
#define BITAIR_VBUS_NUM           63
#define BITAIR_VBUS_DEN           12
#define BITAIR_AIR_UART           UART_NUM_2
#define BITAIR_AHT20_ADDR         0x38

#define BITAIR_LED_TIMER          LEDC_TIMER_3
#define BITAIR_LED_CHANNEL        LEDC_CHANNEL_7
#define BITAIR_LED_FREQ_HZ        5000

#define TASK_PERIOD_MS            100
#define PWM_CAPTURE_WINDOW_MS     3   // ~60 periods at 20 kHz; ISR enabled only inside the window
#define PWM_EDGE_BUF              96
#define INPUT_STABLE_SAMPLES      5   // 500 ms of identical classification before accepting a change
#define INPUT_APPLY_MIN_INTERVAL_US (2LL * 1000 * 1000)
#define AHT20_PERIOD_US           (5LL * 1000 * 1000)
#define AHT20_CONVERSION_US       (90LL * 1000)
#define VBUS_PERIOD_US            (1LL * 1000 * 1000)
#define AIR_STALE_US              (30LL * 1000 * 1000)
#define ROOM_STALE_US             (30LL * 1000 * 1000)
#define TEMP_UNKNOWN_GRACE_US     (3LL * 1000 * 1000)
#define SLOW_PERIOD_US            (1LL * 1000 * 1000)
#define FILTER_SAVE_US            (30LL * 60 * 1000 * 1000)   // NVS write at most every 30 min
#define HISTORY_INTERVAL_S        120
#define HISTORY_LEN               720                         // 24 h at 2 min
#define PRESET_SETTLE_US          (5LL * 1000 * 1000)

// ---------------------------------------------------------------------------
// Shared state (written by the bitair task / fan task, read by the HTTP server)
// ---------------------------------------------------------------------------
typedef struct {
    // purifier PWM request
    volatile float input_duty;          // -1 = unknown
    volatile float input_period_us;
    volatile int input_mode;            // bitair_fan_mode_t, accepted (debounced)
    volatile bool input_active;         // edges present (PWM) vs static level
    // air sensor
    volatile bool air_ok;
    volatile uint16_t air_co2;
    volatile uint16_t air_tvoc_raw;
    volatile uint16_t air_ch2o_raw;
    volatile int64_t air_last_us;
    // room sensor
    volatile bool room_present;
    volatile float room_temp;
    volatile float room_rh;
    volatile int64_t room_last_us;
    // VBUS
    volatile float vbus_v;              // -1 = unknown
    // fan
    volatile uint8_t fan_reg;
    volatile int fan_reason;            // bitair_fan_reason_t
    // filter estimate (hours at full fan speed)
    volatile double filter_used_h;
    // overclock presets
    volatile int preset_active;         // index or BITAIR_PRESET_CUSTOM
    // purifier Off (bitair_off_update)
    volatile int off_phase;             // bitair_off_phase_t
    volatile bool off_paused;           // mining is paused while the purifier is Off
} bitair_state_t;

static bitair_state_t s_state = {
    .input_duty = -1.0f,
    .input_mode = BITAIR_FAN_UNKNOWN,
    .room_temp = -1.0f,
    .room_rh = -1.0f,
    .vbus_v = -1.0f,
    .preset_active = BITAIR_PRESET_CUSTOM,
};

_Static_assert(BITAIR_OC_CHIP_LIMIT_DEFAULT_C == (int)BITAIR_STEP_CHIP_TEMP_C, "chip limit default mismatch");
_Static_assert(BITAIR_OC_CHIP_LIMIT_MIN_C == (int)BITAIR_STEP_CHIP_MIN_C, "chip limit minimum mismatch");

static GlobalState *s_global = NULL;

// ---------------------------------------------------------------------------
// GPIO40 PWM capture: any-edge ISR enabled only for a short window per poll
// ---------------------------------------------------------------------------
static volatile uint32_t s_edge_t[PWM_EDGE_BUF];
static volatile uint8_t s_edge_lvl[PWM_EDGE_BUF];
static volatile uint32_t s_edge_n;
static volatile bool s_capture;
static bool s_purifier_ok;

static void IRAM_ATTR purifier_input_isr(void *arg)
{
    if (!s_capture) {
        return;
    }
    uint32_t n = s_edge_n;
    if (n < PWM_EDGE_BUF) {
        s_edge_t[n] = esp_cpu_get_cycle_count();
        s_edge_lvl[n] = (uint8_t)gpio_get_level(BITAIR_GPIO_PURIFIER_IN);
        s_edge_n = n + 1;
    }
}

static esp_err_t purifier_input_init(void)
{
    // INPUT only, no pulls: the purifier controller drives this line.
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << BITAIR_GPIO_PURIFIER_IN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&io_conf), TAG, "GPIO40 config failed");
    ESP_RETURN_ON_ERROR(gpio_intr_disable(BITAIR_GPIO_PURIFIER_IN), TAG, "GPIO40 intr disable failed");

    esp_err_t err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    ESP_RETURN_ON_ERROR(gpio_isr_handler_add(BITAIR_GPIO_PURIFIER_IN, purifier_input_isr, NULL), TAG, "GPIO40 ISR add failed");
    return ESP_OK;
}

// Returns the classified mode for this sample, updates duty/period telemetry.
// BITAIR_FAN_UNKNOWN: the capture was disturbed (a flash write stalled the
// edge ISR), don't feed it to the debounce.
static bitair_fan_mode_t purifier_input_sample(void)
{
    static uint32_t t[PWM_EDGE_BUF];
    static uint8_t lvl[PWM_EDGE_BUF];

    s_edge_n = 0;
    s_capture = true;
    gpio_intr_enable(BITAIR_GPIO_PURIFIER_IN);
    vTaskDelay(pdMS_TO_TICKS(PWM_CAPTURE_WINDOW_MS));
    gpio_intr_disable(BITAIR_GPIO_PURIFIER_IN);
    s_capture = false;

    int n = (int)s_edge_n;
    for (int i = 0; i < n; i++) {
        t[i] = s_edge_t[i];
        lvl[i] = s_edge_lvl[i];
    }

    float duty = 0.0f, period = 0.0f;
    if (!bitair_edges_consistent(t, n)) {
        return BITAIR_FAN_UNKNOWN;
    }
    if (bitair_duty_from_edges(t, lvl, n, esp_rom_get_cpu_ticks_per_us(), &duty, &period)) {
        s_state.input_active = true;
    } else {
        // No edges: steady level. Steady high = turbo request, steady low = off.
        s_state.input_active = false;
        duty = gpio_get_level(BITAIR_GPIO_PURIFIER_IN) ? 100.0f : 0.0f;
        period = 0.0f;
    }
    s_state.input_duty = duty;
    s_state.input_period_us = period;
    return bitair_classify_duty(duty);
}

// ---------------------------------------------------------------------------
// TPM300A air sensor on UART2 RX (GPIO39)
// ---------------------------------------------------------------------------
static bool s_air_uart_ok;
static bitair_tpm300a_parser_t s_tpm;

static esp_err_t air_sensor_init(void)
{
    uart_config_t cfg = {
        .baud_rate = 9600,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_RETURN_ON_ERROR(uart_driver_install(BITAIR_AIR_UART, 256, 0, 0, NULL, 0), TAG, "UART2 install failed");
    ESP_RETURN_ON_ERROR(uart_param_config(BITAIR_AIR_UART, &cfg), TAG, "UART2 config failed");
    // RX only: TX is not routed to any pin.
    ESP_RETURN_ON_ERROR(uart_set_pin(BITAIR_AIR_UART, UART_PIN_NO_CHANGE, BITAIR_GPIO_AIR_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE), TAG, "UART2 pins failed");
    bitair_tpm300a_parser_init(&s_tpm);
    return ESP_OK;
}

static void air_sensor_poll(int64_t now)
{
    uint8_t buf[64];
    int n;
    while ((n = uart_read_bytes(BITAIR_AIR_UART, buf, sizeof(buf), 0)) > 0) {
        for (int i = 0; i < n; i++) {
            bitair_tpm300a_reading_t r;
            if (bitair_tpm300a_feed(&s_tpm, buf[i], &r)) {
                s_state.air_co2 = r.co2_ppm;
                s_state.air_tvoc_raw = r.tvoc_raw;
                s_state.air_ch2o_raw = r.ch2o_raw;
                s_state.air_last_us = now;
                if (!s_state.air_ok) {
                    ESP_LOGI(TAG, "Air sensor online (CO2 %u ppm, TVOC %.3f mg/m3)", r.co2_ppm, r.tvoc_raw / 1000.0f);
                }
                s_state.air_ok = true;
            }
        }
    }
    if (s_state.air_ok && (now - s_state.air_last_us) > AIR_STALE_US) {
        ESP_LOGW(TAG, "Air sensor data stale");
        s_state.air_ok = false;
    }
}

// ---------------------------------------------------------------------------
// AHT20 room temperature / humidity
// ---------------------------------------------------------------------------
static i2c_master_dev_handle_t s_aht20;
static bool s_aht20_waiting;
static int64_t s_aht20_next_us;
static int64_t s_aht20_trigger_us;
static int s_aht20_retries;

static esp_err_t aht20_init(void)
{
    i2c_master_bus_handle_t bus;
    ESP_RETURN_ON_ERROR(i2c_bitaxe_get_master_bus_handle(&bus), TAG, "no I2C bus");
    if (bus == NULL || i2c_master_probe(bus, BITAIR_AHT20_ADDR, 50) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    ESP_RETURN_ON_ERROR(i2c_bitaxe_add_device(BITAIR_AHT20_ADDR, &s_aht20, "AHT20"), TAG, "AHT20 add failed");

    uint8_t reset = 0xBA;
    i2c_bitaxe_register_write_bytes(s_aht20, &reset, 1);
    vTaskDelay(pdMS_TO_TICKS(20));
    uint8_t init[3] = {0xBE, 0x08, 0x00};
    ESP_RETURN_ON_ERROR(i2c_bitaxe_register_write_bytes(s_aht20, init, sizeof(init)), TAG, "AHT20 init failed");
    vTaskDelay(pdMS_TO_TICKS(10));
    s_state.room_present = true;
    return ESP_OK;
}

static void aht20_poll(int64_t now)
{
    if (!s_state.room_present) {
        return;
    }
    if (!s_aht20_waiting) {
        if (now < s_aht20_next_us) {
            return;
        }
        uint8_t cmd[3] = {0xAC, 0x33, 0x00};
        if (i2c_bitaxe_register_write_bytes(s_aht20, cmd, sizeof(cmd)) == ESP_OK) {
            s_aht20_waiting = true;
            s_aht20_trigger_us = now;
            s_aht20_retries = 0;
        }
        s_aht20_next_us = now + AHT20_PERIOD_US;
        return;
    }
    if (now - s_aht20_trigger_us < AHT20_CONVERSION_US) {
        return;
    }
    uint8_t b[6] = {0};
    float t, rh;
    if (i2c_master_receive(s_aht20, b, sizeof(b), 100) == ESP_OK && bitair_aht20_convert(b, &t, &rh)) {
        s_state.room_temp = t;
        s_state.room_rh = rh;
        s_state.room_last_us = now;
        s_aht20_waiting = false;
    } else if (++s_aht20_retries >= 3) {
        s_aht20_waiting = false;
    }
}

// ---------------------------------------------------------------------------
// LED (GPIO41)
// ---------------------------------------------------------------------------
static bool s_led_ok;
static uint32_t s_led_duty = UINT32_MAX;

static esp_err_t led_init(void)
{
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = BITAIR_LED_TIMER,
        .freq_hz = BITAIR_LED_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "LEDC timer failed");
    uint32_t duty = bitair_led_duty(nvs_config_get_u16(NVS_CONFIG_LED_BRIGHTNESS), nvs_config_get_bool(NVS_CONFIG_NIGHT_MODE));
    ledc_channel_config_t ch = {
        .gpio_num = BITAIR_GPIO_LED,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = BITAIR_LED_CHANNEL,
        .timer_sel = BITAIR_LED_TIMER,
        .duty = duty,
        .hpoint = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&ch), TAG, "LEDC channel failed");
    s_led_duty = duty;
    return ESP_OK;
}

static void led_poll(void)
{
    uint32_t duty = bitair_led_duty(nvs_config_get_u16(NVS_CONFIG_LED_BRIGHTNESS), nvs_config_get_bool(NVS_CONFIG_NIGHT_MODE));
    if (duty != s_led_duty) {
        if (ledc_set_duty(LEDC_LOW_SPEED_MODE, BITAIR_LED_CHANNEL, duty) == ESP_OK &&
            ledc_update_duty(LEDC_LOW_SPEED_MODE, BITAIR_LED_CHANNEL) == ESP_OK) {
            s_led_duty = duty;
        }
    }
}

// ---------------------------------------------------------------------------
// VBUS (GPIO6)
// ---------------------------------------------------------------------------
static bool s_vbus_ok;
static int64_t s_vbus_next_us;

static void vbus_poll(int64_t now)
{
    if (!s_vbus_ok || now < s_vbus_next_us) {
        return;
    }
    s_vbus_next_us = now + VBUS_PERIOD_US;
    int mv = ADC_get_aux_mv();
    if (mv < 0) {
        return;
    }
    float v = (float)mv * BITAIR_VBUS_NUM / BITAIR_VBUS_DEN / 1000.0f;
    s_state.vbus_v = (s_state.vbus_v < 0.0f) ? v : (0.7f * s_state.vbus_v + 0.3f * v);
}

// ---------------------------------------------------------------------------
// HEPA filter estimate: fan run-hours weighted by duty, saved every 30 min
// ---------------------------------------------------------------------------
static float s_filter_cache_seen;      // last settings-cache value we saw
static float s_filter_pending;         // last value we wrote
static int64_t s_filter_saved_us;
static int64_t s_filter_last_us;

static void filter_init(int64_t now)
{
    float v = nvs_config_get_float(NVS_CONFIG_FILTER_USED_HOURS);
    s_state.filter_used_h = v;
    s_filter_cache_seen = v;
    s_filter_pending = v;
    s_filter_saved_us = now;
    s_filter_last_us = now;
}

static void filter_poll(int64_t now)
{
    // A PATCH (reset after a filter change, or a manual value) updates the
    // settings cache: adopt it. Our own writes reach the cache asynchronously,
    // so ignore the value we wrote last.
    float v = nvs_config_get_float(NVS_CONFIG_FILTER_USED_HOURS);
    if (v != s_filter_cache_seen) {
        s_filter_cache_seen = v;
        if (v != s_filter_pending) {
            ESP_LOGI(TAG, "Filter hours set to %.1f h", v);
            s_state.filter_used_h = v;
            s_filter_pending = v;
            s_filter_saved_us = now;
        }
    }
    s_state.filter_used_h = bitair_filter_add_hours(s_state.filter_used_h, s_state.fan_reg,
                                                    (double)(now - s_filter_last_us) / 1e6);
    s_filter_last_us = now;
    if (now - s_filter_saved_us >= FILTER_SAVE_US) {
        s_filter_saved_us = now;
        float f = (float)s_state.filter_used_h;
        if (f != s_filter_pending) {
            s_filter_pending = f;
            nvs_config_set_float(NVS_CONFIG_FILTER_USED_HOURS, f);
        }
    }
}

// ---------------------------------------------------------------------------
// Short history for the Air page (24 h at 2 min, kept in RAM only)
// ---------------------------------------------------------------------------
typedef struct {
    uint16_t co2;       // ppm, 0xFFFF = none
    uint16_t tvoc;      // ug/m3, 0xFFFF = none
    int16_t temp_x10;   // C x10, INT16_MIN = none
    uint16_t rh_x10;    // % x10, 0xFFFF = none
    uint8_t fan_pct;
    uint8_t pad;
} bitair_hist_t;

static bitair_hist_t *s_hist;
static int s_hist_head;      // next write slot
static int s_hist_count;
static int64_t s_hist_last_us;
static SemaphoreHandle_t s_hist_lock;
static double s_acc_co2, s_acc_tvoc, s_acc_temp, s_acc_rh, s_acc_fan;
static int s_acc_air_n, s_acc_room_n, s_acc_n;

static void history_init(int64_t now)
{
    s_hist = heap_caps_calloc(HISTORY_LEN, sizeof(bitair_hist_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_hist == NULL) {
        s_hist = calloc(HISTORY_LEN, sizeof(bitair_hist_t));
    }
    s_hist_lock = xSemaphoreCreateMutex();
    s_hist_last_us = now;
    if (s_hist == NULL || s_hist_lock == NULL) {
        ESP_LOGW(TAG, "No memory for the air history");
    }
}

static void history_poll(int64_t now)
{
    if (s_hist == NULL || s_hist_lock == NULL) {
        return;
    }
    if (s_state.air_ok) {
        s_acc_co2 += s_state.air_co2;
        s_acc_tvoc += s_state.air_tvoc_raw;
        s_acc_air_n++;
    }
    if (s_state.room_temp > -1.0f && s_state.room_rh >= 0.0f) {
        s_acc_temp += s_state.room_temp;
        s_acc_rh += s_state.room_rh;
        s_acc_room_n++;
    }
    s_acc_fan += bitair_fan_reg_to_percent(s_state.fan_reg);
    s_acc_n++;
    if (now - s_hist_last_us < (int64_t)HISTORY_INTERVAL_S * 1000000LL) {
        return;
    }
    s_hist_last_us = now;
    bitair_hist_t h = {
        .co2 = s_acc_air_n ? (uint16_t)(s_acc_co2 / s_acc_air_n + 0.5) : 0xFFFF,
        .tvoc = s_acc_air_n ? (uint16_t)(s_acc_tvoc / s_acc_air_n + 0.5) : 0xFFFF,
        .temp_x10 = s_acc_room_n ? (int16_t)lround(s_acc_temp / s_acc_room_n * 10.0) : INT16_MIN,
        .rh_x10 = s_acc_room_n ? (uint16_t)lround(s_acc_rh / s_acc_room_n * 10.0) : 0xFFFF,
        .fan_pct = s_acc_n ? (uint8_t)lround(s_acc_fan / s_acc_n) : 0,
    };
    s_acc_co2 = s_acc_tvoc = s_acc_temp = s_acc_rh = s_acc_fan = 0.0;
    s_acc_air_n = s_acc_room_n = s_acc_n = 0;
    xSemaphoreTake(s_hist_lock, portMAX_DELAY);
    s_hist[s_hist_head] = h;
    s_hist_head = (s_hist_head + 1) % HISTORY_LEN;
    if (s_hist_count < HISTORY_LEN) s_hist_count++;
    xSemaphoreGive(s_hist_lock);
}

// ---------------------------------------------------------------------------
// Overclock presets (the thermal step-down is a runtime cap, see limiter_poll)
// ---------------------------------------------------------------------------
static char s_preset_seen[16];         // ocPreset value last handled
static int64_t s_preset_applied_us;
static bitair_mig_state_t s_mig;       // migration marker state of this boot (bitair_mig_marker_step)

static uint16_t preset_schema_stored(void)
{
    return nvs_config_has_key(NVS_CONFIG_OC_PRESET_SCHEMA) ? nvs_config_get_u16(NVS_CONFIG_OC_PRESET_SCHEMA) : 0;
}

static void preset_schema_write(const bitair_mig_out_t *o)
{
    if (o->write_schema) nvs_config_set_u16(NVS_CONFIG_OC_PRESET_SCHEMA, o->schema);
}

// Queues the preset's frequency and voltage.
static void preset_store(const bitair_preset_t *p)
{
    // The settings cache updates one queued write at a time, and the power
    // management loop may read in between: frequency first when it goes down,
    // so the chip never runs the old frequency on the new, lower voltage.
    if (bitair_preset_freq_first(nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY), (float)p->frequency_mhz)) {
        nvs_config_set_float(NVS_CONFIG_ASIC_FREQUENCY, (float)p->frequency_mhz);
        nvs_config_set_u16(NVS_CONFIG_ASIC_VOLTAGE, p->core_voltage_mv);
    } else {
        nvs_config_set_u16(NVS_CONFIG_ASIC_VOLTAGE, p->core_voltage_mv);
        nvs_config_set_float(NVS_CONFIG_ASIC_FREQUENCY, (float)p->frequency_mhz);
    }
}

static void preset_apply(int idx, const char *why)
{
    const bitair_preset_t *p = bitair_preset_get(idx);
    if (p == NULL) return;
    ESP_LOGW(TAG, "Overclock preset %s: %u MHz, %u mV, fan at least %s (%s)", p->label, p->frequency_mhz,
             p->core_voltage_mv, bitair_fan_mode_name(p->min_fan), why);
    preset_store(p);
    s_preset_applied_us = esp_timer_get_time();
    s_state.preset_active = idx;
}

void bitair_fw_lineage_check(void)
{
    const char *prev = NULL;
    const char *cur = NULL;
    SYSTEM_firmware_fingerprints(&prev, &cur);
    char *seen = nvs_config_has_key(NVS_CONFIG_OC_PRESET_FW) ? nvs_config_get_string(NVS_CONFIG_OC_PRESET_FW) : NULL;
    char *kept = nvs_config_has_key(NVS_CONFIG_OC_PRESET_KEEP) ? nvs_config_get_string(NVS_CONFIG_OC_PRESET_KEEP) : NULL;
    bitair_mig_in_t in = {.prev_fp = prev, .current_fp = cur, .seen_fp = seen, .kept_fp = kept,
                          .stored_schema = preset_schema_stored()};
    bitair_mig_out_t o;
    bitair_mig_marker_step(BITAIR_MIG_LINEAGE, &in, &s_mig, &o);
    if (o.write_schema) {
        // Kept until the migration is stored again, also if this boot never
        // reaches presets_boot.
        ESP_LOGW(TAG, "An older firmware ran since the preset migration: it runs again");
        preset_schema_write(&o);
    }
    if (o.write_fw) {
        nvs_config_set_string(NVS_CONFIG_OC_PRESET_FW, cur);
    }
    if (o.write_kept) {
        nvs_config_set_string(NVS_CONFIG_OC_PRESET_KEEP, cur);
    }
    free(seen);
    free(kept);
}

// Boot: bring the stored preset in line with the table before mining starts
// (bitair_preset_boot_resolve). Runs once per boot, from bitair_init. Old
// preset values migrate once per migration schema (oc_preset_mig), stored
// once this build stays installed (bitair_preset_schema_when).
static void presets_boot(void)
{
    bool id_set = nvs_config_has_key(NVS_CONFIG_OC_PRESET);
    char *id = id_set ? nvs_config_get_string(NVS_CONFIG_OC_PRESET) : NULL;
    bool core_set = nvs_config_has_key(NVS_CONFIG_ASIC_FREQUENCY) || nvs_config_has_key(NVS_CONFIG_ASIC_VOLTAGE);
    bitair_mig_in_t mig_in = {.stored_schema = preset_schema_stored(), .trial_pending = bitair_ota_trial_pending()};
    bitair_mig_out_t mig;
    bitair_mig_marker_step(BITAIR_MIG_BOOT, &mig_in, &s_mig, &mig);
    uint16_t schema = mig.boot_schema;
    float freq = nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);
    uint16_t mv = nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE);
    int idx = BITAIR_PRESET_CUSTOM;
    bitair_preset_boot_t act = bitair_preset_boot_resolve(id, core_set, schema, freq, mv, &idx);
    const bitair_preset_t *p = bitair_preset_get(idx);
    switch (act) {
        case BITAIR_PRESET_BOOT_APPLY:
            if (p == NULL) break;
            ESP_LOGW(TAG, "Preset at boot: %s at %.0f MHz, %u mV -> %s %u MHz, %u mV", id ? id : "not set", freq, mv,
                     p->label, p->frequency_mhz, p->core_voltage_mv);
            preset_apply(idx, "boot");
            nvs_config_set_string(NVS_CONFIG_OC_PRESET, p->id);
            break;
        case BITAIR_PRESET_BOOT_SET_ID:
            if (p == NULL) break;
            ESP_LOGI(TAG, "Preset at boot: %.0f MHz, %u mV is the %s preset", freq, mv, p->label);
            nvs_config_set_string(NVS_CONFIG_OC_PRESET, p->id);
            s_state.preset_active = idx;
            break;
        case BITAIR_PRESET_BOOT_SET_CUSTOM:
            ESP_LOGI(TAG, "Preset at boot: own setting %.0f MHz, %u mV kept as Custom", freq, mv);
            nvs_config_set_string(NVS_CONFIG_OC_PRESET, "custom");
            s_state.preset_active = BITAIR_PRESET_CUSTOM;
            break;
        case BITAIR_PRESET_BOOT_KEEP:
        default:
            s_state.preset_active = idx >= 0 ? idx : BITAIR_PRESET_CUSTOM;
            break;
    }
    const char *seen = p != NULL ? p->id : "custom";
    snprintf(s_preset_seen, sizeof(s_preset_seen), "%s", seen);
    free(id);
    // After the preset writes (one queue, in order): the migration is done.
    // During an update trial only once it commits, so a rollback (or a later
    // downgrade, see bitair_fw_lineage_check) followed by a new update still
    // migrates the old pairs.
    switch (mig.store) {
        case BITAIR_PRESET_SCHEMA_NOW:
            ESP_LOGI(TAG, "Preset migration schema %u -> %u", schema, BITAIR_PRESET_MIGRATION_SCHEMA);
            preset_schema_write(&mig);
            break;
        case BITAIR_PRESET_SCHEMA_ON_COMMIT:
            ESP_LOGI(TAG, "Preset migration schema %u -> %u once the update trial commits", schema,
                     BITAIR_PRESET_MIGRATION_SCHEMA);
            break;
        case BITAIR_PRESET_SCHEMA_NONE:
        default:
            break;
    }
    if (act == BITAIR_PRESET_BOOT_KEEP) return;
    // The writes go through the NVS queue. Wait briefly so the first ASIC
    // init already reads the new values (the loop would pick them up anyway).
    for (int i = 0; i < 20; i++) {
        char *now_id = nvs_config_get_string(NVS_CONFIG_OC_PRESET);
        bool done = nvs_config_has_key(NVS_CONFIG_OC_PRESET) && now_id != NULL && strcmp(now_id, seen) == 0;
        free(now_id);
        if (done && act == BITAIR_PRESET_BOOT_APPLY) {
            done = bitair_preset_match(nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY),
                                       nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE)) == idx;
        }
        if (done) break;
        vTaskDelay(pdMS_TO_TICKS(25));
    }
}

// Bitair task, after bitair_ota_trial_poll: the trial committed (a rollback
// restarts inside bitair_ota_trial_poll), store the migration schema.
static void presets_mig_commit_poll(void)
{
    if (!s_mig.on_commit) return;
    bitair_mig_in_t in = {.trial_pending = bitair_ota_trial_pending()};
    bitair_mig_out_t o;
    bitair_mig_marker_step(BITAIR_MIG_POLL, &in, &s_mig, &o);
    if (!o.write_schema) return;
    ESP_LOGI(TAG, "Update trial committed: preset migration schema %u stored", BITAIR_PRESET_MIGRATION_SCHEMA);
    preset_schema_write(&o);
}

static void presets_poll(int64_t now)
{
    bool stored = nvs_config_has_key(NVS_CONFIG_OC_PRESET);
    char *id = nvs_config_get_string(NVS_CONFIG_OC_PRESET);
    if (id == NULL) return;
    bitair_preset_poll_t d;
    bitair_preset_poll_decide(stored, id, s_preset_seen, nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY),
                              nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE), now - s_preset_applied_us > PRESET_SETTLE_US,
                              bitair_preset_pick_take(), &d);
    if (d.update_seen) snprintf(s_preset_seen, sizeof(s_preset_seen), "%s", id);
    free(id);
    if (d.apply) {
        // A picked preset may differ from the stored id (overwritten by "custom" meanwhile).
        const char *picked_id = bitair_preset_get(d.active)->id;
        snprintf(s_preset_seen, sizeof(s_preset_seen), "%s", picked_id);
        nvs_config_set_string(NVS_CONFIG_OC_PRESET, picked_id);
        preset_apply(d.active, "selected");
        return;
    }
    if (d.to_custom) {
        ESP_LOGI(TAG, "Frequency/voltage changed outside the preset: preset is now custom");
        snprintf(s_preset_seen, sizeof(s_preset_seen), "custom");
        nvs_config_set_string(NVS_CONFIG_OC_PRESET, "custom");
    }
    if (d.set_active) s_state.preset_active = d.active;
}

// ---------------------------------------------------------------------------
// Fuse-safe input power limiter (bitair_power.c, docs/power-safety.md)
// ---------------------------------------------------------------------------
#define LIM_LOG_LEN 10

typedef struct {
    int64_t us;
    uint8_t ev;
    uint8_t why;
    float amps;
    float mhz;
} lim_log_t;

static bitair_limiter_t s_lim;
static bitair_thermal_t s_thermal;      // gradual thermal step-down (bitair_logic.c), under s_lim_lock
static bool s_lim_ready;
static SemaphoreHandle_t s_lim_lock;
static bitair_input_est_t s_est;
static uint32_t s_tps_fail_seen;
static volatile uint32_t s_pm_seq;      // bumped by the power management loop after each sensor refresh
static bitair_sample_age_t s_pm_age;
static int64_t s_lim_next_us;
static lim_log_t s_lim_log[LIM_LOG_LEN];
static int s_lim_log_head, s_lim_log_n;

static void limiter_init(void)
{
    s_lim_lock = xSemaphoreCreateMutex();
    bitair_limiter_init(&s_lim, nvs_config_get_u16(NVS_CONFIG_INPUT_CURRENT_LIMIT),
                        (float)nvs_config_get_u16(NVS_CONFIG_OC_POWER_LIMIT));
    bitair_thermal_init(&s_thermal);
    s_tps_fail_seen = TPS546_get_read_fail_count();
    s_lim_ready = s_lim_lock != NULL;
}

static void limiter_poll(int64_t now)
{
    GlobalState *g = s_global;
    if (!s_lim_ready || g == NULL || now < s_lim_next_us) return;
    s_lim_next_us = now + BITAIR_LIM_SAMPLE_US;

    PowerManagementModule *pm = &g->POWER_MANAGEMENT_MODULE;
    SystemModule *sys = &g->SYSTEM_MODULE;
    uint32_t fails = TPS546_get_read_fail_count();
    bool read_ok = fails == s_tps_fail_seen;
    s_tps_fail_seen = fails;
    // Readings the power management loop hasn't refreshed for a while (it was
    // blocked in a long step) are stale: invalid, never trusted as current.
    bool fresh = bitair_sample_fresh(&s_pm_age, s_pm_seq, now, BITAIR_SAMPLE_MAX_AGE_US);
    // overheat_mode is not part of this: it can be left set in NVS while the
    // ASIC mines again, and the limits must keep working then.
    bool running = g->ASIC_initalized && !sys->mining_paused && !sys->hardware_fault && !sys->pools_unavailable;
    bitair_input_est_t est;
    bitair_input_estimate(pm->core_voltage / 1000.0f, pm->current / 1000.0f, pm->voltage / 1000.0f, s_state.vbus_v,
                          read_ok && fresh, running, &est);

    bitair_lim_in_t in = {
        .now_us = now,
        .running = running,
        .req_mhz = nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY),
        .req_mv = nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE),
        .est_valid = est.valid,
        .est_over_range = est.over_range,
        .input_a = est.input_a,
        .core_power_w = pm->power,
    };
    bool th_enabled = nvs_config_get_bool(NVS_CONFIG_OC_AUTO_STEP_DOWN);
    float chip_limit = bitair_thermal_chip_limit((float)nvs_config_get_u16(NVS_CONFIG_OC_CHIP_LIMIT));
    float power_limit = (float)nvs_config_get_u16(NVS_CONFIG_OC_POWER_LIMIT);
    xSemaphoreTake(s_lim_lock, portMAX_DELAY);
    s_est = est;
    bitair_limiter_set_limits(&s_lim, nvs_config_get_u16(NVS_CONFIG_INPUT_CURRENT_LIMIT), power_limit);
    in.thermal_cap_mhz = s_thermal.cap_mhz;
    bitair_lim_event_t ev = bitair_limiter_update(&s_lim, &in);
    // Gradual thermal step-down: steps from the frequency the fuse limiter leaves.
    bitair_thermal_in_t th_in = {
        .now_us = now,
        .enabled = th_enabled,
        .running = running && fresh && !bitair_limiter_wants_pause(&s_lim),
        .req_mhz = in.req_mhz,
        .eff_mhz = bitair_limiter_effective_mhz(&s_lim, in.req_mhz),
        .chip_temp = pm->chip_temp_avg,
        .vr_temp = pm->vr_temp,
        .chip_limit_c = chip_limit,
        .core_power_w = pm->power,
        .power_limit_w = power_limit,
    };
    bitair_thermal_event_t th_ev = bitair_thermal_update(&s_thermal, &th_in);
    float th_cap = s_thermal.cap_mhz;
    bitair_step_reason_t th_why = s_thermal.reason;
    float eff = bitair_caps_effective_mhz(&s_lim, &s_thermal, in.req_mhz);
    uint16_t eff_mv = bitair_caps_effective_mv(&s_lim, &s_thermal, in.req_mhz, in.req_mv);
    if (ev != BITAIR_LIM_EV_NONE) {
        lim_log_t *e = &s_lim_log[s_lim_log_head];
        e->us = now;
        e->ev = (uint8_t)ev;
        e->why = (uint8_t)s_lim.last_why;
        e->amps = s_lim.raw_a;
        e->mhz = eff;
        s_lim_log_head = (s_lim_log_head + 1) % LIM_LOG_LEN;
        if (s_lim_log_n < LIM_LOG_LEN) s_lim_log_n++;
    }
    // Copy everything the log lines need before unlocking: other tasks
    // (power-clear from httpd) change s_lim under the lock.
    float avg_a = s_lim.avg_a, raw_a = s_lim.raw_a, limit_a = s_lim.limit_a;
    bitair_lim_why_t why = s_lim.last_why;
    bool paused = bitair_limiter_wants_pause(&s_lim);
    xSemaphoreGive(s_lim_lock);

    if (th_ev != BITAIR_THERMAL_EV_NONE) {
        if (th_ev == BITAIR_THERMAL_EV_STEP || th_ev == BITAIR_THERMAL_EV_FLOOR) {
            ESP_LOGW(TAG, "Thermal step-down %s (%s: chip %.1f C / limit %.0f C, VR %.1f C): limited to %.0f MHz %u mV (set %.0f MHz)",
                     bitair_thermal_event_name(th_ev), bitair_step_reason_name(th_why), pm->chip_temp_avg, chip_limit,
                     pm->vr_temp, eff, eff_mv, in.req_mhz);
        } else {
            ESP_LOGI(TAG, "Thermal step-down %s (chip %.1f C, VR %.1f C): %s%.0f MHz %u mV (set %.0f MHz)",
                     bitair_thermal_event_name(th_ev), pm->chip_temp_avg, pm->vr_temp, th_cap > 0.0f ? "limited to " : "",
                     eff, eff_mv, in.req_mhz);
        }
    }

    if (ev != BITAIR_LIM_EV_NONE) {
        if (ev == BITAIR_LIM_EV_TRIP || ev == BITAIR_LIM_EV_PAUSE || ev == BITAIR_LIM_EV_LATCH ||
            ev == BITAIR_LIM_EV_SENSOR_FALLBACK) {
            ESP_LOGE(TAG, "Power limiter %s (%s): input %.2f A raw, %.2f A avg, limit %.2f A, trip %.2f A -> %.0f MHz %u mV%s",
                     bitair_lim_event_name(ev), bitair_lim_why_name(why), raw_a, avg_a, limit_a,
                     BITAIR_INPUT_TRIP_MA / 1000.0f, eff, eff_mv, paused ? ", mining paused, fan stays on" : "");
        } else {
            ESP_LOGW(TAG, "Power limiter %s (%s): input %.2f A avg, limit %.2f A -> %.0f MHz (requested %.0f MHz)",
                     bitair_lim_event_name(ev), bitair_lim_why_name(why), avg_a, limit_a, eff, in.req_mhz);
        }
    }
}

void bitair_power_apply_caps(float *frequency_mhz, uint16_t *core_voltage_mv)
{
    if (!s_lim_ready) return;
    // The thermal cap's voltage depends on the requested frequency.
    float req = frequency_mhz ? *frequency_mhz : nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);
    xSemaphoreTake(s_lim_lock, portMAX_DELAY);
    if (core_voltage_mv) *core_voltage_mv = bitair_caps_effective_mv(&s_lim, &s_thermal, req, *core_voltage_mv);
    if (frequency_mhz) *frequency_mhz = bitair_caps_effective_mhz(&s_lim, &s_thermal, req);
    xSemaphoreGive(s_lim_lock);
}

void bitair_pm_sample_done(void)
{
    s_pm_seq = s_pm_seq + 1;
}

static volatile bool s_init_deferred;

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
    // A preset selected during the cool-down counts too, also if it is still queued.
    nvs_config_wait_current(NVS_CONFIG_ASIC_FREQUENCY, 500);
    nvs_config_wait_current(NVS_CONFIG_ASIC_VOLTAGE, 500);
    float cur_f = nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);
    uint16_t cur_mv = nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE);
    if (!bitair_overheat_recovery_setting(cur_f, cur_mv, &f, &mv)) {
        ESP_LOGW(TAG, "Overheat recovery: %.0f MHz / %u mV is at or below the recovery point (%u MHz / %u mV), left as is",
                 cur_f, cur_mv, BITAIR_RECOVERY_MHZ, BITAIR_RECOVERY_MV);
        return false;
    }
    ESP_LOGW(TAG, "Overheat recovery: %.0f MHz / %u mV -> %.0f MHz / %u mV (Custom)", cur_f, cur_mv, f, mv);
    // A preset selection that is still pending must not undo it. Cancelled
    // before the writes: bitair_patch_preset queues its pair before the pick.
    bitair_preset_pick("custom");
    if (bitair_preset_freq_first(cur_f, f)) {
        nvs_config_set_float(NVS_CONFIG_ASIC_FREQUENCY, f);
        nvs_config_set_u16(NVS_CONFIG_ASIC_VOLTAGE, mv);
    } else {
        nvs_config_set_u16(NVS_CONFIG_ASIC_VOLTAGE, mv);
        nvs_config_set_float(NVS_CONFIG_ASIC_FREQUENCY, f);
    }
    // The recovery point is below every preset (host tested), so the setting
    // is then Custom. A lower frequency or voltage than the point is kept.
    nvs_config_set_string(NVS_CONFIG_OC_PRESET, "custom");
    return true;
}

bool bitair_power_wants_pause(void)
{
    // A locked chip never mines: keeps the core rail off and the ASIC in reset.
    if (bitair_lock_blocks_mining()) return true;
    if (!s_lim_ready) return false;
    xSemaphoreTake(s_lim_lock, portMAX_DELAY);
    bool p = bitair_limiter_wants_pause(&s_lim);
    xSemaphoreGive(s_lim_lock);
    return p;
}

static bool power_tripped(void)
{
    if (!s_lim_ready) return false;
    xSemaphoreTake(s_lim_lock, portMAX_DELAY);
    bool t = s_lim.trip_active || s_lim.pause || s_lim.latched;
    xSemaphoreGive(s_lim_lock);
    return t;
}

bool bitair_power_clear(void)
{
    if (!s_lim_ready) return false;
    xSemaphoreTake(s_lim_lock, portMAX_DELAY);
    bool ok = bitair_limiter_clear(&s_lim, esp_timer_get_time());
    xSemaphoreGive(s_lim_lock);
    if (ok) ESP_LOGW(TAG, "Power limiter trip cleared by the user");
    return ok;
}

static void power_add_json(cJSON *root)
{
    if (!s_lim_ready) return;
    float req = nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);
    uint16_t req_mv = nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE);
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lim_lock, portMAX_DELAY);
    bitair_input_est_t e = s_est;
    bool have_avg = s_lim.s_n > 0;
    float avg_a = s_lim.avg_a;
    float avg_w = avg_a * (e.valid ? e.vbus_v : BITAIR_VBUS_FALLBACK_V);
    cJSON_AddNumberToObject(root, "inputEstimateValid", e.valid ? 1 : 0);
    cJSON_AddFloatToObject(root, "inputPowerEstimate", have_avg ? avg_w : (e.valid ? e.input_w : -1.0f));
    cJSON_AddFloatToObject(root, "inputCurrentEstimate", have_avg ? avg_a : (e.valid ? e.input_a : -1.0f));
    cJSON_AddFloatToObject(root, "inputPowerEstimateRaw", e.valid ? e.input_w : -1.0f);
    cJSON_AddFloatToObject(root, "inputCurrentEstimateRaw", e.valid ? e.input_a : -1.0f);
    cJSON_AddFloatToObject(root, "inputEstimateVbus", e.vbus_v);
    cJSON_AddNumberToObject(root, "inputEstimateVbusAssumed", e.vbus_assumed ? 1 : 0);
    cJSON_AddFloatToObject(root, "corePowerMeasured", e.valid ? e.core_w : -1.0f);
    cJSON_AddFloatToObject(root, "inputCurrentLimit", s_lim.limit_a);
    cJSON_AddNumberToObject(root, "inputCurrentLimitMa", (int)lroundf(s_lim.limit_a * 1000.0f));
    cJSON_AddFloatToObject(root, "inputCurrentLimitDefault", BITAIR_INPUT_LIMIT_DEFAULT_MA / 1000.0f);
    cJSON_AddFloatToObject(root, "inputCurrentLimitSpec", BITAIR_INPUT_LIMIT_SPEC_MA / 1000.0f);
    cJSON_AddFloatToObject(root, "inputCurrentLimitMax", BITAIR_INPUT_LIMIT_MAX_MA / 1000.0f);
    cJSON_AddFloatToObject(root, "inputCurrentTrip", BITAIR_INPUT_TRIP_MA / 1000.0f);
    cJSON_AddFloatToObject(root, "inputFuseRating", BITAIR_FUSE_A);
    cJSON_AddStringToObject(root, "powerLimiterState", bitair_lim_state_name(s_lim.state));
    float lim_eff = bitair_limiter_effective_mhz(&s_lim, req);
    float eff = bitair_caps_effective_mhz(&s_lim, &s_thermal, req);
    cJSON_AddFloatToObject(root, "frequencyEffective", eff);
    cJSON_AddNumberToObject(root, "coreVoltageEffective", bitair_caps_effective_mv(&s_lim, &s_thermal, req, req_mv));
    cJSON_AddFloatToObject(root, "powerLimiterFreqCap", lim_eff < req ? lim_eff : 0.0f);
    // Combined: the lowest cap and what set it (chip-temp, vr-temp, input-current, core-power, trip, sensor).
    cJSON_AddFloatToObject(root, "frequencyLimitMhz", eff < req ? eff : 0.0f);
    cJSON_AddStringToObject(root, "frequencyLimitReason", bitair_caps_reason(&s_lim, &s_thermal, req));
    // Gradual thermal step-down
    bool th_on = s_thermal.cap_mhz > 0.0f && s_thermal.cap_mhz < req;
    cJSON_AddFloatToObject(root, "thermalLimitMhz", th_on ? s_thermal.cap_mhz : 0.0f);
    cJSON_AddStringToObject(root, "thermalLimitReason", th_on ? bitair_step_reason_name(s_thermal.reason) : "none");
    cJSON_AddNumberToObject(root, "thermalLimitAtFloor", th_on && s_thermal.at_floor ? 1 : 0);
    cJSON_AddNumberToObject(root, "thermalLimitSteps", s_thermal.steps);
    cJSON_AddNumberToObject(root, "thermalLimitReleases", s_thermal.releases);
    cJSON_AddNumberToObject(root, "thermalLimitAgeS",
                            s_thermal.last_change_us ? (double)((now - s_thermal.last_change_us) / 1000000LL) : -1);
    cJSON_AddNumberToObject(root, "powerLimiterPaused", bitair_limiter_wants_pause(&s_lim) ? 1 : 0);
    cJSON_AddNumberToObject(root, "powerLimiterStepDowns", s_lim.steps);
    cJSON_AddNumberToObject(root, "powerLimiterTrips", s_lim.trips);
    cJSON_AddStringToObject(root, "powerLimiterLastEvent", bitair_lim_event_name(s_lim.last_event));
    cJSON_AddStringToObject(root, "powerLimiterLastReason", bitair_lim_why_name(s_lim.last_why));
    cJSON_AddNumberToObject(root, "powerLimiterLastEventAgeS",
                            s_lim.last_event_us ? (double)((now - s_lim.last_event_us) / 1000000LL) : -1);
    cJSON_AddNumberToObject(root, "powerLimiterHoldoffS",
                            s_lim.trip_until_us > now ? (double)((s_lim.trip_until_us - now) / 1000000LL) : 0);
    xSemaphoreGive(s_lim_lock);
}

static cJSON *power_json(void)
{
    cJSON *o = cJSON_CreateObject();
    if (o == NULL) return NULL;
    power_add_json(o);
    cJSON_AddFloatToObject(o, "effVr", BITAIR_EFF_VR);
    cJSON_AddFloatToObject(o, "effBuck", BITAIR_EFF_BUCK);
    cJSON_AddFloatToObject(o, "overheadW", BITAIR_OVERHEAD_W);
    cJSON_AddFloatToObject(o, "vbusFallbackV", BITAIR_VBUS_FALLBACK_V);
    cJSON_AddFloatToObject(o, "presetTargetA", BITAIR_PRESET_TARGET_MA / 1000.0f);
    cJSON *arr = cJSON_AddArrayToObject(o, "events");
    if (s_lim_ready) {
        int64_t now = esp_timer_get_time();
        xSemaphoreTake(s_lim_lock, portMAX_DELAY);
        for (int i = 0; i < s_lim_log_n; i++) {
            const lim_log_t *e = &s_lim_log[(s_lim_log_head - 1 - i + LIM_LOG_LEN) % LIM_LOG_LEN];
            cJSON *x = cJSON_CreateObject();
            cJSON_AddStringToObject(x, "event", bitair_lim_event_name((bitair_lim_event_t)e->ev));
            cJSON_AddStringToObject(x, "reason", bitair_lim_why_name((bitair_lim_why_t)e->why));
            cJSON_AddFloatToObject(x, "inputCurrent", e->amps);
            cJSON_AddFloatToObject(x, "frequency", e->mhz);
            cJSON_AddNumberToObject(x, "ageS", (double)((now - e->us) / 1000000LL));
            cJSON_AddItemToArray(arr, x);
        }
        xSemaphoreGive(s_lim_lock);
    }
    return o;
}

// ---------------------------------------------------------------------------
// Purifier task
// ---------------------------------------------------------------------------
static bitair_fan_mode_t fan_mode_setting(void)
{
    char *s = nvs_config_get_string(NVS_CONFIG_PURIFIER_FAN_MODE);
    bitair_fan_mode_t m = bitair_fan_mode_from_name(s);
    free(s);
    return m;
}

static void bitair_task(void *pv)
{
    bitair_input_debounce_t deb;
    bitair_input_debounce_init(&deb);
    bitair_input_apply_t apply;
    bitair_input_apply_init(&apply);
    int64_t next_slow_us = 0;
    filter_init(esp_timer_get_time());
    history_init(esp_timer_get_time());
    // Slot summary for the Update page (verifies the stock images once).
    bitair_ota_refresh_slots();

    TickType_t wake = xTaskGetTickCount();
    while (1) {
        int64_t now = esp_timer_get_time();

        // No input sampling during a firmware upload: flash writes stall the
        // edge ISR and the readings would turn into fake button presses.
        bool flashing = s_global != NULL && s_global->SYSTEM_MODULE.is_firmware_update;
        bitair_fan_mode_t sample = (s_purifier_ok && !flashing) ? purifier_input_sample() : BITAIR_FAN_UNKNOWN;
        if (s_purifier_ok && sample != BITAIR_FAN_UNKNOWN) {
            bitair_input_event_t ev = bitair_input_debounce_feed(&deb, sample, INPUT_STABLE_SAMPLES);
            if (ev != BITAIR_INPUT_EVENT_NONE) {
                const char *name = bitair_fan_mode_name(deb.accepted);
                s_state.input_mode = deb.accepted;
                if (ev == BITAIR_INPUT_EVENT_BASELINE) {
                    ESP_LOGI(TAG, "Purifier input baseline: %s (duty %.1f%%, period %.1f us%s)",
                             name, s_state.input_duty, s_state.input_period_us, s_state.input_active ? "" : ", static");
                } else {
                    // A purifier-side change is a user request. The latest change from
                    // the purifier, the web UI or the app wins.
                    bitair_fan_mode_t out = BITAIR_FAN_UNKNOWN;
                    bitair_input_apply_action_t act = bitair_input_apply_change(
                        &apply, deb.accepted, fan_mode_setting(), now, INPUT_APPLY_MIN_INTERVAL_US, &out);
                    if (act == BITAIR_INPUT_APPLY_WRITE) {
                        ESP_LOGI(TAG, "Purifier input requested fan mode %s (duty %.1f%%), applying", name,
                                 s_state.input_duty);
                        nvs_config_set_string(NVS_CONFIG_PURIFIER_FAN_MODE, bitair_fan_mode_name(out));
                    } else if (act == BITAIR_INPUT_APPLY_DEFERRED) {
                        ESP_LOGI(TAG, "Purifier input requested fan mode %s soon after the last change, applying shortly",
                                 name);
                    } else if (act == BITAIR_INPUT_APPLY_IGNORED) {
                        ESP_LOGW(TAG, "Purifier input reads %s (duty %.1f%%), fan mode left unchanged", name,
                                 s_state.input_duty);
                    }
                }
            }
            if (apply.pending != BITAIR_FAN_UNKNOWN) {
                // Re-read the setting: a web or app change made meanwhile wins.
                bitair_fan_mode_t out = BITAIR_FAN_UNKNOWN;
                bitair_input_apply_action_t act =
                    bitair_input_apply_poll(&apply, fan_mode_setting(), now, INPUT_APPLY_MIN_INTERVAL_US, &out);
                if (act == BITAIR_INPUT_APPLY_WRITE) {
                    ESP_LOGI(TAG, "Purifier input requested fan mode %s, applying the deferred change",
                             bitair_fan_mode_name(out));
                    nvs_config_set_string(NVS_CONFIG_PURIFIER_FAN_MODE, bitair_fan_mode_name(out));
                } else if (act == BITAIR_INPUT_APPLY_SUPERSEDED) {
                    ESP_LOGI(TAG, "Purifier input change dropped: the fan mode was changed from the web UI or app meanwhile");
                }
            }
        }

        if (s_air_uart_ok) {
            air_sensor_poll(now);
        }
        aht20_poll(now);
        if (s_state.room_present && s_state.room_last_us != 0 && (now - s_state.room_last_us) > ROOM_STALE_US) {
            s_state.room_temp = -1.0f;
            s_state.room_rh = -1.0f;
        }
        if (s_led_ok) {
            led_poll();
        }
        vbus_poll(now);
        limiter_poll(now);

        if (now >= next_slow_us) {
            next_slow_us = now + SLOW_PERIOD_US;
            filter_poll(now);
            history_poll(now);
            presets_poll(now);
            bitair_ota_trial_poll();
            presets_mig_commit_poll();
        }

        vTaskDelayUntil(&wake, pdMS_TO_TICKS(TASK_PERIOD_MS));
    }
}

esp_err_t bitair_init(GlobalState * GLOBAL_STATE)
{
    DeviceConfig *cfg = &GLOBAL_STATE->DEVICE_CONFIG;
    s_global = GLOBAL_STATE;
    bitair_ota_set_global(GLOBAL_STATE);

    ESP_LOGI(TAG, "Heatbit Bitair purifier board support");
    // The 512 KB log ring held only about 30 min, mostly one line per nonce
    // and full mining.notify jobs. Keep warnings and errors from these two:
    // shares, pool results and connections are still logged elsewhere.
    esp_log_level_set("asic_result", ESP_LOG_WARN);
    esp_log_level_set("stratum_api", ESP_LOG_WARN);

    if (cfg->purifier_input) {
        s_purifier_ok = purifier_input_init() == ESP_OK;
        if (!s_purifier_ok) ESP_LOGE(TAG, "Purifier mode input unavailable");
    }
    if (cfg->tpm300a) {
        s_air_uart_ok = air_sensor_init() == ESP_OK;
        if (!s_air_uart_ok) ESP_LOGE(TAG, "Air sensor UART unavailable");
    }
    if (cfg->aht20) {
        esp_err_t err = aht20_init();
        if (err != ESP_OK) ESP_LOGW(TAG, "AHT20 not available (%s)", esp_err_to_name(err));
    }
    if (cfg->status_led) {
        s_led_ok = led_init() == ESP_OK;
    }
    s_vbus_ok = ADC_init_aux_channel(BITAIR_VBUS_ADC_CHANNEL) == ESP_OK;
    limiter_init();
    presets_boot();

    if (xTaskCreate(bitair_task, "bitair", 5120, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Failed to create bitair task");
        return ESP_FAIL;
    }
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// Purifier Off: pause mining like the Heatbit app's Off, cool down, fan off
// (bitair_off_update in bitair_logic.c, docs/air.md)
// ---------------------------------------------------------------------------
static bitair_off_t s_off = {.last_chip = -1.0f, .last_vr = -1.0f};

static void purifier_off_poll(GlobalState *g, bitair_fan_mode_t mode, int64_t now)
{
    PowerManagementModule *pm = &g->POWER_MANAGEMENT_MODULE;
    SystemModule *sys = &g->SYSTEM_MODULE;
    bitair_off_in_t in = {
        .now_us = now,
        .mode_off = mode == BITAIR_FAN_OFF,
        .mining_paused = sys->mining_paused,
        .asic_hashing = g->ASIC_initalized,
        .chip_temp = pm->chip_temp_avg,
        .vr_temp = pm->vr_temp,
#ifdef CONFIG_HEATBIT_CLOUD
        .keep_paused = sys->user_paused || heatbit_cloud_holds_pause(),
#else
        .keep_paused = sys->user_paused,
#endif
    };
    bitair_off_event_t ev;
    bitair_off_action_t act = bitair_off_update(&s_off, &in, &ev);
    if (act == BITAIR_OFF_ACT_PAUSE) {
        sys->mining_paused = true;
        ESP_LOGW(TAG, "Purifier off: mining paused");
    } else if (act == BITAIR_OFF_ACT_RESUME) {
        sys->mining_paused = false;
        ESP_LOGW(TAG, "Purifier on: mining resumed");
    }
    switch (ev) {
        case BITAIR_OFF_EV_ENTER:
            ESP_LOGI(TAG, "Purifier off: fan at Light until chip < %.0f C and VR < %.0f C (%lld-%lld s)",
                     BITAIR_OFF_CHIP_COOL_C, BITAIR_OFF_VR_COOL_C, BITAIR_OFF_MIN_COOL_US / 1000000LL,
                     BITAIR_OFF_MAX_COOL_US / 1000000LL);
            break;
        case BITAIR_OFF_EV_REHEAT:
            ESP_LOGW(TAG, "Purifier off: ASIC powered again, cooling down again");
            break;
        case BITAIR_OFF_EV_COOLED:
            ESP_LOGI(TAG, "Purifier off: cooled (last chip %.1f C, VR %.1f C), fan off", s_off.last_chip, s_off.last_vr);
            break;
        case BITAIR_OFF_EV_EXIT:
            ESP_LOGI(TAG, "Purifier mode %s: off state cleared", bitair_fan_mode_name(mode));
            break;
        default:
            break;
    }
    s_state.off_phase = s_off.phase;
    s_state.off_paused = s_off.phase != BITAIR_OFF_NONE && sys->mining_paused;
}

// ---------------------------------------------------------------------------
// Fan control (called from FAN_CONTROLLER_task)
// ---------------------------------------------------------------------------
#define FAN_FAULT_MSG "Fan Control Failed (Bitair)"

void bitair_fan_update(GlobalState * GLOBAL_STATE)
{
    static bool latch = false;
    static bitair_fan_writer_t writer;   // zero = nothing written yet
    static bool last_fail_logged = false;
    static int64_t temp_unknown_since_us = 0;
    static uint8_t last_reg = 0xFF;
    static bitair_fan_reason_t last_reason = BITAIR_FAN_REASON_NONE;
    static bitair_fan_mode_t last_mode = BITAIR_FAN_UNKNOWN;

    PowerManagementModule *pm = &GLOBAL_STATE->POWER_MANAGEMENT_MODULE;
    int64_t now = esp_timer_get_time();

    char *mode_name = nvs_config_get_string(NVS_CONFIG_PURIFIER_FAN_MODE);
    bitair_fan_mode_t mode = bitair_fan_mode_from_name(mode_name);
    free(mode_name);
    if (mode == BITAIR_FAN_UNKNOWN) {
        mode = BITAIR_FAN_AUTO;
    }

    // Off (AxeOS, purifier buttons or the Heatbit app) pauses mining first.
    purifier_off_poll(GLOBAL_STATE, mode, now);

    uint16_t manual = nvs_config_get_u16(NVS_CONFIG_PURIFIER_MANUAL_FAN);
    uint16_t target = nvs_config_get_u16(NVS_CONFIG_TEMP_TARGET);
    bool overheat = nvs_config_get_bool(NVS_CONFIG_OVERHEAT_MODE);

    bool hashing = GLOBAL_STATE->ASIC_initalized;
    bool powered = hashing || pm->core_voltage > 300.0f;
    float temp = pm->chip_temp_avg;

    if (hashing && !(temp > 0.0f)) {
        if (temp_unknown_since_us == 0) temp_unknown_since_us = now;
    } else {
        temp_unknown_since_us = 0;
    }
    bool temp_unknown_too_long = temp_unknown_since_us != 0 && (now - temp_unknown_since_us) > TEMP_UNKNOWN_GRACE_US;

    bitair_fan_reason_t reason;
    uint8_t reg = bitair_fan_reg_for_mode(mode, manual, temp, target);
    bool off_cooling;
    reg = bitair_off_fan_floor(reg, &s_off, &off_cooling);
    reg = bitair_fan_apply_safety(reg, powered, hashing, temp, temp_unknown_too_long, overheat, &latch, &reason);
    const bitair_preset_t *preset = bitair_preset_get(s_state.preset_active);
    if (preset != NULL && reason == BITAIR_FAN_REASON_NONE) {
        reg = bitair_fan_apply_preset_min(reg, preset->min_fan, hashing, &reason);
    } else if (preset != NULL) {
        reg = bitair_fan_apply_preset_min(reg, preset->min_fan, hashing, NULL);
    }
    if (off_cooling && reason == BITAIR_FAN_REASON_NONE) {
        reason = BITAIR_FAN_REASON_OFF_COOLDOWN;
    }
    // Input power trip: mining may be paused, but the fan keeps running
    // (not after purifier Off has stopped mining and cooled down).
    bool trip_raised = false;
    reg = bitair_trip_fan_floor(reg, power_tripped(), &s_off, &trip_raised);
    if (trip_raised) {
        reason = BITAIR_FAN_REASON_POWER_TRIP;
    }

    // Write on change (plus a refresh once a minute). A failed write is
    // retried. Only repeated failures stop mining, and a good write clears it.
    if (bitair_fan_writer_due(&writer, reg, now)) {
        bool ok = Thermal_set_fan_reg(&GLOBAL_STATE->DEVICE_CONFIG, reg) == ESP_OK;
        SystemModule *sys = &GLOBAL_STATE->SYSTEM_MODULE;
        switch (bitair_fan_writer_result(&writer, reg, ok, now)) {
            case BITAIR_FAN_WRITE_FAILED:
                if (writer.fails == 1) ESP_LOGW(TAG, "Fan write failed, retrying");
                break;
            case BITAIR_FAN_WRITE_FAULT:
                ESP_LOGE(TAG, "Fan write failed %d times in a row. Flagging hardware fault (mining stops).",
                         BITAIR_FAN_FAULT_FAILS);
                sys->hardware_fault = true;
                snprintf(sys->hardware_fault_msg, sizeof(sys->hardware_fault_msg), "%s", FAN_FAULT_MSG);
                break;
            case BITAIR_FAN_WRITE_RECOVERED:
                ESP_LOGW(TAG, "Fan writes work again: hardware fault cleared");
                if (sys->hardware_fault && strcmp(sys->hardware_fault_msg, FAN_FAULT_MSG) == 0) {
                    sys->hardware_fault = false;
                    sys->hardware_fault_msg[0] = '\0';
                }
                break;
            case BITAIR_FAN_WRITE_OK:
            default:
                if (writer.fails == 0 && last_fail_logged) {
                    ESP_LOGI(TAG, "Fan write retry succeeded");
                }
                break;
        }
        last_fail_logged = writer.fails > 0;
    }

    if (reg != last_reg || reason != last_reason || mode != last_mode) {
        ESP_LOGI(TAG, "Fan mode %s -> reg 0x%02X (%.1f%% PWM)%s%s", bitair_fan_mode_name(mode), reg,
                 bitair_fan_reg_to_percent(reg), reason != BITAIR_FAN_REASON_NONE ? ", override: " : "",
                 reason != BITAIR_FAN_REASON_NONE ? bitair_fan_reason_name(reason) : "");
        last_reg = reg;
        last_reason = reason;
        last_mode = mode;
    }

    s_state.fan_reg = reg;
    s_state.fan_reason = reason;
    pm->fan_perc = bitair_fan_reg_to_percent(reg);
    pm->fan_rpm = 0;   // no tach
    pm->fan2_rpm = 0;
}

// ---------------------------------------------------------------------------
// API
// ---------------------------------------------------------------------------
void bitair_get_snapshot(bitair_snapshot_t *out)
{
    if (!out) return;
    out->air_ok = s_state.air_ok;
    out->co2_ppm = s_state.air_co2;
    out->tvoc_raw = s_state.air_tvoc_raw;
    out->ch2o_raw = s_state.air_ch2o_raw;
    out->room_temp = s_state.room_temp;
    out->room_rh = s_state.room_rh;
    out->input_duty = s_state.input_duty;
    out->fan_reg = s_state.fan_reg;
}

void bitair_add_json(cJSON * root, GlobalState * GLOBAL_STATE)
{
    if (!root) return;

    char *mode = nvs_config_get_string(NVS_CONFIG_PURIFIER_FAN_MODE);
    cJSON_AddStringToObject(root, "purifierFanMode", mode && bitair_fan_mode_name_valid(mode) ? mode : "auto");
    free(mode);
    cJSON_AddNumberToObject(root, "purifierManualFanPercent", nvs_config_get_u16(NVS_CONFIG_PURIFIER_MANUAL_FAN));
    cJSON_AddStringToObject(root, "purifierInputMode", bitair_fan_mode_name((bitair_fan_mode_t)s_state.input_mode));
    cJSON_AddFloatToObject(root, "purifierInputDuty", s_state.input_duty);
    cJSON_AddFloatToObject(root, "purifierInputPeriodUs", s_state.input_period_us);
    cJSON_AddStringToObject(root, "purifierOffState", bitair_off_phase_name((bitair_off_phase_t)s_state.off_phase));
    cJSON_AddNumberToObject(root, "purifierOffPaused", s_state.off_paused ? 1 : 0);

    // Secure Boot / Flash Encryption / NVS encryption (bitair_lock.c)
    bitair_lock_add_json(root);

    cJSON_AddNumberToObject(root, "fanDutyReg", s_state.fan_reg);
    cJSON_AddFloatToObject(root, "fanPercent", bitair_fan_reg_to_percent(s_state.fan_reg));
    cJSON_AddFloatToObject(root, "fanMaxPercent", bitair_fan_reg_to_percent(BITAIR_FAN_REG_MAX));
    cJSON_AddStringToObject(root, "fanOverride", bitair_fan_reason_name((bitair_fan_reason_t)s_state.fan_reason));
    cJSON_AddNumberToObject(root, "fanTach", 0);

    bool air = s_state.air_ok;
    cJSON_AddNumberToObject(root, "airSensorOk", air ? 1 : 0);
    cJSON_AddNumberToObject(root, "airCO2", air ? s_state.air_co2 : -1);
    cJSON_AddFloatToObject(root, "airTVOC", air ? s_state.air_tvoc_raw / 1000.0f : -1.0f);

    cJSON_AddFloatToObject(root, "roomTemp", s_state.room_temp);
    cJSON_AddFloatToObject(root, "roomHumidity", s_state.room_rh);

    cJSON_AddNumberToObject(root, "ledBrightness", nvs_config_get_u16(NVS_CONFIG_LED_BRIGHTNESS));
    cJSON_AddNumberToObject(root, "nightMode", nvs_config_get_bool(NVS_CONFIG_NIGHT_MODE) ? 1 : 0);

    cJSON_AddFloatToObject(root, "inputVoltageVbus", s_state.vbus_v);

    // Formaldehyde: TPM300A word 2 / 1000, the scale the stock firmware uses.
    cJSON_AddFloatToObject(root, "airCH2O", air ? s_state.air_ch2o_raw / 1000.0f : -1.0f);
    cJSON_AddStringToObject(root, "airQuality",
                            bitair_air_quality_name(air ? bitair_air_quality(s_state.air_tvoc_raw / 1000.0f, s_state.air_co2)
                                                        : BITAIR_AQ_UNKNOWN));

    uint16_t life = nvs_config_get_u16(NVS_CONFIG_FILTER_LIFE_HOURS);
    cJSON_AddNumberToObject(root, "filterLifeHours", life);
    cJSON_AddFloatToObject(root, "filterUsedHours", (float)s_state.filter_used_h);
    cJSON_AddFloatToObject(root, "filterRemainingPercent", bitair_filter_remaining_percent(s_state.filter_used_h, life));

    char *preset = nvs_config_get_string(NVS_CONFIG_OC_PRESET);
    cJSON_AddStringToObject(root, "ocPreset", preset && bitair_preset_id_valid(preset) ? preset : "custom");
    free(preset);
    const bitair_preset_t *active = bitair_preset_get(s_state.preset_active);
    cJSON_AddStringToObject(root, "ocPresetActive", active ? active->id : "custom");
    cJSON_AddNumberToObject(root, "ocPowerLimit", nvs_config_get_u16(NVS_CONFIG_OC_POWER_LIMIT));
    cJSON_AddNumberToObject(root, "ocAutoStepDown", nvs_config_get_bool(NVS_CONFIG_OC_AUTO_STEP_DOWN) ? 1 : 0);
    float chip_limit = bitair_thermal_chip_limit((float)nvs_config_get_u16(NVS_CONFIG_OC_CHIP_LIMIT));
    cJSON_AddNumberToObject(root, "ocChipLimitC", chip_limit);
    cJSON_AddNumberToObject(root, "ocChipRecoverC", chip_limit - BITAIR_STEP_RECOVER_MARGIN_C);
    cJSON_AddNumberToObject(root, "ocVrLimitC", BITAIR_STEP_VR_TEMP_C);

    char *place = nvs_config_get_string(NVS_CONFIG_WEATHER_PLACE);
    cJSON_AddStringToObject(root, "weatherPlace", place ? place : "");
    free(place);
    cJSON_AddFloatToObject(root, "weatherLat", nvs_config_get_float(NVS_CONFIG_WEATHER_LAT));
    cJSON_AddFloatToObject(root, "weatherLon", nvs_config_get_float(NVS_CONFIG_WEATHER_LON));
    char *ut = nvs_config_get_string(NVS_CONFIG_UNIT_TEMP);
    cJSON_AddStringToObject(root, "unitTemp", ut && strcmp(ut, "f") == 0 ? "f" : "c");
    free(ut);
    char *uw = nvs_config_get_string(NVS_CONFIG_UNIT_WIND);
    cJSON_AddStringToObject(root, "unitWind", uw && strcmp(uw, "mph") == 0 ? "mph" : "kmh");
    free(uw);

    power_add_json(root);
    bitair_ota_add_json(root);
}

// ---------------------------------------------------------------------------
// GET /api/bitair/{history,presets,heatbit}
// ---------------------------------------------------------------------------
static cJSON *history_json(void)
{
    cJSON *o = cJSON_CreateObject();
    if (o == NULL) return NULL;
    cJSON_AddNumberToObject(o, "intervalS", HISTORY_INTERVAL_S);
    if (s_hist == NULL || s_hist_lock == NULL) {
        cJSON_AddNumberToObject(o, "count", 0);
        return o;
    }
    cJSON *co2 = cJSON_AddArrayToObject(o, "co2");
    cJSON *tvoc = cJSON_AddArrayToObject(o, "tvoc");
    cJSON *temp = cJSON_AddArrayToObject(o, "temp");
    cJSON *rh = cJSON_AddArrayToObject(o, "rh");
    cJSON *fan = cJSON_AddArrayToObject(o, "fan");
    xSemaphoreTake(s_hist_lock, portMAX_DELAY);
    int n = s_hist_count;
    int start = (s_hist_head - n + HISTORY_LEN) % HISTORY_LEN;
    int64_t age_us = esp_timer_get_time() - s_hist_last_us;
    for (int i = 0; i < n; i++) {
        const bitair_hist_t *h = &s_hist[(start + i) % HISTORY_LEN];
        cJSON_AddItemToArray(co2, h->co2 == 0xFFFF ? cJSON_CreateNull() : cJSON_CreateNumber(h->co2));
        cJSON_AddItemToArray(tvoc, h->tvoc == 0xFFFF ? cJSON_CreateNull() : cJSON_CreateNumber(h->tvoc / 1000.0));
        cJSON_AddItemToArray(temp, h->temp_x10 == INT16_MIN ? cJSON_CreateNull() : cJSON_CreateNumber(h->temp_x10 / 10.0));
        cJSON_AddItemToArray(rh, h->rh_x10 == 0xFFFF ? cJSON_CreateNull() : cJSON_CreateNumber(h->rh_x10 / 10.0));
        cJSON_AddItemToArray(fan, cJSON_CreateNumber(h->fan_pct));
    }
    xSemaphoreGive(s_hist_lock);
    cJSON_AddNumberToObject(o, "count", n);
    // Seconds since the newest sample; the client derives the timestamps.
    cJSON_AddNumberToObject(o, "lastAgeS", (double)(age_us / 1000000LL));
    return o;
}

static cJSON *presets_json(void)
{
    cJSON *o = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(o, "presets");
    for (int i = 0; i < BITAIR_PRESET_COUNT; i++) {
        const bitair_preset_t *p = bitair_preset_get(i);
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "id", p->id);
        cJSON_AddStringToObject(e, "label", p->label);
        cJSON_AddNumberToObject(e, "frequency", p->frequency_mhz);
        cJSON_AddNumberToObject(e, "coreVoltage", p->core_voltage_mv);
        cJSON_AddStringToObject(e, "minFanMode", bitair_fan_mode_name(p->min_fan));
        cJSON_AddNumberToObject(e, "expectedPowerW", p->expected_power_w);
        cJSON_AddNumberToObject(e, "expectedHashrate", p->expected_ghs);
        cJSON_AddBoolToObject(e, "beyondSpec", p->beyond_spec);
        cJSON_AddNumberToObject(e, "expectedCoreW", p->expected_core_w);
        cJSON_AddNumberToObject(e, "expectedInputA", p->expected_input_a);
        cJSON_AddItemToArray(arr, e);
    }
    cJSON_AddNumberToObject(o, "specPowerW", BITAIR_SPEC_POWER_W);
    cJSON_AddNumberToObject(o, "specChipW", BITAIR_SPEC_CHIP_W);
    cJSON_AddNumberToObject(o, "presetTargetA", BITAIR_PRESET_TARGET_MA / 1000.0);
    cJSON_AddNumberToObject(o, "inputLimitDefaultA", BITAIR_INPUT_LIMIT_DEFAULT_MA / 1000.0);
    cJSON_AddNumberToObject(o, "inputLimitMaxA", BITAIR_INPUT_LIMIT_MAX_MA / 1000.0);
    cJSON_AddNumberToObject(o, "inputTripA", BITAIR_INPUT_TRIP_MA / 1000.0);
    cJSON_AddNumberToObject(o, "stepDownChipTemp", BITAIR_STEP_CHIP_TEMP_C);
    cJSON_AddNumberToObject(o, "stepDownChipMin", BITAIR_STEP_CHIP_MIN_C);
    cJSON_AddNumberToObject(o, "stepDownVrTemp", BITAIR_STEP_VR_TEMP_C);
    cJSON_AddNumberToObject(o, "stepDownRecoverMarginC", BITAIR_STEP_RECOVER_MARGIN_C);
    cJSON_AddNumberToObject(o, "stepDownMhz", BITAIR_STEP_MHZ);
    cJSON_AddNumberToObject(o, "stepDownFloorMhz", BITAIR_STEP_FLOOR_MHZ);
    cJSON_AddNumberToObject(o, "stepDownRecheckS", BITAIR_STEP_RECHECK_US / 1000000LL);
    cJSON_AddNumberToObject(o, "stepDownRecoverS", BITAIR_STEP_RECOVER_US / 1000000LL);
    cJSON_AddNumberToObject(o, "powerLimitMax", BITAIR_OC_POWER_LIMIT_MAX_W);
    return o;
}

cJSON *bitair_api_get(const char *what)
{
    if (what == NULL) return NULL;
    if (strcmp(what, "history") == 0) return history_json();
    if (strcmp(what, "presets") == 0) return presets_json();
    if (strcmp(what, "power") == 0) return power_json();
    if (strcmp(what, "ota") == 0) return bitair_ota_status_json();
    if (strcmp(what, "ota/github") == 0) return bitair_ota_github_status_json();
#ifdef CONFIG_HEATBIT_CLOUD
    if (strcmp(what, "heatbit") == 0) {
        cJSON *o = cJSON_CreateObject();
        heatbit_cloud_add_endpoints_json(o);
        return o;
    }
#endif
    return NULL;
}

// ---------------------------------------------------------------------------
// PATCH /api/system validation for the Bitair settings
// ---------------------------------------------------------------------------
static bool str_in(const cJSON *item, const char *const *allowed, size_t n)
{
    if (!cJSON_IsString(item)) return false;
    for (size_t i = 0; i < n; i++) {
        if (strcmp(item->valuestring, allowed[i]) == 0) return true;
    }
    return false;
}

bool bitair_validate_patch(const cJSON *root)
{
    bool ok = true;
    const cJSON *i = cJSON_GetObjectItem(root, "purifierFanMode");
    if (i != NULL && !(cJSON_IsString(i) && bitair_fan_mode_name_valid(i->valuestring))) {
        ESP_LOGW(TAG, "Invalid purifierFanMode");
        ok = false;
    }
    i = cJSON_GetObjectItem(root, "ocPreset");
    if (i != NULL) {
        if (!cJSON_IsString(i) || !bitair_preset_id_valid(i->valuestring)) {
            ESP_LOGW(TAG, "Invalid ocPreset");
            ok = false;
        } else {
            const bitair_preset_t *p = bitair_preset_get(bitair_preset_index(i->valuestring));
            const cJSON *ack = cJSON_GetObjectItem(root, "ocBeyondSpecAck");
            if (p != NULL && p->beyond_spec && !(cJSON_IsTrue(ack) || (cJSON_IsNumber(ack) && ack->valueint == 1))) {
                ESP_LOGW(TAG, "ocPreset %s is beyond spec: needs ocBeyondSpecAck", p->id);
                ok = false;
            }
        }
    }
    // Input current limit: up to 2.0 A freely, up to 2.25 A only with the
    // explicit beyond-spec acknowledgement.
    i = cJSON_GetObjectItem(root, "inputCurrentLimitMa");
    if (i != NULL) {
        const cJSON *ack = cJSON_GetObjectItem(root, "inputBeyondSpecAck");
        bool acked = cJSON_IsTrue(ack) || (cJSON_IsNumber(ack) && ack->valueint == 1);
        if (!cJSON_IsNumber(i) || !bitair_input_limit_valid(i->valueint, acked)) {
            ESP_LOGW(TAG, "inputCurrentLimitMa refused (1000-2000 mA, up to 2250 mA with inputBeyondSpecAck)");
            ok = false;
        }
    }
    // Frequency and core voltage: a sane Bitair range. Out-of-range values
    // (a typo like 6000 MHz, or 1900 mV) are refused, not clamped.
    if (s_global != NULL && s_global->DEVICE_CONFIG.bitair) {
        const cJSON *fq = cJSON_GetObjectItem(root, "frequency");
        const cJSON *cv = cJSON_GetObjectItem(root, "coreVoltage");
        if (fq != NULL && !(cJSON_IsNumber(fq) && bitair_core_setting_valid((int)fq->valuedouble, BITAIR_CORE_MV_MIN))) {
            ESP_LOGW(TAG, "frequency refused (%d-%d MHz on Bitair)", BITAIR_FREQ_MIN_MHZ, BITAIR_FREQ_MAX_MHZ);
            ok = false;
        }
        if (cv != NULL && !(cJSON_IsNumber(cv) && bitair_core_setting_valid(BITAIR_FREQ_MIN_MHZ, cv->valueint))) {
            ESP_LOGW(TAG, "coreVoltage refused (%d-%d mV on Bitair)", BITAIR_CORE_MV_MIN, BITAIR_CORE_MV_MAX);
            ok = false;
        }
        // A manual pair beyond the chip spec needs the same acknowledgement
        // as the Max preset. One value alone is paired with the stored other
        // one: that must be the last one set, not one from before a preset.
        if ((fq != NULL || cv != NULL) && !(nvs_config_wait_current(NVS_CONFIG_ASIC_FREQUENCY, 2000) &&
                                            nvs_config_wait_current(NVS_CONFIG_ASIC_VOLTAGE, 2000))) {
            ESP_LOGW(TAG, "frequency/coreVoltage refused: the last change is not stored yet");
            ok = false;
        }
        const cJSON *ack = cJSON_GetObjectItem(root, "ocBeyondSpecAck");
        bool acked = cJSON_IsTrue(ack) || (cJSON_IsNumber(ack) && ack->valueint == 1);
        bool has_f = cJSON_IsNumber(fq), has_v = cJSON_IsNumber(cv);
        if (ok && !acked &&
            bitair_core_patch_needs_ack(nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY),
                                        nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE), has_f,
                                        has_f ? (float)fq->valuedouble : 0.0f, has_v,
                                        has_v ? (uint16_t)cv->valueint : 0)) {
            ESP_LOGW(TAG, "frequency/coreVoltage beyond spec: needs ocBeyondSpecAck");
            ok = false;
        }
    }
    i = cJSON_GetObjectItem(root, "updateRepo");
    if (i != NULL && !(cJSON_IsString(i) && bitair_repo_valid(i->valuestring))) {
        ESP_LOGW(TAG, "updateRepo must be owner/repo");
        ok = false;
    }
    // The web UI is embedded: the www partition is not used on Bitair builds.
    i = cJSON_GetObjectItem(root, "useCustomWWW");
    if (i != NULL && s_global != NULL && s_global->DEVICE_CONFIG.bitair &&
        (cJSON_IsTrue(i) || (cJSON_IsNumber(i) && i->valueint != 0))) {
        ESP_LOGW(TAG, "useCustomWWW is not supported on Bitair builds");
        ok = false;
    }
    static const char *const temp_units[] = {"c", "f"};
    static const char *const wind_units[] = {"kmh", "mph"};
    i = cJSON_GetObjectItem(root, "unitTemp");
    if (i != NULL && !str_in(i, temp_units, 2)) ok = false;
    i = cJSON_GetObjectItem(root, "unitWind");
    if (i != NULL && !str_in(i, wind_units, 2)) ok = false;
#ifdef CONFIG_HEATBIT_CLOUD
    if (!heatbit_cloud_validate_patch(root)) ok = false;
#endif
    return ok;
}

bool bitair_patch_preset(const cJSON *root)
{
    const cJSON *i = cJSON_GetObjectItem(root, "ocPreset");
    if (i == NULL) {
        // Values set by hand win over a preset picked before them.
        if (cJSON_GetObjectItem(root, "frequency") != NULL || cJSON_GetObjectItem(root, "coreVoltage") != NULL) {
            bitair_preset_pick("custom");
        }
        return false;
    }
    // Other boards have no preset poll: there the values count.
    const bitair_preset_t *p = bitair_preset_get(bitair_preset_index(i->valuestring));
    bool wins = s_global != NULL && s_global->DEVICE_CONFIG.bitair && p != NULL;
    // Stored right here, so a restart before the next poll keeps the preset.
    // Before the pick: overheat recovery cancels the pick first and then
    // queues its own values, so they always land after these.
    if (wins) preset_store(p);
    bitair_preset_pick(i->valuestring);
    return wins;
}
