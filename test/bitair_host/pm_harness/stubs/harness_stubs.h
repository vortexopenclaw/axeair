// Stub environment for compiling the REAL firmware files on the host:
//   main/tasks/power_management_task.c, main/power/asic_init.c,
//   components/asic/frequency_transition_bmXX.c
// Everything declared here is implemented in ../harness.c. No firmware source
// is copied or modified: the real files are compiled from the repository.
#ifndef HARNESS_STUBS_H_
#define HARNESS_STUBS_H_
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

// ---- esp_err / esp_log -----------------------------------------------------
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
void harness_log(char lvl, const char *tag, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
#define ESP_LOGI(tag, ...) harness_log('I', tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) harness_log('W', tag, __VA_ARGS__)
#define ESP_LOGE(tag, ...) harness_log('E', tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) harness_log('D', tag, __VA_ARGS__)

// ---- FreeRTOS: virtual time, 1 tick = 1 ms ----------------------------------
typedef uint32_t TickType_t;
#define portTICK_PERIOD_MS 1
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
void vTaskDelay(TickType_t ticks);
void vTaskDelete(void *task);

// ---- driver/uart -------------------------------------------------------------
#define UART_NUM_1 1
int uart_flush(int port);

// ---- global_state.h (only the fields the compiled files use) ---------------
typedef struct {
    float fan_perc;
    uint16_t fan_rpm;
    uint16_t fan2_rpm;
    float chip_temp_avg;
    float chip_temp2_avg;
    float vr_temp;
    float voltage;
    float frequency_value;
    float actual_frequency;
    float expected_hashrate;
    float power;
    float current;
    float core_voltage;
} PowerManagementModule;

typedef struct {
    bool mining_paused;
    bool hardware_fault;
    bool pools_unavailable;
    bool overheat_mode;
    bool no_mining_tasks;
    const char *asic_status;
    const char *mining_start_issue;
} SystemModule;

typedef struct {
    bool is_active;
    bool is_finished;
} SelfTestModule;

typedef struct {
    bool bitair;
    bool emc_internal_temp;
    struct {
        uint8_t asic_count;
        struct {
            const char *name;
            int id;
            uint16_t small_core_count;
            uint16_t default_voltage_mv;
            float default_frequency_mhz;
            uint8_t init_retry_attempts;
        } asic;
    } family;
} DeviceConfig;

struct GlobalState {
    PowerManagementModule POWER_MANAGEMENT_MODULE;
    SystemModule SYSTEM_MODULE;
    SelfTestModule SELF_TEST_MODULE;
    DeviceConfig DEVICE_CONFIG;
    bool ASIC_initalized;
};
typedef struct GlobalState GlobalState;

void POWER_MANAGEMENT_init_frequency(GlobalState *GLOBAL_STATE);
void POWER_MANAGEMENT_task(void *pvParameters);

// ---- nvs_config.h ------------------------------------------------------------
typedef enum {
    NVS_CONFIG_ASIC_VOLTAGE,
    NVS_CONFIG_ASIC_FREQUENCY,
    NVS_CONFIG_AUTO_FAN_SPEED,
    NVS_CONFIG_MANUAL_FAN_SPEED,
    NVS_CONFIG_OVERHEAT_MODE,
    NVS_CONFIG_COUNT_
} NvsConfigKey;
uint16_t nvs_config_get_u16(NvsConfigKey key);
float nvs_config_get_float(NvsConfigKey key);
bool nvs_config_get_bool(NvsConfigKey key);
void nvs_config_set_u16(NvsConfigKey key, uint16_t v);
void nvs_config_set_float(NvsConfigKey key, float v);
void nvs_config_set_bool(NvsConfigKey key, bool v);

// ---- vcore.h / power.h / thermal.h ------------------------------------------
esp_err_t VCORE_set_voltage(GlobalState *GLOBAL_STATE, float core_voltage);
int16_t VCORE_get_voltage_mv(GlobalState *GLOBAL_STATE);
esp_err_t VCORE_check_fault(GlobalState *GLOBAL_STATE);
void Power_get_output(GlobalState *GLOBAL_STATE, float *power_out, float *current_out);
float Power_get_input_voltage(GlobalState *GLOBAL_STATE);
float Power_get_vreg_temp(GlobalState *GLOBAL_STATE);
float Thermal_get_chip_temp(GlobalState *GLOBAL_STATE);
float Thermal_get_chip_temp2(GlobalState *GLOBAL_STATE);
void Thermal_reset_diode_grace(void);

// ---- asic.h / asic_common.h / serial.h / utils.h ----------------------------
uint8_t ASIC_init(GlobalState *GLOBAL_STATE);
int ASIC_set_max_baud(GlobalState *GLOBAL_STATE);
void ASIC_set_frequency(GlobalState *GLOBAL_STATE);
void ASIC_set_nonce_space(GlobalState *GLOBAL_STATE);
void clear_asic_chain_error(void);
const char *get_asic_chain_error(void);
#define UART_FREQ 115200
esp_err_t SERIAL_init(void);
void SERIAL_clear_buffer(void);
esp_err_t SERIAL_set_baud(int baud);
bool SERIAL_is_initialized(void);
void suffixString(uint64_t val, char *buf, size_t bufsiz, int sigdigits);

// ---- bitair.h (glue re-implemented in harness.c on the REAL bitair_logic.c /
//      bitair_power.c; see harness.c for the transcription notes) -------------
#include "bitair_logic.h"
#include "bitair_power.h"
void bitair_power_apply_caps(float *frequency_mhz, uint16_t *core_voltage_mv);
bool bitair_power_wants_pause(void);
void bitair_pm_sample_done(void);
void bitair_set_init_deferred(void);
bool bitair_take_init_deferred(void);
bool bitair_overheat_recovery(void);

#endif
