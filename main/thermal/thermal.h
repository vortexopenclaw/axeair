#ifndef THERMAL_H
#define THERMAL_H

#include <esp_err.h>
#include <stdint.h>

typedef struct GlobalState GlobalState;
typedef struct DeviceConfig DeviceConfig;

esp_err_t Thermal_init(DeviceConfig * DEVICE_CONFIG);
esp_err_t Thermal_set_fan_percent(DeviceConfig * DEVICE_CONFIG, float percent);
esp_err_t Thermal_set_fan_reg(DeviceConfig * DEVICE_CONFIG, uint8_t reg);
uint16_t Thermal_get_fan_speed(DeviceConfig * DEVICE_CONFIG);
uint16_t Thermal_get_fan2_speed(DeviceConfig * DEVICE_CONFIG);

float Thermal_get_chip_temp(GlobalState * GLOBAL_STATE);
float Thermal_get_chip_temp2(GlobalState * GLOBAL_STATE);
// Bitair: restart the diode fault-code grace on the next ASIC start (called
// when mining stops).
void Thermal_reset_diode_grace(void);

#endif // THERMAL_H
