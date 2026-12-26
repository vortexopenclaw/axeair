// Host stand-ins for the headers that main/power/TPS546.c includes. The I2C
// functions talk to the fake regulator in harness.c.
#ifndef TPS_STUBS_H
#define TPS_STUBS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
const char *esp_err_to_name(esp_err_t e);

void harness_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define ESP_LOGE(tag, fmt, ...) ((void)(tag), harness_log(fmt, ##__VA_ARGS__))
#define ESP_LOGW(tag, fmt, ...) ((void)(tag), harness_log(fmt, ##__VA_ARGS__))
#define ESP_LOGI(tag, fmt, ...) ((void)(tag), harness_log(fmt, ##__VA_ARGS__))
#define ESP_RETURN_ON_ERROR(x, tag, fmt, ...) \
    do { esp_err_t err_rc_ = (x); if (err_rc_ != ESP_OK) { ESP_LOGE(tag, fmt, ##__VA_ARGS__); return err_rc_; } } while (0)

typedef uint32_t TickType_t;
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
void vTaskDelay(TickType_t ticks);
TickType_t xTaskGetTickCount(void);

typedef int i2c_master_dev_handle_t;
esp_err_t i2c_bitaxe_add_device(uint8_t address, i2c_master_dev_handle_t *dev, const char *tag);
esp_err_t i2c_master_receive(i2c_master_dev_handle_t dev, uint8_t *buf, size_t len, int timeout_ms);
esp_err_t i2c_bitaxe_register_read(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *buf, size_t len);
esp_err_t i2c_bitaxe_register_write_addr(i2c_master_dev_handle_t dev, uint8_t reg);
esp_err_t i2c_bitaxe_register_write_byte(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t data);
esp_err_t i2c_bitaxe_register_write_bytes(i2c_master_dev_handle_t dev, uint8_t *data, uint8_t len);
esp_err_t i2c_bitaxe_register_write_word(i2c_master_dev_handle_t dev, uint8_t reg, uint16_t data);

typedef struct { uint16_t power_fault; } SystemModule;
struct GlobalState { SystemModule SYSTEM_MODULE; };
typedef struct GlobalState GlobalState;

#endif
