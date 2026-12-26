// Host harness for main/bitair/bitair_ota.c: the real upload handler and image
// writer run against a fake flash (factory, ota_0, ota_1), a fake otadata
// (the boot selection), fake NVS and a fake HTTP request. Every call that could
// change what boots next is counted (esp_ota_set_boot_partition, esp_restart,
// the trial record, the early-boot guard), so the tests prove that
// POST /api/system/OTA?storeStockCopy=1 never makes the unit boot the Heatbit
// image it stores.
#include <setjmp.h>
#include <stdarg.h>
#include "ota_stubs.h"
#include "bitair_ota.c"   // statics (trial, early guard) are visible to the tests

static int failures = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------
size_t harness_strlcpy(char *dst, const char *src, size_t size)
{
    size_t n = strlen(src);
    if (size) {
        size_t c = n >= size ? size - 1 : n;
        memcpy(dst, src, c);
        dst[c] = '\0';
    }
    return n;
}

static bool g_quiet = true;
void harness_log(char lvl, const char *tag, const char *fmt, ...)
{
    if (g_quiet) return;
    va_list ap;
    va_start(ap, fmt);
    printf("%c (%s) ", lvl, tag);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

const char *esp_err_to_name(esp_err_t e)
{
    return e == ESP_OK ? "ESP_OK" : "ESP_ERR";
}

// SHA-256 (FIPS 180-4), for the PSA stub and the test images.
static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
    0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
    0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
    0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
    0xc67178f2};
#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha_block(uint32_t h[8], const uint8_t *p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = hh + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
        uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

psa_status_t psa_crypto_init(void) { return PSA_SUCCESS; }

psa_status_t psa_hash_setup(psa_hash_operation_t *op, psa_algorithm_t alg)
{
    if (alg != PSA_ALG_SHA_256) return PSA_ERROR_GENERIC_ERROR;
    static const uint32_t iv[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memset(op, 0, sizeof(*op));
    memcpy(op->h, iv, sizeof(iv));
    op->active = 1;
    return PSA_SUCCESS;
}

psa_status_t psa_hash_update(psa_hash_operation_t *op, const uint8_t *d, size_t n)
{
    if (!op->active) return PSA_ERROR_GENERIC_ERROR;
    op->len += n;
    while (n > 0) {
        size_t c = 64 - op->n < n ? 64 - op->n : n;
        memcpy(op->buf + op->n, d, c);
        op->n += c;
        d += c;
        n -= c;
        if (op->n == 64) {
            sha_block(op->h, op->buf);
            op->n = 0;
        }
    }
    return PSA_SUCCESS;
}

psa_status_t psa_hash_finish(psa_hash_operation_t *op, uint8_t *out, size_t out_size, size_t *out_len)
{
    if (!op->active || out_size < 32) return PSA_ERROR_GENERIC_ERROR;
    uint64_t bits = op->len * 8;
    uint8_t pad = 0x80, zero = 0;
    uint64_t keep = op->len;
    psa_hash_update(op, &pad, 1);
    while (op->n != 56) psa_hash_update(op, &zero, 1);
    uint8_t lb[8];
    for (int i = 0; i < 8; i++) lb[i] = (uint8_t)(bits >> (56 - 8 * i));
    psa_hash_update(op, lb, 8);
    op->len = keep;
    for (int i = 0; i < 8; i++) {
        out[4 * i] = (uint8_t)(op->h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(op->h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(op->h[i] >> 8);
        out[4 * i + 3] = (uint8_t)op->h[i];
    }
    *out_len = 32;
    op->active = 0;
    return PSA_SUCCESS;
}

psa_status_t psa_hash_abort(psa_hash_operation_t *op)
{
    op->active = 0;
    return PSA_SUCCESS;
}

static void sha256(const uint8_t *d, size_t n, uint8_t out[32])
{
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    size_t l = 0;
    psa_hash_setup(&op, PSA_ALG_SHA_256);
    psa_hash_update(&op, d, n);
    psa_hash_finish(&op, out, 32, &l);
}

static void to_hex(const uint8_t in[32], char out[65])
{
    for (int i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", in[i]);
}

// ---------------------------------------------------------------------------
// FreeRTOS, timer, system
// ---------------------------------------------------------------------------
static StaticSemaphore_t g_sem[16];
static int g_sem_n;
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *b) { return b; }
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return g_sem_n < 16 ? &g_sem[g_sem_n++] : NULL; }
static SemaphoreHandle_t g_held[8];   // taken mutexes: taking one twice would deadlock
static int g_held_n, g_lock_errors;
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t t)
{
    (void)t;
    for (int i = 0; i < g_held_n; i++) if (g_held[i] == s) g_lock_errors++;
    if (g_held_n < 8) g_held[g_held_n++] = s; else g_lock_errors++;
    return 1;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t s)
{
    for (int i = g_held_n - 1; i >= 0; i--) {
        if (g_held[i] != s) continue;
        g_held[i] = g_held[--g_held_n];
        return 1;
    }
    g_lock_errors++;
    return 1;
}
void vTaskDelay(TickType_t t) { (void)t; }
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t t) { (void)t; return 0; }
static int g_task_creates;
static bool g_task_ok;            // xTaskCreate works: the task is kept in g_task_fn
static void (*g_task_fn)(void *);
BaseType_t xTaskCreate(void (*fn)(void *), const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *h)
{
    (void)name; (void)stack; (void)arg; (void)prio; (void)h;
    g_task_creates++;
    if (!g_task_ok) return 0;
    g_task_fn = fn;
    return pdPASS;
}
void vTaskDelete(TaskHandle_t t) { (void)t; }
static int64_t g_now = 1000000;
int64_t esp_timer_get_time(void) { return g_now; }
// One timer. run_until fires it when due and then runs the task it created.
struct harness_timer { esp_timer_create_args_t args; int64_t due; };
static struct harness_timer g_timer;
static bool g_in_timer;          // no flash or NVS writes from a timer callback
static int g_timer_writes;
esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out)
{
    g_timer = (struct harness_timer){.args = *args};
    *out = &g_timer;
    return ESP_OK;
}
esp_err_t esp_timer_start_once(esp_timer_handle_t t, uint64_t timeout_us)
{
    t->due = g_now + (int64_t)timeout_us;
    return ESP_OK;
}
static esp_reset_reason_t g_reset = ESP_RST_POWERON;
esp_reset_reason_t esp_reset_reason(void) { return g_reset; }
static int g_restarts;
static jmp_buf *g_restart_jmp;   // set: esp_restart doesn't return, like on the device
void esp_restart(void)
{
    g_restarts++;
    if (g_restart_jmp != NULL) longjmp(*g_restart_jmp, 1);
}
void *heap_caps_calloc(size_t n, size_t size, uint32_t caps) { (void)caps; return calloc(n, size); }

// ---------------------------------------------------------------------------
// Fake flash and otadata
// ---------------------------------------------------------------------------
#define SLOT_SIZE (256 * 1024)
static const esp_partition_t P_FACTORY = {ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, 0x10000, SLOT_SIZE, 4096, "factory"};
static const esp_partition_t P_OTA0 = {ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, 0x710000, SLOT_SIZE, 4096, "ota_0"};
static const esp_partition_t P_OTA1 = {ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, 0xb10000, SLOT_SIZE, 4096, "ota_1"};
static const esp_partition_t *const PARTS[3] = {&P_FACTORY, &P_OTA0, &P_OTA1};
static uint8_t g_flash[3][SLOT_SIZE];

static const esp_partition_t *g_running, *g_boot, *g_next_override;
static int g_set_boot, g_erases, g_ota_begins;
static int g_flip_read_at = -1;   // >=0: esp_partition_read returns this byte flipped (read-back test)

static int part_index(const esp_partition_t *p)
{
    for (int i = 0; i < 3; i++) if (p == PARTS[i]) return i;
    return -1;
}

const esp_partition_t *esp_partition_find_first(esp_partition_type_t type, esp_partition_subtype_t subtype, const char *label)
{
    if (type != ESP_PARTITION_TYPE_APP) return NULL;
    for (int i = 0; i < 3; i++) {
        if (subtype != ESP_PARTITION_SUBTYPE_ANY && PARTS[i]->subtype != subtype) continue;
        if (label != NULL && strcmp(label, PARTS[i]->label) != 0) continue;
        return PARTS[i];
    }
    return NULL;
}

esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t off, size_t len)
{
    int i = part_index(p);
    if (i < 0 || off + len > p->size) return ESP_ERR_INVALID_ARG;
    memset(g_flash[i] + off, 0xff, len);
    g_erases++;
    return ESP_OK;
}

esp_err_t esp_partition_read(const esp_partition_t *p, size_t off, void *dst, size_t len)
{
    int i = part_index(p);
    if (i < 0 || off + len > p->size) return ESP_ERR_INVALID_ARG;
    memcpy(dst, g_flash[i] + off, len);
    if (g_flip_read_at >= 0 && (size_t)g_flip_read_at >= off && (size_t)g_flip_read_at < off + len) {
        ((uint8_t *)dst)[g_flip_read_at - off] ^= 0x01;
    }
    return ESP_OK;
}

// Test image: ESP header (magic, chip id), app description at 32, the length
// in bytes 4..7, payload, and a SHA-256 over everything before it at the end
// (the fake "image hash" that verification checks).
static bool slot_image_ok(int i, uint32_t *len_out)
{
    const uint8_t *b = g_flash[i];
    bitair_img_desc_t d;
    if (!bitair_img_parse(b, 512, &d)) return false;
    uint32_t len = (uint32_t)b[4] | (uint32_t)b[5] << 8 | (uint32_t)b[6] << 16 | (uint32_t)b[7] << 24;
    if (len < 512 || len > SLOT_SIZE) return false;
    uint8_t h[32];
    sha256(b, len - 32, h);
    if (memcmp(h, b + len - 32, 32) != 0) return false;
    if (len_out) *len_out = len;
    return true;
}

esp_err_t esp_image_verify(esp_image_load_mode_t mode, const esp_partition_pos_t *pos, esp_image_metadata_t *md)
{
    (void)mode;
    for (int i = 0; i < 3; i++) {
        if (PARTS[i]->address == pos->offset) {
            uint32_t len = 0;
            if (!slot_image_ok(i, &len)) return ESP_ERR_OTA_VALIDATE_FAILED;
            if (md) md->image_len = len;
            return ESP_OK;
        }
    }
    return ESP_ERR_NOT_FOUND;
}

static struct {
    bool open;
    int slot;
    size_t off;
} g_ota;

esp_err_t esp_ota_begin(const esp_partition_t *p, size_t size, esp_ota_handle_t *h)
{
    (void)size;
    int i = part_index(p);
    // Same rules as ESP-IDF: OTA slots only, never the running one.
    if (i <= 0) return ESP_ERR_INVALID_ARG;
    if (p == g_running) return ESP_ERR_INVALID_STATE;
    memset(g_flash[i], 0xff, SLOT_SIZE);
    g_ota.open = true;
    g_ota.slot = i;
    g_ota.off = 0;
    g_ota_begins++;
    *h = 1;
    return ESP_OK;
}

// Runs once after the first chunk is written (then clears itself): stands in
// for another task that checks the slots while the write is in progress.
static void (*g_write_hook)(void);

esp_err_t esp_ota_write(esp_ota_handle_t h, const void *data, size_t len)
{
    if (h != 1 || !g_ota.open || g_ota.off + len > SLOT_SIZE) return ESP_FAIL;
    memcpy(g_flash[g_ota.slot] + g_ota.off, data, len);
    g_ota.off += len;
    if (g_write_hook != NULL) {
        void (*hook)(void) = g_write_hook;
        g_write_hook = NULL;
        hook();
    }
    return ESP_OK;
}

esp_err_t esp_ota_end(esp_ota_handle_t h)
{
    if (h != 1 || !g_ota.open) return ESP_ERR_NOT_FOUND;
    g_ota.open = false;
    return slot_image_ok(g_ota.slot, NULL) ? ESP_OK : ESP_ERR_OTA_VALIDATE_FAILED;
}

esp_err_t esp_ota_abort(esp_ota_handle_t h)
{
    (void)h;
    g_ota.open = false;
    return ESP_OK;
}

static void (*g_set_boot_hook)(void);   // another task, while the boot slot is selected
esp_err_t esp_ota_set_boot_partition(const esp_partition_t *p)
{
    g_set_boot++;
    if (g_in_timer) g_timer_writes++;
    if (g_set_boot_hook != NULL) g_set_boot_hook();
    int i = part_index(p);
    if (i < 0 || !slot_image_ok(i, NULL)) return ESP_ERR_OTA_VALIDATE_FAILED;
    g_boot = p;
    return ESP_OK;
}

const esp_partition_t *esp_ota_get_running_partition(void) { return g_running; }
const esp_partition_t *esp_ota_get_boot_partition(void) { return g_boot; }

const esp_partition_t *esp_ota_get_next_update_partition(const esp_partition_t *start)
{
    (void)start;
    if (g_next_override) return g_next_override;
    return g_running == &P_OTA0 ? &P_OTA1 : &P_OTA0;
}

esp_err_t esp_ota_get_partition_description(const esp_partition_t *p, esp_app_desc_t *d)
{
    int i = part_index(p);
    bitair_img_desc_t desc;
    if (i < 0 || !bitair_img_parse(g_flash[i], 512, &desc)) return ESP_ERR_NOT_FOUND;
    memset(d, 0, sizeof(*d));
    d->magic_word = BITAIR_APP_DESC_MAGIC;
    strlcpy(d->version, desc.version, sizeof(d->version));
    strlcpy(d->project_name, desc.project, sizeof(d->project_name));
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// Wi-Fi, lock, HTTP client (unused), NVS, misc
// ---------------------------------------------------------------------------
static wifi_mode_t g_wifi_mode = WIFI_MODE_STA;
esp_err_t esp_wifi_get_mode(wifi_mode_t *m) { *m = g_wifi_mode; return ESP_OK; }
static bool g_wifi_up = true;
bool wifi_is_connected(void) { return g_wifi_up; }

static bitair_lock_t g_lock = {.state = BITAIR_LOCK_UNLOCKED};
const bitair_lock_t *bitair_lock_get(void) { return &g_lock; }
bool bitair_lock_blocks_ota(void) { return g_lock.block_ota; }

esp_err_t esp_crt_bundle_attach(void *conf) { (void)conf; return ESP_OK; }
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *c) { (void)c; return NULL; }
esp_err_t esp_http_client_open(esp_http_client_handle_t c, int len) { (void)c; (void)len; return ESP_FAIL; }
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t c) { (void)c; return -1; }
int esp_http_client_get_status_code(esp_http_client_handle_t c) { (void)c; return 0; }
bool esp_http_client_is_chunked_response(esp_http_client_handle_t c) { (void)c; return false; }
int esp_http_client_read(esp_http_client_handle_t c, char *buf, int len) { (void)c; (void)buf; (void)len; return -1; }
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c) { (void)c; return ESP_OK; }

static uint8_t g_nvs_trial[sizeof(bitair_trial_rec_t)];
static bool g_nvs_trial_set;
static int g_trial_writes;
static esp_err_t g_nvs_set_err, g_nvs_commit_err;   // not ESP_OK: the write fails (NVS full)
esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h)
{
    (void)mode;
    if (strcmp(ns, TRIAL_NS) != 0) return ESP_ERR_NOT_FOUND;
    *h = 7;
    return ESP_OK;
}
esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len)
{
    (void)h;
    if (strcmp(key, TRIAL_KEY) != 0 || !g_nvs_trial_set) return ESP_ERR_NOT_FOUND;
    if (*len < sizeof(g_nvs_trial)) return ESP_ERR_INVALID_ARG;
    memcpy(out, g_nvs_trial, sizeof(g_nvs_trial));
    *len = sizeof(g_nvs_trial);
    return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *v, size_t len)
{
    (void)h;
    if (strcmp(key, TRIAL_KEY) != 0 || len != sizeof(g_nvs_trial)) return ESP_ERR_INVALID_ARG;
    if (g_in_timer) g_timer_writes++;
    if (g_nvs_set_err != ESP_OK) return g_nvs_set_err;
    memcpy(g_nvs_trial, v, len);
    g_nvs_trial_set = true;
    g_trial_writes++;
    return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return g_nvs_commit_err; }
void nvs_close(nvs_handle_t h) { (void)h; }
char *nvs_config_get_string(int key) { (void)key; return NULL; }
static int g_www_resets, g_fp_emptied;
void nvs_config_set_bool(int key, bool value) { if (key == NVS_CONFIG_USE_CUSTOM_WWW && !value) g_www_resets++; }
void SYSTEM_reset_custom_www(void) { g_www_resets++; g_fp_emptied++; }   // also empties last_fw_fp

// ---------------------------------------------------------------------------
// HTTP request
// ---------------------------------------------------------------------------
int httpd_req_recv(httpd_req_t *r, char *buf, size_t len)
{
    size_t left = r->content_len - r->body_off;
    if (r->fail_after > 0 && r->body_off >= (size_t)r->fail_after) return -1;
    g_now += r->recv_us;
    if (left == 0) return 0;
    size_t n = len < left ? len : left;
    if (n > 1500) n = 1500;   // like TCP segments
    memcpy(buf, r->body + r->body_off, n);
    r->body_off += n;
    return (int)n;
}

esp_err_t httpd_req_get_url_query_str(httpd_req_t *r, char *buf, size_t len)
{
    if (r->query == NULL || strlen(r->query) >= len) return ESP_ERR_NOT_FOUND;
    strlcpy(buf, r->query, len);
    return ESP_OK;
}

esp_err_t httpd_query_key_value(const char *q, const char *key, char *val, size_t len)
{
    size_t kl = strlen(key);
    const char *p = q;
    while (p && *p) {
        const char *amp = strchr(p, '&');
        size_t pl = amp ? (size_t)(amp - p) : strlen(p);
        if (pl > kl && strncmp(p, key, kl) == 0 && p[kl] == '=') {
            size_t vl = pl - kl - 1;
            if (vl >= len) return ESP_FAIL;
            memcpy(val, p + kl + 1, vl);
            val[vl] = '\0';
            return ESP_OK;
        }
        p = amp ? amp + 1 : NULL;
    }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *r, const char *field, char *val, size_t len)
{
    if (strcmp(field, "X-Image-SHA256") != 0 || r->sha_header == NULL || strlen(r->sha_header) >= len) return ESP_ERR_NOT_FOUND;
    strlcpy(val, r->sha_header, len);
    return ESP_OK;
}

esp_err_t httpd_resp_set_type(httpd_req_t *r, const char *type) { strlcpy(r->type, type, sizeof(r->type)); return ESP_OK; }
esp_err_t httpd_resp_sendstr(httpd_req_t *r, const char *s) { strlcpy(r->resp, s, sizeof(r->resp)); return ESP_OK; }
esp_err_t set_cors_headers(httpd_req_t *r) { (void)r; return ESP_OK; }
esp_err_t HTTP_send_json_error(httpd_req_t *r, const char *status, const char *msg)
{
    strlcpy(r->status, status, sizeof(r->status));
    strlcpy(r->resp, msg, sizeof(r->resp));
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// Test images and unit setup
// ---------------------------------------------------------------------------
typedef struct {
    uint8_t *data;
    size_t len;
    uint8_t sha[32];
    char hex[65];
} img_t;

static void make_img(img_t *im, const char *project, const char *version, size_t len, bool marker, uint32_t seed)
{
    im->len = len;
    im->data = malloc(len);
    uint32_t x = seed * 2654435761u + 1;
    for (size_t i = 0; i < len; i++) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        im->data[i] = (uint8_t)x;
    }
    memset(im->data, 0, 32 + 112);
    im->data[0] = BITAIR_IMG_HEADER_MAGIC;
    im->data[4] = (uint8_t)len; im->data[5] = (uint8_t)(len >> 8); im->data[6] = (uint8_t)(len >> 16); im->data[7] = (uint8_t)(len >> 24);
    im->data[12] = BITAIR_CHIP_ID_ESP32S3;
    uint8_t *d = im->data + BITAIR_IMG_APP_DESC_OFFSET;
    d[0] = 0x32; d[1] = 0x54; d[2] = 0xcd; d[3] = 0xab;
    strncpy((char *)d + 16, version, 31);
    strncpy((char *)d + 48, project, 31);
    // An unrelated string at 144: the head must not be all zeros after the desc.
    if (marker) memcpy(im->data + len / 2, BITAIR_IMAGE_MARKER, strlen(BITAIR_IMAGE_MARKER));
    sha256(im->data, len - 32, im->data + len - 32);
    sha256(im->data, len, im->sha);
    to_hex(im->sha, im->hex);
}

static void put_slot(const esp_partition_t *p, const img_t *im)
{
    int i = part_index(p);
    memset(g_flash[i], 0xff, SLOT_SIZE);
    memcpy(g_flash[i], im->data, im->len);
}

static img_t STOCK30, STOCK38, AIR_OLD, AIR_NEW, UPSTREAM, FOREIGN, STOCK_BAD, HUGE;
static GlobalState G;

// The owner's unit after an AxeAir update: factory Heatbit 0.0.30, the new
// AxeAir running from ota_1 (committed), the previous AxeAir in ota_0.
static void unit_reset(void)
{
    memset(g_flash, 0xff, sizeof(g_flash));
    put_slot(&P_FACTORY, &STOCK30);
    put_slot(&P_OTA0, &AIR_OLD);
    put_slot(&P_OTA1, &AIR_NEW);
    g_running = g_boot = &P_OTA1;
    g_next_override = NULL;
    g_set_boot = g_restarts = g_erases = g_ota_begins = g_trial_writes = g_www_resets = g_fp_emptied = 0;
    g_flip_read_at = -1;
    g_wifi_mode = WIFI_MODE_STA;
    g_lock = (bitair_lock_t){.state = BITAIR_LOCK_UNLOCKED};
    g_reset = ESP_RST_SW;
    memset(&G, 0, sizeof(G));
    bitair_ota_set_global(&G);
    // Committed trial record of the running build.
    bitair_trial_rec_t r = {.state = BITAIR_TRIAL_COMMITTED};
    strcpy(r.prev, "ota_0");
    strcpy(r.next, "ota_1");
    memcpy(g_nvs_trial, &r, sizeof(r));
    g_nvs_trial_set = true;
    memset(&s_early, 0, sizeof(s_early));
    s_trial_active = false;
    bitair_ota_boot_check();
    g_trial_writes = 0;
    verify_cache_drop();
    bitair_ota_refresh_slots();
}

static esp_err_t upload(httpd_req_t *r, const img_t *im, const char *query, const char *sha)
{
    memset(r, 0, sizeof(*r));
    r->content_len = im->len;
    r->body = im->data;
    r->query = query;
    r->sha_header = sha;
    return bitair_ota_upload(r, &G);
}

static bool slot_holds(const esp_partition_t *p, const img_t *im)
{
    return memcmp(g_flash[part_index(p)], im->data, im->len) == 0;
}

static bool slot_header_erased(const esp_partition_t *p)
{
    const uint8_t *b = g_flash[part_index(p)];
    for (int i = 0; i < 4096; i++) if (b[i] != 0xff) return false;
    return true;
}

// Nothing that decides the next boot changed, and nothing restarted.
static bool boot_untouched(void)
{
    return g_set_boot == 0 && g_restarts == 0 && g_boot == g_running && g_trial_writes == 0 && !bitair_early_armed(&s_early) &&
           g_www_resets == 0 && !G.SYSTEM_MODULE.is_firmware_update;
}

static int json_num(cJSON *o, const char *k)
{
    cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsNumber(v) ? v->valueint : -1;
}

static const char *json_str(cJSON *o, const char *k)
{
    cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsString(v) ? v->valuestring : "";
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------
static void test_sha_stub(void)
{
    uint8_t h[32];
    char hex[65];
    sha256((const uint8_t *)"abc", 3, h);
    to_hex(h, hex);
    CHECK(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
}

static void test_store_stock_copy(void)
{
    unit_reset();
    httpd_req_t r;
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1", STOCK38.hex) == ESP_OK);
    CHECK(r.status[0] == '\0');
    CHECK(slot_holds(&P_OTA0, &STOCK38));
    CHECK(boot_untouched());
    CHECK(g_running == &P_OTA1 && g_boot == &P_OTA1);
    CHECK(strcmp(r.type, "application/json") == 0);
    cJSON *o = cJSON_Parse(r.resp);
    CHECK(o != NULL);
    if (o) {
        CHECK(strcmp(json_str(o, "slot"), "ota_0") == 0);
        CHECK(strcmp(json_str(o, "version"), "0.0.38") == 0);
        CHECK(strcmp(json_str(o, "sha256"), STOCK38.hex) == 0);
        CHECK(cJSON_IsFalse(cJSON_GetObjectItem(o, "restart")));
        cJSON_Delete(o);
    }
    CHECK(strcmp(G.SYSTEM_MODULE.firmware_update_status, "Stored") == 0);
    // The slot summary sees the stored copy right away.
    cJSON *info = cJSON_CreateObject();
    bitair_ota_add_json(info);
    CHECK(json_num(info, "otaTargetHoldsStock") == 1);
    CHECK(strcmp(json_str(info, "otaTarget"), "ota_0") == 0);
    CHECK(strcmp(json_str(info, "stockSlot"), "ota_0") == 0);
    CHECK(strcmp(json_str(info, "stockVersion"), "0.0.38") == 0);
    CHECK(strcmp(json_str(info, "otaStockFallback"), "factory") == 0);
    CHECK(strcmp(json_str(info, "otaPolicy"), "replace-stock-ack-required") == 0);
    CHECK(strcmp(json_str(info, "otaTrialState"), "committed") == 0);
    cJSON_Delete(info);
    cJSON *st = bitair_ota_status_json();
    cJSON *slots = cJSON_GetObjectItem(st, "slots");
    cJSON *s1 = cJSON_GetArrayItem(slots, 1);
    CHECK(strcmp(json_str(s1, "label"), "ota_0") == 0 && strcmp(json_str(s1, "kind"), "stock") == 0);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(s1, "verified")));
    cJSON_Delete(st);

    // A later AxeAir update asks once before replacing it.
    CHECK(upload(&r, &AIR_NEW, NULL, AIR_NEW.hex) == ESP_FAIL);
    CHECK(strcmp(r.status, "409 Conflict") == 0 && strstr(r.resp, "replaceStock") != NULL);
    CHECK(slot_holds(&P_OTA0, &STOCK38));
    CHECK(g_set_boot == 0 && g_restarts == 0);
    CHECK(upload(&r, &AIR_NEW, "replaceStock=1", AIR_NEW.hex) == ESP_OK);
    CHECK(slot_holds(&P_OTA0, &AIR_NEW));
    CHECK(g_set_boot == 1 && g_boot == &P_OTA0 && g_restarts == 1);
    bitair_trial_rec_t rec;
    memcpy(&rec, g_nvs_trial, sizeof(rec));
    CHECK(rec.state == BITAIR_TRIAL_PENDING && strcmp(rec.next, "ota_0") == 0 && strcmp(rec.prev, "ota_1") == 0);
}

static void test_store_refuses_other_images(void)
{
    const img_t *bad[] = {&AIR_NEW, &UPSTREAM, &FOREIGN};
    for (int i = 0; i < 3; i++) {
        unit_reset();
        httpd_req_t r;
        CHECK(upload(&r, bad[i], "storeStockCopy=1", bad[i]->hex) == ESP_FAIL);
        CHECK(strcmp(r.status, "400 Bad Request") == 0 && strstr(r.resp, "Heatbit stock image") != NULL);
        CHECK(slot_holds(&P_OTA0, &AIR_OLD));   // refused at the head: nothing erased
        CHECK(g_ota_begins == 0 && g_erases == 0);
        CHECK(boot_untouched());
    }
    // Not an app image at all.
    unit_reset();
    img_t junk = STOCK38;
    uint8_t *copy = malloc(junk.len);
    memcpy(copy, junk.data, junk.len);
    copy[0] = 0x00;
    junk.data = copy;
    httpd_req_t r;
    CHECK(upload(&r, &junk, "storeStockCopy=1", junk.hex) == ESP_FAIL);
    CHECK(strcmp(r.status, "400 Bad Request") == 0 && g_ota_begins == 0 && boot_untouched());
    free(copy);
}

static void test_store_refuses_running_target(void)
{
    // The next OTA slot is the running one (no inactive slot).
    unit_reset();
    g_next_override = &P_OTA1;
    httpd_req_t r;
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1", STOCK38.hex) == ESP_FAIL);
    CHECK(strcmp(r.status, "409 Conflict") == 0);
    CHECK(slot_holds(&P_OTA1, &AIR_NEW) && slot_holds(&P_OTA0, &AIR_OLD));
    CHECK(g_ota_begins == 0 && boot_untouched());

    // factory as target is refused too.
    unit_reset();
    g_next_override = &P_FACTORY;
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1", STOCK38.hex) == ESP_FAIL);
    CHECK(g_ota_begins == 0 && slot_holds(&P_FACTORY, &STOCK30) && boot_untouched());

    // otadata already selects the inactive slot (a pending boot change):
    // writing there would make the next restart boot the stock image.
    unit_reset();
    g_boot = &P_OTA0;
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1", STOCK38.hex) == ESP_FAIL);
    CHECK(strcmp(r.status, "409 Conflict") == 0 && strstr(r.resp, "next boot") != NULL);
    CHECK(slot_holds(&P_OTA0, &AIR_OLD) && g_ota_begins == 0 && g_set_boot == 0 && g_restarts == 0);
}

static void test_store_prechecks(void)
{
    httpd_req_t r;
    // No checksum header.
    unit_reset();
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1", NULL) == ESP_FAIL);
    CHECK(strcmp(r.status, "400 Bad Request") == 0 && strstr(r.resp, "X-Image-SHA256") != NULL);
    CHECK(g_ota_begins == 0 && boot_untouched());
    // Both modes at once.
    unit_reset();
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1&returnToStock=1", STOCK38.hex) == ESP_FAIL);
    CHECK(strcmp(r.status, "400 Bad Request") == 0 && g_ota_begins == 0 && boot_untouched());
    // AP mode.
    unit_reset();
    g_wifi_mode = WIFI_MODE_APSTA;
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1", STOCK38.hex) == ESP_FAIL);
    CHECK(strstr(r.resp, "AP mode") != NULL && g_ota_begins == 0 && boot_untouched());
    // Any chip lock.
    unit_reset();
    g_lock.state = BITAIR_LOCK_LOCKED;
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1", STOCK38.hex) == ESP_FAIL);
    CHECK(strcmp(r.status, "409 Conflict") == 0 && strstr(r.resp, "lock") != NULL && g_ota_begins == 0 && boot_untouched());
    unit_reset();
    g_lock.block_ota = true;
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1", STOCK38.hex) == ESP_FAIL);
    CHECK(g_ota_begins == 0 && boot_untouched());
    // Another update running.
    unit_reset();
    G.SYSTEM_MODULE.is_firmware_update = true;
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1", STOCK38.hex) == ESP_FAIL);
    CHECK(strcmp(r.status, "409 Conflict") == 0 && strstr(r.resp, "Another update") != NULL);
    CHECK(g_ota_begins == 0 && g_set_boot == 0 && g_restarts == 0 && slot_holds(&P_OTA0, &AIR_OLD));
    // The running build is still on trial: ota_0 is its way back.
    unit_reset();
    bitair_trial_rec_t t = {.state = BITAIR_TRIAL_PENDING};
    strcpy(t.prev, "ota_0");
    strcpy(t.next, "ota_1");
    memcpy(g_nvs_trial, &t, sizeof(t));
    bitair_ota_boot_check();
    CHECK(s_trial_active);
    g_trial_writes = 0;
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1", STOCK38.hex) == ESP_FAIL);
    CHECK(strcmp(r.status, "409 Conflict") == 0 && strstr(r.resp, "trial") != NULL);
    CHECK(g_ota_begins == 0 && g_set_boot == 0 && g_restarts == 0 && slot_holds(&P_OTA0, &AIR_OLD));
    // Early-boot guard armed (trial before NVS).
    unit_reset();
    bitair_early_arm(&s_early, "ota_0", "ota_1");
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1", STOCK38.hex) == ESP_FAIL);
    CHECK(strstr(r.resp, "trial") != NULL && g_ota_begins == 0 && g_set_boot == 0 && g_restarts == 0);
}

static void test_store_failures_after_erase(void)
{
    httpd_req_t r;
    // Checksum mismatch: slot written, then the header erased again.
    unit_reset();
    char wrong[65];
    strcpy(wrong, STOCK38.hex);
    wrong[0] = wrong[0] == '0' ? '1' : '0';
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1", wrong) == ESP_FAIL);
    CHECK(strcmp(r.status, "400 Bad Request") == 0 && strstr(r.resp, "SHA-256") != NULL);
    CHECK(slot_header_erased(&P_OTA0) && boot_untouched());
    // Image hash inside the image broken (ESP-IDF validation fails).
    unit_reset();
    CHECK(upload(&r, &STOCK_BAD, "storeStockCopy=1", STOCK_BAD.hex) == ESP_FAIL);
    CHECK(strstr(r.resp, "validation") != NULL && slot_header_erased(&P_OTA0) && boot_untouched());
    // Read-back from flash differs from what was received.
    unit_reset();
    g_flip_read_at = 70000;
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1", STOCK38.hex) == ESP_FAIL);
    CHECK(strstr(r.resp, "Read-back") != NULL);
    g_flip_read_at = -1;
    CHECK(slot_header_erased(&P_OTA0) && boot_untouched());
    // Connection breaks mid-upload.
    unit_reset();
    memset(&r, 0, sizeof(r));
    r.content_len = STOCK38.len;
    r.body = STOCK38.data;
    r.query = "storeStockCopy=1";
    r.sha_header = STOCK38.hex;
    r.fail_after = 30000;
    CHECK(bitair_ota_upload(&r, &G) == ESP_FAIL);
    CHECK(slot_header_erased(&P_OTA0) && boot_untouched());
    // Too large for the slot: refused before erasing.
    unit_reset();
    CHECK(upload(&r, &HUGE, "storeStockCopy=1", HUGE.hex) == ESP_FAIL);
    CHECK(g_ota_begins == 0 && slot_holds(&P_OTA0, &AIR_OLD) && boot_untouched());
}

static void test_store_slot_policy(void)
{
    httpd_req_t r;
    // ota_0 already holds a stock copy and factory holds another: same
    // one-time confirmation as any other write over a stock copy.
    unit_reset();
    put_slot(&P_OTA0, &STOCK38);
    verify_cache_drop();
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1", STOCK38.hex) == ESP_FAIL);
    CHECK(strcmp(r.status, "409 Conflict") == 0 && g_ota_begins == 0);
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1&replaceStock=1", STOCK38.hex) == ESP_OK);
    CHECK(slot_holds(&P_OTA0, &STOCK38) && boot_untouched());
    // ota_0 holds the only stock copy (factory doesn't verify): refused.
    unit_reset();
    put_slot(&P_OTA0, &STOCK38);
    put_slot(&P_FACTORY, &STOCK_BAD);
    verify_cache_drop();
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1&replaceStock=1", STOCK38.hex) == ESP_FAIL);
    CHECK(strstr(r.resp, "only Heatbit stock") != NULL && g_ota_begins == 0 && boot_untouched());
    // Running from ota_0 this time, target ota_1.
    unit_reset();
    put_slot(&P_OTA0, &AIR_NEW);
    put_slot(&P_OTA1, &AIR_OLD);
    g_running = g_boot = &P_OTA0;
    verify_cache_drop();
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1", STOCK38.hex) == ESP_OK);
    CHECK(slot_holds(&P_OTA1, &STOCK38) && slot_holds(&P_OTA0, &AIR_NEW) && boot_untouched());
}

// The boot-time slot refresh runs while a store writes the same slot: it
// caches "not valid" for the half-written image. The store must not leave
// that behind, or the next install would overwrite the stored copy without
// replaceStock (findings A-1).
static void test_store_during_slot_refresh(void)
{
    httpd_req_t r;
    unit_reset();
    g_write_hook = bitair_ota_refresh_slots;
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1", STOCK38.hex) == ESP_OK);
    CHECK(g_write_hook == NULL);   // the hook ran during the write
    CHECK(slot_holds(&P_OTA0, &STOCK38) && boot_untouched());
    cJSON *info = cJSON_CreateObject();
    bitair_ota_add_json(info);
    CHECK(json_num(info, "otaTargetHoldsStock") == 1);
    CHECK(strcmp(json_str(info, "stockSlot"), "ota_0") == 0);
    CHECK(strcmp(json_str(info, "otaPolicy"), "replace-stock-ack-required") == 0);
    cJSON_Delete(info);
    CHECK(upload(&r, &AIR_NEW, NULL, AIR_NEW.hex) == ESP_FAIL);
    CHECK(strcmp(r.status, "409 Conflict") == 0 && strstr(r.resp, "replaceStock") != NULL);
    CHECK(slot_holds(&P_OTA0, &STOCK38) && g_set_boot == 0 && g_restarts == 0);
    // A refused store whose first sector gets erased leaves no stale
    // "valid" entry either.
    unit_reset();
    put_slot(&P_OTA0, &STOCK38);
    verify_cache_drop();
    bitair_ota_refresh_slots();               // caches ota_0 as a valid stock copy
    char wrong[65];
    strcpy(wrong, STOCK38.hex);
    wrong[0] = wrong[0] == '0' ? '1' : '0';
    CHECK(upload(&r, &STOCK38, "storeStockCopy=1&replaceStock=1", wrong) == ESP_FAIL);
    CHECK(slot_header_erased(&P_OTA0));
    info = cJSON_CreateObject();
    bitair_ota_add_json(info);
    CHECK(json_num(info, "otaTargetHoldsStock") == 0);
    CHECK(strcmp(json_str(info, "stockSlot"), "factory") == 0);
    cJSON_Delete(info);
}

// The other modes still select the slot and restart (proves the counters).
static void test_other_modes_unchanged(void)
{
    httpd_req_t r;
    unit_reset();
    CHECK(upload(&r, &STOCK38, "returnToStock=1", STOCK38.hex) == ESP_OK);
    CHECK(g_set_boot == 1 && g_boot == &P_OTA0 && g_restarts == 1);
    unit_reset();
    CHECK(upload(&r, &STOCK38, NULL, STOCK38.hex) == ESP_FAIL);
    CHECK(strstr(r.resp, "Return to Heatbit") != NULL && g_ota_begins == 0 && boot_untouched());
    unit_reset();
    CHECK(upload(&r, &UPSTREAM, NULL, UPSTREAM.hex) == ESP_FAIL);   // no marker: erased again
    CHECK(slot_header_erased(&P_OTA0) && g_set_boot == 0 && g_restarts == 0);
    unit_reset();
    CHECK(upload(&r, &AIR_NEW, NULL, AIR_NEW.hex) == ESP_OK);
    CHECK(g_set_boot == 1 && g_boot == &P_OTA0 && g_restarts == 1 && bitair_early_armed(&s_early));
    CHECK(g_www_resets == 1 && g_fp_emptied == 0);   // last_fw_fp stays (findings L6-1)
}

// A restart: RAM is lost, RTC memory (s_early) and NVS stay, and the slot that
// otadata selects boots. nvs_up: the build gets past NVS init. Follows the
// restart that a rollback makes.
static void reboot_unit(esp_reset_reason_t first_why, bool first_nvs_up)
{
    static jmp_buf jb;
    volatile esp_reset_reason_t why = first_why;   // volatile: changed around the longjmp
    volatile bool nvs_up = first_nvs_up;
    for (volatile int i = 0; i < 4; i++) {
        g_running = g_boot;
        g_reset = why;
        g_now = 1000000;
        memset(&g_timer, 0, sizeof(g_timer));
        g_task_fn = NULL;
        g_held_n = 0;
        s_http_up = false;
        s_trial_active = false;
        memset(&s_trial, 0, sizeof(s_trial));
        memset(&s_trial_rt, 0, sizeof(s_trial_rt));
        s_trial_polled_us = 0;
        memset(&G, 0, sizeof(G));
        verify_cache_drop();
        if (setjmp(jb) == 0) {
            g_restart_jmp = &jb;
            bitair_ota_early_boot_guard();
            if (nvs_up) bitair_ota_boot_check();
            g_restart_jmp = NULL;
            return;
        }
        g_restart_jmp = NULL;
        why = ESP_RST_SW;
        nvs_up = true;          // back on the previous build
    }
    CHECK(!"no restart loop");
}

static void install_new(void)
{
    httpd_req_t r;
    unit_reset();
    CHECK(upload(&r, &AIR_NEW, NULL, AIR_NEW.hex) == ESP_OK);
    CHECK(g_boot == &P_OTA0);
}

// Findings OTA-1: the early guard and the NVS trial chained over reboots.
static void test_crash_rollback_reason(void)
{
    // Three panics after NVS is up, RTC memory intact.
    install_new();
    reboot_unit(ESP_RST_SW, true);
    CHECK(g_running == &P_OTA0 && s_trial_active);
    for (int i = 0; i < 3; i++) reboot_unit(ESP_RST_PANIC, true);
    CHECK(g_running == &P_OTA1);
    CHECK(s_trial.state == BITAIR_TRIAL_ROLLED_BACK && strcmp(s_trial.reason, "crashes") == 0 && s_trial.crashes == 3);
    reboot_unit(ESP_RST_SW, true);                  // stays closed
    CHECK(g_running == &P_OTA1 && s_trial.state == BITAIR_TRIAL_ROLLED_BACK && !bitair_early_armed(&s_early));
    // Three panics before NVS is up: only the RTC record knows.
    install_new();
    reboot_unit(ESP_RST_SW, false);
    for (int i = 0; i < 3; i++) reboot_unit(ESP_RST_PANIC, false);
    CHECK(g_running == &P_OTA1);
    CHECK(s_trial.state == BITAIR_TRIAL_ROLLED_BACK && strcmp(s_trial.reason, "crashes") == 0 && s_trial.crashes == 3);
    // RTC memory lost after every crash: the NVS trial rolls back itself.
    install_new();
    reboot_unit(ESP_RST_SW, true);
    for (int i = 0; i < 3; i++) {
        memset(&s_early, 0xa5, sizeof(s_early));
        reboot_unit(ESP_RST_PANIC, true);
    }
    CHECK(g_running == &P_OTA1);
    CHECK(s_trial.state == BITAIR_TRIAL_ROLLED_BACK && strcmp(s_trial.reason, "crashes") == 0);
    // The bootloader never ran the new image: still "not booted".
    install_new();
    g_boot = &P_OTA1;
    reboot_unit(ESP_RST_SW, true);
    CHECK(s_trial.state == BITAIR_TRIAL_NOT_BOOTED && strcmp(s_trial.reason, "not-booted") == 0 && s_trial.crashes == 0);
}

// Findings OTA-2: nothing erases the other slot while a build is on trial.
static void test_no_install_during_trial(void)
{
    const char *queries[] = {NULL, "replaceStock=1", "returnToStock=1", "storeStockCopy=1"};
    for (int i = 0; i < 4; i++) {
        install_new();
        reboot_unit(ESP_RST_SW, true);
        CHECK(g_running == &P_OTA0 && s_trial_active);
        g_ota_begins = g_erases = g_set_boot = g_restarts = 0;
        const img_t *im = i < 2 ? &AIR_OLD : &STOCK38;
        httpd_req_t r;
        CHECK(upload(&r, im, queries[i], im->hex) == ESP_FAIL);
        CHECK(strcmp(r.status, "409 Conflict") == 0);
        CHECK(strstr(r.resp, "10 minute trial") != NULL && strstr(r.resp, "Try again") != NULL);
        CHECK(r.body_off == r.content_len);   // read, so the connection isn't reset before the reason arrives
        CHECK(g_ota_begins == 0 && g_erases == 0 && g_set_boot == 0 && g_restarts == 0);
        CHECK(slot_holds(&P_OTA1, &AIR_NEW) && s_trial_active && !G.SYSTEM_MODULE.is_firmware_update);
    }
    // The install from GitHub: refused before the download task starts.
    const char *status = NULL;
    char msg[200] = "";
    bitair_ota_set_global(&G);
    g_task_creates = 0;
    CHECK(bitair_ota_github_start("v2.15.4-air.9", true, &status, msg, sizeof(msg)) == ESP_FAIL);
    CHECK(strcmp(status, "409 Conflict") == 0 && strstr(msg, "10 minute trial") != NULL && g_task_creates == 0);
    // Rollback still works ...
    for (int i = 0; i < 3; i++) reboot_unit(ESP_RST_PANIC, true);
    CHECK(g_running == &P_OTA1 && s_trial.state == BITAIR_TRIAL_ROLLED_BACK);
    // ... and so does returning to the stock copy on the unit.
    install_new();
    reboot_unit(ESP_RST_SW, true);
    const char *label = NULL;
    CHECK(s_trial_active && bitair_ota_return_to_stock(&label, msg, sizeof(msg)) == ESP_OK);
    CHECK(label != NULL && strcmp(label, "factory") == 0 && g_boot == &P_FACTORY);
    // After the trial an install works again.
    install_new();
    reboot_unit(ESP_RST_SW, true);
    s_http_up = true;
    bitair_ota_trial_poll();
    s_trial_rt.healthy_since_us = esp_timer_get_time() - BITAIR_TRIAL_HEALTHY_HOLD_US;
    bitair_ota_trial_poll();
    CHECK(!s_trial_active && s_trial.state == BITAIR_TRIAL_COMMITTED);
    httpd_req_t r;
    CHECK(upload(&r, &AIR_OLD, NULL, AIR_OLD.hex) == ESP_OK && g_boot == &P_OTA1);
}

// A refused upload is read to the end, but a slow or silent client can't hold the web server.
static void test_refused_upload_is_drained(void)
{
    install_new();
    reboot_unit(ESP_RST_SW, true);
    httpd_req_t r = {.content_len = AIR_OLD.len, .body = AIR_OLD.data, .recv_us = 4 * 1000000LL};
    int64_t t0 = g_now;
    CHECK(bitair_ota_upload(&r, &G) == ESP_FAIL && strstr(r.resp, "10 minute trial") != NULL);
    CHECK(r.body_off > 0 && r.body_off < r.content_len);
    CHECK(g_now - t0 <= 35 * 1000000LL);
    r = (httpd_req_t){.content_len = AIR_OLD.len, .body = AIR_OLD.data, .fail_after = 5000};
    CHECK(bitair_ota_upload(&r, &G) == ESP_FAIL && r.body_off < r.content_len);
}

// Findings OTA-3: no trial record, no install.
static void test_trial_save_fails(void)
{
    for (int i = 0; i < 2; i++) {
        unit_reset();
        if (i == 0) g_nvs_set_err = ESP_FAIL; else g_nvs_commit_err = ESP_FAIL;
        httpd_req_t r;
        esp_err_t res = upload(&r, &AIR_NEW, NULL, AIR_NEW.hex);
        g_nvs_set_err = g_nvs_commit_err = ESP_OK;
        CHECK(res == ESP_FAIL);
        CHECK(strcmp(r.status, "500 Internal Server Error") == 0 && strstr(r.resp, "trial record") != NULL);
        CHECK(g_set_boot == 0 && g_restarts == 0 && g_boot == &P_OTA1 && !bitair_early_armed(&s_early));
        CHECK(slot_header_erased(&P_OTA0) && !G.SYSTEM_MODULE.is_firmware_update);
        // A restart stays on the running build, and the next install works.
        reboot_unit(ESP_RST_SW, true);
        CHECK(g_running == &P_OTA1 && !trial_running());
        CHECK(upload(&r, &AIR_NEW, NULL, AIR_NEW.hex) == ESP_OK && g_boot == &P_OTA0);
    }
    // Going back to stock runs no trial and doesn't depend on the record.
    unit_reset();
    g_nvs_set_err = ESP_FAIL;
    httpd_req_t r;
    CHECK(upload(&r, &STOCK38, "returnToStock=1", STOCK38.hex) == ESP_OK && g_boot == &P_OTA0);
    g_nvs_set_err = ESP_OK;
}

// Findings OTA-4: a trial that ends around an install.
static bool g_hook_running, g_hook_pending;
static void hook_trial_state(void)
{
    g_hook_running = trial_running();
    g_hook_pending = bitair_ota_trial_pending();
}

static void test_trial_end_and_install(void)
{
    // The hold ends right after an install was tried: the install never took
    // the other slot, so the commit belongs to the running build.
    install_new();
    reboot_unit(ESP_RST_SW, true);
    s_http_up = true;
    bitair_ota_trial_poll();
    httpd_req_t r;
    upload(&r, &AIR_OLD, NULL, AIR_OLD.hex);
    g_now += BITAIR_TRIAL_HEALTHY_HOLD_US;
    bitair_ota_trial_poll();
    bitair_trial_rec_t rec;
    memcpy(&rec, g_nvs_trial, sizeof(rec));
    CHECK(g_boot == &P_OTA0 && slot_holds(&P_OTA1, &AIR_NEW));
    CHECK(rec.state == BITAIR_TRIAL_COMMITTED && strcmp(rec.next, "ota_0") == 0);
    // While a failed trial selects the previous slot it still counts as
    // running: no install erases that slot, and nobody sees a commit.
    install_new();
    reboot_unit(ESP_RST_SW, true);
    g_wifi_up = false;
    g_now = BITAIR_TRIAL_DEADLINE_US;
    g_hook_running = g_hook_pending = false;
    g_set_boot_hook = hook_trial_state;
    bitair_ota_trial_poll();
    g_set_boot_hook = NULL;
    g_wifi_up = true;
    CHECK(g_hook_running && g_hook_pending);
    CHECK(g_boot == &P_OTA1);
}

// Lets the clock reach t: the timer fires when due, then its task runs.
// True when the unit restarted.
static bool run_until(int64_t t)
{
    static jmp_buf jb;
    if (setjmp(jb) != 0) {
        g_restart_jmp = NULL;
        return true;
    }
    g_restart_jmp = &jb;
    while (g_timer.due != 0 && g_timer.due <= t) {
        g_now = g_timer.due;
        g_timer.due = 0;
        g_in_timer = true;
        g_timer.args.callback(g_timer.args.arg);
        g_in_timer = false;
        if (g_task_fn != NULL) {
            void (*fn)(void *) = g_task_fn;
            g_task_fn = NULL;
            fn(NULL);
        }
    }
    g_now = t;
    g_restart_jmp = NULL;
    return false;
}

// Like run_until, with the bitair task alive: it polls every second.
static bool run_polled_until(int64_t t)
{
    while (g_now < t) {
        if (run_until(g_now + 1000 * 1000 < t ? g_now + 1000 * 1000 : t)) return true;
        bitair_ota_trial_poll();
    }
    return false;
}

// Findings OTA-5: the deadline doesn't depend on the bitair task.
static void test_deadline_without_bitair_task(void)
{
    const int64_t MIN = 60LL * 1000 * 1000;
    g_task_ok = true;
    // app_main returned early: nothing polls, no Wi-Fi.
    install_new();
    reboot_unit(ESP_RST_SW, true);
    CHECK(!run_until(29 * MIN) && g_boot == &P_OTA0 && s_trial_active);
    CHECK(run_until(31 * MIN) && g_boot == &P_OTA1);
    reboot_unit(ESP_RST_SW, true);
    CHECK(g_running == &P_OTA1 && s_trial.state == BITAIR_TRIAL_ROLLED_BACK && strcmp(s_trial.reason, "not-healthy") == 0);
    // No memory for the task at first: tried again.
    install_new();
    reboot_unit(ESP_RST_SW, true);
    g_task_ok = false;
    CHECK(!run_until(31 * MIN));
    g_task_ok = true;
    CHECK(run_until(32 * MIN) && g_boot == &P_OTA1);
    // The bitair task follows a healthy stretch past the deadline: it decides.
    install_new();
    reboot_unit(ESP_RST_SW, true);
    s_http_up = true;
    g_wifi_up = false;
    CHECK(!run_polled_until(25 * MIN));
    g_wifi_up = true;
    CHECK(!run_polled_until(34 * MIN) && s_trial_active && g_boot == &P_OTA0);
    CHECK(!run_polled_until(36 * MIN) && !s_trial_active && s_trial.state == BITAIR_TRIAL_COMMITTED);
    g_task_creates = 0;
    CHECK(!run_until(60 * MIN) && g_task_creates <= 1 && g_timer.due == 0 && g_boot == &P_OTA0);
    // Committed before the deadline: the timer does nothing.
    install_new();
    reboot_unit(ESP_RST_SW, true);
    s_http_up = true;
    bitair_ota_trial_poll();
    g_now = 11 * MIN;
    bitair_ota_trial_poll();
    CHECK(!s_trial_active);
    g_task_creates = 0;
    CHECK(!run_until(60 * MIN) && g_task_creates == 0 && g_boot == &P_OTA0 && s_trial.state == BITAIR_TRIAL_COMMITTED);
    // The previous slot is unusable: closed once, keeps running.
    install_new();
    reboot_unit(ESP_RST_SW, true);
    memset(g_flash[2], 0xff, 4096);
    CHECK(!run_until(60 * MIN) && !s_trial_active && s_trial.state == BITAIR_TRIAL_COMMITTED);
    CHECK(strcmp(s_trial.reason, "no-previous") == 0 && g_boot == &P_OTA0);
    // No trial: no timer.
    unit_reset();
    reboot_unit(ESP_RST_SW, true);
    CHECK(g_timer.due == 0);
    CHECK(g_timer_writes == 0);
    g_task_ok = false;
    g_now = 1000000;
}

// Findings FR-A3: the bitair task blocks for good after a healthy poll, while
// Wi-Fi and the web server stay up. Nobody follows the healthy stretch (and the
// purifier and the power limiter have stopped), so the trial goes back.
static void test_deadline_bitair_task_hangs(void)
{
    const int64_t MIN = 60LL * 1000 * 1000;
    const int64_t hang_at[] = {1 * MIN, 9 * MIN, 29 * MIN, 33 * MIN};
    g_task_ok = true;
    for (int i = 0; i < 4; i++) {
        install_new();
        reboot_unit(ESP_RST_SW, true);
        s_http_up = true;
        if (i >= 2) {
            // The healthy stretch starts late, so it runs past the deadline.
            g_wifi_up = false;
            CHECK(!run_polled_until(25 * MIN));
            g_wifi_up = true;
        }
        CHECK(!run_polled_until(hang_at[i]) && s_trial_active && s_trial_rt.healthy_since_us != 0);
        g_restarts = g_set_boot = 0;
        CHECK(run_until(45 * MIN) && g_now >= BITAIR_TRIAL_DEADLINE_US && g_now <= 36 * MIN);
        CHECK(g_boot == &P_OTA1 && g_set_boot == 1 && g_restarts == 1);
        reboot_unit(ESP_RST_SW, true);
        CHECK(g_running == &P_OTA1 && s_trial.state == BITAIR_TRIAL_ROLLED_BACK && !s_trial_active);
        // Installs work again.
        httpd_req_t r;
        CHECK(upload(&r, &AIR_NEW, NULL, AIR_NEW.hex) == ESP_OK);
    }
    // The previous slot is unusable: the trial still ends, and installs work.
    install_new();
    reboot_unit(ESP_RST_SW, true);
    s_http_up = true;
    CHECK(!run_polled_until(1 * MIN));
    memset(g_flash[2], 0xff, 4096);
    CHECK(!run_until(45 * MIN) && !s_trial_active && g_timer.due == 0 && g_boot == &P_OTA0);
    httpd_req_t r;
    CHECK(upload(&r, &AIR_OLD, NULL, AIR_OLD.hex) == ESP_OK);
    CHECK(g_timer_writes == 0 && g_lock_errors == 0);
    g_task_ok = false;
    g_now = 1000000;
}

static void test_logic(void)
{
    bitair_upload_mode_t m;
    CHECK(bitair_upload_mode_from_flags(false, false, &m) && m == BITAIR_UPLOAD_INSTALL);
    CHECK(bitair_upload_mode_from_flags(true, false, &m) && m == BITAIR_UPLOAD_RETURN_TO_STOCK);
    CHECK(bitair_upload_mode_from_flags(false, true, &m) && m == BITAIR_UPLOAD_STORE_STOCK);
    CHECK(!bitair_upload_mode_from_flags(true, true, &m));
    bitair_upload_finish_t f;
    bitair_upload_finish_plan(BITAIR_UPLOAD_STORE_STOCK, &f);
    CHECK(!f.save_trial && !f.select_boot && !f.arm_early && !f.restart && f.read_back);
    bitair_upload_finish_plan(BITAIR_UPLOAD_INSTALL, &f);
    CHECK(f.save_trial && f.select_boot && f.arm_early && f.restart && !f.read_back);
    bitair_upload_finish_plan(BITAIR_UPLOAD_RETURN_TO_STOCK, &f);
    CHECK(f.select_boot && f.restart && !f.arm_early);
    bitair_upload_pre_t p = {.mode = BITAIR_UPLOAD_STORE_STOCK, .has_sha = true};
    CHECK(bitair_upload_precheck(&p) == BITAIR_PRE_OK);
    p.has_sha = false;
    CHECK(bitair_upload_precheck(&p) == BITAIR_PRE_NEEDS_SHA);
    p.trial_running = true;
    CHECK(bitair_upload_precheck(&p) == BITAIR_PRE_TRIAL_RUNNING);
    p.chip_locked = true;
    CHECK(bitair_upload_precheck(&p) == BITAIR_PRE_CHIP_LOCKED);
    p.ap_mode = true;
    CHECK(bitair_upload_precheck(&p) == BITAIR_PRE_AP_MODE);
    bitair_upload_pre_t q = {.mode = BITAIR_UPLOAD_RETURN_TO_STOCK, .secure_boot_blocks = true, .chip_locked = true};
    CHECK(bitair_upload_precheck(&q) == BITAIR_PRE_OK);   // unchanged: return to stock works on locked units
    q.trial_running = true;
    CHECK(bitair_upload_precheck(&q) == BITAIR_PRE_TRIAL_RUNNING);
    q.trial_running = false;
    q.mode = BITAIR_UPLOAD_INSTALL;
    CHECK(bitair_upload_precheck(&q) == BITAIR_PRE_SECURE_BOOT);
    q.secure_boot_blocks = false;
    CHECK(bitair_upload_precheck(&q) == BITAIR_PRE_OK);
    CHECK(bitair_upload_precheck(NULL) == BITAIR_PRE_AP_MODE);
    CHECK(strcmp(bitair_upload_mode_name(BITAIR_UPLOAD_STORE_STOCK), "store-stock-copy") == 0);
}

int main(void)
{
    g_quiet = getenv("OTA_HARNESS_VERBOSE") == NULL;
    make_img(&STOCK30, "bitair-miner", "0.0.30", 60000, false, 1);
    make_img(&STOCK38, "bitair-miner", "0.0.38", 90001, false, 2);
    make_img(&AIR_OLD, "esp-miner", "v2.15.4-air.6-2-g759a8376", 80000, true, 3);
    make_img(&AIR_NEW, "esp-miner", "v2.15.4-air.6-4-g0000000", 81000, true, 4);
    make_img(&UPSTREAM, "esp-miner", "v2.15.4", 70000, false, 5);
    make_img(&FOREIGN, "other-app", "1.0.0", 50000, false, 6);
    make_img(&STOCK_BAD, "bitair-miner", "0.0.38", 90001, false, 7);
    STOCK_BAD.data[5000] ^= 0xff;            // breaks the image hash
    sha256(STOCK_BAD.data, STOCK_BAD.len, STOCK_BAD.sha);
    to_hex(STOCK_BAD.sha, STOCK_BAD.hex);
    make_img(&HUGE, "bitair-miner", "0.0.38", SLOT_SIZE + 4096, false, 8);

    test_sha_stub();
    test_logic();
    test_store_stock_copy();
    test_store_refuses_other_images();
    test_store_refuses_running_target();
    test_store_prechecks();
    test_store_failures_after_erase();
    test_store_slot_policy();
    test_store_during_slot_refresh();
    test_other_modes_unchanged();
    test_crash_rollback_reason();
    test_no_install_during_trial();
    test_refused_upload_is_drained();
    test_trial_save_fails();
    test_trial_end_and_install();
    test_deadline_without_bitair_task();
    test_deadline_bitair_task_hangs();
    printf("ota_harness: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
