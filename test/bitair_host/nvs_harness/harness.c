// Host harness for main/nvs_config.c: the real settings cache and NVS task
// against an in-memory NVS store and save queue (stubs/nvs_stubs.h).
//
// Findings B-L1: a missing key reads as its default, and the setter used to
// skip a write that equals the cached value. Writing "stock" to a missing
// oc_preset (default "stock") then never stored the key, so the boot step ran
// again on every boot.
//
// The same cache and queue also run under the settings PATCH and the preset
// poll: run.sh cuts those functions out of http_server.c and bitair.c as they
// are (patch_functions.inc), so the tests can put the 1 s poll at any point of
// the save queue.
#include <stdarg.h>
#include <stdio.h>
#include "nvs_stubs.h"
// global_state.h and display.h sit next to nvs_config.c, so a quoted include
// finds them before the stubs: their guards keep them out (the stubs have
// what nvs_config.c needs from them).
#define GLOBAL_STATE_H_
#define DISPLAY_H_
// nvs_config.c is firmware code, compiled as it is (its task parameter is unused).
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "nvs_config.c"
#pragma GCC diagnostic pop

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

void harness_log(const char *fmt, ...)
{
    (void)fmt;
}

const char *esp_err_to_name(esp_err_t e)
{
    return e == ESP_OK ? "ESP_OK" : "ESP_ERR";
}

// ---------------------------------------------------------------------------
// In-memory NVS ("main" namespace only, other namespaces don't exist)
// ---------------------------------------------------------------------------
#define FAKE_KEYS 256
typedef enum { K_STR, K_U16, K_I32, K_U64 } kind_t;
typedef struct {
    bool used;
    char key[NVS_KEY_NAME_MAX_SIZE];
    kind_t kind;
    char *str;
    uint64_t num;
} entry_t;
static entry_t g_nvs[FAKE_KEYS];
static int g_sets, g_commits;
static bool g_flash_fails;   // every nvs_set_* returns an error

static entry_t *find(const char *key, kind_t kind, bool create)
{
    for (int i = 0; i < FAKE_KEYS; i++) {
        if (g_nvs[i].used && strcmp(g_nvs[i].key, key) == 0) {
            if (g_nvs[i].kind != kind && !create) return NULL;
            g_nvs[i].kind = kind;
            return &g_nvs[i];
        }
    }
    if (!create) return NULL;
    for (int i = 0; i < FAKE_KEYS; i++) {
        if (!g_nvs[i].used) {
            g_nvs[i].used = true;
            snprintf(g_nvs[i].key, sizeof(g_nvs[i].key), "%s", key);
            g_nvs[i].kind = kind;
            return &g_nvs[i];
        }
    }
    return NULL;
}

static void fake_nvs_clear(void)
{
    for (int i = 0; i < FAKE_KEYS; i++) free(g_nvs[i].str);
    memset(g_nvs, 0, sizeof(g_nvs));
    g_sets = g_commits = 0;
}

static bool fake_has(const char *key)
{
    for (int i = 0; i < FAKE_KEYS; i++) if (g_nvs[i].used && strcmp(g_nvs[i].key, key) == 0) return true;
    return false;
}

static const char *fake_str(const char *key)
{
    entry_t *e = find(key, K_STR, false);
    return e ? e->str : NULL;
}

esp_err_t nvs_flash_init(void) { return ESP_OK; }
esp_err_t nvs_flash_erase(void) { fake_nvs_clear(); return ESP_OK; }

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h)
{
    (void)mode;
    if (strcmp(ns, "main") != 0) return ESP_ERR_NVS_NOT_FOUND;
    *h = 1;
    return ESP_OK;
}

void nvs_close(nvs_handle_t h) { (void)h; }

esp_err_t nvs_get_stats(const char *part, nvs_stats_t *st)
{
    (void)part;
    memset(st, 0, sizeof(*st));
    return ESP_OK;
}

esp_err_t nvs_find_key(nvs_handle_t h, const char *key, nvs_type_t *type)
{
    (void)h;
    (void)type;
    return fake_has(key) ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t nvs_get_str(nvs_handle_t h, const char *key, char *out, size_t *len)
{
    (void)h;
    entry_t *e = find(key, K_STR, false);
    if (e == NULL) return ESP_ERR_NVS_NOT_FOUND;
    size_t need = strlen(e->str) + 1;
    if (out == NULL) { *len = need; return ESP_OK; }
    if (*len < need) return ESP_ERR_NVS_INVALID_LENGTH;
    memcpy(out, e->str, need);
    *len = need;
    return ESP_OK;
}

esp_err_t nvs_set_str(nvs_handle_t h, const char *key, const char *value)
{
    (void)h;
    if (g_flash_fails) return ESP_FAIL;
    entry_t *e = find(key, K_STR, true);
    if (e == NULL) return ESP_ERR_NO_MEM;
    free(e->str);
    e->str = strdup(value);
    g_sets++;
    return ESP_OK;
}

#define NUM_GET(name, T, K) \
    esp_err_t name(nvs_handle_t h, const char *key, T *out) \
    { \
        (void)h; \
        entry_t *e = find(key, K, false); \
        if (e == NULL) return ESP_ERR_NVS_NOT_FOUND; \
        *out = (T)e->num; \
        return ESP_OK; \
    }
#define NUM_SET(name, T, K) \
    esp_err_t name(nvs_handle_t h, const char *key, T value) \
    { \
        (void)h; \
        if (g_flash_fails) return ESP_FAIL; \
        entry_t *e = find(key, K, true); \
        if (e == NULL) return ESP_ERR_NO_MEM; \
        e->num = (uint64_t)value; \
        g_sets++; \
        return ESP_OK; \
    }
NUM_GET(nvs_get_u16, uint16_t, K_U16)
NUM_SET(nvs_set_u16, uint16_t, K_U16)
NUM_GET(nvs_get_i32, int32_t, K_I32)
NUM_SET(nvs_set_i32, int32_t, K_I32)
NUM_GET(nvs_get_u64, uint64_t, K_U64)
NUM_SET(nvs_set_u64, uint64_t, K_U64)

esp_err_t nvs_commit(nvs_handle_t h) { (void)h; g_commits++; return ESP_OK; }

// ---------------------------------------------------------------------------
// FreeRTOS
// ---------------------------------------------------------------------------
struct harness_queue {
    unsigned n, size, head, count;
    unsigned char *buf;
};
struct harness_sem { int taken; };
jmp_buf g_task_exit;
static int g_sent;
static int g_receive_max = -1;   // >= 0: nvs_task stops after this many updates
static void (*g_before_take)(void);   // runs once, right before the next mutex take

QueueHandle_t xQueueCreate(unsigned n, unsigned item_size)
{
    QueueHandle_t q = calloc(1, sizeof(*q));
    if (q == NULL) return NULL;
    q->n = n;
    q->size = item_size;
    q->buf = calloc(n, item_size);
    return q;
}

BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t wait)
{
    (void)wait;
    CHECK(nvs_cache_mutex->taken == 0);   // blocking here with the mutex would stop nvs_task
    if (q->count == q->n) return pdFALSE;
    memcpy(q->buf + ((q->head + q->count) % q->n) * q->size, item, q->size);
    q->count++;
    g_sent++;
    return pdTRUE;
}

BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t wait)
{
    (void)wait;
    if (q->count == 0 || g_receive_max == 0) longjmp(g_task_exit, 1);
    if (g_receive_max > 0) g_receive_max--;
    memcpy(item, q->buf + q->head * q->size, q->size);
    q->head = (q->head + 1) % q->n;
    q->count--;
    return pdTRUE;
}

SemaphoreHandle_t xSemaphoreCreateMutex(void) { return calloc(1, sizeof(struct harness_sem)); }
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait)
{
    (void)wait;
    void (*other_task)(void) = g_before_take;
    g_before_take = NULL;
    if (other_task) other_task();
    CHECK(s->taken == 0);   // not recursive
    s->taken++;
    return pdTRUE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t s) { s->taken--; return pdTRUE; }

BaseType_t xTaskCreate(void (*fn)(void *), const char *name, uint32_t stack, void *arg, unsigned prio,
                       TaskHandle_t *out)
{
    (void)fn; (void)name; (void)stack; (void)arg; (void)prio;
    if (out) *out = NULL;
    return pdPASS;   // the harness runs the task by hand (drain)
}

// Runs nvs_task until the queue is empty.
static void drain(void)
{
    if (setjmp(g_task_exit) == 0) nvs_task(NULL);
}

// Runs nvs_task for n updates at most.
static void drain_n(int n)
{
    g_receive_max = n;
    drain();
    g_receive_max = -1;
}

// Another task sleeps: nvs_task gets one update done, or none when the flash hangs.
static uint32_t g_slept_ms;
static bool g_flash_hangs;
void vTaskDelay(TickType_t ticks)
{
    CHECK(ticks > 0);
    g_slept_ms += ticks;
    if (!g_flash_hangs) drain_n(1);
}

// A fresh boot: free the cache and load it again from the fake NVS.
static void boot(void)
{
    for (NvsConfigKey key = 0; key < NVS_CONFIG_COUNT; key++) {
        Settings *s = &settings[key];
        if (s->value != NULL) {
            if (s->type == TYPE_STR) {
                for (int i = 0; i < get_array_size(s); i++) free(s->value[i].str);
            }
            free(s->value);
            s->value = NULL;
        }
        s->is_set = false;
    }
    if (nvs_save_queue) { free(nvs_save_queue->buf); free(nvs_save_queue); nvs_save_queue = NULL; }
    free(nvs_cache_mutex);
    nvs_cache_mutex = NULL;
    CHECK(nvs_config_init() == ESP_OK);
}

static void test_set_string_default_persists(void)
{
    fake_nvs_clear();
    boot();
    // Missing key: reads as the default, has_key false.
    CHECK(!nvs_config_has_key(NVS_CONFIG_OC_PRESET));
    char *v = nvs_config_get_string(NVS_CONFIG_OC_PRESET);
    CHECK(v != NULL && strcmp(v, "stock") == 0);
    free(v);
    // Writing the default stores the key.
    int sent = g_sent;
    nvs_config_set_string(NVS_CONFIG_OC_PRESET, "stock");
    CHECK(g_sent == sent + 1);
    drain();
    CHECK(nvs_config_has_key(NVS_CONFIG_OC_PRESET));
    CHECK(fake_str("oc_preset") != NULL && strcmp(fake_str("oc_preset"), "stock") == 0);
    // Stored with this value: the same write is skipped now.
    sent = g_sent;
    nvs_config_set_string(NVS_CONFIG_OC_PRESET, "stock");
    CHECK(g_sent == sent);
    // And it survives a reboot.
    boot();
    CHECK(nvs_config_has_key(NVS_CONFIG_OC_PRESET));
    v = nvs_config_get_string(NVS_CONFIG_OC_PRESET);
    CHECK(v != NULL && strcmp(v, "stock") == 0);
    free(v);
    // A different value is written as before.
    nvs_config_set_string(NVS_CONFIG_OC_PRESET, "custom");
    drain();
    CHECK(strcmp(fake_str("oc_preset"), "custom") == 0);
    nvs_config_set_string(NVS_CONFIG_OC_PRESET, NULL);   // ignored, no crash
    drain();
    CHECK(strcmp(fake_str("oc_preset"), "custom") == 0);
}

static void test_migration_schema_key(void)
{
    fake_nvs_clear();
    boot();
    CHECK(!nvs_config_has_key(NVS_CONFIG_OC_PRESET_SCHEMA));
    CHECK(nvs_config_get_u16(NVS_CONFIG_OC_PRESET_SCHEMA) == 0);
    nvs_config_set_u16(NVS_CONFIG_OC_PRESET_SCHEMA, 1);
    drain();
    boot();
    CHECK(nvs_config_has_key(NVS_CONFIG_OC_PRESET_SCHEMA));
    CHECK(nvs_config_get_u16(NVS_CONFIG_OC_PRESET_SCHEMA) == 1);
    CHECK(settings[NVS_CONFIG_OC_PRESET_SCHEMA].rest_name == NULL);   // internal, not in the API
    CHECK(strlen(settings[NVS_CONFIG_OC_PRESET_SCHEMA].nvs_key_name) < NVS_KEY_NAME_MAX_SIZE);
    // Findings FX-3: the firmware that last kept the marker, internal too.
    CHECK(!nvs_config_has_key(NVS_CONFIG_OC_PRESET_FW));
    nvs_config_set_string(NVS_CONFIG_OC_PRESET_FW, "v2.15.4-air.7_Dec  7 2026_12:00:00");
    drain();
    boot();
    CHECK(nvs_config_has_key(NVS_CONFIG_OC_PRESET_FW));
    char *fw = nvs_config_get_string(NVS_CONFIG_OC_PRESET_FW);
    CHECK(fw != NULL && strcmp(fw, "v2.15.4-air.7_Dec  7 2026_12:00:00") == 0);
    free(fw);
    CHECK(settings[NVS_CONFIG_OC_PRESET_FW].rest_name == NULL);
    CHECK(settings[NVS_CONFIG_OC_PRESET_FW].type == TYPE_STR);
    CHECK(strlen(settings[NVS_CONFIG_OC_PRESET_FW].nvs_key_name) < NVS_KEY_NAME_MAX_SIZE);
    // Findings L6-1: the last build that leaves last_fw_fp alone, internal too.
    CHECK(!nvs_config_has_key(NVS_CONFIG_OC_PRESET_KEEP));
    CHECK(settings[NVS_CONFIG_OC_PRESET_KEEP].rest_name == NULL && settings[NVS_CONFIG_OC_PRESET_KEEP].type == TYPE_STR);
    CHECK(strlen(settings[NVS_CONFIG_OC_PRESET_KEEP].nvs_key_name) < NVS_KEY_NAME_MAX_SIZE);
    CHECK(strcmp(settings[NVS_CONFIG_OC_PRESET_FW].nvs_key_name, settings[NVS_CONFIG_LAST_FW_FINGERPRINT].nvs_key_name) != 0);
}

// Findings FA-2: a setter compared with the cache only. A, then B, then A
// again before nvs_task had B in the cache dropped the last write.
static void set_all(bool second)
{
    nvs_config_set_string(NVS_CONFIG_HOSTNAME, second ? "two" : "one");
    nvs_config_set_string_indexed(NVS_CONFIG_POOL, 3, second ? "{\"b\":2}" : "{\"a\":1}");
    nvs_config_set_u16(NVS_CONFIG_ASIC_VOLTAGE, second ? 1200 : 1175);
    nvs_config_set_i32(NVS_CONFIG_DISPLAY_TIMEOUT, second ? 7 : 5);
    nvs_config_set_u64(NVS_CONFIG_BEST_DIFF, second ? 1ULL << 40 : 1ULL << 33);
    nvs_config_set_float(NVS_CONFIG_ASIC_FREQUENCY, second ? 600.0f : 525.0f);
    nvs_config_set_bool(NVS_CONFIG_INVERT_SCREEN, second);
}

static bool all_are(bool second)
{
    char *s = nvs_config_get_string(NVS_CONFIG_HOSTNAME);
    char *p = nvs_config_get_string_indexed(NVS_CONFIG_POOL, 3);
    bool ok = strcmp(s, second ? "two" : "one") == 0 && strcmp(p, second ? "{\"b\":2}" : "{\"a\":1}") == 0;
    ok = ok && nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE) == (second ? 1200 : 1175);
    ok = ok && nvs_config_get_i32(NVS_CONFIG_DISPLAY_TIMEOUT) == (second ? 7 : 5);
    ok = ok && nvs_config_get_u64(NVS_CONFIG_BEST_DIFF) == (second ? 1ULL << 40 : 1ULL << 33);
    ok = ok && nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY) == (second ? 600.0f : 525.0f);
    ok = ok && nvs_config_get_bool(NVS_CONFIG_INVERT_SCREEN) == second;
    free(s);
    free(p);
    return ok;
}

// Nothing on its way: setting what is stored must not queue a flash write.
static bool idle_set_is_free(bool second)
{
    int sent = g_sent;
    set_all(second);
    return g_sent == sent;
}

static void other_task_sets_1175(void) { nvs_config_set_u16(NVS_CONFIG_ASIC_VOLTAGE, 1175); }

static void test_set_back_while_queued(void)
{
    // At every point of the queue: B is still queued, partly worked off, or done.
    for (int k = 0; k <= 7; k++) {
        fake_nvs_clear();
        boot();
        set_all(false);
        drain();
        CHECK(all_are(false) && idle_set_is_free(false));
        set_all(true);
        drain_n(k);
        set_all(false);
        drain();
        CHECK(all_are(false));
        CHECK(idle_set_is_free(false));
        boot();
        CHECK(all_are(false));   // and in flash
    }
    // B has left the queue, but isn't in the cache yet.
    set_all(false);
    drain();
    nvs_config_set_u16(NVS_CONFIG_ASIC_VOLTAGE, 1200);
    g_before_take = other_task_sets_1175;
    drain();
    CHECK(nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE) == 1175);
    // Failed flash writes and an update that nvs_task refuses don't leave a
    // setting "on its way" for good.
    g_flash_fails = true;
    set_all(true);
    drain();
    g_flash_fails = false;
    CHECK(all_are(true) && idle_set_is_free(true));
    nvs_config_set_u16(NVS_CONFIG_ASIC_VOLTAGE, 1150);
    nvs_config_set_string(NVS_CONFIG_HOSTNAME, "refused");
    settings[NVS_CONFIG_ASIC_VOLTAGE].type = TYPE_I32;
    settings[NVS_CONFIG_HOSTNAME].type = TYPE_U16;
    drain();
    settings[NVS_CONFIG_ASIC_VOLTAGE].type = TYPE_U16;
    settings[NVS_CONFIG_HOSTNAME].type = TYPE_STR;
    CHECK(all_are(true) && idle_set_is_free(true));
    // Nor does a write that didn't fit into the queue.
    for (int i = 0; i < 30; i++) nvs_config_set_u16(NVS_CONFIG_ASIC_VOLTAGE, (uint16_t)(1100 + i));
    drain();
    uint16_t last = nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE);
    int sent = g_sent;
    nvs_config_set_u16(NVS_CONFIG_ASIC_VOLTAGE, last);
    CHECK(last == 1119 && g_sent == sent);
}

// ---------------------------------------------------------------------------
// PATCH /api/system and the preset poll
// ---------------------------------------------------------------------------
#include "bitair_logic.h"
#include "bitair_ota_logic.h"
typedef struct {
    struct { bool bitair; } DEVICE_CONFIG;
} harness_global_t;
static harness_global_t g_global, *s_global = &g_global, *GLOBAL_STATE = &g_global;
static struct { int preset_active; } s_state;
static char s_preset_seen[16];
static int64_t s_preset_applied_us;
static int64_t g_now;
#define PRESET_SETTLE_US (5LL * 1000 * 1000)
static int64_t esp_timer_get_time(void) { return g_now; }
// What the handler calls for hostname and display (not in these tests).
static void normalize_hostname(char *h, size_t n) { (void)h; (void)n; }
static void update_mdns_hostname(const char *h, harness_global_t *g) { (void)h; (void)g; }
static const void *get_display_config(const char *name) { return name; }
static bool validate_pool_json(const cJSON *pool, int i) { (void)pool; (void)i; return true; }
// system.c: the pool in RAM comes from the settings cache.
static char *g_pool_ram[MAX_POOLS];
static void SYSTEM_load_pool_from_nvs(harness_global_t *g, int i)
{
    (void)g;
    free(g_pool_ram[i]);
    g_pool_ram[i] = nvs_config_get_string_indexed(NVS_CONFIG_POOL, i);
}
// esp_http_server.h, for the pool delete handler.
typedef struct { const char *uri; } httpd_req_t;
enum { HTTPD_400_BAD_REQUEST, HTTPD_401_UNAUTHORIZED };
static int api_common_prebuffer_len;
static esp_err_t is_network_allowed(httpd_req_t *r) { (void)r; return ESP_OK; }
static esp_err_t set_cors_headers(httpd_req_t *r) { (void)r; return ESP_OK; }
static esp_err_t httpd_resp_send_500(httpd_req_t *r) { (void)r; return ESP_OK; }
static esp_err_t httpd_resp_set_type(httpd_req_t *r, const char *t) { (void)r; (void)t; return ESP_OK; }
static esp_err_t httpd_resp_send_err(httpd_req_t *r, int code, const char *m) { (void)r; (void)code; (void)m; return ESP_FAIL; }
static esp_err_t HTTP_send_json(httpd_req_t *r, const cJSON *j, int *n) { (void)r; (void)j; (void)n; return ESP_OK; }
#define strlcpy(d, s, n) snprintf(d, n, "%s", s)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "patch_functions.inc"
#pragma GCC diagnostic pop
#undef strlcpy

static bool patch(const char *json)
{
    cJSON *root = cJSON_Parse(json);
    CHECK(root != NULL);
    char *redirect = NULL;
    bool ok = check_settings_and_update(root, &redirect);
    free(redirect);
    cJSON_Delete(root);
    return ok;
}

// A Bitair that has been running on this setting for a while.
static void unit_on(const char *id, float mhz, uint16_t mv)
{
    fake_nvs_clear();
    boot();
    g_global.DEVICE_CONFIG.bitair = true;
    nvs_config_set_string(NVS_CONFIG_OC_PRESET, id);
    nvs_config_set_float(NVS_CONFIG_ASIC_FREQUENCY, mhz);
    nvs_config_set_u16(NVS_CONFIG_ASIC_VOLTAGE, mv);
    drain();
    snprintf(s_preset_seen, sizeof(s_preset_seen), "%s", id);
    bitair_preset_pick("custom");
    g_now = 3600LL * 1000 * 1000;
    s_preset_applied_us = 0;
}

static void poll_once(void)
{
    g_now += 1000 * 1000;
    presets_poll(g_now);
}

// Ten more seconds, then the setting the unit ended on.
static bool ends_on(const char *id, float mhz, uint16_t mv)
{
    for (int i = 0; i < 10; i++) {
        drain();
        poll_once();
    }
    drain();
    char *have = nvs_config_get_string(NVS_CONFIG_OC_PRESET);
    float f = nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);
    uint16_t v = nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE);
    bool ok = strcmp(have, id) == 0 && fabsf(f - mhz) < 0.5f && v == mv;
    if (!ok) printf("ended on %s %.0f/%u, expected %s %.0f/%u\n", have, f, v, id, mhz, mv);
    free(have);
    return ok;
}

// Findings FR-A2: a preset wins over frequency and coreVoltage in the same
// request, wherever the poll comes in while the save queue is worked off.
static void test_patch_preset_and_values(void)
{
    for (int k = 0; k <= 6; k++) {
        unit_on("performance", 650, 1200);
        CHECK(patch("{\"ocPreset\":\"performance\",\"frequency\":550}"));
        drain_n(k);
        poll_once();
        CHECK(ends_on("performance", 650, 1200));
        unit_on("custom", 500, 1175);
        CHECK(patch("{\"frequency\":500,\"coreVoltage\":1150,\"ocPreset\":\"stock\"}"));
        drain_n(k);
        poll_once();
        CHECK(ends_on("stock", 600, 1200));
    }
    // The values that lose are still checked: range and acknowledgement.
    unit_on("stock", 600, 1200);
    CHECK(!patch("{\"ocPreset\":\"performance\",\"frequency\":900}"));
    CHECK(!patch("{\"ocPreset\":\"performance\",\"coreVoltage\":1500}"));
    CHECK(!patch("{\"ocPreset\":\"performance\",\"frequency\":\"650\"}"));
    CHECK(!patch("{\"ocPreset\":\"performance\",\"frequency\":700}"));
    CHECK(!patch("{\"ocPreset\":\"max\",\"frequency\":600}"));
    CHECK(ends_on("stock", 600, 1200));
    CHECK(patch("{\"ocPreset\":\"max\",\"frequency\":600,\"ocBeyondSpecAck\":1}"));
    CHECK(ends_on("max", 675, 1225));
    // "custom" is no preset: the values in the request count.
    CHECK(patch("{\"ocPreset\":\"custom\",\"frequency\":525,\"coreVoltage\":1175}"));
    CHECK(ends_on("custom", 525, 1175));
    // Other boards have no presets: the values are written as before.
    unit_on("custom", 500, 1175);
    g_global.DEVICE_CONFIG.bitair = false;
    CHECK(patch("{\"ocPreset\":\"stock\",\"frequency\":550}"));
    drain();
    CHECK(nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY) == 550.0f);
}

// A restart: the next boot keeps the preset, or makes the setting Custom.
static bool boots_as(const char *id, float mhz, uint16_t mv)
{
    drain();
    boot();
    char *have = nvs_config_get_string(NVS_CONFIG_OC_PRESET);
    float f = nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);
    uint16_t v = nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE);
    int idx = BITAIR_PRESET_CUSTOM;
    bitair_preset_boot_t act = bitair_preset_boot_resolve(have, true, BITAIR_PRESET_MIGRATION_SCHEMA, f, v, &idx);
    bool ok = strcmp(have, id) == 0 && act == BITAIR_PRESET_BOOT_KEEP && fabsf(f - mhz) < 0.5f && v == mv;
    if (!ok) printf("boots on %s %.0f/%u (action %d), expected %s %.0f/%u\n", have, f, v, act, id, mhz, mv);
    free(have);
    return ok;
}

// Findings FA-1: a restart before the next poll kept the preset's name with
// the old values, and the boot made that Custom.
static void test_patch_preset_then_restart(void)
{
    unit_on("stock", 600, 1200);
    CHECK(patch("{\"ocPreset\":\"performance\",\"frequency\":650,\"coreVoltage\":1200}"));
    CHECK(boots_as("performance", 650, 1200));
    unit_on("stock", 600, 1200);
    CHECK(patch("{\"ocPreset\":\"performance\",\"frequency\":500}"));   // the preset's pair, not the body's
    CHECK(boots_as("performance", 650, 1200));
    unit_on("custom", 500, 1150);
    CHECK(patch("{\"ocPreset\":\"max\",\"ocBeyondSpecAck\":1}"));       // the web UI sends no values
    CHECK(boots_as("max", 675, 1225));
    // A refused preset stores nothing.
    unit_on("stock", 600, 1200);
    CHECK(!patch("{\"ocPreset\":\"max\"}"));
    CHECK(boots_as("stock", 600, 1200));
    // The pair a single value is checked with is the preset's, also while that
    // is still queued: 675 MHz at 1250 mV is beyond spec, 500 MHz isn't.
    unit_on("custom", 500, 1200);
    CHECK(patch("{\"ocPreset\":\"max\",\"ocBeyondSpecAck\":1}"));
    CHECK(!patch("{\"coreVoltage\":1250}"));
    CHECK(ends_on("max", 675, 1225));
    // The same when that write hangs: refused, not checked against the old pair.
    unit_on("custom", 500, 1200);
    CHECK(patch("{\"ocPreset\":\"max\",\"ocBeyondSpecAck\":1}"));
    g_flash_hangs = true;
    CHECK(!patch("{\"coreVoltage\":1250}"));
    g_flash_hangs = false;
    drain();
    // Overheat recovery wins over a preset selected during the cool-down,
    // wherever the queue is, also from a setting below the recovery point.
    for (int k = 0; k <= 4; k++) {
        unit_on("custom", 500, 1150);
        CHECK(patch("{\"ocPreset\":\"max\",\"ocBeyondSpecAck\":1}"));
        drain_n(k);
        CHECK(bitair_overheat_recovery());
        CHECK(ends_on("custom", 525, 1175));
    }
}

// Findings FR-A1: frequency or coreVoltage set after a preset pick win, also
// when the poll hasn't applied the pick yet.
static void test_patch_manual_after_pick(void)
{
    for (int k = 0; k <= 4; k++) {
        // The active preset is picked again, then values are set by hand.
        unit_on("stock", 600, 1200);
        CHECK(patch("{\"ocPreset\":\"stock\"}"));
        drain_n(k);
        CHECK(patch("{\"frequency\":525,\"coreVoltage\":1175}"));
        drain_n(k);
        poll_once();
        CHECK(ends_on("custom", 525, 1175));
        // Another preset, not applied by the poll yet: its pair is stored with
        // the pick, and one value set by hand changes that pair.
        unit_on("custom", 500, 1175);
        CHECK(patch("{\"ocPreset\":\"stock\"}"));
        drain_n(k);
        CHECK(patch("{\"frequency\":525}"));
        drain_n(k);
        poll_once();
        CHECK(ends_on("custom", 525, 1200));
        unit_on("performance", 650, 1200);
        CHECK(patch("{\"ocPreset\":\"max\",\"ocBeyondSpecAck\":1}"));
        drain_n(k);
        CHECK(patch("{\"coreVoltage\":1175}"));
        drain_n(k);
        poll_once();
        CHECK(ends_on("custom", 675, 1175));
        // Overheat recovery cancels a pick the same way.
        unit_on("custom", 610, 1210);
        CHECK(patch("{\"ocPreset\":\"max\",\"ocBeyondSpecAck\":1}"));
        drain_n(k);
        CHECK(bitair_overheat_recovery());
        drain_n(k);
        poll_once();
        CHECK(ends_on("custom", 525, 1175));
    }
    // The poll applied the pick first: the values change the preset's pair.
    unit_on("custom", 500, 1175);
    CHECK(patch("{\"ocPreset\":\"stock\"}"));
    drain();
    poll_once();
    drain();
    CHECK(patch("{\"frequency\":525}"));
    CHECK(ends_on("custom", 525, 1200));
    // Findings FA-2: the preset's writes are still queued, and the values set
    // by hand are the old ones.
    for (int k = 0; k <= 4; k++) {
        unit_on("custom", 525, 1175);
        CHECK(patch("{\"ocPreset\":\"stock\"}"));
        drain();
        poll_once();
        drain_n(k);
        CHECK(patch("{\"frequency\":525,\"coreVoltage\":1175}"));
        CHECK(ends_on("custom", 525, 1175));
    }
    // A refused request and other settings leave the pick alone.
    unit_on("custom", 500, 1175);
    CHECK(patch("{\"ocPreset\":\"stock\"}"));
    CHECK(!patch("{\"frequency\":900}"));
    CHECK(patch("{\"ocChipLimitC\":60}"));
    CHECK(ends_on("stock", 600, 1200));
    // The last pick wins over values set before it.
    CHECK(patch("{\"frequency\":525}"));
    drain();
    CHECK(patch("{\"ocPreset\":\"performance\"}"));
    CHECK(ends_on("performance", 650, 1200));
}

static bool pool_ram_has(int i, const char *text)
{
    return g_pool_ram[i] != NULL && strstr(g_pool_ram[i], text) != NULL;
}

// Findings N-2: a saved pool was loaded into RAM from the cache right after its
// write was queued, so the old pool could come back.
static void test_pool_save_loads_new_pool(void)
{
    unit_on("stock", 600, 1200);
    for (int i = 0; i < MAX_POOLS; i++) SYSTEM_load_pool_from_nvs(GLOBAL_STATE, i);
    nvs_config_set_u16(NVS_CONFIG_OC_CHIP_LIMIT, 60);   // something else is queued before it
    CHECK(patch("{\"pools\":[{\"id\":0,\"stratumURL\":\"new.example\",\"stratumPassword\":\"secret\"},"
                "{\"id\":7,\"stratumURL\":\"last.example\"}]}"));
    CHECK(pool_ram_has(0, "new.example") && pool_ram_has(0, "secret"));
    CHECK(pool_ram_has(7, "last.example"));
    // The next save sees the stored password, not an older one.
    CHECK(patch("{\"pools\":[{\"id\":0,\"stratumURL\":\"next.example\",\"stratumPassword\":\"*****\"}]}"));
    CHECK(pool_ram_has(0, "next.example") && pool_ram_has(0, "secret"));
    // Delete: the slot is empty in RAM too.
    nvs_config_set_u16(NVS_CONFIG_PRIMARY_POOL_INDEX, 0);
    nvs_config_set_u16(NVS_CONFIG_SECONDARY_POOL_INDEX, 1);
    drain();
    httpd_req_t req = {.uri = "/api/system/pools/7"};
    CHECK(DELETE_system_pool(&req) == ESP_OK);
    CHECK(g_pool_ram[7] != NULL && !pool_ram_has(7, "last.example"));
    // Nothing to wait for: no delay. A PATCH without pools doesn't wait either.
    g_slept_ms = 0;
    CHECK(patch("{\"ocChipLimitC\":61}"));
    CHECK(patch("{\"pools\":[]}"));
    CHECK(g_slept_ms == 0);
    // The flash hangs: the web server goes on after 2 s, however many pools.
    g_flash_hangs = true;
    CHECK(patch("{\"pools\":[{\"id\":0,\"stratumURL\":\"a.example\"},{\"id\":1,\"stratumURL\":\"b.example\"},"
                "{\"id\":2,\"stratumURL\":\"c.example\"}]}"));
    CHECK(g_slept_ms <= 2000);
    g_flash_hangs = false;
    drain();
    for (int i = 0; i < MAX_POOLS; i++) {
        free(g_pool_ram[i]);
        g_pool_ram[i] = NULL;
    }
}

int main(void)
{
    test_set_string_default_persists();
    test_migration_schema_key();
    test_set_back_while_queued();
    test_patch_preset_and_values();
    test_patch_preset_then_restart();
    test_patch_manual_after_pick();
    test_pool_save_loads_new_pool();
    printf("nvs_harness: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
