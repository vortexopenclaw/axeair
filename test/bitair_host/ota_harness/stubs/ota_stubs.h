#ifndef OTA_STUBS_H_
#define OTA_STUBS_H_
// Minimal ESP-IDF, FreeRTOS, PSA and HTTP server surface for compiling
// main/bitair/bitair_ota.c on the host (test/bitair_host/ota_harness).
// Flash, otadata, NVS and the HTTP request are fakes in harness.c, which
// counts every call that could change what boots next.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>

// strlcpy is missing from older glibc and hidden under -std=c11.
#undef strlcpy
#define strlcpy harness_strlcpy
size_t harness_strlcpy(char *dst, const char *src, size_t size);

// esp_err.h
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_OTA_VALIDATE_FAILED 0x1503
#define ESP_ERR_HTTP_EAGAIN 0x7007
const char *esp_err_to_name(esp_err_t e);

// esp_log.h
#define ESP_LOGE(tag, ...) harness_log('E', tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) harness_log('W', tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) harness_log('I', tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) do { } while (0)
#define ESP_EARLY_LOGE(tag, ...) harness_log('E', tag, __VA_ARGS__)
void harness_log(char lvl, const char *tag, const char *fmt, ...);

// FreeRTOS
typedef uint32_t TickType_t;
typedef int BaseType_t;
typedef unsigned UBaseType_t;
typedef void *TaskHandle_t;
typedef struct { int dummy; } StaticSemaphore_t;
typedef StaticSemaphore_t *SemaphoreHandle_t;
typedef struct { int dummy; } portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED {0}
#define portMAX_DELAY 0xffffffffu
#define pdPASS 1
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define taskENTER_CRITICAL(m) ((void)(m))
#define taskEXIT_CRITICAL(m) ((void)(m))
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *b);
SemaphoreHandle_t xSemaphoreCreateMutex(void);
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t t);
BaseType_t xSemaphoreGive(SemaphoreHandle_t s);
void vTaskDelay(TickType_t t);
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t t);
BaseType_t xTaskCreate(void (*fn)(void *), const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *h);
void vTaskDelete(TaskHandle_t t);

// esp_timer.h, esp_system.h, esp_attr.h, esp_heap_caps.h
int64_t esp_timer_get_time(void);
typedef struct { void (*callback)(void *arg); void *arg; const char *name; } esp_timer_create_args_t;
typedef struct harness_timer *esp_timer_handle_t;
esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out);
esp_err_t esp_timer_start_once(esp_timer_handle_t t, uint64_t timeout_us);
typedef enum {
    ESP_RST_UNKNOWN, ESP_RST_POWERON, ESP_RST_EXT, ESP_RST_SW, ESP_RST_PANIC, ESP_RST_INT_WDT,
    ESP_RST_TASK_WDT, ESP_RST_WDT, ESP_RST_DEEPSLEEP, ESP_RST_BROWNOUT, ESP_RST_SDIO,
} esp_reset_reason_t;
esp_reset_reason_t esp_reset_reason(void);
void esp_restart(void);
#define RTC_NOINIT_ATTR
#define MALLOC_CAP_SPIRAM (1 << 10)
#define MALLOC_CAP_8BIT (1 << 2)
void *heap_caps_calloc(size_t n, size_t size, uint32_t caps);

// esp_partition.h
typedef enum { ESP_PARTITION_TYPE_APP = 0x00, ESP_PARTITION_TYPE_DATA = 0x01, ESP_PARTITION_TYPE_BOOTLOADER = 0x02,
               ESP_PARTITION_TYPE_PARTITION_TABLE = 0x03 } esp_partition_type_t;
typedef enum {
    ESP_PARTITION_SUBTYPE_APP_FACTORY = 0x00,
    ESP_PARTITION_SUBTYPE_APP_OTA_MIN = 0x10,
    ESP_PARTITION_SUBTYPE_APP_OTA_0 = 0x10,
    ESP_PARTITION_SUBTYPE_APP_OTA_1 = 0x11,
    ESP_PARTITION_SUBTYPE_APP_OTA_MAX = 0x20,
    ESP_PARTITION_SUBTYPE_DATA_OTA = 0x00,
    ESP_PARTITION_SUBTYPE_ANY = 0xff,
} esp_partition_subtype_t;
typedef struct {
    esp_partition_type_t type;
    esp_partition_subtype_t subtype;
    uint32_t address;
    uint32_t size;
    uint32_t erase_size;
    char label[17];
} esp_partition_t;
const esp_partition_t *esp_partition_find_first(esp_partition_type_t type, esp_partition_subtype_t subtype, const char *label);
esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t off, size_t len);
esp_err_t esp_partition_read(const esp_partition_t *p, size_t off, void *dst, size_t len);

// esp_app_desc.h, esp_image_format.h, esp_ota_ops.h
typedef struct {
    uint32_t magic_word;
    uint32_t secure_version;
    uint32_t reserv1[2];
    char version[32];
    char project_name[32];
    char time[16];
    char date[16];
    char idf_ver[32];
    uint8_t app_elf_sha256[32];
} esp_app_desc_t;
typedef struct { uint32_t offset; uint32_t size; } esp_partition_pos_t;
typedef struct { uint32_t start_addr; uint32_t image_len; } esp_image_metadata_t;
typedef enum { ESP_IMAGE_VERIFY, ESP_IMAGE_VERIFY_SILENT } esp_image_load_mode_t;
esp_err_t esp_image_verify(esp_image_load_mode_t mode, const esp_partition_pos_t *pos, esp_image_metadata_t *md);
typedef uint32_t esp_ota_handle_t;
#define OTA_SIZE_UNKNOWN 0xffffffff
esp_err_t esp_ota_begin(const esp_partition_t *p, size_t size, esp_ota_handle_t *h);
esp_err_t esp_ota_write(esp_ota_handle_t h, const void *data, size_t len);
esp_err_t esp_ota_end(esp_ota_handle_t h);
esp_err_t esp_ota_abort(esp_ota_handle_t h);
esp_err_t esp_ota_set_boot_partition(const esp_partition_t *p);
const esp_partition_t *esp_ota_get_running_partition(void);
const esp_partition_t *esp_ota_get_boot_partition(void);
const esp_partition_t *esp_ota_get_next_update_partition(const esp_partition_t *start);
esp_err_t esp_ota_get_partition_description(const esp_partition_t *p, esp_app_desc_t *d);

// esp_wifi.h, connect.h
typedef enum { WIFI_MODE_NULL = 0, WIFI_MODE_STA, WIFI_MODE_AP, WIFI_MODE_APSTA } wifi_mode_t;
esp_err_t esp_wifi_get_mode(wifi_mode_t *m);
bool wifi_is_connected(void);

// esp_http_client.h, esp_crt_bundle.h (the download path is compiled, not run)
typedef void *esp_http_client_handle_t;
typedef enum { HTTP_EVENT_ERROR, HTTP_EVENT_ON_HEADER } esp_http_client_event_id_t;
typedef struct {
    esp_http_client_event_id_t event_id;
    char *header_key;
    char *header_value;
    void *user_data;
} esp_http_client_event_t;
typedef enum { HTTP_METHOD_GET = 0 } esp_http_client_method_t;
typedef struct {
    const char *url;
    esp_http_client_method_t method;
    int timeout_ms;
    esp_err_t (*crt_bundle_attach)(void *conf);
    bool disable_auto_redirect;
    int buffer_size;
    int buffer_size_tx;
    const char *user_agent;
    esp_err_t (*event_handler)(esp_http_client_event_t *e);
    void *user_data;
    bool keep_alive_enable;
} esp_http_client_config_t;
esp_err_t esp_crt_bundle_attach(void *conf);
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *c);
esp_err_t esp_http_client_open(esp_http_client_handle_t c, int len);
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t c);
int esp_http_client_get_status_code(esp_http_client_handle_t c);
bool esp_http_client_is_chunked_response(esp_http_client_handle_t c);
int esp_http_client_read(esp_http_client_handle_t c, char *buf, int len);
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c);

// esp_http_server.h, http_server.h
#define HTTPD_SOCK_ERR_TIMEOUT -3
typedef struct httpd_req {
    size_t content_len;
    const char *query;        // NULL = none
    const char *sha_header;   // X-Image-SHA256, NULL = none
    const uint8_t *body;
    size_t body_off;
    int fail_after;           // >0: the connection breaks after this many bytes
    int64_t recv_us;          // time each read takes
    char status[48];          // response status ("" = 200 OK)
    char resp[512];           // response body
    char type[32];
} httpd_req_t;
int httpd_req_recv(httpd_req_t *r, char *buf, size_t len);
esp_err_t httpd_req_get_url_query_str(httpd_req_t *r, char *buf, size_t len);
esp_err_t httpd_query_key_value(const char *q, const char *key, char *val, size_t len);
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *r, const char *field, char *val, size_t len);
esp_err_t httpd_resp_set_type(httpd_req_t *r, const char *type);
esp_err_t httpd_resp_sendstr(httpd_req_t *r, const char *s);
esp_err_t set_cors_headers(httpd_req_t *r);
esp_err_t HTTP_send_json_error(httpd_req_t *r, const char *status, const char *msg);

// nvs.h, nvs_config.h, system.h
typedef uint32_t nvs_handle_t;
typedef enum { NVS_READONLY, NVS_READWRITE } nvs_open_mode_t;
esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h);
esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len);
esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *v, size_t len);
esp_err_t nvs_commit(nvs_handle_t h);
void nvs_close(nvs_handle_t h);
#define NVS_CONFIG_UPDATE_REPO 1
#define NVS_CONFIG_USE_CUSTOM_WWW 2
void nvs_config_set_bool(int key, bool value);
char *nvs_config_get_string(int key);
void SYSTEM_reset_custom_www(void);

// psa/crypto.h (SHA-256 only)
typedef int32_t psa_status_t;
typedef uint32_t psa_algorithm_t;
#define PSA_SUCCESS 0
#define PSA_ERROR_GENERIC_ERROR -132
#define PSA_ALG_SHA_256 0x02000009u
typedef struct { uint32_t h[8]; uint64_t len; uint8_t buf[64]; size_t n; int active; } psa_hash_operation_t;
#define PSA_HASH_OPERATION_INIT {{0}, 0, {0}, 0, 0}
psa_status_t psa_crypto_init(void);
psa_status_t psa_hash_setup(psa_hash_operation_t *op, psa_algorithm_t alg);
psa_status_t psa_hash_update(psa_hash_operation_t *op, const uint8_t *d, size_t n);
psa_status_t psa_hash_finish(psa_hash_operation_t *op, uint8_t *out, size_t out_size, size_t *out_len);
psa_status_t psa_hash_abort(psa_hash_operation_t *op);

// global_state.h
typedef struct GlobalState {
    struct {
        bool is_firmware_update;
        char firmware_update_filename[20];
        char firmware_update_status[20];
    } SYSTEM_MODULE;
} GlobalState;

#endif
