#include "thermal.h"
#include "device_config.h"
#include "global_state.h"

#include "esp_log.h"
#include "esp_check.h"
#include "esp_timer.h"

#include "EMC2101.h"
#include "EMC2103.h"
#include "EMC2302.h"
#include "TMP1075.h"

static const char * TAG = "thermal";

#define BM1373_TEMP_SCALE 0.9613546f
#define BM1373_TEMP_OFFSET (-5.0858026f)
#define NAJA_DUO_DIODE2_TEMP_OFFSET (-10.7f)

// EMC2101 external diode fault codes are 0x3F8..0x3FF (127.0 .. 127.875 C)
#define THERMAL_EMC2101_FAULT_TEMP 127.0f
#define THERMAL_DIODE_GRACE_US (10LL * 1000 * 1000)

esp_err_t Thermal_init(DeviceConfig * DEVICE_CONFIG)
{
    if (DEVICE_CONFIG->EMC2101) {
        // Apply any board fan cap before the first possible write to the fan register.
        if (DEVICE_CONFIG->emc_fan_max_reg != 0) {
            EMC2101_set_max_fan_reg(DEVICE_CONFIG->emc_fan_max_reg);
        }
        ESP_RETURN_ON_ERROR(EMC2101_init(DEVICE_CONFIG->temp_offset), TAG, "Failed to initialise EMC2101");
        // TODO: Improve this check.
        if (DEVICE_CONFIG->emc_ideality_factor != 0x00) {
            ESP_LOGI(TAG, "EMC2101 configuration: Ideality Factor: %02x, Beta Compensation: %02x", DEVICE_CONFIG->emc_ideality_factor, DEVICE_CONFIG->emc_beta_compensation);
            EMC2101_set_ideality_factor(DEVICE_CONFIG->emc_ideality_factor);
            EMC2101_set_beta_compensation(DEVICE_CONFIG->emc_beta_compensation);
        }
    }
    if (DEVICE_CONFIG->EMC2103) {
        ESP_RETURN_ON_ERROR(EMC2103_init(DEVICE_CONFIG->temp_offset,
                                         DEVICE_CONFIG->temp_flip,
                                         DEVICE_CONFIG->emc_direct_pwm),
                            TAG,
                            "Failed to initialise EMC2103");
        if (DEVICE_CONFIG->emc_ideality_factor != 0x00) {
            ESP_RETURN_ON_ERROR(EMC2103_set_ideality_factor(DEVICE_CONFIG->emc_ideality_factor),
                                TAG, "Failed to set EMC2103 ideality factor");
            ESP_RETURN_ON_ERROR(EMC2103_set_beta_compensation(DEVICE_CONFIG->emc_beta_compensation),
                                TAG, "Failed to set EMC2103 beta compensation");
        }
        if (DEVICE_CONFIG->family.asic.id == BM1373) {
            ESP_RETURN_ON_ERROR(EMC2103_set_external_temp_calibration(
                                    1, BM1373_TEMP_SCALE, BM1373_TEMP_OFFSET),
                                TAG, "Failed to calibrate BM1373 diode 1");
            ESP_RETURN_ON_ERROR(EMC2103_set_external_temp_calibration(
                                    2, BM1373_TEMP_SCALE,
                                    BM1373_TEMP_OFFSET + NAJA_DUO_DIODE2_TEMP_OFFSET),
                                TAG, "Failed to calibrate BM1373 diode 2");
        }
    }
    if (DEVICE_CONFIG->EMC2302) {
        ESP_RETURN_ON_ERROR(EMC2302_init(), TAG, "Failed to initialise EMC2302");
    }
    if (DEVICE_CONFIG->TMP1075) {
        ESP_RETURN_ON_ERROR(TMP1075_init(DEVICE_CONFIG->temp_offset), TAG, "Failed to initialise TMP1075");
    }

    return ESP_OK;
}

//percent is a float between 0.0 and 1.0
esp_err_t Thermal_set_fan_percent(DeviceConfig * DEVICE_CONFIG, float percent)
{
    if (DEVICE_CONFIG->EMC2101) {
        return EMC2101_set_fan_speed(percent);
    }
    if (DEVICE_CONFIG->EMC2103) {
        return EMC2103_set_fan_speed(percent);
    }
    if (DEVICE_CONFIG->EMC2302) {
        return EMC2302_set_fan_speed(percent);
    }
    return ESP_OK;
}

// Raw EMC2101 fan register write (0..63, hard-capped by the driver), read back.
esp_err_t Thermal_set_fan_reg(DeviceConfig * DEVICE_CONFIG, uint8_t reg)
{
    if (DEVICE_CONFIG->EMC2101) {
        return EMC2101_set_fan_reg_checked(reg);
    }
    return ESP_ERR_NOT_SUPPORTED;
}

uint16_t Thermal_get_fan_speed(DeviceConfig * DEVICE_CONFIG) 
{
    if (DEVICE_CONFIG->no_tach) {
        return 0; // no tach wired: RPM is unavailable, never a fan failure
    }
    if (DEVICE_CONFIG->EMC2101) {
        return EMC2101_get_fan_speed();
    }
    if (DEVICE_CONFIG->EMC2103) {
        return EMC2103_get_fan_speed();
    }
    if (DEVICE_CONFIG->EMC2302) {
        return EMC2302_get_fan_speed();
    }
    return 0;
}

uint16_t Thermal_get_fan2_speed(DeviceConfig * DEVICE_CONFIG) 
{
    if (DEVICE_CONFIG->EMC2302) {
        return EMC2302_get_fan2_speed();
    }
    return 0;
}

static int64_t bitair_asic_up_since_us = 0;
static bool bitair_asic_was_up = false;

void Thermal_reset_diode_grace(void)
{
    bitair_asic_up_since_us = 0;
    bitair_asic_was_up = false;
}

float Thermal_get_chip_temp(GlobalState * GLOBAL_STATE)
{
    if (!GLOBAL_STATE->ASIC_initalized) {
        Thermal_reset_diode_grace();
        return -1;
    }
    // Re-arm the diode grace on every ASIC start. Callers like the overheat
    // cool-down loop never read the chip while it's down, so the reset above
    // alone can miss a stop and start.
    if (!bitair_asic_was_up) {
        bitair_asic_was_up = true;
        bitair_asic_up_since_us = 0;
    }

    if (GLOBAL_STATE->DEVICE_CONFIG.EMC2101) {
        if (GLOBAL_STATE->DEVICE_CONFIG.emc_internal_temp) {
            return EMC2101_get_internal_temp();
        }

        float temp = EMC2101_get_external_temp();

        if (GLOBAL_STATE->DEVICE_CONFIG.bitair) {
            // The ASIC diode reads a fault code (~127.75 C) while the ASIC is unpowered.
            // Right after the ASIC comes up, mask fault codes for a short grace period so
            // a stale conversion can't latch overheat mode. After the grace period a fault
            // reading is reported as-is, so normal overheat protection trips (fail-safe).
            int64_t now = esp_timer_get_time();
            if (bitair_asic_up_since_us == 0) {
                bitair_asic_up_since_us = now;
            }
            if (temp >= THERMAL_EMC2101_FAULT_TEMP && (now - bitair_asic_up_since_us) < THERMAL_DIODE_GRACE_US) {
                return -1;
            }
        }
        return temp;
    }
    if (GLOBAL_STATE->DEVICE_CONFIG.EMC2103) {
        return EMC2103_get_external_temp();
    }
    if (GLOBAL_STATE->DEVICE_CONFIG.TMP1075) {
        return TMP1075_read_temperature(0);
    }
    return -1;
}

float Thermal_get_chip_temp2(GlobalState * GLOBAL_STATE)
{
    if (!GLOBAL_STATE->ASIC_initalized) {
        return -1;
    }
    if (GLOBAL_STATE->DEVICE_CONFIG.EMC2103) {
        return EMC2103_get_external_temp2();
    }
    if (GLOBAL_STATE->DEVICE_CONFIG.TMP1075) {
        return TMP1075_read_temperature(1);
    }
    return -1;
}
