// Host stand-ins for the ESP-IDF, FreeRTOS and project headers that
// main/nvs_config.c includes. Every stub header includes this one. The NVS
// store and the save queue are in-memory fakes (harness.c).
#ifndef NVS_STUBS_H
#define NVS_STUBS_H

#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// esp_err.h
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_NVS_BASE 0x1100
#define ESP_ERR_NVS_NOT_FOUND (ESP_ERR_NVS_BASE + 0x02)
#define ESP_ERR_NVS_INVALID_LENGTH (ESP_ERR_NVS_BASE + 0x0c)
#define ESP_ERR_NVS_NO_FREE_PAGES (ESP_ERR_NVS_BASE + 0x0d)
#define ESP_ERR_NVS_NEW_VERSION_FOUND (ESP_ERR_NVS_BASE + 0x10)
const char *esp_err_to_name(esp_err_t e);

// esp_log.h: the arguments are checked like printf and dropped.
void harness_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define ESP_LOGE(tag, fmt, ...) ((void)(tag), harness_log(fmt, ##__VA_ARGS__))
#define ESP_LOGW(tag, fmt, ...) ((void)(tag), harness_log(fmt, ##__VA_ARGS__))
#define ESP_LOGI(tag, fmt, ...) ((void)(tag), harness_log(fmt, ##__VA_ARGS__))
#define ESP_LOGD(tag, fmt, ...) ((void)(tag), harness_log(fmt, ##__VA_ARGS__))

// nvs.h / nvs_flash.h
typedef uint32_t nvs_handle_t;
typedef enum { NVS_READONLY, NVS_READWRITE } nvs_open_mode_t;
typedef enum { NVS_TYPE_ANY = 0 } nvs_type_t;
typedef struct {
    size_t used_entries, free_entries, available_entries, total_entries, namespace_count;
} nvs_stats_t;
#define NVS_KEY_NAME_MAX_SIZE 16
esp_err_t nvs_flash_init(void);
esp_err_t nvs_flash_erase(void);
esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h);
void nvs_close(nvs_handle_t h);
esp_err_t nvs_get_stats(const char *part, nvs_stats_t *st);
esp_err_t nvs_find_key(nvs_handle_t h, const char *key, nvs_type_t *type);
esp_err_t nvs_get_str(nvs_handle_t h, const char *key, char *out, size_t *len);
esp_err_t nvs_set_str(nvs_handle_t h, const char *key, const char *value);
esp_err_t nvs_get_u16(nvs_handle_t h, const char *key, uint16_t *out);
esp_err_t nvs_set_u16(nvs_handle_t h, const char *key, uint16_t value);
esp_err_t nvs_get_i32(nvs_handle_t h, const char *key, int32_t *out);
esp_err_t nvs_set_i32(nvs_handle_t h, const char *key, int32_t value);
esp_err_t nvs_get_u64(nvs_handle_t h, const char *key, uint64_t *out);
esp_err_t nvs_set_u64(nvs_handle_t h, const char *key, uint64_t value);
esp_err_t nvs_commit(nvs_handle_t h);

// FreeRTOS: the queue is a FIFO in memory. xQueueReceive on an empty queue
// leaves nvs_task through g_task_exit (harness_drain).
typedef int BaseType_t;
typedef uint32_t TickType_t;
typedef void *TaskHandle_t;
typedef struct harness_queue *QueueHandle_t;
typedef struct harness_sem *SemaphoreHandle_t;
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define portMAX_DELAY 0xffffffffu
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
void vTaskDelay(TickType_t ticks);
QueueHandle_t xQueueCreate(unsigned n, unsigned item_size);
BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t wait);
BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t wait);
SemaphoreHandle_t xSemaphoreCreateMutex(void);
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait);
BaseType_t xSemaphoreGive(SemaphoreHandle_t s);
BaseType_t xTaskCreate(void (*fn)(void *), const char *name, uint32_t stack, void *arg, unsigned prio,
                       TaskHandle_t *out);
extern jmp_buf g_task_exit;

// Project headers (only what nvs_config.c uses)
#define MAX_POOLS 8
#define MAX_SCOREBOARD 20
#define SV2_CHANNEL_TYPE_EXTENDED "extended"
#define STRATUM_V1 "SV1"
#define DEFAULT_DISPLAY "NONE"
#define DEFAULT_THEME "dark"
#define DEFAULT_COLOR "#000000"
#define LCD_SH1107_PARAM_DEFAULT_DISP_OFFSET 0
#define strdup_psram strdup

// sdkconfig.h
#define CONFIG_ASIC_FREQUENCY 525
#define CONFIG_ASIC_VOLTAGE 1150
#define CONFIG_ESP_WIFI_SSID ""
#define CONFIG_ESP_WIFI_PASSWORD ""
#define CONFIG_LWIP_LOCAL_HOSTNAME "espressif"
#define CONFIG_STRATUM_URL ""
#define CONFIG_STRATUM_PORT 3333
#define CONFIG_STRATUM_USER ""
#define CONFIG_STRATUM_PW "x"
#define CONFIG_STRATUM_DIFFICULTY 1000
#define CONFIG_STRATUM_TLS 0
#define CONFIG_STRATUM_CERT ""
#define CONFIG_FALLBACK_STRATUM_URL ""
#define CONFIG_FALLBACK_STRATUM_PORT 3333
#define CONFIG_FALLBACK_STRATUM_USER ""
#define CONFIG_FALLBACK_STRATUM_PW "x"
#define CONFIG_FALLBACK_STRATUM_DIFFICULTY 1000
#define CONFIG_FALLBACK_STRATUM_TLS 0
#define CONFIG_FALLBACK_STRATUM_CERT ""

#endif
