// Firmware updates on Bitair boards. See bitair_ota.h and docs/updates.md.
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <strings.h>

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
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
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

// esp_image_verify() and esp_ota_end() map the image through bootloader_mmap(),
// which holds a single mapping for the whole app: two verifications at the same
// time make one of them fail. Every caller in this file takes this lock (the
// Heatbit app link setup scans the stock images while the slot summary is
// being refreshed at boot).
static SemaphoreHandle_t s_img_lock;
static StaticSemaphore_t s_img_lock_buf;
static portMUX_TYPE s_img_lock_mux = portMUX_INITIALIZER_UNLOCKED;

static void img_lock(void)
{
    taskENTER_CRITICAL(&s_img_lock_mux);
    if (s_img_lock == NULL) s_img_lock = xSemaphoreCreateMutexStatic(&s_img_lock_buf);
    taskEXIT_CRITICAL(&s_img_lock_mux);
    xSemaphoreTake(s_img_lock, portMAX_DELAY);
}

static void img_unlock(void)
{
    xSemaphoreGive(s_img_lock);
}

static bool image_verify(const esp_partition_t *p, esp_image_metadata_t *md)
{
    esp_partition_pos_t pos = {.offset = p->address, .size = p->size};
    img_lock();
    bool ok = esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &pos, md) == ESP_OK;
    img_unlock();
    return ok;
}

// esp_ota_set_boot_partition() verifies the image too.
static esp_err_t set_boot_locked(const esp_partition_t *p)
{
    img_lock();
    esp_err_t err = esp_ota_set_boot_partition(p);
    img_unlock();
    return err;
}

void bitair_ota_image_lock(void)
{
    img_lock();
}

void bitair_ota_image_unlock(void)
{
    img_unlock();
}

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
    esp_image_metadata_t md;
    bool ok = image_verify(p, &md);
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
static bool s_early_rolled_back;    // the guard returned to this slot on the last boot

void bitair_ota_early_boot_guard(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_reset_reason_t why = esp_reset_reason();
    bool crash = why == ESP_RST_PANIC || why == ESP_RST_INT_WDT || why == ESP_RST_TASK_WDT || why == ESP_RST_WDT ||
                 why == ESP_RST_BROWNOUT;
    s_early_rolled_back = bitair_early_rolled_back(&s_early, running ? running->label : NULL);
    bitair_early_action_t act = bitair_early_on_boot(&s_early, running ? running->label : NULL, crash);
    s_early_boots = act == BITAIR_EARLY_ACT_CONTINUE ? s_early.boots : 0;
    if (act != BITAIR_EARLY_ACT_ROLLBACK) return;
    // Too many resets before the trial committed. Only boot a slot that still
    // holds a build of this firmware, otherwise keep running (never brick).
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, s_early.prev);
    esp_app_desc_t d;
    if (p == NULL || p == running || esp_ota_get_partition_description(p, &d) != ESP_OK ||
        strcmp(d.project_name, BITAIR_OUR_PROJECT) != 0) {
        bitair_early_disarm(&s_early);
        ESP_EARLY_LOGE(TAG, "Early trial: previous slot unusable, staying");
        return;
    }
    if (set_boot_locked(p) == ESP_OK) {
        ESP_EARLY_LOGE(TAG, "Early trial: %d resets before the update was confirmed, booting %s again",
                       BITAIR_EARLY_MAX_RESETS, p->label);
        // The record stays (not armed): it tells the previous slot why.
        esp_restart();
    }
    bitair_early_disarm(&s_early);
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
static int64_t s_trial_polled_us;   // last bitair_ota_trial_poll, under s_trial_lock
static volatile bool s_http_up;
// Ends the trial once: the bitair task (trial_poll) or the deadline task.
static SemaphoreHandle_t s_trial_lock;
static StaticSemaphore_t s_trial_lock_buf;
static void trial_deadline_start(void);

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
    esp_err_t err = set_boot_locked(p);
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
    // The guard counted the crashes, also the ones before NVS was up.
    if (s_early_rolled_back) r.crashes = BITAIR_EARLY_MAX_RESETS;
    bitair_trial_action_t act = bitair_trial_on_boot(&r, running ? running->label : "", crash_reset());
    switch (act) {
        case BITAIR_TRIAL_ACT_NONE:
            break;
        case BITAIR_TRIAL_ACT_SAVE:
            ESP_LOGW(TAG, "Update to %s: %s, running %s; trial closed", r.version, r.reason, running ? running->label : "?");
            trial_save(&r);
            break;
        case BITAIR_TRIAL_ACT_CONTINUE:
            ESP_LOGW(TAG, "Trial of %s: becomes permanent after %d min with Wi-Fi and the web server up (crash resets so far: %u)",
                     r.version, (int)(BITAIR_TRIAL_HEALTHY_HOLD_US / 60000000LL), r.crashes);
            trial_save(&r);
            s_trial_lock = xSemaphoreCreateMutexStatic(&s_trial_lock_buf);
            s_trial_active = true;
            trial_deadline_start();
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

bool bitair_ota_trial_pending(void)
{
    return s_trial_active;
}

void bitair_ota_set_http_up(void)
{
    s_http_up = true;
}

// Caller holds s_trial_lock. s_trial_active stays set until the restart: no
// install may erase the previous slot meanwhile, and the bitair task must not
// take the end of the trial for a commit.
static void trial_rollback(void)
{
    ESP_LOGE(TAG, "Trial failed: no confirmed %d min with Wi-Fi and the web server up, %d min deadline passed",
             (int)(BITAIR_TRIAL_HEALTHY_HOLD_US / 60000000LL), (int)(BITAIR_TRIAL_DEADLINE_US / 60000000LL));
    early_disarm();
    if (boot_previous(s_trial.prev)) {
        s_trial.state = BITAIR_TRIAL_ROLLED_BACK;
        strlcpy(s_trial.reason, "not-healthy", sizeof(s_trial.reason));
        trial_save(&s_trial);
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_restart();
    }
    s_trial.state = BITAIR_TRIAL_COMMITTED;
    strlcpy(s_trial.reason, "no-previous", sizeof(s_trial.reason));
    trial_save(&s_trial);
    s_trial_active = false;
}

void bitair_ota_trial_poll(void)
{
    if (!s_trial_active) return;
    xSemaphoreTake(s_trial_lock, portMAX_DELAY);
    if (s_trial_active) {
        bool healthy = s_http_up && wifi_is_connected();
        s_trial_polled_us = esp_timer_get_time();
        bitair_trial_tick_t t = bitair_trial_tick(&s_trial_rt, healthy, s_trial_polled_us);
        if (t == BITAIR_TRIAL_TICK_COMMIT) {
            s_trial.state = BITAIR_TRIAL_COMMITTED;
            s_trial.reason[0] = '\0';
            trial_save(&s_trial);
            early_disarm();
            s_trial_active = false;
#ifdef CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
            esp_ota_mark_app_valid_cancel_rollback();
#endif
            ESP_LOGI(TAG, "Trial passed: %s is now permanent", s_trial.version);
        } else if (t == BITAIR_TRIAL_TICK_ROLLBACK) {
            trial_rollback();
        }
    }
    xSemaphoreGive(s_trial_lock);
}

// The deadline without the bitair task: app_main returned early, or the task
// could not be created. Then nothing ever set healthy_since_us. While the
// bitair task runs it acts first (the timer is a little later), and a healthy
// stretch that it follows past the deadline is left to it. The timer keeps
// checking until that stretch ends the trial: a bitair task that has hung (it
// polls every second) can't finish it, and doesn't run the power limiter
// either, so that build goes back.
#define DEADLINE_MARGIN_US (5LL * 1000 * 1000)
#define DEADLINE_RETRY_US  (10LL * 1000 * 1000)
#define TRIAL_POLL_STALL_US (60LL * 1000 * 1000)
static esp_timer_handle_t s_deadline_timer;

static void trial_deadline_task(void *arg)
{
    (void)arg;
    xSemaphoreTake(s_trial_lock, portMAX_DELAY);
    if (s_trial_active) {
        bool stalled = esp_timer_get_time() - s_trial_polled_us >= TRIAL_POLL_STALL_US;
        if (stalled) ESP_LOGE(TAG, "Trial: the bitair task doesn't run");
        if (stalled || s_trial_rt.healthy_since_us == 0) trial_rollback();
    }
    if (s_trial_active) esp_timer_start_once(s_deadline_timer, DEADLINE_RETRY_US);
    xSemaphoreGive(s_trial_lock);
    vTaskDelete(NULL);
}

// Runs in the esp_timer task: no flash work here (it would hold up every other
// timer, on a small stack). A task with an internal stack does it.
static void trial_deadline_cb(void *arg)
{
    (void)arg;
    if (!s_trial_active) return;
    if (xTaskCreate(trial_deadline_task, "bitair_trial", 5120, NULL, 4, NULL) != pdPASS) {
        esp_timer_start_once(s_deadline_timer, DEADLINE_RETRY_US);
    }
}

static void trial_deadline_start(void)
{
    const esp_timer_create_args_t args = {.callback = trial_deadline_cb, .name = "bitair_trial"};
    esp_err_t err = esp_timer_create(&args, &s_deadline_timer);
    if (err == ESP_OK) {
        err = esp_timer_start_once(s_deadline_timer, BITAIR_TRIAL_DEADLINE_US + DEADLINE_MARGIN_US - esp_timer_get_time());
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "Trial deadline timer: %s", esp_err_to_name(err));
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
// One update at a time: a browser upload or a download on the device
// ---------------------------------------------------------------------------
// s_dl and the claim of is_firmware_update are guarded by s_update_lock.
static SemaphoreHandle_t s_update_lock;
static StaticSemaphore_t s_update_lock_buf;
static bitair_dl_t s_dl;
static GlobalState *s_gs;

void bitair_ota_set_global(GlobalState *gs)
{
    if (s_update_lock == NULL) s_update_lock = xSemaphoreCreateMutexStatic(&s_update_lock_buf);
    s_gs = gs;
}

static void update_lock(void)
{
    if (s_update_lock != NULL) xSemaphoreTake(s_update_lock, portMAX_DELAY);
}

static void update_unlock(void)
{
    if (s_update_lock != NULL) xSemaphoreGive(s_update_lock);
}

// Claims the update flag for an upload. False while anything else updates.
static bool claim_upload(GlobalState *gs)
{
    update_lock();
    bool ok = !gs->SYSTEM_MODULE.is_firmware_update && !bitair_dl_busy(&s_dl);
    if (ok) gs->SYSTEM_MODULE.is_firmware_update = true;
    update_unlock();
    return ok;
}

bool bitair_ota_busy(void)
{
    update_lock();
    bool busy = bitair_dl_busy(&s_dl) || (s_gs != NULL && s_gs->SYSTEM_MODULE.is_firmware_update);
    update_unlock();
    return busy;
}

// ---------------------------------------------------------------------------
// Image writer, shared by the upload and the download on the device. Every
// image goes through the same checks: slot policy before erasing, the image
// head, then streamed into the inactive slot with SHA-256 and the marker scan,
// ESP-IDF validation, the checksum compare, and only then the trial record,
// the boot selection and the early-boot guard. On any failure after the erase
// the first sector is erased again.
//
// Store-only (BITAIR_UPLOAD_STORE_STOCK) stops after the checks and a read-back
// of the slot: no trial record, no otadata write, no early-boot guard, no
// restart (bitair_upload_finish_plan). The running firmware keeps running.
// ---------------------------------------------------------------------------
typedef int (*img_read_fn)(void *ctx, uint8_t *buf, size_t want);   // >0 bytes, <=0 error

typedef struct {
    // in
    bitair_upload_mode_t mode;
    bool replace_stock;
    bool check_sha;
    uint8_t want_sha[32];
    int total;
    img_read_fn read;
    void *ctx;
    void (*written)(void *ctx);   // optional: the whole image is in the slot
    // out
    const char *status;           // HTTP status of a refusal
    char msg[160];
    bool stock;                   // a Heatbit image was written
    bool restart;                 // the caller must restart (the boot slot changed)
    char version[33];
    char slot[17];                // slot written
    uint8_t sha[32];              // SHA-256 of the image (store-only: read back from flash)
} img_job_t;

static esp_err_t job_fail(img_job_t *j, GlobalState *gs, const char *status, const char *msg)
{
    ESP_LOGW(TAG, "Update refused: %s", msg);
    j->status = status;
    strlcpy(j->msg, msg, sizeof(j->msg));
    if (gs) {
        snprintf(gs->SYSTEM_MODULE.firmware_update_status, 20, "Refused");
        gs->SYSTEM_MODULE.is_firmware_update = false;
    }
    return ESP_FAIL;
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

// SHA-256 of the first len bytes of a slot, read back from flash.
static bool slot_sha256(const esp_partition_t *p, size_t len, uint8_t *buf, uint8_t out[32])
{
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    if (psa_crypto_init() != PSA_SUCCESS || psa_hash_setup(&op, PSA_ALG_SHA_256) != PSA_SUCCESS) return false;
    bool ok = true;
    for (size_t off = 0; off < len && ok; off += RX_BUF_LEN) {
        size_t n = len - off < RX_BUF_LEN ? len - off : RX_BUF_LEN;
        ok = esp_partition_read(p, off, buf, n) == ESP_OK && psa_hash_update(&op, buf, n) == PSA_SUCCESS;
        if ((off / RX_BUF_LEN) % 16 == 15) vTaskDelay(pdMS_TO_TICKS(1));
    }
    size_t got = 0;
    if (ok) {
        ok = psa_hash_finish(&op, out, 32, &got) == PSA_SUCCESS && got == 32;
    } else {
        psa_hash_abort(&op);
    }
    return ok;
}

// The caller set is_firmware_update. It is cleared on every failure. On
// success j->restart says whether the caller restarts (install, return to
// stock) or not (store-only, which also clears is_firmware_update).
static esp_err_t write_image(img_job_t *j, GlobalState *gs)
{
    snprintf(gs->SYSTEM_MODULE.firmware_update_filename, 20, "esp-miner.bin");
    snprintf(gs->SYSTEM_MODULE.firmware_update_status, 20, "Checking...");

    // Slot policy first: nothing is erased if the update is not allowed.
    slots_t *sl = calloc(1, sizeof(slots_t));
    uint8_t *buf = malloc(RX_BUF_LEN);
    if (sl == NULL || buf == NULL) {
        free(sl);
        free(buf);
        return job_fail(j, gs, "500 Internal Server Error", "Out of memory");
    }
    inspect_all(sl, true);
    cache_from(sl);
    const esp_partition_t *target = sl->target;
    bitair_slot_decision_t dec = policy_for(sl, j->replace_stock);
    char running_label[17] = {0};
    if (sl->running) strlcpy(running_label, sl->running->label, sizeof(running_label));
    // Store-only must leave the next boot on the running slot: if otadata
    // already points elsewhere, a restart would boot whatever is written.
    bool boot_is_running = sl->running != NULL && esp_ota_get_boot_partition() == sl->running;
    free(sl);
    esp_err_t res = ESP_FAIL;
    esp_ota_handle_t h = 0;
    bool begun = false;
    psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
    bool hashing = false;
    bool erase_started = false;   // the target slot no longer holds its old image

    if (dec == BITAIR_SLOT_REFUSE_TARGET || target == NULL) {
        // Also the case when the next OTA slot is the running one.
        res = job_fail(j, gs, j->mode == BITAIR_UPLOAD_STORE_STOCK ? "409 Conflict" : "500 Internal Server Error",
                       "No inactive OTA slot to write");
        goto out;
    }
    if (j->mode == BITAIR_UPLOAD_STORE_STOCK && !boot_is_running) {
        res = job_fail(j, gs, "409 Conflict",
                       "The next boot is not set to the running slot. Restart first, then store the stock copy");
        goto out;
    }
    if (dec == BITAIR_SLOT_REFUSE_ONLY_STOCK) {
        res = job_fail(j, gs, "409 Conflict",
                       "The inactive OTA slot holds the only Heatbit stock firmware left; refusing to overwrite it");
        goto out;
    }
    if (dec == BITAIR_SLOT_NEEDS_ACK) {
        res = job_fail(j, gs, "409 Conflict",
                       "This update replaces the Heatbit stock copy in the inactive OTA slot. Confirm with replaceStock=1 (factory keeps a stock copy)");
        goto out;
    }
    int total = j->total;
    if (total < HEAD_LEN || (size_t)total > target->size) {
        res = job_fail(j, gs, "400 Bad Request", "File size does not fit an app image for this slot");
        goto out;
    }

    // Read the image head and check it before erasing the slot.
    int have = 0;
    while (have < HEAD_LEN) {
        int n = j->read(j->ctx, buf + have, HEAD_LEN - have);
        if (n <= 0) {
            res = job_fail(j, gs, "500 Internal Server Error", "Protocol Error");
            goto out;
        }
        have += n;
    }
    bitair_img_desc_t desc;
    bitair_img_parse(buf, have, &desc);
    switch (bitair_upload_head_check(j->mode, &desc)) {
        case BITAIR_HEAD_OK:
            break;
        case BITAIR_HEAD_INVALID:
            res = job_fail(j, gs, "400 Bad Request", "Not an ESP32-S3 app image");
            goto out;
        case BITAIR_HEAD_STOCK_NEEDS_MODE:
            res = job_fail(j, gs, "400 Bad Request",
                           "This is the Heatbit stock firmware. Use Settings > Return to Heatbit firmware instead");
            goto out;
        case BITAIR_HEAD_MODE_NEEDS_STOCK:
            res = job_fail(j, gs, "400 Bad Request",
                           j->mode == BITAIR_UPLOAD_STORE_STOCK ? "storeStockCopy needs a Heatbit stock image"
                                                                : "returnToStock needs a Heatbit stock image");
            goto out;
        case BITAIR_HEAD_NOT_OURS:
        default:
            res = job_fail(j, gs, "400 Bad Request", "Not a build of this firmware (app description does not match)");
            goto out;
    }
    bool stock = strcmp(desc.project, BITAIR_STOCK_PROJECT) == 0;
    bitair_upload_finish_t fin;
    bitair_upload_finish_plan(j->mode, &fin);
    ESP_LOGW(TAG, "Update (%s): %s %s -> %s (%d bytes)%s", bitair_upload_mode_name(j->mode), desc.project,
             desc.version, target->label, total, j->replace_stock ? ", replacing the stock copy (confirmed)" : "");

    bitair_marker_scan_t marker;
    bitair_marker_init(&marker);
    if (psa_crypto_init() == PSA_SUCCESS && psa_hash_setup(&hash, PSA_ALG_SHA_256) == PSA_SUCCESS) {
        hashing = true;
    } else if (j->check_sha || fin.read_back) {
        res = job_fail(j, gs, "500 Internal Server Error", "SHA-256 unavailable");
        goto out;
    }

    snprintf(gs->SYSTEM_MODULE.firmware_update_status, 20, "Erasing...");
    verify_cache_drop();
    erase_started = true;
    if (esp_ota_begin(target, OTA_SIZE_UNKNOWN, &h) != ESP_OK) {
        res = job_fail(j, gs, "500 Internal Server Error", "Could not start the update");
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
                res = job_fail(j, gs, "500 Internal Server Error", "Write Error");
                goto out;
            }
            remaining -= n;
            snprintf(gs->SYSTEM_MODULE.firmware_update_status, 20, "Working (%d%%)", 100 - (remaining * 100 / total));
            if (++chunks % 16 == 0) vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (remaining <= 0) break;
        n = j->read(j->ctx, buf, remaining < RX_BUF_LEN ? remaining : RX_BUF_LEN);
        if (n <= 0) {
            res = job_fail(j, gs, "500 Internal Server Error", "Protocol Error");
            goto out;
        }
    }
    if (j->written) j->written(j->ctx);

    img_lock();
    esp_err_t end = esp_ota_end(h);
    img_unlock();
    begun = false;
    if (end != ESP_OK) {
        res = job_fail(j, gs, "400 Bad Request", "Image validation failed");
        goto out;
    }
    if (!stock && !marker.found) {
        res = job_fail(j, gs, "400 Bad Request",
                       "Not a Bitair build of this firmware (marker missing). Upstream ESP-Miner does not drive the purifier");
        goto out;
    }
    if (hashing) {
        size_t got_len = 0;
        bool ok = psa_hash_finish(&hash, j->sha, sizeof(j->sha), &got_len) == PSA_SUCCESS && got_len == 32;
        hashing = false;
        if (!ok && (j->check_sha || fin.read_back)) {
            res = job_fail(j, gs, "500 Internal Server Error", "SHA-256 unavailable");
            goto out;
        }
        if (j->check_sha && memcmp(j->sha, j->want_sha, 32) != 0) {
            res = job_fail(j, gs, "400 Bad Request", "SHA-256 does not match the release checksum");
            goto out;
        }
    }
    j->stock = stock;
    strlcpy(j->version, desc.version, sizeof(j->version));
    strlcpy(j->slot, target->label, sizeof(j->slot));

    if (fin.read_back) {
        // Read the slot back from flash: it must hash to what was received.
        uint8_t back[32];
        if (!slot_sha256(target, (size_t)total, buf, back) || memcmp(back, j->sha, 32) != 0) {
            res = job_fail(j, gs, "500 Internal Server Error", "Read-back of the written slot does not match");
            goto out;
        }
    }
    if (!fin.select_boot) {
        // Store-only: otadata, the trial record and the early-boot guard are
        // not touched, and nothing restarts.
        free(buf);
        buf = NULL;
        // A slot check that overlapped the write (the boot-time refresh)
        // may have cached a result for the half-written slot: drop it, so
        // the summary and the replaceStock policy see the stored copy.
        verify_cache_drop();
        bitair_ota_refresh_slots();
        snprintf(gs->SYSTEM_MODULE.firmware_update_status, 20, "Stored");
        update_lock();
        gs->SYSTEM_MODULE.is_firmware_update = false;
        update_unlock();
        j->restart = false;
        ESP_LOGW(TAG, "Stored %s %s in %s without selecting it, %s keeps running", desc.project, desc.version,
                 target->label, running_label);
        return ESP_OK;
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
    if (fin.save_trial && trial_save(&rec) != ESP_OK && !stock) {
        // Without the record the new build would run with no way back.
        res = job_fail(j, gs, "500 Internal Server Error",
                       "Could not save the trial record, so the new version would have no rollback. Not installed");
        goto out;
    }

    if (set_boot_locked(target) != ESP_OK) {
        bitair_trial_rec_t none = {0};
        trial_save(&none);
        res = job_fail(j, gs, "500 Internal Server Error", "Validation / Activation Error");
        goto out;
    }
    if (fin.arm_early) {
        // Early-boot guard for the new build (survives the restart).
        bitair_early_arm(&s_early, running_label, target->label);
    } else {
        early_disarm();
    }
    snprintf(gs->SYSTEM_MODULE.firmware_update_status, 20, "Rebooting...");
    // Not SYSTEM_reset_custom_www: it also empties last_fw_fp, and the preset
    // migration needs that to notice a downgrade (bitair_fw_foreign_emptied).
    nvs_config_set_bool(NVS_CONFIG_USE_CUSTOM_WWW, false);
    j->restart = fin.restart;
    ESP_LOGW(TAG, "Update written to %s, restarting", target->label);
    free(buf);
    return ESP_OK;

out:
    if (begun) esp_ota_abort(h);
    if (hashing) psa_hash_abort(&hash);
    if (erase_started && target != NULL) {
        // A refused or broken update must not leave a bootable image behind
        // (an upstream build passes the header check, and the marker is only
        // found after the whole image is written). Erasing the first sector
        // removes the image header, so nothing can select this slot.
        esp_err_t e = esp_partition_erase_range(target, 0, target->erase_size > 4096 ? target->erase_size : 4096);
        ESP_LOGW(TAG, "Refused update: first sector of %s erased (%s)", target->label, esp_err_to_name(e));
        verify_cache_drop();
        bitair_ota_refresh_slots();
    }
    free(buf);
    return res;
}

// ---------------------------------------------------------------------------
// Upload (POST /api/system/OTA)
// ---------------------------------------------------------------------------
static esp_err_t fail(httpd_req_t *req, const char *status, const char *msg)
{
    ESP_LOGW(TAG, "Update refused: %s", msg);
    HTTP_send_json_error(req, status, msg);
    return ESP_FAIL;   // closes the connection (the body may not be read)
}

static int recv_some(void *ctx, uint8_t *buf, size_t want)
{
    httpd_req_t *req = ctx;
    for (int tries = 0; tries < 20; tries++) {
        int n = httpd_req_recv(req, (char *)buf, want);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        return n;
    }
    return HTTPD_SOCK_ERR_TIMEOUT;
}

// After a refusal: read and drop the rest of the upload. Closing with unread
// data resets the connection, and the client loses the reason. Ends when the
// client goes quiet (one receive timeout) or after 30 s. Never inlined: the
// buffer would sit in bitair_ota_upload's frame while the image is written.
#define DRAIN_MAX_US (30 * 1000000LL)
static __attribute__((noinline)) void drain_body(httpd_req_t *req)
{
    char buf[1024];
    int64_t end = esp_timer_get_time() + DRAIN_MAX_US;
    while (httpd_req_recv(req, buf, sizeof(buf)) > 0 && esp_timer_get_time() < end) {
    }
}

static bool ap_mode(void)
{
    wifi_mode_t mode;
    return esp_wifi_get_mode(&mode) == ESP_OK && (mode == WIFI_MODE_AP || mode == WIFI_MODE_APSTA);
}

#define SECURE_BOOT_REFUSAL "Secure Boot is on in this chip's eFuses, so an unsigned AxeAir image would not start. Not installed"

#define TRIAL_REFUSAL "The running version is still on its 10 minute trial and the other slot is its way back. Try again when the trial has finished"

static bool trial_running(void)
{
    return s_trial_active || s_trial.state == BITAIR_TRIAL_PENDING || bitair_early_armed(&s_early);
}

static void hex32(const uint8_t in[32], char out[65])
{
    static const char d[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[2 * i] = d[in[i] >> 4];
        out[2 * i + 1] = d[in[i] & 15];
    }
    out[64] = '\0';
}

// POST /api/system/OTA
//   (no flag)          build of this firmware: trial, boot it, restart
//   ?returnToStock=1   Heatbit image: boot it, restart
//   ?storeStockCopy=1  Heatbit image, X-Image-SHA256 required: write it to the
//                      inactive slot and read it back. otadata, the trial and
//                      the running firmware stay as they are. No restart.
esp_err_t bitair_ota_upload(httpd_req_t *req, GlobalState *gs)
{
    img_job_t *j = calloc(1, sizeof(img_job_t));
    if (j == NULL) return fail(req, "500 Internal Server Error", "Out of memory");
    bool to_stock = false, store = false;
    char query[96];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        char v[8];
        to_stock = httpd_query_key_value(query, "returnToStock", v, sizeof(v)) == ESP_OK && strcmp(v, "1") == 0;
        store = httpd_query_key_value(query, "storeStockCopy", v, sizeof(v)) == ESP_OK && strcmp(v, "1") == 0;
        j->replace_stock = httpd_query_key_value(query, "replaceStock", v, sizeof(v)) == ESP_OK && strcmp(v, "1") == 0;
    }
    esp_err_t res = ESP_FAIL;
    if (!bitair_upload_mode_from_flags(to_stock, store, &j->mode)) {
        res = fail(req, "400 Bad Request", "returnToStock and storeStockCopy can't be combined");
        goto done;
    }
    char hex[72];
    if (httpd_req_get_hdr_value_str(req, "X-Image-SHA256", hex, sizeof(hex)) == ESP_OK) {
        if (!parse_sha(hex, j->want_sha)) {
            res = fail(req, "400 Bad Request", "Malformed X-Image-SHA256 header");
            goto done;
        }
        j->check_sha = true;
    }
    const bitair_lock_t *lk = bitair_lock_get();
    bitair_upload_pre_t pre = {
        .mode = j->mode,
        .ap_mode = ap_mode(),
        .secure_boot_blocks = bitair_lock_blocks_ota(),
        .chip_locked = lk == NULL || lk->state != BITAIR_LOCK_UNLOCKED,
        .has_sha = j->check_sha,
        .trial_running = trial_running(),
    };
    switch (bitair_upload_precheck(&pre)) {
        case BITAIR_PRE_OK:
            break;
        case BITAIR_PRE_AP_MODE:
            res = fail(req, "500 Internal Server Error", "Not allowed in AP mode");
            goto done;
        case BITAIR_PRE_SECURE_BOOT:
            // The bootloader only starts signed images behind Secure Boot.
            res = fail(req, "409 Conflict", SECURE_BOOT_REFUSAL);
            goto done;
        case BITAIR_PRE_CHIP_LOCKED:
            res = fail(req, "409 Conflict", "The chip reports a lock (see chipLock in /api/system/info). Not stored");
            goto done;
        case BITAIR_PRE_TRIAL_RUNNING:
            res = fail(req, "409 Conflict", TRIAL_REFUSAL);
            goto done;
        case BITAIR_PRE_NEEDS_SHA:
            res = fail(req, "400 Bad Request", "storeStockCopy needs the X-Image-SHA256 header");
            goto done;
    }
    if (!claim_upload(gs)) {
        res = fail(req, "409 Conflict", "Another update is running. Wait until it has finished");
        goto done;
    }
    j->total = req->content_len;
    j->read = recv_some;
    j->ctx = req;
    if (write_image(j, gs) != ESP_OK) {
        res = fail(req, j->status, j->msg);
        goto done;
    }
    set_cors_headers(req);
    if (!j->restart) {
        // Store-only: answer with what was stored, keep running.
        char sha[65];
        hex32(j->sha, sha);
        cJSON *o = cJSON_CreateObject();
        if (o != NULL) {
            cJSON_AddStringToObject(o, "message", "Heatbit stock copy stored. Nothing else changed, no restart");
            cJSON_AddStringToObject(o, "slot", j->slot);
            cJSON_AddStringToObject(o, "version", j->version);
            cJSON_AddStringToObject(o, "sha256", sha);
            cJSON_AddBoolToObject(o, "readBack", true);
            cJSON_AddBoolToObject(o, "restart", false);
        }
        char *txt = o != NULL ? cJSON_PrintUnformatted(o) : NULL;
        cJSON_Delete(o);
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, txt != NULL ? txt : "{}");
        free(txt);
        free(j);
        return ESP_OK;
    }
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_sendstr(req, j->stock ? "Heatbit firmware installed, rebooting now!\n"
                                     : "Firmware update complete, rebooting now! The new version runs on trial.\n");
    free(j);
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return ESP_OK;

done:
    free(j);
    drain_body(req);
    return res;
}

// ---------------------------------------------------------------------------
// Install from a GitHub release on the device (POST /api/bitair/ota/github)
// ---------------------------------------------------------------------------
#define DL_TIMEOUT_MS   20000
#define DL_RX_BUF       2048
#define DL_TX_BUF       (BITAIR_DL_URL_MAX + 512)
#define DL_STACK        9216

typedef struct {
    char tag[33];
    char repo[101];
    bool replace_stock;
} dl_req_t;

typedef struct {
    char *location;               // Location header of the last response
    bool location_too_long;
} dl_hdr_t;

typedef struct {
    esp_http_client_handle_t client;
} dl_stream_t;

static void dl_fail(const char *msg)
{
    ESP_LOGW(TAG, "Install from GitHub failed: %s", msg);
    update_lock();
    bitair_dl_fail(&s_dl, msg);
    if (s_gs != NULL) s_gs->SYSTEM_MODULE.is_firmware_update = false;
    update_unlock();
}

static void dl_advance(bitair_dl_state_t st)
{
    update_lock();
    bitair_dl_advance(&s_dl, st);
    update_unlock();
}

static esp_err_t dl_http_evt(esp_http_client_event_t *e)
{
    dl_hdr_t *h = e->user_data;
    if (e->event_id == HTTP_EVENT_ON_HEADER && h != NULL && e->header_key != NULL && e->header_value != NULL &&
        strcasecmp(e->header_key, "Location") == 0) {
        size_t n = strlen(e->header_value);
        if (n >= BITAIR_DL_URL_MAX) {
            h->location_too_long = true;
            h->location[0] = '\0';
        } else {
            memcpy(h->location, e->header_value, n + 1);
        }
    }
    return ESP_OK;
}

// Opens `url` and follows redirects to allowed hosts only. On success the
// returned client is positioned at the body of a 200 response whose size is
// within [min_len, max_len] (s_dl.total). url is overwritten while following.
static esp_http_client_handle_t dl_open(char *url, dl_hdr_t *hdr, int64_t min_len, int64_t max_len, char *why,
                                        size_t why_len)
{
    while (1) {
        esp_http_client_config_t cfg = {
            .url = url,
            .method = HTTP_METHOD_GET,
            .timeout_ms = DL_TIMEOUT_MS,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .disable_auto_redirect = true,
            .buffer_size = DL_RX_BUF,
            .buffer_size_tx = DL_TX_BUF,
            .user_agent = BITAIR_PROJECT_NAME,
            .event_handler = dl_http_evt,
            .user_data = hdr,
            .keep_alive_enable = false,
        };
        hdr->location[0] = '\0';
        hdr->location_too_long = false;
        esp_http_client_handle_t c = esp_http_client_init(&cfg);
        if (c == NULL) {
            snprintf(why, why_len, "Out of memory for the download");
            return NULL;
        }
        esp_err_t err = esp_http_client_open(c, 0);
        if (err != ESP_OK) {
            snprintf(why, why_len, "Can't connect to GitHub (%s). Check the network or install with Browse",
                     esp_err_to_name(err));
            esp_http_client_cleanup(c);
            return NULL;
        }
        int64_t len = esp_http_client_fetch_headers(c);
        int status = esp_http_client_get_status_code(c);
        if (len < 0 && status <= 0) {
            snprintf(why, why_len, "No answer from GitHub. Check the network or install with Browse");
            esp_http_client_cleanup(c);
            return NULL;
        }
        if (len < 0 || esp_http_client_is_chunked_response(c)) len = -1;
        if (hdr->location_too_long) {
            snprintf(why, why_len, "Redirect address too long");
            esp_http_client_cleanup(c);
            return NULL;
        }
        update_lock();
        bitair_dl_hop_t hop = bitair_dl_on_response(&s_dl, status, hdr->location[0] ? hdr->location : NULL, len,
                                                    min_len, max_len, why, why_len);
        update_unlock();
        if (hop == BITAIR_DL_HOP_BODY) return c;
        esp_http_client_cleanup(c);
        if (hop == BITAIR_DL_HOP_FAIL) return NULL;
        // FOLLOW: the location passed bitair_dl_url_allowed.
        strlcpy(url, hdr->location, BITAIR_DL_URL_MAX);
    }
}

static int dl_read(void *ctx, uint8_t *buf, size_t want)
{
    dl_stream_t *st = ctx;
    for (int tries = 0; tries < 3; tries++) {
        int n = esp_http_client_read(st->client, (char *)buf, (int)want);
        if (n == -ESP_ERR_HTTP_EAGAIN) continue;
        if (n <= 0) return -1;
        update_lock();
        bool ok = bitair_dl_on_data(&s_dl, n);
        update_unlock();
        return ok ? n : -1;
    }
    return -1;
}

static void dl_written(void *ctx)
{
    (void)ctx;
    dl_advance(BITAIR_DL_VERIFYING);
}

// Buffers of the download in PSRAM: internal RAM is tight while TLS, Wi-Fi
// and mining run. The task stack and the flash write buffer stay internal.
static void *dl_alloc(size_t n)
{
    void *p = heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p != NULL ? p : calloc(1, n);
}

static void dl_task(void *arg)
{
    dl_req_t *rq = arg;
    char *url = dl_alloc(BITAIR_DL_URL_MAX);
    char *loc = dl_alloc(BITAIR_DL_URL_MAX);
    char *sums = dl_alloc(BITAIR_DL_SUMS_MAX + 1);
    img_job_t *j = dl_alloc(sizeof(img_job_t));
    char why[128] = {0};
    dl_hdr_t hdr = {.location = loc};
    esp_http_client_handle_t c = NULL;
    if (url == NULL || loc == NULL || sums == NULL || j == NULL) {
        dl_fail("Out of memory");
        goto out;
    }

    // 1. SHA256SUMS of the release
    dl_advance(BITAIR_DL_SUMS);
    if (!bitair_release_asset_url(url, BITAIR_DL_URL_MAX, rq->repo, rq->tag, BITAIR_DL_ASSET_SUMS)) {
        dl_fail("Invalid update repository or tag");
        goto out;
    }
    ESP_LOGI(TAG, "Install from GitHub: %s %s", rq->repo, rq->tag);
    c = dl_open(url, &hdr, BITAIR_DL_SUMS_MIN, BITAIR_DL_SUMS_MAX, why, sizeof(why));
    if (c == NULL) {
        char msg[160];
        snprintf(msg, sizeof(msg), "SHA256SUMS: %s", why);
        dl_fail(msg);
        goto out;
    }
    int got = 0;
    update_lock();
    int64_t want = s_dl.total;
    update_unlock();
    dl_stream_t st = {.client = c};
    while (got < want) {
        int n = dl_read(&st, (uint8_t *)sums + got, (size_t)(want - got));
        if (n <= 0) break;
        got += n;
    }
    esp_http_client_cleanup(c);
    c = NULL;
    if (got != want) {
        dl_fail("SHA256SUMS: download broke off");
        goto out;
    }
    sums[got] = '\0';
    if (!bitair_sha256sums_lookup(sums, (size_t)got, BITAIR_DL_ASSET_BIN, j->want_sha)) {
        dl_fail("SHA256SUMS has no single valid entry for esp-miner.bin. Not installed");
        goto out;
    }
    j->check_sha = true;

    // 2. esp-miner.bin, streamed into the inactive slot through write_image
    dl_advance(BITAIR_DL_IMAGE);
    if (!bitair_release_asset_url(url, BITAIR_DL_URL_MAX, rq->repo, rq->tag, BITAIR_DL_ASSET_BIN)) {
        dl_fail("Invalid update repository or tag");
        goto out;
    }
    const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
    int64_t max_len = target != NULL ? (int64_t)target->size : 0;
    c = dl_open(url, &hdr, HEAD_LEN, max_len, why, sizeof(why));
    if (c == NULL) {
        char msg[160];
        snprintf(msg, sizeof(msg), "esp-miner.bin: %s", why);
        dl_fail(msg);
        goto out;
    }
    st.client = c;
    update_lock();
    j->total = (int)s_dl.total;
    update_unlock();
    j->replace_stock = rq->replace_stock;
    j->read = dl_read;
    j->ctx = &st;
    j->written = dl_written;
    if (write_image(j, s_gs) != ESP_OK) {
        esp_http_client_cleanup(c);
        c = NULL;
        dl_fail(j->msg);
        goto out;
    }
    esp_http_client_cleanup(c);
    c = NULL;
    dl_advance(BITAIR_DL_REBOOTING);
    ESP_LOGW(TAG, "Install from GitHub: %s verified and selected, restarting (stack left %u bytes)", j->version,
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    // Time for the Update page to see the result before the restart.
    vTaskDelay(pdMS_TO_TICKS(3000));
    esp_restart();

out:
    if (c != NULL) esp_http_client_cleanup(c);
    ESP_LOGI(TAG, "Install from GitHub: task ends (stack left %u bytes)", (unsigned)uxTaskGetStackHighWaterMark(NULL));
    free(url);
    free(loc);
    free(sums);
    free(j);
    free(rq);
    vTaskDelete(NULL);
}

esp_err_t bitair_ota_github_start(const char *tag, bool replace_stock, const char **status, char *msg, size_t msg_len)
{
    *status = "409 Conflict";
    if (s_gs == NULL) {
        *status = "503 Service Unavailable";
        snprintf(msg, msg_len, "Not ready yet");
        return ESP_FAIL;
    }
    if (ap_mode()) {
        *status = "500 Internal Server Error";
        snprintf(msg, msg_len, "Not allowed in AP mode");
        return ESP_FAIL;
    }
    if (bitair_lock_blocks_ota()) {
        snprintf(msg, msg_len, SECURE_BOOT_REFUSAL);
        return ESP_FAIL;
    }
    if (trial_running()) {
        snprintf(msg, msg_len, TRIAL_REFUSAL);
        return ESP_FAIL;
    }
    if (!bitair_release_tag_valid(tag)) {
        *status = "400 Bad Request";
        snprintf(msg, msg_len, "Invalid release tag: expected v<major>.<minor>.<patch>-air.<n>");
        return ESP_FAIL;
    }
    dl_req_t *rq = dl_alloc(sizeof(dl_req_t));
    if (rq == NULL) {
        *status = "500 Internal Server Error";
        snprintf(msg, msg_len, "Out of memory");
        return ESP_FAIL;
    }
    // Only the configured update repository (the same value the Update page shows).
    char *repo = nvs_config_get_string(NVS_CONFIG_UPDATE_REPO);
    strlcpy(rq->repo, repo && bitair_repo_valid(repo) ? repo : BITAIR_UPDATE_REPO_DEFAULT, sizeof(rq->repo));
    free(repo);
    strlcpy(rq->tag, tag, sizeof(rq->tag));
    rq->replace_stock = replace_stock;
    if (!bitair_repo_valid(rq->repo)) {
        free(rq);
        *status = "500 Internal Server Error";
        snprintf(msg, msg_len, "No valid update repository");
        return ESP_FAIL;
    }

    // Same slot policy answer as an upload, before anything starts.
    slots_t *sl = calloc(1, sizeof(slots_t));
    if (sl == NULL) {
        free(rq);
        *status = "500 Internal Server Error";
        snprintf(msg, msg_len, "Out of memory");
        return ESP_FAIL;
    }
    inspect_all(sl, true);
    cache_from(sl);
    bitair_slot_decision_t dec = policy_for(sl, replace_stock);
    free(sl);
    if (dec != BITAIR_SLOT_OK) {
        free(rq);
        if (dec == BITAIR_SLOT_NEEDS_ACK) {
            snprintf(msg, msg_len, "This update replaces the Heatbit stock copy in the inactive OTA slot. Confirm with replaceStock (factory keeps a stock copy)");
        } else if (dec == BITAIR_SLOT_REFUSE_ONLY_STOCK) {
            snprintf(msg, msg_len, "The inactive OTA slot holds the only Heatbit stock firmware left; refusing to overwrite it");
        } else {
            *status = "500 Internal Server Error";
            snprintf(msg, msg_len, "No inactive OTA slot to write");
        }
        return ESP_FAIL;
    }

    update_lock();
    bitair_dl_start_t sr = bitair_dl_start(&s_dl, tag, s_gs->SYSTEM_MODULE.is_firmware_update);
    if (sr == BITAIR_DL_START_OK) s_gs->SYSTEM_MODULE.is_firmware_update = true;
    update_unlock();
    if (sr != BITAIR_DL_START_OK) {
        free(rq);
        snprintf(msg, msg_len, "Another update is running. Wait until it has finished");
        return ESP_FAIL;
    }
    snprintf(s_gs->SYSTEM_MODULE.firmware_update_filename, 20, "esp-miner.bin");
    snprintf(s_gs->SYSTEM_MODULE.firmware_update_status, 20, "Downloading...");
    // The task owns rq from here and frees it when it ends, which can happen
    // before xTaskCreate returns on the other core: write the answer first.
    snprintf(msg, msg_len, "Downloading %s from %s on the device", rq->tag, rq->repo);
    // TLS needs a larger stack. It stays in internal RAM because flash writes
    // turn the PSRAM cache off.
    if (xTaskCreate(dl_task, "bitair_dl", DL_STACK, rq, 5, NULL) != pdPASS) {
        free(rq);
        dl_fail("Could not start the download task");
        *status = "500 Internal Server Error";
        snprintf(msg, msg_len, "Could not start the download task");
        return ESP_FAIL;
    }
    return ESP_OK;
}

cJSON *bitair_ota_github_status_json(void)
{
    bitair_dl_t d;
    update_lock();
    d = s_dl;
    update_unlock();
    cJSON *o = cJSON_CreateObject();
    if (o == NULL) return NULL;
    cJSON_AddStringToObject(o, "state", bitair_dl_state_name(d.state));
    cJSON_AddStringToObject(o, "tag", d.tag);
    cJSON_AddStringToObject(o, "error", d.error);
    cJSON_AddNumberToObject(o, "received", (double)d.received);
    cJSON_AddNumberToObject(o, "total", (double)d.total);
    cJSON_AddNumberToObject(o, "percent", bitair_dl_percent(&d));
    cJSON_AddBoolToObject(o, "busy", bitair_ota_busy());
    return o;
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
    if (bitair_ota_busy()) {
        snprintf(msg, msg_len, "An update is running. Wait until it has finished");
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
// Stock images for the Heatbit app link setup
// ---------------------------------------------------------------------------
int bitair_ota_stock_images(bitair_stock_image_t *out, int max, bool verify)
{
    if (out == NULL || max <= 0) return 0;
    if (bitair_ota_busy()) return -1;
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_subtype_t subs[3] = {ESP_PARTITION_SUBTYPE_APP_FACTORY, ESP_PARTITION_SUBTYPE_APP_OTA_0,
                                             ESP_PARTITION_SUBTYPE_APP_OTA_1};
    int n = 0;
    for (int i = 0; i < 3 && n < max; i++) {
        const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_APP, subs[i], NULL);
        if (p == NULL || p == running) continue;
        esp_app_desc_t d;
        if (esp_ota_get_partition_description(p, &d) != ESP_OK || strcmp(d.project_name, BITAIR_STOCK_PROJECT) != 0) {
            continue;
        }
        uint32_t len = 0;
        if (verify) {
            esp_image_metadata_t md;
            if (!image_verify(p, &md) || md.image_len == 0 || md.image_len > p->size) {
                ESP_LOGW(TAG, "Stock image in %s does not verify, not used", p->label);
                continue;
            }
            len = md.image_len;
        }
        bitair_stock_image_t *s = &out[n++];
        memset(s, 0, sizeof(*s));
        s->part = p;
        strlcpy(s->version, d.version, sizeof(s->version));
        s->image_len = len;
        memcpy(s->elf_sha256, d.app_elf_sha256, sizeof(s->elf_sha256));
    }
    // An upload that started meanwhile may be rewriting one of them.
    return bitair_ota_busy() ? -1 : n;
}

// ---------------------------------------------------------------------------
// Return to stock
// ---------------------------------------------------------------------------
esp_err_t bitair_ota_return_to_stock(const char **label, char *msg, size_t msg_len)
{
    static char s_label[17];
    if (bitair_ota_busy()) {
        snprintf(msg, msg_len, "An update is running. Wait until it has finished");
        return ESP_ERR_INVALID_STATE;
    }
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
    esp_err_t err = set_boot_locked(sp->part);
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
