// Host harness for main/nvs_config.c: the real settings cache and NVS task
// against an in-memory NVS store and save queue (stubs/nvs_stubs.h).
//
// Findings B-L1: a missing key reads as its default, and the setter used to
// skip a write that equals the cached value. Writing "stock" to a missing
// oc_preset (default "stock") then never stored the key, so the boot step ran
// again on every boot.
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
    if (q->count == q->n) return pdFALSE;
    memcpy(q->buf + ((q->head + q->count) % q->n) * q->size, item, q->size);
    q->count++;
    g_sent++;
    return pdTRUE;
}

BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t wait)
{
    (void)wait;
    if (q->count == 0) longjmp(g_task_exit, 1);
    memcpy(item, q->buf + q->head * q->size, q->size);
    q->head = (q->head + 1) % q->n;
    q->count--;
    return pdTRUE;
}

SemaphoreHandle_t xSemaphoreCreateMutex(void) { return calloc(1, sizeof(struct harness_sem)); }
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait) { (void)wait; s->taken++; return pdTRUE; }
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

int main(void)
{
    test_set_string_default_persists();
    test_migration_schema_key();
    printf("nvs_harness: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
