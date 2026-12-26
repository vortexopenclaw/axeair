/*
 * Heatbit app link: lets the official Heatbit phone app monitor and control a
 * Bitair running AxeOS, with the cloud identity the stock firmware left in NVS.
 *
 * Message formats, command handling, pool-config validation, the metrics and
 * security payloads, reconnect backoff and the WebSocket Auth token are ported
 * from the Bitair firmware published by Heatbit Inc. (components/heatbit,
 * components/backend_auth, components/device_identity; Copyright (C)
 * 2025-2026 Heatbit Inc., GPL-3.0), see hb_protocol.c. Modified in 2026 for
 * AxeOS:
 *   - Authentication follows the no-certificate path of the stock v0.0.38
 *     firmware on this unit (its NVS dev_cert namespace is empty): HTTP Basic
 *     (UUID / worker_id) on the REST calls, the Fernet Auth header on the
 *     WebSocket, username/password on plain-TCP MQTT. No client certificate.
 *   - One task with esp_transport_ws instead of esp_websocket_client, AxeOS
 *     GlobalState and settings instead of the Heatbit state service.
 *   - No OTA client, no certificate enrollment, no device registration.
 *
 * GPL-3.0, see LICENSE.
 */
#include "sdkconfig.h"

#ifdef CONFIG_HEATBIT_CLOUD

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_crt_bundle.h"
#include "esp_efuse.h"
#include "esp_efuse_table.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_secure_boot.h"
#include "esp_timer.h"
#include "esp_transport.h"
#include "esp_transport_ssl.h"
#include "esp_transport_ws.h"
#include "nvs.h"
#include "psa/crypto.h"

#ifdef CONFIG_HEATBIT_CLOUD_MQTT
#include "mqtt_client.h"
#endif

#include "bitair.h"
#include "bitair_ota.h"
#include "connect.h"
#include "global_state.h"
#include "protocol_coordinator.h"
#include "nvs_config.h"
#include "system.h"

#include "hb_protocol.h"
#include "hb_stock_scan.h"
#include "heatbit_cloud.h"
#include "bitair_settings.h"
#include "esp_system.h"

/* Static guard: this build must never contain a Heatbit OTA client or the
 * certificate enrollment client. Their Kconfig options do not exist here; if
 * someone adds them, the build fails. */
#if defined(CONFIG_HEATBIT_OTA_SERVER_URL) || defined(CONFIG_HEATBIT_OTA_VERSION_PATH) || \
    defined(CONFIG_HEATBIT_OTA_DOWNLOAD_PATH) || defined(CONFIG_HEATBIT_ENROLL_ENABLED) || \
    defined(CONFIG_HEATBIT_ENROLL_URL)
#error "Heatbit OTA/enrollment is not supported in AxeOS: remove the HEATBIT_OTA_*/HEATBIT_ENROLL_* options"
#endif

#ifndef CONFIG_HEATBIT_REPORTED_PARTITION
#define CONFIG_HEATBIT_REPORTED_PARTITION ""
#endif

static const char *TAG = "heatbit_cloud";

/* Cadence of the published client / stock firmware. */
#define WS_STATUS_PERIOD_US      (10LL * 1000 * 1000)   /* metrics_service: WS status every 10 s */
#define REST_PERIOD_US           (30LL * 1000 * 1000)   /* HEATBIT_METRICS_SEND_PERIOD_MS */
#define MQTT_PERIOD_US           (30LL * 1000 * 1000)
#define WS_PING_PERIOD_US        (10LL * 1000 * 1000)   /* esp_websocket_client default */
#define WS_PONG_TIMEOUT_US       (60LL * 1000 * 1000)
#define POOL_STOP_TIMEOUT_US     (120LL * 1000 * 1000)
#define HTTP_TIMEOUT_MS          10000
#define WS_CONNECT_TIMEOUT_MS    10000
#define WS_RX_MAX                2048
#define HTTP_BODY_MAX            1024
#define TASK_STACK               9216

#define ENDPOINT_RELOAD_US       (5LL * 1000 * 1000)

/* Backend endpoints: runtime settings (NVS), empty by default. Only the cloud
 * task writes s_eps/s_ep; heatbit_cloud_add_json reads the two flags. */
typedef struct {
    char api_url[128];
    char metrics_path[96];
    char pool_config_path[96];
    char ws_url[160];
    char mqtt_host[96];
    uint16_t mqtt_port;
    char telemetry_topic[96];
    char commands_topic[96];
} hb_endpoint_store_t;

static hb_endpoint_store_t s_eps;
static hb_endpoints_t s_ep;
static volatile bool s_ep_configured;
static volatile bool s_ep_mqtt_configured;

typedef enum { POOL_IDLE = 0, POOL_WAIT_STOP } pool_state_t;

/* Status shown in /api/system/info; guarded by s_lock. */
typedef struct {
    char status[48];
    char last_error[96];
    int64_t last_error_us;
    char last_command[96];
    int64_t last_command_us;
    int config_http;
    int update_http;
    int64_t last_sync_us;
    char app_pool_url[160];
    char app_pool_user[HB_POOL_WORKER_MAX];
    int app_psu_limit;
    bool restart_required;
    char pool_state[64];
} hb_status_t;

static GlobalState *s_gs;
static hb_identity_t s_id;
static bool s_have_id;
static SemaphoreHandle_t s_lock;
static hb_status_t s_st;
static volatile bool s_ws_connected;
static volatile bool s_mqtt_connected;

/* Task-local state (only the cloud task touches these). */
static esp_transport_handle_t s_ws;
static esp_transport_handle_t s_ssl;
static int64_t s_ws_last_ping_us;
static int64_t s_ws_last_pong_us;
static bool s_ws_pong_seen;
static hb_backoff_t s_ws_backoff = HB_BACKOFF_INIT(5000, 30000);   /* ws_backend_service: 5..30 s */
static int64_t s_ws_next_attempt_us;
static char *s_rx_buf;
static size_t s_rx_len;
static bool s_rx_collecting;
static bool s_we_paused;
static pool_state_t s_pool_state;
static bool s_pool_paused;
static int64_t s_pool_deadline_us;
static int64_t s_mining_since_us;
static uint64_t s_last_accepted;
static int64_t s_last_accepted_us;
static hb_security_info_t s_security;
static bool s_security_ready;
/* App state in RAM: nvs_config setters update their cache asynchronously. */
static volatile bool s_power = true;
static char s_work_mode[24] = "heater";
static char s_fan_pending[24];
static volatile bool s_link_active;
static int64_t s_fan_pending_us;

#ifdef CONFIG_HEATBIT_CLOUD_MQTT
static esp_mqtt_client_handle_t s_mqtt;
static char s_topic_telemetry[160];
static char s_topic_commands[160];
#endif

/* ------------------------------------------------------------------------
 * Status helpers
 * ------------------------------------------------------------------------ */
static void st_lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void st_unlock(void) { xSemaphoreGive(s_lock); }

static void set_status(const char *status)
{
    st_lock();
    if (strcmp(s_st.status, status) != 0) {
        ESP_LOGI(TAG, "status: %s", status);
        snprintf(s_st.status, sizeof(s_st.status), "%s", status);
    }
    st_unlock();
}

static int64_t now_us_for_status(void) { return esp_timer_get_time(); }

static void set_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void set_error(const char *fmt, ...)
{
    char buf[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    st_lock();
    snprintf(s_st.last_error, sizeof(s_st.last_error), "%s", buf);
    s_st.last_error_us = now_us_for_status();
    st_unlock();
    ESP_LOGW(TAG, "%s", buf);
}

static int64_t now_us(void) { return esp_timer_get_time(); }

/* ------------------------------------------------------------------------
 * Endpoint settings
 * ------------------------------------------------------------------------ */
static void copy_setting(NvsConfigKey key, char *out, size_t len)
{
    char *v = nvs_config_get_string(key);
    snprintf(out, len, "%s", v != NULL ? v : "");
    free(v);
}

static bool power_on_boot(void)
{
    return esp_reset_reason() == ESP_RST_POWERON;
}

static void read_endpoint_settings(hb_endpoint_store_t *s)
{
    memset(s, 0, sizeof(*s));
    copy_setting(NVS_CONFIG_HEATBIT_API_URL, s->api_url, sizeof(s->api_url));
    copy_setting(NVS_CONFIG_HEATBIT_METRICS_PATH, s->metrics_path, sizeof(s->metrics_path));
    copy_setting(NVS_CONFIG_HEATBIT_POOL_CONFIG_PATH, s->pool_config_path, sizeof(s->pool_config_path));
    copy_setting(NVS_CONFIG_HEATBIT_WS_URL, s->ws_url, sizeof(s->ws_url));
    copy_setting(NVS_CONFIG_HEATBIT_MQTT_HOST, s->mqtt_host, sizeof(s->mqtt_host));
    s->mqtt_port = nvs_config_get_u16(NVS_CONFIG_HEATBIT_MQTT_PORT);
    copy_setting(NVS_CONFIG_HEATBIT_TELEMETRY_TOPIC, s->telemetry_topic, sizeof(s->telemetry_topic));
    copy_setting(NVS_CONFIG_HEATBIT_COMMANDS_TOPIC, s->commands_topic, sizeof(s->commands_topic));
}

static void bind_endpoints(hb_endpoints_t *e, const hb_endpoint_store_t *s)
{
    e->api_url = s->api_url;
    e->metrics_path = s->metrics_path;
    e->pool_config_path = s->pool_config_path;
    e->ws_url = s->ws_url;
    e->mqtt_host = s->mqtt_host;
    e->mqtt_port = s->mqtt_port;
    e->telemetry_topic = s->telemetry_topic;
    e->commands_topic = s->commands_topic;
}

/* Reloads the settings. Returns true when they changed. Values are never logged. */
static bool endpoints_reload(void)
{
    hb_endpoint_store_t fresh;
    read_endpoint_settings(&fresh);
    bool changed = memcmp(&fresh, &s_eps, sizeof(fresh)) != 0;
    if (changed) {
        s_eps = fresh;
        bind_endpoints(&s_ep, &s_eps);
    }
    s_ep_configured = hb_endpoints_configured(&s_ep);
    s_ep_mqtt_configured = hb_mqtt_configured(&s_ep);
    memset(&fresh, 0, sizeof(fresh));
    return changed;
}

/* ------------------------------------------------------------------------
 * Endpoints from the stock Heatbit image on the unit
 *
 * Every Bitair keeps a stock Heatbit image in factory (and sometimes a newer
 * one in an OTA slot). Its strings hold the backend endpoints, so the link
 * can set itself up without anything being built in or typed in. At boot,
 * when the saved endpoints are incomplete, the verified stock images are
 * scanned (hb_stock_scan.c, newest version preferred) and the values found
 * are saved. They come from the unit's own flash, not from the network, so
 * the 10 min edit window for API changes doesn't apply. A fingerprint of the
 * scanned images is kept so the same images aren't scanned on every boot
 * (for example after the owner cleared the endpoints). POST
 * /api/bitair/heatbit/detect scans again on request. Values are never
 * logged.
 * ------------------------------------------------------------------------ */
#define DETECT_NS          "hb_detect"
#define DETECT_KEY_FP      "scan_fp"
#define DETECT_MAX_IMAGES  3
#define DETECT_CHUNK       4096
#define DETECT_RETRY_US    (60LL * 1000 * 1000)

typedef enum {
    DETECT_SAVED = 0,     /* found and saved */
    DETECT_KEPT,          /* found, the current values were complete and kept */
    DETECT_NOT_FOUND,     /* stock images scanned, the REST/WS set incomplete */
    DETECT_NO_STOCK,      /* no stock image verified (scanned again next boot) */
    DETECT_RETRY,         /* update running, out of memory, or a read error */
} detect_result_t;

static volatile bool s_task_running;
static volatile bool s_detect_request;
static char s_detect_state[HB_DETECT_STATE_MAX] = "not run";   /* guarded by s_lock */
static char s_detect_source[64];
static int s_detect_fields;

static void set_detect(hb_detect_state_t state, const char *source, int fields)
{
    st_lock();
    snprintf(s_detect_state, sizeof(s_detect_state), "%s", hb_detect_state_name(state));
    if (source != NULL) {
        snprintf(s_detect_source, sizeof(s_detect_source), "%s", source);
        s_detect_fields = fields;
    }
    st_unlock();
}

/* Identifies the stock images present (slot, version, ELF hash). */
static void stock_fingerprint(const bitair_stock_image_t *imgs, int n, char out[17])
{
    uint8_t h[32];
    size_t hl = 0;
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    out[0] = '\0';
    if (psa_crypto_init() != PSA_SUCCESS || psa_hash_setup(&op, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        return;
    }
    for (int i = 0; i < n; i++) {
        psa_hash_update(&op, (const uint8_t *)imgs[i].part->label, strlen(imgs[i].part->label) + 1);
        psa_hash_update(&op, (const uint8_t *)imgs[i].version, strlen(imgs[i].version) + 1);
        psa_hash_update(&op, imgs[i].elf_sha256, sizeof(imgs[i].elf_sha256));
    }
    if (psa_hash_finish(&op, h, sizeof(h), &hl) != PSA_SUCCESS) {
        psa_hash_abort(&op);
        return;
    }
    for (int i = 0; i < 8; i++) {
        snprintf(out + 2 * i, 3, "%02x", h[i]);
    }
}

static bool fingerprint_load(char out[17])
{
    nvs_handle_t h;
    out[0] = '\0';
    if (nvs_open(DETECT_NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t len = 17;
    esp_err_t err = nvs_get_str(h, DETECT_KEY_FP, out, &len);
    nvs_close(h);
    return err == ESP_OK;
}

static void fingerprint_save(const char *fp)
{
    nvs_handle_t h;
    if (fp[0] == '\0' || nvs_open(DETECT_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    if (nvs_set_str(h, DETECT_KEY_FP, fp) == ESP_OK) {
        nvs_commit(h);
    }
    nvs_close(h);
}

/* Scans one image into *r. False on a read error. */
static bool scan_image(const bitair_stock_image_t *img, hb_scan_t *sc, uint8_t *buf, hb_scan_result_t *r)
{
    hb_scan_init(sc);
    uint32_t chunks = 0;
    for (uint32_t off = 0; off < img->image_len; off += DETECT_CHUNK) {
        size_t n = img->image_len - off < DETECT_CHUNK ? img->image_len - off : DETECT_CHUNK;
        if (esp_partition_read(img->part, off, buf, n) != ESP_OK) {
            memset(sc, 0, sizeof(*sc));
            return false;
        }
        hb_scan_feed(sc, buf, n);
        if (++chunks % 32 == 0) {
            vTaskDelay(1);   /* flash reads pause the cache: give other tasks room */
        }
    }
    hb_scan_finish(sc, r);
    memset(sc, 0, sizeof(*sc));
    return true;
}

/* Waits until the settings cache holds the saved values (the nvs_config
 * setters apply asynchronously), at most about 5 s. */
static void wait_for_settings(const hb_scan_result_t *r, bool rest, bool mqtt)
{
    for (int i = 0; i < 50; i++) {
        hb_endpoint_store_t s;
        read_endpoint_settings(&s);
        bool ok = (!rest || (strcmp(s.api_url, r->api_url) == 0 && strcmp(s.metrics_path, r->metrics_path) == 0 &&
                             strcmp(s.pool_config_path, r->pool_config_path) == 0 &&
                             strcmp(s.ws_url, r->ws_url) == 0)) &&
                  (!mqtt || (strcmp(s.mqtt_host, r->mqtt_host) == 0 && s.mqtt_port == r->mqtt_port &&
                             strcmp(s.telemetry_topic, r->telemetry_topic) == 0 &&
                             strcmp(s.commands_topic, r->commands_topic) == 0));
        memset(&s, 0, sizeof(s));
        if (ok) {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

/* Saves the REST/WS group and the MQTT group, each only when complete. At
 * boot (overwrite false) a group the owner already set is kept. Returns
 * true when anything was written. */
static bool detect_save(const hb_scan_result_t *r, bool overwrite)
{
    hb_endpoint_store_t cur;
    hb_endpoints_t ce;
    read_endpoint_settings(&cur);
    bind_endpoints(&ce, &cur);
    bool rest = hb_scan_rest_complete(r) && (overwrite || !hb_endpoints_configured(&ce));
    bool mqtt = hb_scan_mqtt_complete(r) && (overwrite || !hb_mqtt_configured(&ce));
    memset(&cur, 0, sizeof(cur));
    if (rest) {
        nvs_config_set_string(NVS_CONFIG_HEATBIT_API_URL, r->api_url);
        nvs_config_set_string(NVS_CONFIG_HEATBIT_METRICS_PATH, r->metrics_path);
        nvs_config_set_string(NVS_CONFIG_HEATBIT_POOL_CONFIG_PATH, r->pool_config_path);
        nvs_config_set_string(NVS_CONFIG_HEATBIT_WS_URL, r->ws_url);
    }
    if (mqtt) {
        nvs_config_set_string(NVS_CONFIG_HEATBIT_MQTT_HOST, r->mqtt_host);
        nvs_config_set_u16(NVS_CONFIG_HEATBIT_MQTT_PORT, r->mqtt_port);
        nvs_config_set_string(NVS_CONFIG_HEATBIT_TELEMETRY_TOPIC, r->telemetry_topic);
        nvs_config_set_string(NVS_CONFIG_HEATBIT_COMMANDS_TOPIC, r->commands_topic);
    }
    if (rest || mqtt) {
        wait_for_settings(r, rest, mqtt);
    }
    return rest || mqtt;
}

static detect_result_t detect_run(bool overwrite)
{
    set_detect(HB_DETECT_RUNNING, NULL, 0);
    detect_result_t res = DETECT_RETRY;
    bitair_stock_image_t *imgs = calloc(DETECT_MAX_IMAGES, sizeof(*imgs));
    hb_scan_result_t *found = heap_caps_calloc(DETECT_MAX_IMAGES, sizeof(*found), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    hb_scan_t *sc = heap_caps_malloc(sizeof(*sc), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *buf = malloc(DETECT_CHUNK);
    if (imgs == NULL || found == NULL || sc == NULL || buf == NULL) {
        set_detect(HB_DETECT_FAILED_MEMORY, "", 0);
        goto out;
    }
    int n = bitair_ota_stock_images(imgs, DETECT_MAX_IMAGES, true);
    if (n < 0) {
        set_detect(HB_DETECT_UPDATE_RUNNING, "", 0);
        goto out;
    }
    if (n == 0) {
        ESP_LOGW(TAG, "Heatbit endpoints: no verified Heatbit stock image on this unit");
        set_detect(HB_DETECT_NO_STOCK, "", 0);
        res = DETECT_NO_STOCK;
        goto out;
    }
    /* Newest version first: stop early once one has all 8 fields. */
    int order[DETECT_MAX_IMAGES];
    for (int i = 0; i < n; i++) {
        order[i] = i;
    }
    for (int i = 1; i < n; i++) {
        for (int j = i; j > 0 && hb_scan_version_cmp(imgs[order[j]].version, imgs[order[j - 1]].version) > 0; j--) {
            int t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    }
    hb_scan_rank_t rank[DETECT_MAX_IMAGES] = {0};
    for (int k = 0; k < n; k++) {
        int i = order[k];
        rank[i].version = imgs[i].version;
        if (!scan_image(&imgs[i], sc, buf, &found[i])) {
            ESP_LOGW(TAG, "Heatbit endpoints: reading the stock image in %s failed", imgs[i].part->label);
            set_detect(HB_DETECT_FAILED_READ, "", 0);
            goto out;
        }
        rank[i].fields = hb_scan_count(&found[i]);
        ESP_LOGI(TAG, "Heatbit endpoints: stock firmware %s in %s has %d/8 fields", imgs[i].version,
                 imgs[i].part->label, rank[i].fields);
        if (rank[i].fields == 8) {
            break;
        }
    }
    if (bitair_ota_busy()) {
        set_detect(HB_DETECT_UPDATE_RUNNING, "", 0);   /* a slot may have changed under us */
        goto out;
    }
    int best = hb_scan_pick(rank, n);
    char source[64] = "";
    if (best >= 0) {
        snprintf(source, sizeof(source), "%.16s %.32s", imgs[best].part->label, imgs[best].version);
    }
    if (best < 0 || !hb_scan_rest_complete(&found[best])) {
        ESP_LOGW(TAG, "Heatbit endpoints: not found in the stock firmware, set them in Settings");
        set_detect(HB_DETECT_NOT_FOUND, source, best >= 0 ? rank[best].fields : 0);
        res = DETECT_NOT_FOUND;
        goto out;
    }
    bool wrote = detect_save(&found[best], overwrite);
    ESP_LOGI(TAG, "Heatbit endpoints: %d/8 fields found in the stock firmware in %s, %s", rank[best].fields, source,
             wrote ? "saved" : "the current settings were kept");
    set_detect(wrote ? HB_DETECT_SAVED : HB_DETECT_KEPT, source, rank[best].fields);
    res = wrote ? DETECT_SAVED : DETECT_KEPT;
out:
    if (found != NULL) {
        memset(found, 0, DETECT_MAX_IMAGES * sizeof(*found));
    }
    free(imgs);
    free(found);
    free(sc);
    free(buf);
    return res;
}

/* Boot: scan only when the saved endpoints are incomplete and these stock
 * images haven't been scanned before. Returns true when it should be tried
 * again (an update was running, or a read or verification failed). */
static bool detect_at_boot(void)
{
    endpoints_reload();
    if (s_ep_configured && s_ep_mqtt_configured) {
        set_detect(HB_DETECT_NOT_NEEDED, "", 0);
        return false;
    }
    bitair_stock_image_t imgs[DETECT_MAX_IMAGES];
    int n = bitair_ota_stock_images(imgs, DETECT_MAX_IMAGES, false);
    if (n < 0) {
        set_detect(HB_DETECT_UPDATE_RUNNING, "", 0);
        return true;
    }
    if (n == 0) {
        ESP_LOGW(TAG, "Heatbit endpoints incomplete and no Heatbit stock image on this unit: set them in Settings");
        set_detect(HB_DETECT_NO_STOCK, "", 0);
        return false;
    }
    char fp[17], stored[17];
    stock_fingerprint(imgs, n, fp);
    if (fp[0] != '\0' && fingerprint_load(stored) && strcmp(fp, stored) == 0) {
        ESP_LOGI(TAG, "Heatbit endpoints incomplete, stock firmware already scanned (use Detect to scan again)");
        set_detect(HB_DETECT_SCANNED_BEFORE, "", 0);
        return false;
    }
    /* Remember these images only once they were actually scanned, so a
     * failed verification or read is tried again on the next boot. */
    detect_result_t r = detect_run(false);
    if (r == DETECT_SAVED || r == DETECT_KEPT || r == DETECT_NOT_FOUND) {
        fingerprint_save(fp);
    }
    endpoints_reload();
    return r == DETECT_RETRY || r == DETECT_NO_STOCK;
}

esp_err_t heatbit_cloud_detect_request(void)
{
    if (!s_task_running || s_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    set_detect(HB_DETECT_RUNNING, NULL, 0);
    s_detect_request = true;
    return ESP_OK;
}

/* ------------------------------------------------------------------------
 * Identity: NVS "device" namespace, opened read-only (device_id.c)
 * ------------------------------------------------------------------------ */
static bool derive_worker_id(const char *uuid, char out[HB_WORKER_ID_LEN + 1])
{
    uint8_t h[32];
    size_t hl = 0;
    if (psa_crypto_init() != PSA_SUCCESS ||
        psa_hash_compute(PSA_ALG_SHA_256, (const uint8_t *)uuid, strlen(uuid), h, sizeof(h), &hl) != PSA_SUCCESS) {
        return false;
    }
    for (int i = 0; i < HB_WORKER_ID_LEN / 2; i++) {
        snprintf(out + 2 * i, 3, "%02x", h[i]);
    }
    out[HB_WORKER_ID_LEN] = '\0';
    return true;
}

static bool load_identity(hb_identity_t *id)
{
    memset(id, 0, sizeof(*id));
    nvs_handle_t nvs;
    if (nvs_open("device", NVS_READONLY, &nvs) != ESP_OK) {
        return false;
    }
    size_t len = sizeof(id->uuid);
    esp_err_t err = nvs_get_str(nvs, "uuid", id->uuid, &len);
    len = sizeof(id->worker_id);
    if (nvs_get_str(nvs, "worker_id", id->worker_id, &len) != ESP_OK) {
        id->worker_id[0] = '\0';
    }
    nvs_close(nvs);
    if (err != ESP_OK || !hb_uuid_valid(id->uuid)) {
        memset(id, 0, sizeof(*id));
        return false;
    }
    if (!hb_worker_id_valid(id->worker_id)) {
        /* Stock derives worker_id = hex(SHA-256(uuid))[0:14]. Values are never logged. */
        ESP_LOGW(TAG, "worker_id missing or malformed in NVS, using the value derived from the UUID");
        if (!derive_worker_id(id->uuid, id->worker_id)) {
            memset(id, 0, sizeof(*id));
            return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------------
 * Security block: real eFuse/bootloader values (same chip and bootloader as
 * stock), running partition as stock 0.0.38 reported it (security_info.c).
 * ------------------------------------------------------------------------ */
static void read_security_info(void)
{
    hb_security_info_t *s = &s_security;
    memset(s, 0, sizeof(*s));
    s->cert_enrolled = false;   /* dev_cert namespace is empty on this unit */
    s->secure_boot = esp_secure_boot_enabled();
    s->flash_encryption = esp_efuse_is_flash_encryption_enabled();
    for (int i = 0; i < 6; i++) {
        s->key_purpose[i] = (int)esp_efuse_get_key_purpose((esp_efuse_block_t)(EFUSE_BLK_KEY0 + i));
    }
    s->sb_key_revoked[0] = esp_efuse_read_field_bit(ESP_EFUSE_SECURE_BOOT_KEY_REVOKE0);
    s->sb_key_revoked[1] = esp_efuse_read_field_bit(ESP_EFUSE_SECURE_BOOT_KEY_REVOKE1);
    s->sb_key_revoked[2] = esp_efuse_read_field_bit(ESP_EFUSE_SECURE_BOOT_KEY_REVOKE2);
    s->dis_pad_jtag = esp_efuse_read_field_bit(ESP_EFUSE_DIS_PAD_JTAG);
    s->dis_usb_jtag = esp_efuse_read_field_bit(ESP_EFUSE_DIS_USB_JTAG);
    s->dis_download_mode = esp_efuse_read_field_bit(ESP_EFUSE_DIS_DOWNLOAD_MODE);
    s->security_download = esp_efuse_read_field_bit(ESP_EFUSE_ENABLE_SECURITY_DOWNLOAD);
    size_t secure_version = 0;
    if (esp_efuse_read_field_cnt(ESP_EFUSE_SECURE_VERSION, &secure_version) == ESP_OK) {
        s->app_secure_version = (int)secure_version;
    }
    const esp_partition_t *running = esp_ota_get_running_partition();
    snprintf(s->running_partition, sizeof(s->running_partition), "%s",
             CONFIG_HEATBIT_REPORTED_PARTITION[0] != '\0' ? CONFIG_HEATBIT_REPORTED_PARTITION
             : (running != NULL ? running->label : "unknown"));
    esp_bootloader_desc_t bl;
    if (esp_ota_get_bootloader_description(NULL, &bl) == ESP_OK) {
        s->bootloader_desc_ok = true;
        s->bootloader_version = (int)bl.version;
        snprintf(s->bootloader_idf, sizeof(s->bootloader_idf), "%s", bl.idf_ver);
        s->bootloader_secure_version = (int)bl.secure_version;
    }
    s_security_ready = true;
    ESP_LOGI(TAG, "security block: secure_boot=%d flash_encryption=%d running_partition=%s bootloader=%s",
             s->secure_boot, s->flash_encryption, s->running_partition,
             s->bootloader_desc_ok ? s->bootloader_idf : "(no description)");
}

/* ------------------------------------------------------------------------
 * AxeOS state <-> Heatbit model
 * ------------------------------------------------------------------------ */
static bool app_power_on(void)
{
    return s_power;
}

static void current_work_mode(char *out, size_t len)
{
    snprintf(out, len, "%s", s_work_mode);
}

static void set_work_mode(const char *wm)
{
    snprintf(s_work_mode, sizeof(s_work_mode), "%s", strcmp(wm, "air_purifier") == 0 ? "air_purifier" : "heater");
    nvs_config_set_string(NVS_CONFIG_HEATBIT_WORK_MODE, s_work_mode);
}

static void set_power(bool on)
{
    s_power = on;
    nvs_config_set_bool(NVS_CONFIG_HEATBIT_POWER, on);
}

static void set_fan_mode(const char *mode)
{
    snprintf(s_fan_pending, sizeof(s_fan_pending), "%s", mode);
    s_fan_pending_us = esp_timer_get_time();
    nvs_config_set_string(NVS_CONFIG_PURIFIER_FAN_MODE, mode);
}

static void axeos_fan_mode(char *out, size_t len)
{
    char *m = nvs_config_get_string(NVS_CONFIG_PURIFIER_FAN_MODE);
    const char *v = m != NULL ? m : "auto";
    if (s_fan_pending[0] != '\0') {
        /* The settings cache catches up within milliseconds; bridge that gap. */
        if (strcmp(v, s_fan_pending) != 0 && esp_timer_get_time() - s_fan_pending_us < 3000000LL) {
            v = s_fan_pending;
        } else {
            s_fan_pending[0] = '\0';
        }
    }
    snprintf(out, len, "%s", v);
    free(m);
}

/* fan_mode reported to the app ("off" while the app has the unit off). */
static void app_fan_mode(char *out, size_t len)
{
    char axe[24];
    axeos_fan_mode(axe, sizeof(axe));
    snprintf(out, len, "%s", app_power_on() ? hb_app_fan_mode(axe) : "off");
}

static bool app_power_pin(void)
{
    char fan[24];
    app_fan_mode(fan, sizeof(fan));
    return strcmp(fan, "off") != 0;
}

/* Mining runs in the heater work mode with the unit on; air_purifier runs the
 * fan only (state_listeners.c mining gate). */
static bool cloud_wants_pause(void)
{
    char wm[24];
    current_work_mode(wm, sizeof(wm));
    return hb_cloud_wants_pause(app_power_on(), wm);
}

/* Uses the AxeOS pause path (SYSTEM_MODULE.mining_paused, as POST
 * /api/system/pause). from_command: an app command may resume mining that was
 * paused locally; otherwise only a pause set by this link is released. With
 * the link off nothing is wanted from here any more. */
static void apply_power_state(bool from_command)
{
    SystemModule *sys = &s_gs->SYSTEM_MODULE;
    bool we = s_we_paused;
    hb_pause_action_t act = hb_power_pause_eval(heatbit_cloud_holds_pause(), sys->mining_paused, from_command,
                                                s_pool_state == POOL_IDLE, &sys->user_paused, &we);
    s_we_paused = we;
    if (act == HB_PAUSE_SET) {
        sys->mining_paused = true;
        ESP_LOGI(TAG, "mining paused by the Heatbit app");
    } else if (act == HB_PAUSE_CLEAR) {
        sys->mining_paused = false;
        ESP_LOGI(TAG, "mining resumed by the Heatbit app link");
    }
}

/* The local fan mode left Off (AxeOS, the purifier buttons, or a restart
 * after such a change) while the app had the unit off: the unit is on again,
 * so the app power flag returns to on. Runs with the link on or off, so an
 * old app Off can't pause mining when the link is turned on later. */
static void sync_local_power(bool link_on)
{
    char m[24];
    axeos_fan_mode(m, sizeof(m));
    if (!hb_app_power_restore(app_power_on(), m)) {
        return;
    }
    set_power(true);
    ESP_LOGI(TAG, "unit turned on locally (fan mode %s): app power flag back on", m);
    if (link_on) {
        apply_power_state(false);   /* a local change, not an app command: a POST pause stays */
    }
}

bool heatbit_cloud_holds_pause(void)
{
    return s_gs != NULL && s_link_active && cloud_wants_pause();
}

/* Link off: lets go of the link's own pause. A pool switch in progress keeps
 * mining paused until pool_try_finish ends it. */
static void release_pause(void)
{
    s_link_active = false;
    apply_power_state(false);
}

static const char *reported_version(char *buf, size_t len)
{
    char *v = nvs_config_get_string(NVS_CONFIG_HEATBIT_REPORTED_VERSION);
    if (v != NULL && v[0] != '\0' && heatbit_cloud_reported_version_valid(v)) {
        snprintf(buf, len, "%s", v);
    } else {
        snprintf(buf, len, "%s", s_gs->SYSTEM_MODULE.version ? s_gs->SYSTEM_MODULE.version : "unknown");
    }
    free(v);
    return buf;
}

bool heatbit_cloud_reported_version_valid(const char *v)
{
    if (v == NULL || strlen(v) > 31) {
        return false;
    }
    for (const char *p = v; *p; p++) {
        char c = *p;
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '_' ||
              c == '-' || c == '+')) {
            return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------------
 * WebSocket (control channel)
 * ------------------------------------------------------------------------ */
static void ws_close(void)
{
    if (s_ws != NULL) {
        esp_transport_close(s_ws);
        esp_transport_destroy(s_ws);   /* does NOT destroy the parent transport */
        s_ws = NULL;
    }
    if (s_ssl != NULL) {
        esp_transport_destroy(s_ssl);
        s_ssl = NULL;
    }
    if (s_ws_connected) {
        ESP_LOGW(TAG, "WebSocket closed");
    }
    s_ws_connected = false;
    s_rx_len = 0;
    s_rx_collecting = false;
}

static int ws_send_text(const char *msg, const char *what)
{
    if (s_ws == NULL || !s_ws_connected || msg == NULL) {
        return -1;
    }
    int len = (int)strlen(msg);
    int r = esp_transport_ws_send_raw(s_ws, WS_TRANSPORT_OPCODES_TEXT | WS_TRANSPORT_OPCODES_FIN, msg, len, 5000);
    if (r < 0) {
        set_error("WS send failed (%s)", what);
        ws_close();
        s_ws_next_attempt_us = now_us() + hb_backoff_next_ms(&s_ws_backoff, esp_random()) * 1000LL;
        return -1;
    }
    ESP_LOGD(TAG, "WS TX %s (%d bytes)", what, len);
    return r;
}

static esp_err_t ws_connect(void)
{
    ws_close();
    if (!hb_url_allowed(&s_ep, s_ep.ws_url)) {
        set_error("WS URL refused by the allowlist");
        return ESP_ERR_NOT_ALLOWED;
    }
    uint16_t port;
    char host[96];
    char path[128];
    if (!hb_url_split(s_ep.ws_url, "wss", host, sizeof(host), &port, path, sizeof(path))) {
        set_error("WS URL is malformed");
        return ESP_ERR_INVALID_ARG;
    }

    s_ssl = esp_transport_ssl_init();
    if (s_ssl == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_transport_ssl_crt_bundle_attach(s_ssl, esp_crt_bundle_attach);
    s_ws = esp_transport_ws_init(s_ssl);
    if (s_ws == NULL) {
        ws_close();
        return ESP_ERR_NO_MEM;
    }

    /* Fernet timestamp = seconds since boot, like the published client and stock. */
    uint8_t iv[16];
    esp_fill_random(iv, sizeof(iv));
    char *headers = calloc(1, 384);
    if (headers == NULL) {
        ws_close();
        return ESP_ERR_NO_MEM;
    }
    if (hb_ws_headers(&s_id, (uint64_t)(now_us() / 1000000LL), iv, headers, 384) != HB_OK) {
        free(headers);
        ws_close();
        set_error("WS auth header failed");
        return ESP_FAIL;
    }
    esp_transport_ws_config_t cfg = {
        .ws_path = path,
        .user_agent = "ESP32 Websocket Client",   /* what esp_websocket_client sends */
        .headers = headers,
        .propagate_control_frames = true,         /* PING/PONG/CLOSE handled below */
    };
    esp_err_t err = esp_transport_ws_set_config(s_ws, &cfg);
    memset(headers, 0, 384);
    free(headers);   /* the transport keeps its own copy */
    if (err != ESP_OK) {
        ws_close();
        return err;
    }

    ESP_LOGI(TAG, "WebSocket connecting (internal free %u, largest %u)",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    if (esp_transport_connect(s_ws, host, port, WS_CONNECT_TIMEOUT_MS) < 0) {
        int hs = esp_transport_ws_get_upgrade_request_status(s_ws);
        set_error("WS connect failed (handshake HTTP %d)", hs);
        ws_close();
        return ESP_FAIL;
    }
    s_ws_connected = true;
    s_ws_last_ping_us = now_us();
    s_ws_last_pong_us = now_us();
    s_ws_pong_seen = false;
    hb_backoff_reset(&s_ws_backoff);
    ESP_LOGI(TAG, "WebSocket connected to the backend");
    return ESP_OK;
}

static void publish_ws_status(void);

static void handle_backend_message(const char *json, size_t len)
{
    hb_command_t cmd;
    cJSON *root = hb_command_parse(json, len, &cmd);
    if (root == NULL) {
        if (hb_ws_frame_is_heartbeat(json, len)) {
            ESP_LOGD(TAG, "WS RX: heartbeat (%u bytes)", (unsigned)len);
        } else {
            ESP_LOGW(TAG, "WS RX: not a JSON object (%u bytes), ignored", (unsigned)len);
        }
        return;
    }

    /* Run the commands first, then acknowledge with the actual result
     * (handle_backend_message order: work mode, fan mode, logging). */
    const char *error = NULL;
    hb_cmd_result_t results[3];
    results[0] = hb_command_check_work_mode(&cmd, &error);
    if (results[0] == HB_CMD_APPLIED) {
        set_work_mode(cmd.work_mode);
        apply_power_state(true);
    }

    results[1] = hb_command_check_fan_mode(&cmd, &error);
    if (results[1] == HB_CMD_APPLIED) {
        if (strcmp(cmd.fan_mode, "off") == 0) {
            /* Stock: fan_mode off also drops power_pin (unit off). Pause mining
             * first; the Bitair fan safety rule keeps the fan at >= silent until
             * the ASIC is unpowered, then it stops. */
            set_power(false);
            apply_power_state(true);
            set_fan_mode("off");
        } else {
            /* Only turning the unit on ends the owner's pause, not another speed.
             * It counts as off after a local Off too (what the app shows). */
            bool was_on = app_power_pin();
            set_fan_mode(cmd.fan_mode);
            set_power(true);
            apply_power_state(!was_on);
        }
    }

    results[2] = hb_command_check_monitor_logging(&cmd, &error);
    if (results[2] == HB_CMD_APPLIED) {
        esp_log_level_set(TAG, cmd.monitor_logging ? ESP_LOG_DEBUG : ESP_LOG_INFO);
    }

    bool success;
    const char *ack_error;
    hb_command_aggregate(results, error, &success, &ack_error);

    char summary[192];
    snprintf(summary, sizeof(summary), "%s%s%s%s%s%s -> %s",
             cmd.has_work_mode ? "work_mode=" : "", cmd.has_work_mode ? cmd.work_mode : "",
             cmd.has_fan_mode ? (cmd.has_work_mode ? " fan_mode=" : "fan_mode=") : "", cmd.has_fan_mode ? cmd.fan_mode : "",
             cmd.has_monitor_logging ? " monitor_logging" : "",
             (!cmd.has_work_mode && !cmd.has_fan_mode && !cmd.has_monitor_logging) ? "(unsupported)" : "",
             success ? "ok" : (ack_error ? ack_error : "failed"));
    ESP_LOGI(TAG, "app command: %s", summary);
    st_lock();
    snprintf(s_st.last_command, sizeof(s_st.last_command), "%.95s", summary);
    s_st.last_command_us = now_us();
    st_unlock();

    char *ack = hb_build_ack(root, success, ack_error, s_id.uuid);
    cJSON_Delete(root);
    if (ack != NULL) {
        ws_send_text(ack, "ack");
        free(ack);
    }
    /* ws_backend_service_state_listener: publish the new state right away. */
    publish_ws_status();
}

/* Reads at most one frame (or times out). */
static void ws_poll(int timeout_ms)
{
    if (s_rx_buf == NULL) {
        s_rx_buf = heap_caps_malloc(WS_RX_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_rx_buf == NULL) {
            s_rx_buf = malloc(WS_RX_MAX);
        }
        if (s_rx_buf == NULL) {
            vTaskDelay(pdMS_TO_TICKS(timeout_ms));
            return;
        }
    }
    char ctrl[128];
    int r = esp_transport_read(s_ws, ctrl, sizeof(ctrl), timeout_ms);
    if (r < 0) {
        set_error("WS read error, reconnecting");
        ws_close();
        s_ws_next_attempt_us = now_us() + hb_backoff_next_ms(&s_ws_backoff, esp_random()) * 1000LL;
        return;
    }
    ws_transport_opcodes_t op = esp_transport_ws_get_read_opcode(s_ws);
    if (op == WS_TRANSPORT_OPCODES_NONE) {
        return;   /* timeout */
    }
    int payload_len = esp_transport_ws_get_read_payload_len(s_ws);
    bool fin = esp_transport_ws_get_fin_flag(s_ws);

    switch (op) {
    case WS_TRANSPORT_OPCODES_PING:
        esp_transport_ws_send_raw(s_ws, WS_TRANSPORT_OPCODES_PONG | WS_TRANSPORT_OPCODES_FIN, ctrl, r > 0 ? r : 0, 2000);
        s_ws_last_pong_us = now_us();
        return;
    case WS_TRANSPORT_OPCODES_PONG:
        s_ws_pong_seen = true;
        s_ws_last_pong_us = now_us();
        return;
    case WS_TRANSPORT_OPCODES_CLOSE:
        if (r >= 2) {
            unsigned code = ((unsigned)(uint8_t)ctrl[0] << 8) | (uint8_t)ctrl[1];
            if (hb_ws_close_is_error(true, code)) {
                set_error("WS closed by server (code %u)", code);
            } else {
                ESP_LOGI(TAG, "WS closed by server (normal close), reconnecting");
            }
        } else {
            set_error("WS closed by server");
        }
        esp_transport_ws_send_raw(s_ws, WS_TRANSPORT_OPCODES_CLOSE | WS_TRANSPORT_OPCODES_FIN, NULL, 0, 1000);
        ws_close();
        s_ws_next_attempt_us = now_us() + hb_backoff_next_ms(&s_ws_backoff, esp_random()) * 1000LL;
        return;
    case WS_TRANSPORT_OPCODES_TEXT:
        s_rx_len = 0;
        s_rx_collecting = true;
        break;
    case WS_TRANSPORT_OPCODES_CONT:
        if (!s_rx_collecting) {
            return;
        }
        break;
    default:
        /* binary frames are not used by the backend: drain and ignore */
        s_rx_collecting = false;
        break;
    }
    s_ws_last_pong_us = now_us();   /* any data frame proves the link is alive */

    /* Read the rest of this frame's payload. */
    bool overflow = false;
    int got = r;
    if (s_rx_collecting) {
        if (s_rx_len + (size_t)r < WS_RX_MAX) {
            memcpy(s_rx_buf + s_rx_len, ctrl, (size_t)r);
            s_rx_len += (size_t)r;
        } else {
            overflow = true;
        }
    }
    while (got < payload_len) {
        int n = esp_transport_read(s_ws, ctrl, sizeof(ctrl), 2000);
        if (n <= 0) {
            set_error("WS read error in frame, reconnecting");
            ws_close();
            s_ws_next_attempt_us = now_us() + hb_backoff_next_ms(&s_ws_backoff, esp_random()) * 1000LL;
            return;
        }
        if (s_rx_collecting && !overflow) {
            if (s_rx_len + (size_t)n < WS_RX_MAX) {
                memcpy(s_rx_buf + s_rx_len, ctrl, (size_t)n);
                s_rx_len += (size_t)n;
            } else {
                overflow = true;
            }
        }
        got += n;
    }
    if (overflow) {
        ESP_LOGW(TAG, "WS RX message too large, dropped");
        s_rx_collecting = false;
        s_rx_len = 0;
        return;
    }
    if (s_rx_collecting && fin) {
        s_rx_buf[s_rx_len] = '\0';
        s_rx_collecting = false;
        handle_backend_message(s_rx_buf, s_rx_len);
        s_rx_len = 0;
    }
}

static void ws_keepalive(void)
{
    if (s_ws == NULL || !s_ws_connected) {
        return;
    }
    int64_t t = now_us();
    if (t - s_ws_last_ping_us >= WS_PING_PERIOD_US) {
        s_ws_last_ping_us = t;
        if (esp_transport_ws_send_raw(s_ws, WS_TRANSPORT_OPCODES_PING | WS_TRANSPORT_OPCODES_FIN, NULL, 0, 2000) < 0) {
            set_error("WS ping failed, reconnecting");
            ws_close();
            s_ws_next_attempt_us = t + hb_backoff_next_ms(&s_ws_backoff, esp_random()) * 1000LL;
            return;
        }
    }
    /* Only enforce the pong timeout once the server has shown it answers pings. */
    if (s_ws_pong_seen && t - s_ws_last_pong_us > WS_PONG_TIMEOUT_US) {
        set_error("WS: no pong for 60 s, reconnecting");
        ws_close();
        s_ws_next_attempt_us = t + hb_backoff_next_ms(&s_ws_backoff, esp_random()) * 1000LL;
    }
}

/* ------------------------------------------------------------------------
 * Telemetry snapshot
 * ------------------------------------------------------------------------ */
static bool mining_now(void)
{
    return s_gs->ASIC_initalized && !s_gs->SYSTEM_MODULE.mining_paused;
}

static void track_counters(void)
{
    int64_t t = now_us();
    if (mining_now()) {
        if (s_mining_since_us == 0) s_mining_since_us = t;
    } else {
        s_mining_since_us = 0;
    }
    uint64_t acc = s_gs->SYSTEM_MODULE.shares_accepted;
    if (acc != s_last_accepted) {
        s_last_accepted = acc;
        s_last_accepted_us = t;
    }
}

static bool temp_sensor_fault(void)
{
    float t = s_gs->POWER_MANAGEMENT_MODULE.chip_temp_avg;
    return s_gs->ASIC_initalized && (!(t > 0.0f) || t >= 127.0f);
}

static void publish_ws_status(void)
{
    if (!s_ws_connected) {
        return;
    }
    bitair_snapshot_t snap;
    bitair_get_snapshot(&snap);
    char fan[24], wm[24];
    app_fan_mode(fan, sizeof(fan));
    current_work_mode(wm, sizeof(wm));
    float watts = s_gs->POWER_MANAGEMENT_MODULE.power;
    uint32_t mhs = hb_mhs_from_ghs(s_gs->SYSTEM_MODULE.current_hashrate);

    char *m = hb_build_ws_air_msg(s_id.uuid, snap.air_ok ? snap.tvoc_raw : 0, snap.air_ok ? snap.co2_ppm : 0,
                                  snap.air_ok ? snap.ch2o_raw / 1000.0f : 0.0f);
    if (m != NULL) { ws_send_text(m, "air"); free(m); }
    m = hb_build_ws_miner_msg(s_id.uuid, watts, mhs);
    if (m != NULL) { ws_send_text(m, "miner"); free(m); }
    m = hb_build_ws_power_msg(s_id.uuid, wm, fan, app_power_pin());
    if (m != NULL) { ws_send_text(m, "power"); free(m); }
}

/* ------------------------------------------------------------------------
 * REST (HTTP Basic uuid:worker_id, CA bundle; no redirects)
 * ------------------------------------------------------------------------ */
typedef struct {
    char *buf;
    size_t len;
} http_body_t;

static esp_err_t http_evt(esp_http_client_event_t *e)
{
    http_body_t *b = e->user_data;
    if (e->event_id == HTTP_EVENT_ON_DATA && b != NULL && b->buf != NULL && e->data_len > 0) {
        size_t n = (size_t)e->data_len;
        if (n > HTTP_BODY_MAX - 1 - b->len) {
            n = HTTP_BODY_MAX - 1 - b->len;
        }
        memcpy(b->buf + b->len, e->data, n);
        b->len += n;
        b->buf[b->len] = '\0';
    }
    return ESP_OK;
}

/* Returns the HTTP status or -1. resp->buf holds up to 1 KiB of the body. */
static int http_post(const char *url, const char *content_type, const char *body, http_body_t *resp)
{
    if (!hb_url_allowed(&s_ep, url)) {
        set_error("blocked request to a URL outside the allowlist");
        return -1;
    }
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .auth_type = HTTP_AUTH_TYPE_BASIC,
        .username = s_id.uuid,
        .password = s_id.worker_id,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = http_evt,
        .user_data = resp,
        .disable_auto_redirect = true,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (c == NULL) {
        return -1;
    }
    int status = -1;
    if (esp_http_client_set_header(c, "Content-Type", content_type) == ESP_OK &&
        esp_http_client_set_post_field(c, body, (int)strlen(body)) == ESP_OK) {
        esp_err_t err = esp_http_client_perform(c);
        if (err == ESP_OK) {
            status = esp_http_client_get_status_code(c);
        } else {
            set_error("HTTP request failed: %s", esp_err_to_name(err));
        }
    }
    esp_http_client_cleanup(c);
    return status;
}

static bool json_str_eq(const cJSON *o, const char *key, const char *value)
{
    const cJSON *i = cJSON_GetObjectItem(o, key);
    return cJSON_IsString(i) && i->valuestring != NULL && strcmp(i->valuestring, value) == 0;
}

static bool json_num_eq(const cJSON *o, const char *key, int value)
{
    const cJSON *i = cJSON_GetObjectItem(o, key);
    return cJSON_IsNumber(i) && i->valueint == value;
}

static void pool_try_finish(void);

/* nvs_config setters are queued: waits until the settings cache has the pool. */
static bool pool_saved(uint16_t idx, const char *js)
{
    for (int i = 0; i < 50; i++) {
        char *cur = nvs_config_get_string_indexed(NVS_CONFIG_POOL, idx);
        bool same = cur != NULL && strcmp(cur, js) == 0;
        free(cur);
        if (same) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return false;
}

/* No task mines on the primary pool: no pool answers, or the fallback runs. The
 * coordinator still probes the primary, with a copy of its strings. */
static bool primary_unused(void)
{
    const SystemModule *sys = &s_gs->SYSTEM_MODULE;
    return sys->pools_unavailable || (sys->is_using_fallback && sys->primary_pool_index != sys->secondary_pool_index);
}

static void pool_finish(const char *state, bool restart_required);

/* Nothing has to stop while the primary is unused: the next probe takes the new
 * pool. Not with an SV2 primary, the coordinator keeps its protocol until a
 * restart. False too when the coordinator went back to the primary meanwhile:
 * its task may have read the old strings. */
static bool pool_load_unused(void)
{
    if (!primary_unused() || !protocol_coordinator_primary_is_v1()) {
        return false;
    }
    SYSTEM_load_pool_from_nvs(s_gs, s_gs->SYSTEM_MODULE.primary_pool_index);
    if (!primary_unused()) {
        return false;
    }
    pool_finish("applied, used when the primary pool answers", false);
    ESP_LOGI(TAG, "pool from the Heatbit app loaded for the next probe of the primary pool");
    return true;
}

/* Applies the app's pool to the primary AxeOS pool (pool_config_apply). */
static void apply_app_pool(const hb_pool_config_t *p)
{
    char url[sizeof(s_st.app_pool_url)];
    if (p->has_pool) {
        snprintf(url, sizeof(url), "%s://%s:%u", p->tls ? "stratum+ssl" : "stratum+tcp", p->host, p->port);
    } else {
        url[0] = '\0';
    }
    st_lock();
    snprintf(s_st.app_pool_url, sizeof(s_st.app_pool_url), "%s", url);
    snprintf(s_st.app_pool_user, sizeof(s_st.app_pool_user), "%s", p->has_worker ? p->worker : "");
    s_st.app_psu_limit = p->has_power_limit ? p->power_limit_w : -1;
    st_unlock();
    if (p->has_power_limit) {
        ESP_LOGD(TAG, "app psu_power_limit=%u W (ignored: AxeOS keeps its own power settings)", p->power_limit_w);
    }

    if (!nvs_config_get_bool(NVS_CONFIG_HEATBIT_POOL_SYNC) || !p->has_pool || !p->has_worker) {
        return;
    }
    if (s_pool_state != POOL_IDLE) {
        return;   /* a switch is already in progress */
    }

    uint16_t idx = s_gs->SYSTEM_MODULE.primary_pool_index;
    char *old_json = nvs_config_get_string_indexed(NVS_CONFIG_POOL, idx);
    cJSON *o = (old_json != NULL && old_json[0] != '\0') ? cJSON_Parse(old_json) : NULL;
    free(old_json);
    if (o == NULL) {
        o = cJSON_CreateObject();
        if (o == NULL) return;
    }
    const cJSON *old_pass = cJSON_GetObjectItem(o, "stratumPassword");
    const char *pass = p->has_password ? p->password
                       : (cJSON_IsString(old_pass) && old_pass->valuestring ? old_pass->valuestring : "x");
    if (pass[0] == '\0') pass = "x";

    if (json_str_eq(o, "stratumURL", p->host) && json_num_eq(o, "stratumPort", p->port) &&
        json_str_eq(o, "stratumUser", p->worker) && json_str_eq(o, "stratumPassword", pass) &&
        json_num_eq(o, "stratumTLS", p->tls) &&
        (cJSON_GetObjectItem(o, "stratumProtocol") == NULL || json_str_eq(o, "stratumProtocol", STRATUM_V1))) {
        cJSON_Delete(o);
        if (s_st.restart_required) {
            pool_load_unused();   /* saved earlier, and the old pool failed since */
        }
        return;   /* unchanged */
    }

    char *pass_copy = strdup(pass);
    if (pass_copy == NULL) {
        cJSON_Delete(o);
        return;
    }
    cJSON_DeleteItemFromObject(o, "stratumProtocol");
    cJSON_DeleteItemFromObject(o, "stratumURL");
    cJSON_DeleteItemFromObject(o, "stratumPort");
    cJSON_DeleteItemFromObject(o, "stratumUser");
    cJSON_DeleteItemFromObject(o, "stratumPassword");
    cJSON_DeleteItemFromObject(o, "stratumTLS");
    cJSON_AddStringToObject(o, "stratumProtocol", STRATUM_V1);
    cJSON_AddStringToObject(o, "stratumURL", p->host);
    cJSON_AddNumberToObject(o, "stratumPort", p->port);
    cJSON_AddStringToObject(o, "stratumUser", p->worker);
    cJSON_AddStringToObject(o, "stratumPassword", pass_copy);
    cJSON_AddNumberToObject(o, "stratumTLS", p->tls);
    if (cJSON_GetObjectItem(o, "stratumCert") == NULL) cJSON_AddStringToObject(o, "stratumCert", "");
    if (cJSON_GetObjectItem(o, "stratumDecodeCoinbase") == NULL) cJSON_AddBoolToObject(o, "stratumDecodeCoinbase", true);
    if (cJSON_GetObjectItem(o, "stratumSuggestedDifficulty") == NULL) cJSON_AddNumberToObject(o, "stratumSuggestedDifficulty", 0);
    if (cJSON_GetObjectItem(o, "stratumExtranonceSubscribe") == NULL) cJSON_AddBoolToObject(o, "stratumExtranonceSubscribe", false);
    memset(pass_copy, 0, strlen(pass_copy));
    free(pass_copy);
    char *js = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (js == NULL) {
        return;
    }
    nvs_config_set_string_indexed(NVS_CONFIG_POOL, idx, js);
    bool saved = pool_saved(idx, js);
    memset(js, 0, strlen(js));
    free(js);
    ESP_LOGW(TAG, "primary pool %u set from the Heatbit app: %s (user %s)", idx, url, p->worker);

    /* Live switch: stop mining through the pause path so the stratum task
     * drops the connection and stops using the pool strings, reload, resume. */
    if (saved && pool_load_unused()) {
        return;
    }
    bool sv2 = s_gs->stratum_protocol != STRATUM_PROTOCOL_V1;
    if (sv2 || !saved || primary_unused()) {
        st_lock();
        s_st.restart_required = true;
        snprintf(s_st.pool_state, sizeof(s_st.pool_state), "saved, restart to apply%s", sv2 ? " (SV2 active)" : "");
        st_unlock();
        return;
    }
    if (!s_gs->SYSTEM_MODULE.mining_paused) {
        s_gs->SYSTEM_MODULE.mining_paused = true;
        s_pool_paused = true;
    }
    s_pool_state = POOL_WAIT_STOP;
    s_pool_deadline_us = now_us() + POOL_STOP_TIMEOUT_US;
    st_lock();
    snprintf(s_st.pool_state, sizeof(s_st.pool_state), "switching");
    st_unlock();
    pool_try_finish();
}

/* The switch hands its pause to the link, and the power state is evaluated
 * again: it may have changed while the switch was running. */
static void pool_finish(const char *state, bool restart_required)
{
    s_pool_state = POOL_IDLE;
    if (s_pool_paused) {
        s_we_paused = true;
    }
    s_pool_paused = false;
    st_lock();
    s_st.restart_required = restart_required;   /* a live load reads the whole saved pool */
    snprintf(s_st.pool_state, sizeof(s_st.pool_state), "%s", state);
    st_unlock();
    apply_power_state(false);
}

static void pool_try_finish(void)
{
    if (s_pool_state != POOL_WAIT_STOP || pool_load_unused()) {
        return;
    }
    if (!s_gs->SYSTEM_MODULE.mining_paused) {
        /* Leaving purifier Off or POST resume ended the pause: the switch
         * still needs one. pool_finish releases it. */
        s_gs->SYSTEM_MODULE.mining_paused = true;
        s_pool_paused = true;
    }
    /* stratum_idle: transport is also NULL while the task resolves the old
     * pool's name, and it would go on with the old strings. */
    bool stopped = !s_gs->ASIC_initalized && s_gs->transport == NULL && s_gs->stratum_idle &&
                   !primary_unused();
    if (stopped) {
        SYSTEM_load_pool_from_nvs(s_gs, s_gs->SYSTEM_MODULE.primary_pool_index);
        pool_finish("applied live", false);
        ESP_LOGI(TAG, "pool from the Heatbit app applied without restart");
    } else if (now_us() > s_pool_deadline_us) {
        pool_finish("saved, restart to apply", true);
        ESP_LOGW(TAG, "stratum did not stop in time: pool saved, restart to apply");
    }
}

static void rest_cycle(void)
{
    http_body_t resp = {.buf = heap_caps_malloc(HTTP_BODY_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT), .len = 0};
    if (resp.buf == NULL) {
        return;
    }
    resp.buf[0] = '\0';
    char url[256];

    /* 1. config-info: form miner_id=<uuid> (fetch_pool_config_from_backend) */
    char form[64];
    snprintf(form, sizeof(form), "miner_id=%s", s_id.uuid);
    snprintf(url, sizeof(url), "%s%s", s_ep.api_url, s_ep.pool_config_path);
    int st = http_post(url, "application/x-www-form-urlencoded", form, &resp);
    st_lock();
    s_st.config_http = st;
    st_unlock();
    /* The body carries the pool password: log its size only. */
    ESP_LOGI(TAG, "config-info: HTTP %d, %u bytes", st, (unsigned)resp.len);
    if (st == 200 && resp.len > 0) {
        hb_pool_config_t pool;
        if (hb_pool_config_parse(resp.buf, &pool) == HB_OK) {
            apply_app_pool(&pool);
        } else {
            set_error("config-info: unexpected response");
        }
        memset(&pool, 0, sizeof(pool));
    } else if (st == 401 || st == 403) {
        set_error("config-info rejected (HTTP %d): check identity/auth", st);
    }
    memset(resp.buf, 0, HTTP_BODY_MAX);
    resp.len = 0;

    /* 2. update-info: JSON metrics + security block (send_metrics_to_backend) */
    bitair_snapshot_t snap;
    bitair_get_snapshot(&snap);
    char fan[24], wm[24], ver[40];
    app_fan_mode(fan, sizeof(fan));
    current_work_mode(wm, sizeof(wm));
    if (!s_security_ready) {
        read_security_info();
    }
    hb_metrics_t m = {
        .miner_id = s_id.uuid,
        .ssid = s_gs->SYSTEM_MODULE.ssid,
        .mhs_5s = hb_mhs_from_ghs(s_gs->SYSTEM_MODULE.current_hashrate),
        .fan_mode = fan,
        .work_mode = wm,
        .power_pin = app_power_pin(),
        .firmware_version = reported_version(ver, sizeof(ver)),
        .voc = snap.air_ok ? snap.tvoc_raw : 0,
        .gas = snap.air_ok ? snap.ch2o_raw / 1000.0f : 0,
        .co2 = snap.air_ok ? snap.co2_ppm : 0,
        .miner_consumption = s_gs->POWER_MANAGEMENT_MODULE.power,
        .temp_sensor_fault = temp_sensor_fault(),
        .security = &s_security,
    };
    char *body = hb_build_metrics(&m);
    if (body != NULL) {
        snprintf(url, sizeof(url), "%s%s", s_ep.api_url, s_ep.metrics_path);
        st = http_post(url, "application/json", body, &resp);
        free(body);
        int code = hb_response_code(resp.buf);
        st_lock();
        s_st.update_http = st;
        if (st >= 200 && st < 400) s_st.last_sync_us = now_us();
        st_unlock();
        ESP_LOGI(TAG, "update-info: HTTP %d", st);
        if (code == 40502) {
            /* Stock re-registers through a device-create endpoint here. Not
             * implemented (needs a key embedded in the stock image). */
            set_error("backend: device not registered (code 40502)");
        } else if (st >= 400) {
            set_error("update-info HTTP %d (code %d)", st, code);
        }
    }
    free(resp.buf);
}

/* ------------------------------------------------------------------------
 * MQTT (plain TCP, user = UUID, password = worker_id, like stock 0.0.38)
 * ------------------------------------------------------------------------ */
#ifdef CONFIG_HEATBIT_CLOUD_MQTT
static void mqtt_evt(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    esp_mqtt_event_handle_t e = data;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        s_mqtt_connected = true;
        ESP_LOGI(TAG, "MQTT connected");
        esp_mqtt_client_subscribe_single(e->client, s_topic_commands, 1);
        break;
    case MQTT_EVENT_DISCONNECTED:
        if (s_mqtt_connected) ESP_LOGW(TAG, "MQTT disconnected");
        s_mqtt_connected = false;
        break;
    case MQTT_EVENT_DATA:
        if (e->data_len == 4 && memcmp(e->data, "ping", 4) == 0 && s_mqtt_connected) {
            esp_mqtt_client_publish(e->client, s_topic_telemetry, "{\"type\":\"pong\"}", 0, 1, 0);
        } else {
            ESP_LOGD(TAG, "MQTT command ignored (%d bytes)", e->data_len);
        }
        break;
    case MQTT_EVENT_ERROR:
        ESP_LOGW(TAG, "MQTT error (type %d)", e->error_handle ? (int)e->error_handle->error_type : -1);
        break;
    default:
        break;
    }
}

static void mqtt_stop(void)
{
    if (s_mqtt != NULL) {
        esp_mqtt_client_stop(s_mqtt);
        esp_mqtt_client_destroy(s_mqtt);
        s_mqtt = NULL;
    }
    s_mqtt_connected = false;
}

static void mqtt_ensure(void)
{
    bool want = nvs_config_get_bool(NVS_CONFIG_HEATBIT_MQTT) && hb_mqtt_host_allowed(&s_ep, s_ep.mqtt_host);
    if (!want) {
        mqtt_stop();
        return;
    }
    if (s_mqtt != NULL) {
        return;
    }
    if (!hb_format_topic(s_topic_telemetry, sizeof(s_topic_telemetry), s_ep.telemetry_topic, s_id.uuid) ||
        !hb_format_topic(s_topic_commands, sizeof(s_topic_commands), s_ep.commands_topic, s_id.uuid)) {
        return;
    }
    esp_mqtt_client_config_t cfg = {
        .broker.address.hostname = s_ep.mqtt_host,
        .broker.address.port = s_ep.mqtt_port,
        .broker.address.transport = MQTT_TRANSPORT_OVER_TCP,
        .credentials.client_id = s_id.uuid,
        .credentials.username = s_id.uuid,
        .credentials.authentication.password = s_id.worker_id,
        .session.keepalive = 60,
        .network.timeout_ms = 10000,
        .network.reconnect_timeout_ms = 15000,
        .task.stack_size = 4096,
    };
    s_mqtt = esp_mqtt_client_init(&cfg);
    if (s_mqtt == NULL) {
        return;
    }
    esp_mqtt_client_register_event(s_mqtt, ESP_EVENT_ANY_ID, mqtt_evt, NULL);
    if (esp_mqtt_client_start(s_mqtt) != ESP_OK) {
        mqtt_stop();
    }
}

static void mqtt_publish_telemetry(void)
{
    if (s_mqtt == NULL || !s_mqtt_connected) {
        return;
    }
    bitair_snapshot_t snap;
    bitair_get_snapshot(&snap);
    char fan[24], wm[24], ver[40];
    app_fan_mode(fan, sizeof(fan));
    current_work_mode(wm, sizeof(wm));
    int8_t rssi = -127;
    get_wifi_current_rssi(&rssi);
    PowerManagementModule *pm = &s_gs->POWER_MANAGEMENT_MODULE;
    SystemModule *sys = &s_gs->SYSTEM_MODULE;
    float ghs = sys->current_hashrate;
    int64_t t = now_us();
    time_t wall = time(NULL);
    hb_telemetry_t tel = {
        .uptime_s = (uint64_t)(t / 1000000LL),
        .power_pin = app_power_pin(),
        .work_mode = wm,
        .fan_mode = fan,
        .pwm_in = snap.input_duty > 0 ? snap.input_duty : 0,
        .pwm_fan = pm->fan_perc,
        .rssi = rssi,
        .mining = mining_now(),
        .mining_uptime_s = s_mining_since_us ? (uint64_t)((t - s_mining_since_us) / 1000000LL) : 0,
        .mhs_5s = hb_mhs_from_ghs(ghs),
        .asic_efficiency = (ghs > 0 && pm->power > 0) ? pm->power / (ghs / 1000.0f) : 0,
        .asic_frequency = pm->frequency_value,
        .vcore_mv = pm->core_voltage,
        .iout_ma = pm->current,
        .power_total_w = pm->power,
        .temp_chip = pm->chip_temp_avg,
        .temp_vr = pm->vr_temp,
        .shares_submitted = sys->shares_accepted + sys->shares_rejected,
        .shares_accepted = sys->shares_accepted,
        .shares_rejected = sys->shares_rejected,
        .last_share_submitted_s = s_last_accepted_us ? (uint64_t)((t - s_last_accepted_us) / 1000000LL) : 0,
        .last_share_accepted_s = s_last_accepted_us ? (uint64_t)((t - s_last_accepted_us) / 1000000LL) : 0,
        .stratum_connected = mining_now() && s_gs->transport != NULL,
        .pool_difficulty = s_gs->pool_difficulty,
        .timestamp = wall > 1735689600 ? (int64_t)wall : 0,
        .app_version = reported_version(ver, sizeof(ver)),
        .websocket_connected = s_ws_connected,
        .wifi_ssid = sys->ssid,
        .local_ip = sys->ip_addr_str,
        .sensor_temp = snap.room_temp > -1.0f ? snap.room_temp : 0,
        .sensor_humidity = snap.room_rh >= 0.0f ? snap.room_rh : 0,
        .air_sensor_available = snap.air_ok,
        .air_sensor_tvoc = snap.air_ok ? snap.tvoc_raw : 0,
        .air_sensor_co2 = snap.air_ok ? snap.co2_ppm : 0,
    };
    char *payload = hb_build_telemetry(&tel);
    if (payload != NULL) {
        esp_mqtt_client_publish(s_mqtt, s_topic_telemetry, payload, 0, 1, 0);
        free(payload);
    }
}
#else
static void mqtt_stop(void) {}
static void mqtt_ensure(void) {}
static void mqtt_publish_telemetry(void) {}
#endif

/* ------------------------------------------------------------------------
 * Task
 * ------------------------------------------------------------------------ */
static void teardown_network(void)
{
    ws_close();
    mqtt_stop();
}

static void heatbit_cloud_task(void *arg)
{
    (void)arg;
    bool link_was_on = false;
    int64_t next_status = 0, next_rest = 0, next_mqtt = 0, next_reload = 0;

    /* A failed boot scan is retried a few times, a minute apart. */
    int detect_retries = detect_at_boot() ? 3 : 0;
    int64_t next_detect = now_us() + DETECT_RETRY_US;

    for (;;) {
        if (s_detect_request) {
            s_detect_request = false;
            detect_retries = 0;
            detect_run(true);
            next_reload = 0;   /* reconnect below if the values changed */
        } else if (detect_retries > 0 && now_us() >= next_detect) {
            detect_retries = detect_at_boot() ? detect_retries - 1 : 0;
            next_detect = now_us() + DETECT_RETRY_US;
            next_reload = 0;
        }
        track_counters();
        sync_local_power(link_was_on);
        s_link_active = link_was_on;
        pool_try_finish();   /* here, so a switch also ends with the link off or no Wi-Fi */
        if (now_us() >= next_reload) {
            next_reload = now_us() + ENDPOINT_RELOAD_US;
            if (endpoints_reload() && link_was_on) {
                /* New endpoints: drop the old connections, reconnect right away. */
                ESP_LOGI(TAG, "endpoint settings changed, reconnecting");
                teardown_network();
                s_ws_next_attempt_us = 0;
                next_status = next_rest = next_mqtt = 0;
                hb_backoff_reset(&s_ws_backoff);
            }
        }
        bool link = nvs_config_get_bool(NVS_CONFIG_HEATBIT_LINK);
        if (!link) {
            if (link_was_on) {
                teardown_network();
                release_pause();
                link_was_on = false;
            }
            set_status("disabled");
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        if (!hb_endpoints_configured(&s_ep)) {
            teardown_network();
            if (link_was_on) {
                release_pause();   /* no app connection: same as link off */
                link_was_on = false;
            }
            set_status("not configured (no endpoints found in the stock firmware, set them in Settings)");
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }
        if (!s_have_id) {
            set_status("no Heatbit identity in NVS");
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }
        if (!link_was_on) {
            link_was_on = true;
            s_link_active = true;
            apply_power_state(false);   /* restore the app's on/off and work mode */
            next_status = next_rest = next_mqtt = 0;
            s_ws_next_attempt_us = 0;
            hb_backoff_reset(&s_ws_backoff);
        }
        if (!wifi_is_connected()) {
            teardown_network();
            set_status("waiting for Wi-Fi");
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        mqtt_ensure();

        int64_t t = now_us();
        if (!s_ws_connected && t >= s_ws_next_attempt_us) {
            set_status("connecting");
            if (ws_connect() == ESP_OK) {
                next_status = 0;   /* publish the full state right after connecting */
            } else {
                s_ws_next_attempt_us = now_us() + hb_backoff_next_ms(&s_ws_backoff, esp_random()) * 1000LL;
            }
        }
        set_status(s_ws_connected ? "connected" : "reconnecting");

        if (s_ws_connected) {
            ws_poll(500);
            ws_keepalive();
        } else {
            vTaskDelay(pdMS_TO_TICKS(500));
        }

        t = now_us();
        if (s_ws_connected && t >= next_status) {
            publish_ws_status();
            next_status = t + WS_STATUS_PERIOD_US;
        }
        if (t >= next_rest) {
            next_rest = t + REST_PERIOD_US;
            rest_cycle();
        }
        if (t >= next_mqtt) {
            next_mqtt = t + MQTT_PERIOD_US;
            mqtt_publish_telemetry();
        }
    }
}

esp_err_t heatbit_cloud_start(GlobalState *GLOBAL_STATE)
{
    s_gs = GLOBAL_STATE;
    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutex();
        if (s_lock == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    snprintf(s_st.status, sizeof(s_st.status), "disabled");
    s_st.config_http = 0;
    s_st.update_http = 0;
    s_st.app_psu_limit = -1;
    if (!GLOBAL_STATE->DEVICE_CONFIG.bitair) {
        snprintf(s_st.status, sizeof(s_st.status), "not a Bitair");
        return ESP_OK;
    }
    s_power = nvs_config_get_bool(NVS_CONFIG_HEATBIT_POWER);
    char *wm = nvs_config_get_string(NVS_CONFIG_HEATBIT_WORK_MODE);
    snprintf(s_work_mode, sizeof(s_work_mode), "%s", (wm != NULL && strcmp(wm, "air_purifier") == 0) ? "air_purifier" : "heater");
    free(wm);
    s_have_id = load_identity(&s_id);
    endpoints_reload();
    ESP_LOGI(TAG, "Heatbit app link: identity %s, endpoints %s, link %s",
             s_have_id ? "found" : "missing", s_ep_configured ? "configured" : "not configured",
             nvs_config_get_bool(NVS_CONFIG_HEATBIT_LINK) ? "on" : "off");
    if (xTaskCreate(heatbit_cloud_task, "heatbit_cloud", TASK_STACK, NULL, 3, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s_task_running = true;
    return ESP_OK;
}

void heatbit_cloud_add_json(cJSON *root)
{
    if (root == NULL || s_lock == NULL) {
        return;
    }
    cJSON_AddNumberToObject(root, "heatbitLink", nvs_config_get_bool(NVS_CONFIG_HEATBIT_LINK) ? 1 : 0);
    cJSON_AddNumberToObject(root, "heatbitPoolSync", nvs_config_get_bool(NVS_CONFIG_HEATBIT_POOL_SYNC) ? 1 : 0);
    cJSON_AddNumberToObject(root, "heatbitMqtt", nvs_config_get_bool(NVS_CONFIG_HEATBIT_MQTT) ? 1 : 0);
    char *v = nvs_config_get_string(NVS_CONFIG_HEATBIT_REPORTED_VERSION);
    cJSON_AddStringToObject(root, "heatbitReportedVersion", v != NULL ? v : "");
    free(v);
    char wm[24];
    current_work_mode(wm, sizeof(wm));
    cJSON_AddStringToObject(root, "heatbitWorkMode", wm);
    cJSON_AddNumberToObject(root, "heatbitPower", app_power_on() ? 1 : 0);
    cJSON_AddNumberToObject(root, "heatbitIdentity", s_have_id ? 1 : 0);
    cJSON_AddNumberToObject(root, "heatbitConfigured", s_ep_configured ? 1 : 0);
    cJSON_AddNumberToObject(root, "heatbitMqttConfigured", s_ep_mqtt_configured ? 1 : 0);
    cJSON_AddNumberToObject(root, "heatbitConnected", s_ws_connected ? 1 : 0);
    cJSON_AddNumberToObject(root, "heatbitMqttConnected", s_mqtt_connected ? 1 : 0);

    int64_t t = now_us();
    st_lock();
    cJSON_AddStringToObject(root, "heatbitStatus", s_st.status);
    cJSON_AddStringToObject(root, "heatbitLastError", s_st.last_error);
    cJSON_AddNumberToObject(root, "heatbitLastErrorAgeS",
                            s_st.last_error[0] && s_st.last_error_us ? (double)((t - s_st.last_error_us) / 1000000LL) : -1);
    cJSON_AddStringToObject(root, "heatbitLastCommand", s_st.last_command);
    cJSON_AddNumberToObject(root, "heatbitLastCommandAgeS", s_st.last_command_us ? (double)((t - s_st.last_command_us) / 1000000LL) : -1);
    cJSON_AddNumberToObject(root, "heatbitLastSyncAgeS", s_st.last_sync_us ? (double)((t - s_st.last_sync_us) / 1000000LL) : -1);
    cJSON_AddNumberToObject(root, "heatbitConfigInfoHttp", s_st.config_http);
    cJSON_AddNumberToObject(root, "heatbitUpdateInfoHttp", s_st.update_http);
    cJSON_AddStringToObject(root, "heatbitAppPoolUrl", s_st.app_pool_url);
    cJSON_AddStringToObject(root, "heatbitAppPoolUser", s_st.app_pool_user);
    cJSON_AddNumberToObject(root, "heatbitAppPsuPowerLimit", s_st.app_psu_limit);
    cJSON_AddStringToObject(root, "heatbitPoolState", s_st.pool_state);
    cJSON_AddNumberToObject(root, "heatbitRestartRequired", s_st.restart_required ? 1 : 0);
    st_unlock();
}

/* ------------------------------------------------------------------------
 * Settings API helpers
 * ------------------------------------------------------------------------ */
typedef struct {
    NvsConfigKey key;
    const char *rest;
    hb_endpoint_field_t field;
} hb_setting_desc_t;

static const hb_setting_desc_t ENDPOINT_SETTINGS[] = {
    {NVS_CONFIG_HEATBIT_API_URL, "heatbitApiUrl", HB_FIELD_API_URL},
    {NVS_CONFIG_HEATBIT_METRICS_PATH, "heatbitMetricsPath", HB_FIELD_METRICS_PATH},
    {NVS_CONFIG_HEATBIT_POOL_CONFIG_PATH, "heatbitPoolConfigPath", HB_FIELD_POOL_CONFIG_PATH},
    {NVS_CONFIG_HEATBIT_WS_URL, "heatbitWsUrl", HB_FIELD_WS_URL},
    {NVS_CONFIG_HEATBIT_MQTT_HOST, "heatbitMqttHost", HB_FIELD_MQTT_HOST},
    {NVS_CONFIG_HEATBIT_TELEMETRY_TOPIC, "heatbitMqttTelemetryTopic", HB_FIELD_TOPIC},
    {NVS_CONFIG_HEATBIT_COMMANDS_TOPIC, "heatbitMqttCommandsTopic", HB_FIELD_TOPIC},
};

bool heatbit_cloud_validate_patch(const cJSON *root)
{
    bool ok = true;
    const cJSON *v = cJSON_GetObjectItem(root, "heatbitReportedVersion");
    if (cJSON_IsString(v) && !heatbit_cloud_reported_version_valid(v->valuestring)) {
        ESP_LOGW(TAG, "Invalid heatbitReportedVersion");
        ok = false;
    }

    /* Each endpoint value must be well formed (empty = unset). */
    hb_endpoint_store_t merged;
    read_endpoint_settings(&merged);
    char *dst[] = {merged.api_url, merged.metrics_path, merged.pool_config_path, merged.ws_url,
                   merged.mqtt_host, merged.telemetry_topic, merged.commands_topic};
    size_t dst_len[] = {sizeof(merged.api_url), sizeof(merged.metrics_path), sizeof(merged.pool_config_path),
                        sizeof(merged.ws_url), sizeof(merged.mqtt_host), sizeof(merged.telemetry_topic),
                        sizeof(merged.commands_topic)};
    const bool pob = power_on_boot();
    const int64_t up = esp_timer_get_time();
    for (size_t i = 0; i < sizeof(ENDPOINT_SETTINGS) / sizeof(ENDPOINT_SETTINGS[0]); i++) {
        const cJSON *item = cJSON_GetObjectItem(root, ENDPOINT_SETTINGS[i].rest);
        if (item == NULL) {
            continue;
        }
        if (!cJSON_IsString(item) || !hb_endpoint_value_valid(ENDPOINT_SETTINGS[i].field, item->valuestring)) {
            ESP_LOGW(TAG, "Invalid %s (format, scheme, or an OTA-like address)", ENDPOINT_SETTINGS[i].rest);
            ok = false;
            continue;
        }
        hb_ep_change_t ch = hb_endpoint_change_allowed(pob, up, dst[i], item->valuestring);
        if (ch != HB_EP_CHANGE_OK) {
            ESP_LOGW(TAG, "%s refused: endpoints can only change within 10 min after plugging the unit in",
                     ENDPOINT_SETTINGS[i].rest);
            ok = false;
            continue;
        }
        snprintf(dst[i], dst_len[i], "%s", item->valuestring);
    }
    const cJSON *port = cJSON_GetObjectItem(root, "heatbitMqttPort");
    if (cJSON_IsNumber(port)) {
        char cur[8], req[8];
        snprintf(cur, sizeof(cur), "%u", (unsigned)merged.mqtt_port);
        snprintf(req, sizeof(req), "%u", (unsigned)(uint16_t)port->valueint);
        /* Port 0 = unset, like an empty string. */
        hb_ep_change_t ch = hb_endpoint_change_allowed(pob, up, cur, (uint16_t)port->valueint == 0 ? "" : req);
        if (ch != HB_EP_CHANGE_OK) {
            ESP_LOGW(TAG, "heatbitMqttPort refused");
            ok = false;
        } else {
            merged.mqtt_port = (uint16_t)port->valueint;
        }
    }

    /* The link can only be turned on once the endpoints are complete. */
    const cJSON *link = cJSON_GetObjectItem(root, "heatbitLink");
    if (link != NULL && (cJSON_IsTrue(link) || (cJSON_IsNumber(link) && link->valueint != 0))) {
        hb_endpoints_t e;
        bind_endpoints(&e, &merged);
        if (!hb_endpoints_configured(&e)) {
            ESP_LOGW(TAG, "heatbitLink refused: set the Heatbit endpoints first");
            ok = false;
        }
    }
    memset(&merged, 0, sizeof(merged));
    return ok;
}

void heatbit_cloud_add_endpoints_json(cJSON *root)
{
    if (root == NULL) {
        return;
    }
    hb_endpoint_store_t s;
    read_endpoint_settings(&s);
    cJSON_AddStringToObject(root, "heatbitApiUrl", s.api_url);
    cJSON_AddStringToObject(root, "heatbitMetricsPath", s.metrics_path);
    cJSON_AddStringToObject(root, "heatbitPoolConfigPath", s.pool_config_path);
    cJSON_AddStringToObject(root, "heatbitWsUrl", s.ws_url);
    cJSON_AddStringToObject(root, "heatbitMqttHost", s.mqtt_host);
    cJSON_AddNumberToObject(root, "heatbitMqttPort", s.mqtt_port);
    cJSON_AddStringToObject(root, "heatbitMqttTelemetryTopic", s.telemetry_topic);
    cJSON_AddStringToObject(root, "heatbitMqttCommandsTopic", s.commands_topic);
    hb_endpoints_t e;
    bind_endpoints(&e, &s);
    cJSON_AddNumberToObject(root, "heatbitConfigured", hb_endpoints_configured(&e) ? 1 : 0);
    cJSON_AddNumberToObject(root, "heatbitMqttConfigured", hb_mqtt_configured(&e) ? 1 : 0);
    cJSON_AddNumberToObject(root, "heatbitEndpointsEditableS",
                            hb_endpoint_edit_window_left_s(power_on_boot(), esp_timer_get_time()));
    memset(&s, 0, sizeof(s));
    if (s_lock != NULL) {
        st_lock();
        cJSON_AddStringToObject(root, "heatbitDetectState", s_detect_state);
        cJSON_AddStringToObject(root, "heatbitDetectSource", s_detect_source);
        cJSON_AddNumberToObject(root, "heatbitDetectFields", s_detect_fields);
        st_unlock();
    }
}

#endif /* CONFIG_HEATBIT_CLOUD */
