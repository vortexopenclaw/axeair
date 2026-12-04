// Firmware updates on Bitair boards. See bitair_ota.h and docs/updates.md.
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_image_format.h"
#include "esp_app_desc.h"
#include "esp_wifi.h"
#include "esp_attr.h"
#include "nvs.h"
#include "psa/crypto.h"

#include "global_state.h"
#include "http_server.h"
#include "nvs_config.h"
#include "system.h"
#include "connect.h"
#include "bitair_ota.h"
#include "bitair_ota_logic.h"
#include "bitair_lock.h"
#include "bitair_project.h"

static const char *TAG = "bitair_ota";

#define TRIAL_NS  "bitair_ota"
#define TRIAL_KEY "trial"
#define RX_BUF_LEN 4096
#define HEAD_LEN   512

// ---------------------------------------------------------------------------
// Slot inspection
// ---------------------------------------------------------------------------
typedef struct {
    const esp_partition_t *part;
    bool has_app;
    bool verified;
    bool stock;
    bool ours;
    char version[33];
    char project[33];
} slot_t;

typedef struct {
    slot_t factory, ota0, ota1;
    const esp_partition_t *running;
    const esp_partition_t *target;
} slots_t;

// Full image verification reads the whole slot (1-2 s each). Slots only change
// through an upload here, so the results are cached per slot address and
// dropped when an upload starts writing.
#define VERIFY_CACHE_N 4
static struct {
    uint32_t addr;
    bool valid;
    bool ok;
} s_verify_cache[VERIFY_CACHE_N];
static SemaphoreHandle_t s_verify_lock;

static void verify_cache_drop(void)
{
    if (s_verify_lock == NULL) return;
    xSemaphoreTake(s_verify_lock, portMAX_DELAY);
    memset(s_verify_cache, 0, sizeof(s_verify_cache));
    xSemaphoreGive(s_verify_lock);
}

static bool verify_cached(const esp_partition_t *p)
{
    if (s_verify_lock == NULL) s_verify_lock = xSemaphoreCreateMutex();
    if (s_verify_lock != NULL) {
        xSemaphoreTake(s_verify_lock, portMAX_DELAY);
        for (int i = 0; i < VERIFY_CACHE_N; i++) {
            if (s_verify_cache[i].valid && s_verify_cache[i].addr == p->address) {
                bool ok = s_verify_cache[i].ok;
                xSemaphoreGive(s_verify_lock);
                return ok;
            }
        }
        xSemaphoreGive(s_verify_lock);
    }
    esp_partition_pos_t pos = {.offset = p->address, .size = p->size};
    esp_image_metadata_t md;
    bool ok = esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &pos, &md) == ESP_OK;
    if (s_verify_lock != NULL) {
        xSemaphoreTake(s_verify_lock, portMAX_DELAY);
        for (int i = 0; i < VERIFY_CACHE_N; i++) {
            if (!s_verify_cache[i].valid) {
                s_verify_cache[i].addr = p->address;
                s_verify_cache[i].ok = ok;
                s_verify_cache[i].valid = true;
                break;
            }
        }
        xSemaphoreGive(s_verify_lock);
    }
    return ok;
}

static void inspect(const esp_partition_t *p, slot_t *s, bool verify)
{
    memset(s, 0, sizeof(*s));
    s->part = p;
    if (p == NULL) return;
    esp_app_desc_t d;
    if (esp_ota_get_partition_description(p, &d) != ESP_OK) return;
    s->has_app = true;
    strlcpy(s->version, d.version, sizeof(s->version));
    strlcpy(s->project, d.project_name, sizeof(s->project));
    s->stock = strcmp(d.project_name, BITAIR_STOCK_PROJECT) == 0;
    s->ours = strcmp(d.project_name, BITAIR_OUR_PROJECT) == 0;
    if (verify) {
        s->verified = verify_cached(p);
    } else {
        s->verified = true;
    }
    // A stock copy only counts if the whole image verifies.
    if (!s->verified) s->stock = false;
}

static void inspect_all(slots_t *sl, bool verify)
{
    sl->running = esp_ota_get_running_partition();
    sl->target = esp_ota_get_next_update_partition(NULL);
    const esp_partition_t *f = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, NULL);
    const esp_partition_t *a = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    const esp_partition_t *b = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);
    inspect(f, &sl->factory, verify);
    inspect(a, &sl->ota0, verify && a != sl->running);
    inspect(b, &sl->ota1, verify && b != sl->running);
}

static const slot_t *slot_for(const slots_t *sl, const esp_partition_t *p)
{
    if (p == NULL) return NULL;
    if (p == sl->factory.part) return &sl->factory;
    if (p == sl->ota0.part) return &sl->ota0;
    if (p == sl->ota1.part) return &sl->ota1;
    return NULL;
}

static bitair_slot_decision_t policy_for(const slots_t *sl, bool ack)
{
    const slot_t *t = slot_for(sl, sl->target);
    bitair_slot_in_t in = {
        .target_is_ota = sl->target != NULL && sl->target->type == ESP_PARTITION_TYPE_APP &&
                         sl->target->subtype >= ESP_PARTITION_SUBTYPE_APP_OTA_MIN &&
                         sl->target->subtype < ESP_PARTITION_SUBTYPE_APP_OTA_MAX,
        .target_is_running = sl->target == sl->running,
        .target_holds_stock = t != NULL && t->stock,
        .factory_holds_stock = sl->factory.stock,
        .other_ota_holds_stock = false,
        .ack_replace_stock = ack,
    };
    const slot_t *others[2] = {&sl->ota0, &sl->ota1};
    for (int i = 0; i < 2; i++) {
        if (others[i]->part != NULL && others[i]->part != sl->target && others[i]->part != sl->running && others[i]->stock) {
            in.other_ota_holds_stock = true;
        }
    }
    return bitair_slot_policy(&in);
}

static const slot_t *stock_pick(const slots_t *sl)
{
    const slot_t *list[3] = {&sl->factory, &sl->ota0, &sl->ota1};
    bitair_slot_info_t info[3];
    for (int i = 0; i < 3; i++) {
        info[i].is_factory = i == 0;
        info[i].is_running = list[i]->part != NULL && list[i]->part == sl->running;
        info[i].holds_stock = list[i]->part != NULL && list[i]->stock;
    }
    int k = bitair_stock_pick(info, 3);
    return k >= 0 ? list[k] : NULL;
}

// Cached summary for /api/system/info
static struct {
    bool valid;
    char target[17];
    bool target_stock;
    char target_version[33];
    char stock_slot[17];
    char stock_version[33];
    char fallback_slot[17];     // stock copy that stays after an update
    char policy[32];
} s_cache;
static SemaphoreHandle_t s_cache_lock;

static void cache_from(const slots_t *sl)
{
    if (s_cache_lock == NULL) s_cache_lock = xSemaphoreCreateMutex();
    if (s_cache_lock == NULL) return;
    xSemaphoreTake(s_cache_lock, portMAX_DELAY);
    memset(&s_cache, 0, sizeof(s_cache));
    const slot_t *t = slot_for(sl, sl->target);
    if (sl->target) strlcpy(s_cache.target, sl->target->label, sizeof(s_cache.target));
    s_cache.target_stock = t && t->stock;
    if (t && t->has_app) strlcpy(s_cache.target_version, t->version, sizeof(s_cache.target_version));
    const slot_t *sp = stock_pick(sl);
    if (sp) {
        strlcpy(s_cache.stock_slot, sp->part->label, sizeof(s_cache.stock_slot));
        strlcpy(s_cache.stock_version, sp->version, sizeof(s_cache.stock_version));
    }
    // The stock copy that remains when the target is overwritten.
    const slot_t *list[3] = {&sl->factory, &sl->ota0, &sl->ota1};
    for (int i = 0; i < 3; i++) {
        if (list[i]->part && list[i]->stock && list[i]->part != sl->target && list[i]->part != sl->running) {
            strlcpy(s_cache.fallback_slot, list[i]->part->label, sizeof(s_cache.fallback_slot));
            break;
        }
    }
    strlcpy(s_cache.policy, bitair_slot_decision_name(policy_for(sl, false)), sizeof(s_cache.policy));
    s_cache.valid = true;
    xSemaphoreGive(s_cache_lock);
}

void bitair_ota_refresh_slots(void)
{
    slots_t *sl = calloc(1, sizeof(slots_t));
    if (sl == NULL) return;
    inspect_all(sl, true);
    cache_from(sl);
    ESP_LOGI(TAG, "Slots: factory %s %s, ota_0 %s %s, ota_1 %s %s, running %s, next OTA target %s (%s)",
             sl->factory.project, sl->factory.version, sl->ota0.project, sl->ota0.version, sl->ota1.project,
             sl->ota1.version, sl->running ? sl->running->label : "?", sl->target ? sl->target->label : "none",
             s_cache.policy);
    free(sl);
}

// ---------------------------------------------------------------------------
// Early-boot guard (RTC memory, see bitair_ota_logic.h)
// ---------------------------------------------------------------------------
RTC_NOINIT_ATTR static bitair_early_rec_t s_early;
static uint32_t s_early_boots;      // copy for the API

void bitair_ota_early_boot_guard(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_reset_reason_t why = esp_reset_reason();
    bool crash = why == ESP_RST_PANIC || why == ESP_RST_INT_WDT || why == ESP_RST_TASK_WDT || why == ESP_RST_WDT ||
                 why == ESP_RST_BROWNOUT;
    bitair_early_action_t act = bitair_early_on_boot(&s_early, running ? running->label : NULL, crash);
    s_early_boots = act == BITAIR_EARLY_ACT_CONTINUE ? s_early.boots : 0;
    if (act != BITAIR_EARLY_ACT_ROLLBACK) return;
    // Too many resets before the trial committed. Only boot a slot that still
    // holds a build of this firmware, otherwise keep running (never brick).
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, s_early.prev);
    esp_app_desc_t d;
    bitair_early_disarm(&s_early);
    if (p == NULL || p == running || esp_ota_get_partition_description(p, &d) != ESP_OK ||
        strcmp(d.project_name, BITAIR_OUR_PROJECT) != 0) {
        ESP_EARLY_LOGE(TAG, "Early trial: previous slot unusable, staying");
        return;
    }
    if (esp_ota_set_boot_partition(p) == ESP_OK) {
        ESP_EARLY_LOGE(TAG, "Early trial: %d resets before the update was confirmed, booting %s again",
                       BITAIR_EARLY_MAX_RESETS, p->label);
        esp_restart();
    }
}

static void early_disarm(void)
{
    bitair_early_disarm(&s_early);
    s_early_boots = 0;
}

// ---------------------------------------------------------------------------
// Trial record (own NVS namespace, written synchronously)
// ---------------------------------------------------------------------------
static bitair_trial_rec_t s_trial;
static bool s_trial_active;
static bitair_trial_rt_t s_trial_rt;
static volatile bool s_http_up;

static bool trial_load(bitair_trial_rec_t *r)
{
    memset(r, 0, sizeof(*r));
    nvs_handle_t h;
    if (nvs_open(TRIAL_NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t len = sizeof(*r);
    esp_err_t err = nvs_get_blob(h, TRIAL_KEY, r, &len);
    nvs_close(h);
    if (err != ESP_OK || len != sizeof(*r)) {
        memset(r, 0, sizeof(*r));
        return false;
    }
    r->prev[sizeof(r->prev) - 1] = '\0';
    r->next[sizeof(r->next) - 1] = '\0';
    r->version[sizeof(r->version) - 1] = '\0';
    r->reason[sizeof(r->reason) - 1] = '\0';
    return true;
}

static esp_err_t trial_save(const bitair_trial_rec_t *r)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(TRIAL_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, TRIAL_KEY, r, sizeof(*r));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) ESP_LOGE(TAG, "Saving the trial record failed: %s", esp_err_to_name(err));
    return err;
}

static bool crash_reset(void)
{
    switch (esp_reset_reason()) {
        case ESP_RST_PANIC:
        case ESP_RST_INT_WDT:
        case ESP_RST_TASK_WDT:
        case ESP_RST_WDT:
        case ESP_RST_BROWNOUT:
            return true;
        default:
            return false;
    }
}

// Boots the previous slot if it still holds a build of this firmware.
static bool boot_previous(const char *prev)
{
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, prev);
    if (p == NULL || p == esp_ota_get_running_partition()) {
        ESP_LOGE(TAG, "Trial rollback: previous slot %s not usable", prev);
        return false;
    }
    esp_app_desc_t d;
    if (esp_ota_get_partition_description(p, &d) != ESP_OK || strcmp(d.project_name, BITAIR_OUR_PROJECT) != 0) {
        ESP_LOGE(TAG, "Trial rollback: %s does not hold this firmware anymore", prev);
        return false;
    }
    esp_err_t err = esp_ota_set_boot_partition(p);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Trial rollback: selecting %s failed: %s", prev, esp_err_to_name(err));
        return false;
    }
    ESP_LOGW(TAG, "Trial rollback: next boot from %s (%s)", prev, d.version);
    return true;
}

void bitair_ota_boot_check(void)
{
    bitair_trial_rec_t r;
    if (!trial_load(&r) || r.state != BITAIR_TRIAL_PENDING) {
        // No trial running (or it ended): the early guard has nothing to do.
        early_disarm();
        s_trial = r;
        return;
    }
    const esp_partition_t *running = esp_ota_get_running_partition();
    bitair_trial_action_t act = bitair_trial_on_boot(&r, running ? running->label : "", crash_reset());
    switch (act) {
        case BITAIR_TRIAL_ACT_NONE:
            break;
        case BITAIR_TRIAL_ACT_SAVE:
            ESP_LOGW(TAG, "Update to %s did not boot (running %s); trial closed", r.version, running ? running->label : "?");
            trial_save(&r);
            break;
        case BITAIR_TRIAL_ACT_CONTINUE:
            ESP_LOGW(TAG, "Trial of %s: becomes permanent after %d min with Wi-Fi and the web server up (crash resets so far: %u)",
                     r.version, (int)(BITAIR_TRIAL_HEALTHY_HOLD_US / 60000000LL), r.crashes);
            trial_save(&r);
            s_trial_active = true;
            break;
        case BITAIR_TRIAL_ACT_ROLLBACK:
            ESP_LOGE(TAG, "Trial of %s: %u crash resets, returning to %s", r.version, r.crashes, r.prev);
            early_disarm();
            if (boot_previous(r.prev)) {
                trial_save(&r);
                vTaskDelay(pdMS_TO_TICKS(200));
                esp_restart();
            }
            // Previous slot unusable: keep running this one.
            r.state = BITAIR_TRIAL_COMMITTED;
            strlcpy(r.reason, "no-previous", sizeof(r.reason));
            trial_save(&r);
            break;
    }
    s_trial = r;
}

void bitair_ota_set_http_up(void)
{
    s_http_up = true;
}

void bitair_ota_trial_poll(void)
{
    if (!s_trial_active) return;
    bool healthy = s_http_up && wifi_is_connected();
    bitair_trial_tick_t t = bitair_trial_tick(&s_trial_rt, healthy, esp_timer_get_time());
    if (t == BITAIR_TRIAL_TICK_COMMIT) {
        s_trial.state = BITAIR_TRIAL_COMMITTED;
        s_trial.reason[0] = '\0';
        trial_save(&s_trial);
        s_trial_active = false;
        early_disarm();
#ifdef CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
        esp_ota_mark_app_valid_cancel_rollback();
#endif
        ESP_LOGI(TAG, "Trial passed: %s is now permanent", s_trial.version);
    } else if (t == BITAIR_TRIAL_TICK_ROLLBACK) {
        ESP_LOGE(TAG, "Trial failed: Wi-Fi and the web server were not up for %d min within %d min",
                 (int)(BITAIR_TRIAL_HEALTHY_HOLD_US / 60000000LL), (int)(BITAIR_TRIAL_DEADLINE_US / 60000000LL));
        s_trial_active = false;
        early_disarm();
        s_trial.state = BITAIR_TRIAL_ROLLED_BACK;
        strlcpy(s_trial.reason, "not-healthy", sizeof(s_trial.reason));
        if (boot_previous(s_trial.prev)) {
            trial_save(&s_trial);
            vTaskDelay(pdMS_TO_TICKS(500));
            esp_restart();
        }
        s_trial.state = BITAIR_TRIAL_COMMITTED;
        strlcpy(s_trial.reason, "no-previous", sizeof(s_trial.reason));
        trial_save(&s_trial);
    }
}

static void add_trial_json(cJSON *o)
{
    cJSON_AddStringToObject(o, "otaTrialState", bitair_trial_state_name(s_trial.state));
    cJSON_AddStringToObject(o, "otaTrialVersion", s_trial.version);
    cJSON_AddStringToObject(o, "otaTrialPrev", s_trial.prev);
    cJSON_AddStringToObject(o, "otaTrialReason", s_trial.reason);
    cJSON_AddNumberToObject(o, "otaTrialCrashes", s_trial.crashes);
    cJSON_AddNumberToObject(o, "otaEarlyGuardArmed", bitair_early_armed(&s_early) ? 1 : 0);
    cJSON_AddNumberToObject(o, "otaEarlyGuardResets", s_early_boots);
    int64_t now = esp_timer_get_time();
    double healthy_s = (s_trial_active && s_trial_rt.healthy_since_us) ? (double)((now - s_trial_rt.healthy_since_us) / 1000000LL) : 0;
    double left_s = s_trial_active ? (double)((BITAIR_TRIAL_DEADLINE_US - now) / 1000000LL) : -1;
    if (s_trial_active && left_s < 0) left_s = 0;
    cJSON_AddNumberToObject(o, "otaTrialHealthyS", healthy_s);
    cJSON_AddNumberToObject(o, "otaTrialHoldS", (double)(BITAIR_TRIAL_HEALTHY_HOLD_US / 1000000LL));
    cJSON_AddNumberToObject(o, "otaTrialDeadlineS", left_s);
}

void bitair_ota_add_json(cJSON *root)
{
    add_trial_json(root);
    if (s_cache_lock == NULL || !s_cache.valid) return;
    xSemaphoreTake(s_cache_lock, portMAX_DELAY);
    cJSON_AddStringToObject(root, "otaTarget", s_cache.target);
    cJSON_AddNumberToObject(root, "otaTargetHoldsStock", s_cache.target_stock ? 1 : 0);
    cJSON_AddStringToObject(root, "otaTargetVersion", s_cache.target_version);
    cJSON_AddStringToObject(root, "otaStockFallback", s_cache.fallback_slot);
    cJSON_AddStringToObject(root, "otaPolicy", s_cache.policy);
    cJSON_AddStringToObject(root, "stockSlot", s_cache.stock_slot);
    cJSON_AddStringToObject(root, "stockVersion", s_cache.stock_version);
    xSemaphoreGive(s_cache_lock);
}

static void add_slot(cJSON *arr, const slot_t *s, const slots_t *sl)
{
    if (s->part == NULL) return;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "label", s->part->label);
    cJSON_AddStringToObject(o, "kind", !s->has_app ? "empty" : s->stock ? "stock" : s->ours ? "ours" : "other");
    cJSON_AddStringToObject(o, "project", s->project);
    cJSON_AddStringToObject(o, "version", s->version);
    cJSON_AddBoolToObject(o, "verified", s->verified);
    cJSON_AddBoolToObject(o, "running", s->part == sl->running);
    cJSON_AddBoolToObject(o, "otaTarget", s->part == sl->target);
    cJSON_AddItemToArray(arr, o);
}

cJSON *bitair_ota_status_json(void)
{
    slots_t *sl = calloc(1, sizeof(slots_t));
    if (sl == NULL) return NULL;
    inspect_all(sl, true);
    cache_from(sl);
    cJSON *o = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(o, "slots");
    add_slot(arr, &sl->factory, sl);
    add_slot(arr, &sl->ota0, sl);
    add_slot(arr, &sl->ota1, sl);
    bitair_add_build_json(o);
    xSemaphoreTake(s_cache_lock, portMAX_DELAY);
    cJSON_AddStringToObject(o, "otaTarget", s_cache.target);
    cJSON_AddNumberToObject(o, "otaTargetHoldsStock", s_cache.target_stock ? 1 : 0);
    cJSON_AddStringToObject(o, "otaTargetVersion", s_cache.target_version);
    cJSON_AddStringToObject(o, "otaStockFallback", s_cache.fallback_slot);
    cJSON_AddStringToObject(o, "otaPolicy", s_cache.policy);
    cJSON_AddStringToObject(o, "stockSlot", s_cache.stock_slot);
    cJSON_AddStringToObject(o, "stockVersion", s_cache.stock_version);
    xSemaphoreGive(s_cache_lock);
    add_trial_json(o);
    free(sl);
    return o;
}

void bitair_add_build_json(cJSON *root)
{
    cJSON_AddStringToObject(root, "projectName", BITAIR_PROJECT_NAME);
    char *repo = nvs_config_get_string(NVS_CONFIG_UPDATE_REPO);
    cJSON_AddStringToObject(root, "updateRepo", repo && bitair_repo_valid(repo) ? repo : BITAIR_UPDATE_REPO_DEFAULT);
    free(repo);
    cJSON_AddStringToObject(root, "updateRepoDefault", BITAIR_UPDATE_REPO_DEFAULT);
}

// ---------------------------------------------------------------------------
// Upload
// ---------------------------------------------------------------------------
static esp_err_t fail(httpd_req_t *req, GlobalState *gs, const char *status, const char *msg)
{
    ESP_LOGW(TAG, "Update refused: %s", msg);
    if (gs) {
        snprintf(gs->SYSTEM_MODULE.firmware_update_status, 20, "Refused");
        gs->SYSTEM_MODULE.is_firmware_update = false;
    }
    HTTP_send_json_error(req, status, msg);
    return ESP_FAIL;   // closes the connection (the body may not be read)
}

static bool parse_sha(const char *hex, uint8_t out[32])
{
    if (strlen(hex) != 64) return false;
    for (int i = 0; i < 32; i++) {
        char b[3] = {hex[2 * i], hex[2 * i + 1], 0};
        if (!isxdigit((unsigned char)b[0]) || !isxdigit((unsigned char)b[1])) return false;
        out[i] = (uint8_t)strtoul(b, NULL, 16);
    }
    return true;
}

static int recv_some(httpd_req_t *req, uint8_t *buf, size_t want)
{
    for (int tries = 0; tries < 20; tries++) {
        int n = httpd_req_recv(req, (char *)buf, want);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        return n;
    }
    return HTTPD_SOCK_ERR_TIMEOUT;
}

esp_err_t bitair_ota_upload(httpd_req_t *req, GlobalState *gs)
{
    wifi_mode_t mode;
    if (esp_wifi_get_mode(&mode) == ESP_OK && (mode == WIFI_MODE_AP || mode == WIFI_MODE_APSTA)) {
        return fail(req, NULL, "500 Internal Server Error", "Not allowed in AP mode");
    }

    bool return_to_stock = false, replace_stock = false;
    char query[96];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        char v[8];
        return_to_stock = httpd_query_key_value(query, "returnToStock", v, sizeof(v)) == ESP_OK && strcmp(v, "1") == 0;
        replace_stock = httpd_query_key_value(query, "replaceStock", v, sizeof(v)) == ESP_OK && strcmp(v, "1") == 0;
    }
    if (bitair_lock_blocks_ota() && !return_to_stock) {
        // The bootloader only starts signed images behind Secure Boot.
        return fail(req, NULL, "409 Conflict",
                    "Secure Boot is on in this chip's eFuses, so an unsigned AxeAir image would not start. Not installed");
    }
    uint8_t want_sha[32];
    bool check_sha = false;
    char hex[72];
    if (httpd_req_get_hdr_value_str(req, "X-Image-SHA256", hex, sizeof(hex)) == ESP_OK) {
        if (!parse_sha(hex, want_sha)) return fail(req, NULL, "400 Bad Request", "Malformed X-Image-SHA256 header");
        check_sha = true;
    }

    gs->SYSTEM_MODULE.is_firmware_update = true;
    snprintf(gs->SYSTEM_MODULE.firmware_update_filename, 20, "esp-miner.bin");
    snprintf(gs->SYSTEM_MODULE.firmware_update_status, 20, "Checking...");

    // Slot policy first: nothing is erased if the update is not allowed.
    slots_t *sl = calloc(1, sizeof(slots_t));
    uint8_t *buf = malloc(RX_BUF_LEN);
    if (sl == NULL || buf == NULL) {
        free(sl);
        free(buf);
        return fail(req, gs, "500 Internal Server Error", "Out of memory");
    }
    inspect_all(sl, true);
    cache_from(sl);
    const esp_partition_t *target = sl->target;
    bitair_slot_decision_t dec = policy_for(sl, replace_stock);
    char running_label[17] = {0};
    if (sl->running) strlcpy(running_label, sl->running->label, sizeof(running_label));
    free(sl);
    esp_err_t res = ESP_FAIL;
    esp_ota_handle_t h = 0;
    bool begun = false;
    psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
    bool hashing = false;
    bool erase_started = false;   // the target slot no longer holds its old image

    if (dec == BITAIR_SLOT_REFUSE_TARGET || target == NULL) {
        res = fail(req, gs, "500 Internal Server Error", "No inactive OTA slot to write");
        goto out;
    }
    if (dec == BITAIR_SLOT_REFUSE_ONLY_STOCK) {
        res = fail(req, gs, "409 Conflict",
                   "The inactive OTA slot holds the only Heatbit stock firmware left; refusing to overwrite it");
        goto out;
    }
    if (dec == BITAIR_SLOT_NEEDS_ACK) {
        res = fail(req, gs, "409 Conflict",
                   "This update replaces the Heatbit stock copy in the inactive OTA slot. Confirm with replaceStock=1 (factory keeps a stock copy)");
        goto out;
    }
    int total = req->content_len;
    if (total < HEAD_LEN || (size_t)total > target->size) {
        res = fail(req, gs, "400 Bad Request", "File size does not fit an app image for this slot");
        goto out;
    }

    // Read the image head and check it before erasing the slot.
    int have = 0;
    while (have < HEAD_LEN) {
        int n = recv_some(req, buf + have, HEAD_LEN - have);
        if (n <= 0) {
            res = fail(req, gs, "500 Internal Server Error", "Protocol Error");
            goto out;
        }
        have += n;
    }
    bitair_img_desc_t desc;
    bitair_img_parse(buf, have, &desc);
    if (!desc.header_ok) {
        res = fail(req, gs, "400 Bad Request", "Not an ESP32-S3 app image");
        goto out;
    }
    bool stock = strcmp(desc.project, BITAIR_STOCK_PROJECT) == 0;
    if (stock && !return_to_stock) {
        res = fail(req, gs, "400 Bad Request",
                   "This is the Heatbit stock firmware. Use Settings > Return to Heatbit firmware instead");
        goto out;
    }
    if (!stock && return_to_stock) {
        res = fail(req, gs, "400 Bad Request", "returnToStock needs a Heatbit stock image");
        goto out;
    }
    if (!stock && (strcmp(desc.project, BITAIR_OUR_PROJECT) != 0 || !bitair_img_version_looks_ours(desc.version))) {
        res = fail(req, gs, "400 Bad Request", "Not a build of this firmware (app description does not match)");
        goto out;
    }
    ESP_LOGW(TAG, "Update: %s %s -> %s (%d bytes)%s", desc.project, desc.version, target->label, total,
             replace_stock ? ", replacing the stock copy (confirmed)" : "");

    bitair_marker_scan_t marker;
    bitair_marker_init(&marker);
    if (psa_crypto_init() == PSA_SUCCESS && psa_hash_setup(&hash, PSA_ALG_SHA_256) == PSA_SUCCESS) {
        hashing = true;
    } else if (check_sha) {
        res = fail(req, gs, "500 Internal Server Error", "SHA-256 unavailable");
        goto out;
    }

    snprintf(gs->SYSTEM_MODULE.firmware_update_status, 20, "Erasing...");
    verify_cache_drop();
    erase_started = true;
    if (esp_ota_begin(target, OTA_SIZE_UNKNOWN, &h) != ESP_OK) {
        res = fail(req, gs, "500 Internal Server Error", "Could not start the update");
        goto out;
    }
    begun = true;

    int remaining = total;
    int chunks = 0;
    int n = have;
    while (1) {
        if (n > 0) {
            bitair_marker_feed(&marker, buf, n);
            if (hashing) psa_hash_update(&hash, buf, n);
            if (esp_ota_write(h, buf, n) != ESP_OK) {
                res = fail(req, gs, "500 Internal Server Error", "Write Error");
                goto out;
            }
            remaining -= n;
            snprintf(gs->SYSTEM_MODULE.firmware_update_status, 20, "Working (%d%%)", 100 - (remaining * 100 / total));
            if (++chunks % 16 == 0) vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (remaining <= 0) break;
        n = recv_some(req, buf, remaining < RX_BUF_LEN ? remaining : RX_BUF_LEN);
        if (n <= 0) {
            res = fail(req, gs, "500 Internal Server Error", "Protocol Error");
            goto out;
        }
    }

    esp_err_t end = esp_ota_end(h);
    begun = false;
    if (end != ESP_OK) {
        res = fail(req, gs, "400 Bad Request", "Image validation failed");
        goto out;
    }
    if (!stock && !marker.found) {
        res = fail(req, gs, "400 Bad Request",
                   "Not a Bitair build of this firmware (marker missing). Upstream ESP-Miner does not drive the purifier");
        goto out;
    }
    if (check_sha) {
        uint8_t got[32];
        size_t got_len = 0;
        bool ok = psa_hash_finish(&hash, got, sizeof(got), &got_len) == PSA_SUCCESS && got_len == 32 &&
                  memcmp(got, want_sha, 32) == 0;
        hashing = false;
        if (!ok) {
            res = fail(req, gs, "400 Bad Request", "SHA-256 does not match the release checksum");
            goto out;
        }
    }

    bitair_trial_rec_t rec = {0};
    if (!stock) {
        rec.state = BITAIR_TRIAL_PENDING;
        strlcpy(rec.prev, running_label, sizeof(rec.prev));
        strlcpy(rec.next, target->label, sizeof(rec.next));
        strlcpy(rec.version, desc.version, sizeof(rec.version));
    } else {
        rec.state = BITAIR_TRIAL_NONE;
    }
    trial_save(&rec);

    if (esp_ota_set_boot_partition(target) != ESP_OK) {
        bitair_trial_rec_t none = {0};
        trial_save(&none);
        res = fail(req, gs, "500 Internal Server Error", "Validation / Activation Error");
        goto out;
    }
    if (!stock) {
        // Early-boot guard for the new build (survives the restart below).
        bitair_early_arm(&s_early, running_label, target->label);
    } else {
        early_disarm();
    }
    snprintf(gs->SYSTEM_MODULE.firmware_update_status, 20, "Rebooting...");
    SYSTEM_reset_custom_www();
    set_cors_headers(req);
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_sendstr(req, stock ? "Heatbit firmware installed, rebooting now!\n"
                                  : "Firmware update complete, rebooting now! The new version runs on trial.\n");
    ESP_LOGW(TAG, "Update written to %s, restarting", target->label);
    free(buf);
    buf = NULL;
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return ESP_OK;

out:
    if (begun) esp_ota_abort(h);
    if (hashing) psa_hash_abort(&hash);
    if (erase_started && target != NULL) {
        // A refused or broken upload must not leave a bootable image behind
        // (an upstream build passes the header check, and the marker is only
        // found after the whole image is written). Erasing the first sector
        // removes the image header, so nothing can select this slot.
        esp_err_t e = esp_partition_erase_range(target, 0, target->erase_size > 4096 ? target->erase_size : 4096);
        ESP_LOGW(TAG, "Refused upload: first sector of %s erased (%s)", target->label, esp_err_to_name(e));
        bitair_ota_refresh_slots();
    }
    free(buf);
    return res;
}

// ---------------------------------------------------------------------------
// POST /api/system/boot on Bitair
// ---------------------------------------------------------------------------
bool bitair_ota_boot_allowed(const esp_partition_t *p, char *msg, size_t msg_len)
{
    if (p == NULL) {
        snprintf(msg, msg_len, "Partition not found");
        return false;
    }
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_app_desc_t d;
    bitair_img_desc_t desc = {0};
    bool has = esp_ota_get_partition_description(p, &d) == ESP_OK;
    if (has) {
        desc.header_ok = true;
        strlcpy(desc.project, d.project_name, sizeof(desc.project));
        strlcpy(desc.version, d.version, sizeof(desc.version));
    }
    bool verified = has && verify_cached(p);
    bool marker = false;
    if (verified && strcmp(desc.project, BITAIR_OUR_PROJECT) == 0) {
        // Look for the image marker (only builds of this firmware carry it).
        uint8_t *buf = malloc(RX_BUF_LEN);
        if (buf != NULL) {
            bitair_marker_scan_t scan;
            bitair_marker_init(&scan);
            for (size_t off = 0; off < p->size && !scan.found; off += RX_BUF_LEN) {
                size_t n = p->size - off < RX_BUF_LEN ? p->size - off : RX_BUF_LEN;
                if (esp_partition_read(p, off, buf, n) != ESP_OK) break;
                bitair_marker_feed(&scan, buf, n);
            }
            marker = scan.found;
            free(buf);
        }
    }
    bitair_img_kind_t kind = has ? bitair_img_classify(&desc, marker) : BITAIR_IMG_INVALID;
    if (bitair_boot_target_allowed(kind, verified, p == running)) return true;
    snprintf(msg, msg_len, "%s holds %s firmware%s: only this firmware or the Heatbit stock firmware can be booted",
             p->label, bitair_img_kind_name(kind), has && !verified ? " that does not verify" : "");
    return false;
}

// ---------------------------------------------------------------------------
// Return to stock
// ---------------------------------------------------------------------------
esp_err_t bitair_ota_return_to_stock(const char **label, char *msg, size_t msg_len)
{
    static char s_label[17];
    slots_t *sl = calloc(1, sizeof(slots_t));
    if (sl == NULL) {
        snprintf(msg, msg_len, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    inspect_all(sl, true);
    cache_from(sl);
    const slot_t *sp = stock_pick(sl);
    if (sp == NULL) {
        free(sl);
        snprintf(msg, msg_len, "No verified Heatbit stock firmware found in factory or an OTA slot");
        return ESP_ERR_NOT_FOUND;
    }
    // For factory, esp_ota_set_boot_partition erases otadata so the
    // bootloader falls back to factory. NVS is never touched.
    esp_err_t err = esp_ota_set_boot_partition(sp->part);
    if (err != ESP_OK) {
        snprintf(msg, msg_len, "Selecting %s failed: %s", sp->part->label, esp_err_to_name(err));
        free(sl);
        return err;
    }
    strlcpy(s_label, sp->part->label, sizeof(s_label));
    snprintf(msg, msg_len, "Next boot: Heatbit firmware %s in %s. Restarting.", sp->version, sp->part->label);
    ESP_LOGW(TAG, "Return to Heatbit firmware: %s (%s)", sp->part->label, sp->version);
    bitair_trial_rec_t none = {0};
    trial_save(&none);
    free(sl);
    if (label) *label = s_label;
    return ESP_OK;
}
