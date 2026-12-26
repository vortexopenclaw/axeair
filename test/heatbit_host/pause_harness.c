/* Mining pause ownership and the app's pool switch. run.sh extracts the real
 * functions from the firmware sources into pause_ext_*.inc (heatbit_cloud.c
 * with its task loop, bitair.c, http_server.c, system.c). This file supplies
 * the state they use and stubs for the network, NVS and FreeRTOS. The ASIC and
 * the stratum task are modelled by a few flags. */
#include <pthread.h>
#include <setjmp.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "bitair_logic.h"
#include "cJSON.h"
#include "hb_protocol.h"

#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGD(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
#define CONFIG_HEATBIT_CLOUD 1

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __func__, __LINE__, #c); } } while (0)

/* --- types from global_state.h, only the fields used here --- */
#define MAX_POOLS 8
#define STRATUM_V1 "SV1"
#define STRATUM_V2 "SV2"
typedef enum { STRATUM_PROTOCOL_UNKNOWN = -1, STRATUM_PROTOCOL_V1 = 0, STRATUM_PROTOCOL_V2 } stratum_protocol_t;
typedef int sv2_channel_type_t;
typedef struct {
    stratum_protocol_t protocol;
    char *url;
    uint16_t port;
    char *user;
    char *pass;
    uint16_t difficulty;
    bool extranonce_subscribe;
    uint16_t tls;
    char *cert;
    bool decode_coinbase_tx;
    sv2_channel_type_t sv2_channel_type;
    char *sv2_authority_pubkey;
    bool sv2_require_auth;
} PoolConfig;
typedef struct {
    PoolConfig pools[MAX_POOLS];
    uint16_t primary_pool_index, secondary_pool_index;
    bool is_using_fallback;
    bool mining_paused;
    bool user_paused;
    bool pools_unavailable;
    bool hardware_fault;
    bool overheat_mode;
} SystemModule;
typedef struct { float chip_temp_avg, vr_temp; } PowerManagementModule;
typedef struct {
    SystemModule SYSTEM_MODULE;
    PowerManagementModule POWER_MANAGEMENT_MODULE;
    bool ASIC_initalized;
    bool stratum_idle;
    void *transport;
    stratum_protocol_t stratum_protocol;
} GlobalState;
static GlobalState gs, *s_gs = &gs, *GLOBAL_STATE = &gs;

/* --- settings: a write reaches the cache after `nvs_delay` task delays --- */
typedef enum { NVS_CONFIG_POOL, NVS_CONFIG_HEATBIT_POOL_SYNC, NVS_CONFIG_HEATBIT_LINK } NvsConfigKey;
static char nvs_pool[1024], nvs_pending[1024];
static int nvs_delay, nvs_wait;
static bool nvs_link = true;
static bool nvs_config_get_bool(NvsConfigKey k) { return k == NVS_CONFIG_HEATBIT_LINK ? nvs_link : true; }
static char *nvs_config_get_string_indexed(NvsConfigKey k, int i) { (void)k; return strdup(i == 0 ? nvs_pool : ""); }
static void nvs_config_set_string_indexed(NvsConfigKey k, int i, const char *v)
{
    (void)k; (void)i;
    snprintf(nvs_pending, sizeof(nvs_pending), "%s", v);
    nvs_wait = nvs_delay;
    if (nvs_wait == 0) memcpy(nvs_pool, nvs_pending, sizeof(nvs_pool));
}

/* --- FreeRTOS, HTTP server, clock --- */
typedef int esp_err_t;
typedef struct { int unused; } httpd_req_t;
#define ESP_OK 0
#define HTTPD_401_UNAUTHORIZED 401
#define HTTPD_500_INTERNAL_SERVER_ERROR 500
#define pdMS_TO_TICKS(ms) (ms)
static int api_common_prebuffer_len;
static esp_err_t is_network_allowed(httpd_req_t *r) { (void)r; return ESP_OK; }
static esp_err_t set_cors_headers(httpd_req_t *r) { (void)r; return ESP_OK; }
static esp_err_t httpd_resp_send_err(httpd_req_t *r, int c, const char *m) { (void)r; (void)c; (void)m; return ESP_OK; }
static esp_err_t httpd_resp_send_500(httpd_req_t *r) { (void)r; return ESP_OK; }
static esp_err_t httpd_resp_set_type(httpd_req_t *r, const char *t) { (void)r; (void)t; return ESP_OK; }
static esp_err_t HTTP_send_json(httpd_req_t *r, cJSON *j, int *l) { (void)r; (void)j; (void)l; return ESP_OK; }

static int64_t t_us;
static int64_t now_us(void) { return t_us; }
static jmp_buf loop_exit;
static bool in_loop;
static int loop_step;
static void (*loop_script)(int step);
static void step(int ms)
{
    t_us += ms * 1000LL;
    if (nvs_wait > 0 && --nvs_wait == 0) memcpy(nvs_pool, nvs_pending, sizeof(nvs_pool));
    if (in_loop) loop_script(++loop_step);
}
static void vTaskDelay(int ms) { step(ms); }

/* --- heatbit_cloud.c state and the parts of its task that are not under test --- */
typedef enum { POOL_IDLE = 0, POOL_WAIT_STOP } pool_state_t;
#define POOL_STOP_TIMEOUT_US (120LL * 1000 * 1000)
#define DETECT_RETRY_US      (60LL * 1000 * 1000)
#define ENDPOINT_RELOAD_US   (5LL * 1000 * 1000)
#define WS_STATUS_PERIOD_US  (10LL * 1000 * 1000)
#define REST_PERIOD_US       (30LL * 1000 * 1000)
#define MQTT_PERIOD_US       (30LL * 1000 * 1000)
static struct {
    char app_pool_url[160], app_pool_user[HB_POOL_WORKER_MAX], pool_state[64];
    int app_psu_limit;
    bool restart_required;
    char last_command[96];
    int64_t last_command_us;
} s_st;
static struct { char uuid[8]; } s_id;
static hb_endpoints_t s_ep;
static bool s_we_paused, s_pool_paused, s_power = true, s_link_active, s_have_id = true, s_ws_connected;
static bool s_detect_request;
static char s_wm[24] = "heater", axe_mode[16] = "auto";
static pool_state_t s_pool_state;
static int64_t s_pool_deadline_us, s_ws_next_attempt_us;
static hb_backoff_t s_ws_backoff = HB_BACKOFF_INIT(5000, 30000);
static void st_lock(void) {}
static void st_unlock(void) {}
static bool app_power_on(void) { return s_power; }
static void set_power(bool on) { s_power = on; }
static void current_work_mode(char *o, size_t n) { snprintf(o, n, "%s", s_wm); }
static void set_work_mode(const char *m) { snprintf(s_wm, sizeof(s_wm), "%s", m); }
static void axeos_fan_mode(char *o, size_t n) { snprintf(o, n, "%s", axe_mode); }
static void set_fan_mode(const char *m) { snprintf(axe_mode, sizeof(axe_mode), "%s", m); }
static void esp_log_level_set(const char *tag, int level) { (void)tag; (void)level; }
#define TAG "test"
#define ESP_LOG_DEBUG 4
#define ESP_LOG_INFO 3
static int ws_send_text(const char *msg, const char *what) { (void)msg; (void)what; return 0; }
static bool detect_at_boot(void) { return false; }
static void detect_run(bool o) { (void)o; }
static void track_counters(void) {}
static bool endpoints_reload(void) { return false; }
static void teardown_network(void) {}
static void set_status(const char *s) { (void)s; }
static bool wifi_up = true;
static bool wifi_is_connected(void) { return wifi_up; }
static void mqtt_ensure(void) {}
static void mqtt_publish_telemetry(void) {}
static int ws_connect(void) { return -1; }
static void ws_poll(int ms) { (void)ms; }
static void ws_keepalive(void) {}
static void publish_ws_status(void) {}
static void rest_cycle(void) {}
static uint32_t esp_random(void) { return 0; }

/* --- bitair.c state --- */
static bitair_off_t s_off = {.last_chip = -1.0f, .last_vr = -1.0f};
static struct { bitair_off_phase_t off_phase; bool off_paused; } s_state;

bool heatbit_cloud_holds_pause(void);
void SYSTEM_load_pool_from_nvs(GlobalState *g, int i);
static void pool_try_finish(void);
static void pool_finish(const char *state, bool restart_required);
static bool primary_is_v1;              /* what the coordinator saw at boot */
static bool protocol_coordinator_primary_is_v1(void) { return primary_is_v1; }
static stratum_protocol_t stratum_protocol_from_string(const char *s)
{
    return strcmp(s, STRATUM_V2) == 0 ? STRATUM_PROTOCOL_V2 : STRATUM_PROTOCOL_V1;
}
static sv2_channel_type_t sv2_channel_type_from_string(const char *s) { (void)s; return 0; }
#define SV2_CHANNEL_EXTENDED 0
#define SV2_CHANNEL_UNKNOWN (-1)
#define CONFIG_STRATUM_URL "default.example.invalid"
#define CONFIG_STRATUM_PORT 3333
#define CONFIG_STRATUM_USER "default"
#define CONFIG_STRATUM_PW "x"
#define CONFIG_STRATUM_DIFFICULTY 0
#define CONFIG_STRATUM_TLS 0
/* B-5: with race_on, two tasks reach each free() together, unless one is locked out. */
static atomic_bool race_on;
static atomic_int race_at[32];
static _Thread_local int race_n;
static void (*during_parse)(void);
static void race_free(void *p)
{
    if (during_parse != NULL) during_parse();
    if (race_on && race_n < 32) {
        atomic_int *at = &race_at[race_n++];
        (*at)++;
        for (int i = 0; race_on && *at < 2; i++) {
            if (i == 300) race_on = false;
            usleep(1000);
        }
    }
    free(p);
}
#define free race_free
#include "pause_ext_system.inc"
#undef free
#include "pause_ext_http.inc"
#include "pause_ext_cloud.inc"
#include "pause_ext_bitair.inc"

/* --- the coordinator's probe, with something happening while it runs --- */
typedef uint16_t tls_mode;
static void (*during_probe)(void);
static char probed[128];
static bool probe_pool_sv2(const char *url, uint16_t port) { (void)url; (void)port; return false; }
static bool probe_pool_v1(GlobalState *g, const char *url, uint16_t port, tls_mode tls, char *cert, const char *user,
                          const char *pass)
{
    (void)g; (void)port; (void)tls;
    if (during_probe != NULL) during_probe();
    snprintf(probed, sizeof(probed), "%s %s %s [%s]", url, user, pass, cert);
    return true;
}
#include "pause_ext_coord.inc"

/* --- the test's own moves --- */
#define SYS gs.SYSTEM_MODULE
static int dummy;
static void stratum_running(void) { gs.ASIC_initalized = true; gs.transport = &dummy; gs.stratum_idle = false; }
static void stratum_stops(void) { gs.ASIC_initalized = false; gs.transport = NULL; gs.stratum_idle = true; }
static void reset(void)
{
    memset(&s_st, 0, sizeof(s_st));
    SYS.mining_paused = SYS.user_paused = SYS.pools_unavailable = SYS.is_using_fallback = false;
    SYS.hardware_fault = SYS.overheat_mode = false;
    s_we_paused = s_pool_paused = false;
    s_power = s_link_active = nvs_link = wifi_up = true;
    s_pool_state = POOL_IDLE;
    SYS.secondary_pool_index = 1;
    gs.stratum_protocol = STRATUM_PROTOCOL_V1;
    primary_is_v1 = true;
    nvs_delay = nvs_wait = 0;
    in_loop = false;
    loop_step = 0;
    t_us = 1000000000LL;
    snprintf(s_wm, sizeof(s_wm), "heater");
    snprintf(axe_mode, sizeof(axe_mode), "auto");
    snprintf(nvs_pool, sizeof(nvs_pool),
             "{\"stratumURL\":\"old.example.invalid\",\"stratumPort\":3333,\"stratumUser\":\"old\",\"stratumPassword\":\"x\"}");
    bitair_off_init(&s_off);
    s_ep = (hb_endpoints_t){.api_url = "https://api.example.invalid", .metrics_path = "/m", .pool_config_path = "/p",
                            .ws_url = "wss://ws.example.invalid/x"};
    stratum_running();
    SYSTEM_load_pool_from_nvs(&gs, 0);
}
static void user_pause(void) { httpd_req_t r; POST_mining_pause(&r); }
static void user_resume(void) { httpd_req_t r; POST_mining_resume(&r); }
static void purifier(const char *mode)
{
    snprintf(axe_mode, sizeof(axe_mode), "%s", mode);
    t_us += 1000000;
    purifier_off_poll(&gs, strcmp(mode, "off") == 0 ? BITAIR_FAN_OFF : BITAIR_FAN_AUTO, t_us);
}
static void app_cmd(const char *json) { handle_backend_message(json, strlen(json)); }
static void app_fan(const char *mode)
{
    char js[48];
    snprintf(js, sizeof(js), "{\"fan_mode\":\"%s\"}", mode);
    app_cmd(js);
}
static void app_off(void) { app_fan("off"); }
static void app_on(void) { app_fan("auto"); }
static void app_pool_to(const char *host)
{
    hb_pool_config_t p = {.has_pool = true, .has_worker = true, .port = 3333};
    snprintf(p.host, sizeof(p.host), "%s", host);
    snprintf(p.worker, sizeof(p.worker), "new");
    apply_app_pool(&p);
}
static void app_pool(void) { app_pool_to("new.example.invalid"); }
static bool new_pool_live(void) { return SYS.pools[0].url != NULL && strcmp(SYS.pools[0].url, "new.example.invalid") == 0; }
static void run_loop(void (*script)(int))
{
    loop_script = script;
    in_loop = true;
    if (setjmp(loop_exit) == 0) heatbit_cloud_task(NULL);
    in_loop = false;
}

/* L1-01: Off, then POST pause, then another fan mode. */
static void test_api_pause_while_purifier_off(void)
{
    reset(); s_link_active = false;
    purifier("off"); user_pause(); purifier("auto");
    CHECK(SYS.mining_paused);
    user_resume();
    CHECK(!SYS.mining_paused);
    reset(); s_link_active = false;
    purifier("off"); user_pause(); user_resume(); purifier("off");
    CHECK(SYS.mining_paused);          /* Off asserts its own pause again */
    purifier("auto");
    CHECK(!SYS.mining_paused);
    /* the app's Off, POST pause, then a local fan mode: not an app command */
    reset();
    app_off(); user_pause();
    purifier("auto"); sync_local_power(true);
    CHECK(s_power && SYS.mining_paused);
    app_off(); app_on();
    CHECK(!SYS.mining_paused && !SYS.user_paused);
}

/* L4-5, L5-2: the link and a pool switch leave the owner's pause alone. */
static void test_owner_pause_stays(void)
{
    reset();
    app_pool(); user_pause(); stratum_stops(); pool_try_finish();
    CHECK(new_pool_live() && SYS.mining_paused);
    reset();
    user_pause(); app_off(); release_pause();
    CHECK(SYS.mining_paused);
    reset();
    user_pause(); snprintf(s_wm, sizeof(s_wm), "air_purifier"); apply_power_state(true);
    release_pause();
    CHECK(SYS.mining_paused);
    reset();                            /* the link's own pause is released */
    app_off(); release_pause();
    CHECK(!SYS.mining_paused);
    /* the link takes over a purifier Off pause, and still releases it */
    reset();
    purifier("off"); snprintf(s_wm, sizeof(s_wm), "air_purifier"); apply_power_state(true); purifier("auto");
    CHECK(SYS.mining_paused);
    release_pause();
    CHECK(!SYS.mining_paused);
    /* fault flags are never touched */
    reset();
    SYS.hardware_fault = SYS.overheat_mode = true;
    app_off(); app_on(); release_pause(); user_resume();
    CHECK(SYS.hardware_fault && SYS.overheat_mode);
}

/* B-1: owner pause, app Off, owner resume, then a local fan mode. Off paused
 * again after the resume, and hands that pause to the link. */
static void test_resume_after_app_off(void)
{
    reset();
    user_pause(); app_off(); purifier("off");
    user_resume(); purifier("off");
    CHECK(SYS.mining_paused);
    purifier("auto"); sync_local_power(true); purifier("auto");
    CHECK(s_power && !SYS.mining_paused);
}

/* B-3: another fan speed in the app is not an On. */
static void test_app_fan_speed_keeps_owner_pause(void)
{
    reset();
    user_pause(); app_fan("silent"); app_fan("turbo");
    CHECK(SYS.mining_paused && SYS.user_paused);
    app_cmd("{\"work_mode\":\"heater\"}");
    CHECK(!SYS.mining_paused && !SYS.user_paused);
    reset();                            /* the app shows a local Off as off, so this is an On */
    user_pause(); purifier("off"); app_fan("silent");
    CHECK(!SYS.mining_paused && !SYS.user_paused);
    reset();                            /* a speed during a switch: still paused after it */
    user_pause(); app_pool(); app_fan("turbo"); stratum_stops(); pool_try_finish();
    CHECK(new_pool_live() && SYS.mining_paused && SYS.user_paused);
}

/* L4-2, L5-1: the power state changed while the switch was running. */
static void test_on_during_pool_switch(void)
{
    for (int timeout = 0; timeout < 2; timeout++) {
        reset();
        app_off(); app_pool(); app_on();
        CHECK(SYS.mining_paused && s_pool_state == POOL_WAIT_STOP);
        if (timeout) t_us += POOL_STOP_TIMEOUT_US + 1; else stratum_stops();
        pool_try_finish();
        CHECK(s_pool_state == POOL_IDLE && !SYS.mining_paused);
        CHECK(s_st.restart_required == (timeout == 1));
        /* owner pause first: the app's On still counts once the switch ends */
        reset();
        user_pause(); app_pool(); app_off(); app_on();
        if (timeout) t_us += POOL_STOP_TIMEOUT_US + 1; else stratum_stops();
        pool_try_finish();
        CHECK(!SYS.mining_paused);
        /* Off during the switch stays paused */
        reset();
        app_pool(); app_off();
        if (timeout) t_us += POOL_STOP_TIMEOUT_US + 1; else stratum_stops();
        pool_try_finish();
        CHECK(SYS.mining_paused && s_we_paused);
    }
}

/* The ASIC and the stratum task follow the pause, the cloud task keeps looping. */
static void loop_switch(void)
{
    for (int i = 0; i < 300 && s_pool_state != POOL_IDLE; i++) {
        if (SYS.mining_paused) stratum_stops(); else stratum_running();
        t_us += 500000;
        pool_try_finish();
    }
}

/* Purifier Off left, or POST resume, during a switch: it still ends live. */
static void test_pause_released_during_switch(void)
{
    reset();
    purifier("off"); app_pool(); purifier("auto");
    loop_switch();
    CHECK(new_pool_live() && !s_st.restart_required && !SYS.mining_paused);
    reset();
    app_pool(); user_resume();
    loop_switch();
    CHECK(new_pool_live() && !s_st.restart_required && !SYS.mining_paused);
    reset();                            /* owner pause in between: it stays */
    app_pool(); user_resume(); pool_try_finish(); user_pause();
    loop_switch();
    CHECK(new_pool_live() && SYS.mining_paused && SYS.user_paused);
}

/* B-4: a live switch ends the restart notice of an earlier change. */
static void test_live_switch_clears_restart_notice(void)
{
    reset();
    app_pool(); t_us += POOL_STOP_TIMEOUT_US + 1; pool_try_finish();
    CHECK(!new_pool_live() && s_st.restart_required);
    app_pool_to("third.example.invalid");
    loop_switch();
    CHECK(strcmp(SYS.pools[0].url, "third.example.invalid") == 0 && !s_st.restart_required);
}

/* L4-1: link off during a switch, through the real task loop. */
static void link_off_script(int n)
{
    if (n == 2) app_pool();
    if (n == 3) nvs_link = false;
    if (n == 6) { CHECK(SYS.mining_paused); stratum_stops(); }
    if (n == 9) longjmp(loop_exit, 1);
}
static void test_link_off_during_switch(void)
{
    reset();
    run_loop(link_off_script);
    CHECK(new_pool_live() || s_st.restart_required);
    CHECK(strcmp(s_st.pool_state, "switching") != 0);
    CHECK(!SYS.mining_paused);
}

/* L4-6: endpoints cleared with the link still on. */
static void cleared_script(int n)
{
    if (n == 2) { app_off(); CHECK(SYS.mining_paused); }
    if (n == 3) s_ep.api_url = "";
    if (n == 6) longjmp(loop_exit, 1);
}
static void cleared_switch_script(int n)
{
    if (n == 2) app_pool();
    if (n == 3) s_ep.api_url = "";
    if (n == 40) longjmp(loop_exit, 1);
}
static void test_endpoints_cleared(void)
{
    reset();
    run_loop(cleared_script);
    CHECK(!SYS.mining_paused);
    reset();                            /* stratum never stops: the 120 s limit still applies */
    run_loop(cleared_switch_script);
    CHECK(!SYS.mining_paused && s_st.restart_required);
}

/* L4-3: no live reload while the stratum task can still use the old strings.
 * B-2: with the old pool dead (no pool answers, or the fallback runs) no task
 * uses them, so the new pool is loaded at once. */
static void test_reload_only_when_idle(void)
{
    reset();
    app_pool(); stratum_stops();
    gs.stratum_idle = false;            /* still resolving the old pool's name */
    pool_try_finish();
    CHECK(!new_pool_live() && s_pool_state == POOL_WAIT_STOP);
    gs.stratum_idle = true;
    pool_try_finish();
    CHECK(new_pool_live() && !SYS.mining_paused && !s_st.restart_required);
    for (int i = 0; i < 4; i++) {
        reset();
        if (i & 1) SYS.is_using_fallback = true; else SYS.pools_unavailable = true;
        if (i & 2) user_pause();
        if (i & 1) gs.stratum_protocol = STRATUM_PROTOCOL_V2;   /* the fallback's */
        app_pool();
        CHECK(new_pool_live() && !s_st.restart_required && s_pool_state == POOL_IDLE);
        CHECK(SYS.mining_paused == ((i & 2) != 0));
    }
    reset();                            /* the pool fails during the switch */
    app_pool(); stratum_stops(); gs.stratum_idle = false; SYS.pools_unavailable = true;
    pool_try_finish();
    CHECK(new_pool_live() && !s_st.restart_required && s_pool_state == POOL_IDLE && !SYS.mining_paused);
    reset();                            /* it fails after the switch timed out: the next config-info loads it */
    app_pool(); t_us += POOL_STOP_TIMEOUT_US + 1; pool_try_finish();
    app_pool();
    CHECK(!new_pool_live() && s_st.restart_required && s_pool_state == POOL_IDLE);
    SYS.pools_unavailable = true;
    app_pool();
    CHECK(new_pool_live() && !s_st.restart_required);
    reset();                            /* fallback = the same pool entry: a task does mine on it */
    SYS.is_using_fallback = true; SYS.secondary_pool_index = 0;
    app_pool();
    CHECK(!new_pool_live() && s_pool_state == POOL_WAIT_STOP);
    loop_switch();
    CHECK(new_pool_live() && !s_st.restart_required && !SYS.mining_paused);
}

/* B-2: the coordinator's probe holds the old strings for seconds. A local save
 * and the app's pool can both reload the pool meanwhile (ASan). */
static void two_reloads(void)
{
    SYSTEM_load_pool_from_nvs(&gs, 0);
    app_pool();
    SYSTEM_load_pool_from_nvs(&gs, 0);
}
static void test_probe_during_reloads(void)
{
    reset();
    SYS.pools_unavailable = true;
    during_probe = two_reloads;
    CHECK(probe_pool(&gs, false));
    CHECK(strcmp(probed, "old.example.invalid old x []") == 0);
    during_probe = NULL;
    CHECK(probe_pool(&gs, false));
    CHECK(strcmp(probed, "new.example.invalid new x []") == 0);
}

/* B-2: the coordinator goes back to the primary at the moment of the load. Its
 * task may have the old name, so the switch stops it first. */
static void back_to_primary(void) { SYS.is_using_fallback = false; stratum_running(); }
static void test_primary_returns_during_load(void)
{
    reset();
    SYS.is_using_fallback = true;
    during_parse = back_to_primary;
    app_pool();
    during_parse = NULL;
    CHECK(s_pool_state == POOL_WAIT_STOP && SYS.mining_paused);
    loop_switch();
    CHECK(new_pool_live() && !s_st.restart_required && !SYS.mining_paused);
}

/* L4-4: the settings cache is behind the write. */
static void test_reload_waits_for_settings(void)
{
    reset();
    stratum_stops();
    nvs_delay = 3;
    app_pool();
    CHECK(new_pool_live() && !s_st.restart_required);
    reset();                            /* never seen in the cache: no false "applied live" */
    stratum_stops();
    nvs_delay = 1000;
    app_pool();
    CHECK(!new_pool_live() && s_st.restart_required);
}

/* L4-7: SV2 primary, SV1 fallback chosen by the coordinator. */
static void test_sv2_primary_needs_restart(void)
{
    reset();
    SYS.pools[0].protocol = STRATUM_PROTOCOL_V2;
    primary_is_v1 = false;
    SYS.is_using_fallback = true;
    app_pool(); stratum_stops(); pool_try_finish();
    CHECK(!new_pool_live() && s_st.restart_required);
    CHECK(strstr(s_st.pool_state, "restart to apply") != NULL);
    reset();                            /* a local save made the entry V1 since boot: still SV2 for the coordinator */
    primary_is_v1 = false;
    SYS.pools_unavailable = true;
    app_pool(); app_pool();
    CHECK(!new_pool_live() && s_st.restart_required);
}

/* L4-3: a reader in another task may hold a string across a reload (ASan). */
static void test_reload_keeps_strings_in_use(void)
{
    reset();
    const char *held = SYS.pools[0].url;
    SYSTEM_load_pool_from_nvs(&gs, 0);
    CHECK(strcmp(held, "old.example.invalid") == 0);
}

/* B-5: the app link and the web server reload the same pool at once (ASan). */
static void *reload_task(void *arg) { (void)arg; SYSTEM_load_pool_from_nvs(&gs, 0); return NULL; }
static void test_two_tasks_reload(void)
{
    reset();
    SYSTEM_load_pool_from_nvs(&gs, 0);
    race_on = true;
    pthread_t t[2];
    for (int i = 0; i < 2; i++) if (pthread_create(&t[i], NULL, reload_task, NULL) != 0) abort();
    for (int i = 0; i < 2; i++) pthread_join(t[i], NULL);
    race_on = false;
    CHECK(strcmp(SYS.pools[0].url, "old.example.invalid") == 0);
}

/* Every order of the events below, of any length: a breadth-first search over
 * the pause state, so a failure prints the shortest sequence. The fan task, the
 * cloud task and the ASIC are events of their own, so their order varies too. */
enum { EV_PAUSE, EV_RESUME, EV_LOCAL_OFF, EV_LOCAL_ON, EV_APP_OFF, EV_APP_FAN, EV_APP_AIR, EV_APP_HEATER, EV_LINK_OFF,
       EV_LINK_ON, EV_APP_POOL, EV_POOLS_DEAD, EV_POOLS_BACK, EV_FAN_TASK, EV_CLOUD_TASK, EV_ASIC, EV_TIMEOUT, EV_COUNT };
static const char *const ev_name[] = {"POST pause", "POST resume", "local Off", "local On", "app Off", "app fan speed",
    "app air_purifier", "app heater", "link off", "link on", "app pool change", "pools dead", "pools back", "fan task",
    "cloud task", "ASIC follows", "switch timeout"};
typedef struct {
    bool mining, user, we, by_switch, power, air, off, link, dead, asic, switching;
    bool owner;                         /* the rule under test: the owner's pause is in force */
    bitair_off_t s_off;
    int parent, ev;
} pstate_t;
static pstate_t ps[1 << 15];
static short ps_seen[1 << 15];
static bool owner;

static int ps_key(const pstate_t *s)
{
    const bool b[] = {s->mining, s->user, s->we, s->by_switch, s->power, s->air, s->off, s->link, s->dead, s->asic,
                      s->switching, s->owner, s->s_off.we_paused, s->s_off.phase & 1, s->s_off.phase >> 1};
    int k = 0;
    for (int i = 0; i < 15; i++) k |= b[i] << i;
    return k;
}
static void ps_load(const pstate_t *s)
{
    SYS.mining_paused = s->mining; SYS.user_paused = s->user; s_we_paused = s->we; s_pool_paused = s->by_switch;
    s_power = s->power; s_link_active = s->link; SYS.pools_unavailable = s->dead; owner = s->owner; s_off = s->s_off;
    set_work_mode(s->air ? "air_purifier" : "heater");
    set_fan_mode(s->off ? "off" : "auto");
    if (s->asic) stratum_running(); else stratum_stops();
    s_pool_state = s->switching ? POOL_WAIT_STOP : POOL_IDLE;
    s_pool_deadline_us = t_us + POOL_STOP_TIMEOUT_US;
}
static pstate_t ps_now(void)
{
    return (pstate_t){.mining = SYS.mining_paused, .user = SYS.user_paused, .we = s_we_paused, .by_switch = s_pool_paused,
        .power = s_power, .air = strcmp(s_wm, "heater") != 0, .off = strcmp(axe_mode, "off") == 0, .link = s_link_active,
        .dead = SYS.pools_unavailable, .asic = gs.ASIC_initalized, .switching = s_pool_state != POOL_IDLE, .owner = owner,
        .s_off = s_off};
}
static bool ps_event(int ev)
{
    bool off = strcmp(axe_mode, "off") == 0, app_off_now = off || !s_power;
    if (ev >= EV_APP_OFF && ev <= EV_LINK_OFF && !s_link_active) return false;
    switch (ev) {
    case EV_PAUSE:      user_pause(); owner = true; break;
    case EV_RESUME:     user_resume(); owner = false; break;
    case EV_LOCAL_OFF:  set_fan_mode("off"); break;
    case EV_LOCAL_ON:   set_fan_mode("auto"); break;
    case EV_APP_OFF:    app_fan("off"); break;
    case EV_APP_FAN:    app_fan("silent"); if (app_off_now && !cloud_wants_pause()) owner = false; break;
    case EV_APP_AIR:    app_cmd("{\"work_mode\":\"air_purifier\"}"); break;
    case EV_APP_HEATER: app_cmd("{\"work_mode\":\"heater\"}"); if (!cloud_wants_pause()) owner = false; break;
    case EV_LINK_OFF:   release_pause(); break;
    case EV_LINK_ON:    if (s_link_active) return false; s_link_active = true; apply_power_state(false); break;
    case EV_APP_POOL:
        if (!s_link_active || s_pool_state != POOL_IDLE) return false;
        app_pool_to(new_pool_live() ? "third.example.invalid" : "new.example.invalid");
        break;
    case EV_POOLS_DEAD: SYS.pools_unavailable = true; break;
    case EV_POOLS_BACK: SYS.pools_unavailable = false; break;
    case EV_FAN_TASK:   t_us += 60000000; purifier_off_poll(&gs, off ? BITAIR_FAN_OFF : BITAIR_FAN_AUTO, t_us); break;
    case EV_CLOUD_TASK: sync_local_power(s_link_active); pool_try_finish(); break;
    case EV_ASIC:       if (SYS.mining_paused || SYS.pools_unavailable) stratum_stops(); else stratum_running(); break;
    case EV_TIMEOUT:
        if (s_pool_state == POOL_IDLE) return false;
        t_us = s_pool_deadline_us + 1; pool_try_finish();
        break;
    }
    return true;
}
/* What must hold right now, and once everything has caught up. */
static const char *ps_wrong(bool settled)
{
    if (!SYS.hardware_fault || !SYS.overheat_mode) return "a fault pause was released";
    if (owner && !SYS.mining_paused) return "mining runs against the owner's pause";
    if (SYS.user_paused != owner) return "user_paused is wrong";
    if (!settled) return NULL;
    bool off = strcmp(axe_mode, "off") == 0;
    if (s_pool_state != POOL_IDLE || s_pool_paused) return "the pool switch never ends";
    if (off && !SYS.mining_paused) return "mining runs with the purifier off";
    if (SYS.mining_paused && !owner && !off && !heatbit_cloud_holds_pause()) return "mining stays paused for nobody";
    return NULL;
}
static void test_every_event_order(void)
{
    reset();
    SYS.hardware_fault = SYS.overheat_mode = true;
    int n = 0, bad = 0;
    memset(ps_seen, 0, sizeof(ps_seen));
    owner = false;
    ps[n] = ps_now(); ps[n].parent = -1;
    ps_seen[ps_key(&ps[n++])] = 1;
    for (int i = 0; i < n && bad < 10; i++) {
        for (int ev = -2; ev < EV_COUNT; ev++) {
            ps_load(&ps[i]);
            const char *wrong;
            if (ev < 0) {               /* let it settle, either task first */
                for (int k = 0; k < 6; k++) {
                    ps_event(EV_ASIC);
                    ps_event((k + ev) & 1 ? EV_FAN_TASK : EV_CLOUD_TASK);
                }
                wrong = ps_wrong(true);
            } else {
                if (!ps_event(ev)) continue;
                wrong = ps_wrong(false);
            }
            checks++;
            if (wrong != NULL) {
                int path[64], d = 0;
                if (ev >= 0) path[d++] = ev;
                for (int j = i; ps[j].parent >= 0 && d < 64; j = ps[j].parent) path[d++] = ps[j].ev;
                failures++; bad++;
                printf("FAIL %s: %s after:", __func__, wrong);
                for (; d > 0; d--) printf(" %s%s", ev_name[path[d - 1]], d > 1 ? " ->" : "\n");
            } else if (ev >= 0) {
                pstate_t s = ps_now();
                int k = ps_key(&s);
                if (!ps_seen[k]) {
                    ps_seen[k] = 1;
                    s.parent = i; s.ev = ev;
                    ps[n++] = s;
                }
            }
        }
    }
    CHECK(n > 500);                     /* the search did go somewhere */
    printf("every event order: %d states, %d wrong\n", n, bad);
    reset();
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);   /* keep the FAIL lines when ASan aborts */
    test_api_pause_while_purifier_off();
    test_owner_pause_stays();
    test_resume_after_app_off();
    test_app_fan_speed_keeps_owner_pause();
    test_on_during_pool_switch();
    test_pause_released_during_switch();
    test_live_switch_clears_restart_notice();
    test_link_off_during_switch();
    test_endpoints_cleared();
    test_reload_only_when_idle();
    test_primary_returns_during_load();
    test_reload_waits_for_settings();
    test_sv2_primary_needs_restart();
    test_reload_keeps_strings_in_use();
    test_every_event_order();
    test_two_tasks_reload();
    test_probe_during_reloads();
    printf("pause and pool switch harness: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
