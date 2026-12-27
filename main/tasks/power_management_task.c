#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "global_state.h"
#include "nvs_config.h"
#include "vcore.h"
#include "thermal.h"
#include "power.h"
#include "asic.h"
#include "utils.h"
#include "asic_init.h"
#include "asic_reset.h"
#include "driver/uart.h"
#include "bitair.h"

#define POLL_RATE 100
#define MAX_TEMP 90.0
#define THROTTLE_TEMP 75.0
#define SAFE_TEMP 45.0

#define VOLTAGE_START_THROTTLE 4900
#define VOLTAGE_MIN_THROTTLE 3500
#define VOLTAGE_RANGE (VOLTAGE_START_THROTTLE - VOLTAGE_MIN_THROTTLE)

#define TPS546_THROTTLE_TEMP 105.0
#define TPS546_MAX_TEMP 145.0

#define ASIC_REDUCTION 100.0

// No chip found on a resume: next start after 30 s, then twice as long, up to 5 min
#define START_RETRY_PASSES (30 * 1000 / POLL_RATE)
#define START_RETRY_MAX_PASSES (300 * 1000 / POLL_RATE)
#define OVERHEAT_LEFT_PASSES (30 * 1000 / POLL_RATE)
#define VCORE_RETRY_PASSES (1000 / POLL_RATE)
#define VCORE_RETRY_MAX_PASSES (10 * 1000 / POLL_RATE)
#define POWER_OFF_RETRY_MAX_PASSES (60 * 1000 / POLL_RATE)

static const char * TAG = "power_management";

// While the regulator refuses a voltage: the frequency the loop holds, also for
// an ASIC init by app_main. 0: no hold.
static float held_mhz = 0;

// Back-off for something that failed, counted in passes of the loop. All zero:
// nothing failed, no wait.
typedef struct {
    int wait; // passes left until the next try
    int next; // length of the wait after that one
} retry_t;

static void retry_after_failure(retry_t * retry, int first, int max)
{
    retry->wait = retry->next > 0 ? retry->next : first;
    retry->next = retry->wait * 2 < max ? retry->wait * 2 : max;
}

// Once per pass, while there is something to try
static bool retry_due(retry_t * retry)
{
    if (retry->wait > 0) retry->wait--;
    return retry->wait == 0;
}

// next > 0: the regulator refused the power off, the core rail may still be on
static retry_t power_off_retry = {0};

static void asic_power_off(GlobalState * GLOBAL_STATE)
{
    if (VCORE_set_voltage(GLOBAL_STATE, 0.0f) == ESP_OK) {
        if (power_off_retry.next > 0) ESP_LOGW(TAG, "ASIC power is off now");
        power_off_retry = (retry_t) {0};
        return;
    }
    if (power_off_retry.next == 0) ESP_LOGE(TAG, "ASIC power off failed, trying again while mining is stopped");
    retry_after_failure(&power_off_retry, VCORE_RETRY_PASSES, POWER_OFF_RETRY_MAX_PASSES);
}

static void mining_stop(GlobalState * GLOBAL_STATE)
{
    ESP_LOGI(TAG, "Stopping mining");
    if (GLOBAL_STATE->DEVICE_CONFIG.bitair) {
        bitair_boot_init_note_stop();
    }

    // Wind frequency down to 50 MHz before cutting power. This also updates
    // the transition tracker so the ramp starts from 50 MHz on next start,
    // rather than the stale pre-reset frequency.
    GLOBAL_STATE->POWER_MANAGEMENT_MODULE.frequency_value = 50;
    GLOBAL_STATE->POWER_MANAGEMENT_MODULE.expected_hashrate = 0;

    ASIC_set_frequency(GLOBAL_STATE);
    ASIC_set_nonce_space(GLOBAL_STATE);

    // Cut ASIC power and hold in reset
    asic_power_off(GLOBAL_STATE);
    asic_hold_reset_low();

    // Mark uninitialized immediately so tasks stop issuing UART commands
    GLOBAL_STATE->ASIC_initalized = false;
    // Bitair: the next start gets the full diode fault-code grace again.
    Thermal_reset_diode_grace();

    // Give tasks time to complete any in-progress UART operation
    vTaskDelay(500 / portTICK_PERIOD_MS);

    // Flush any stale data from the UART buffers
    uart_flush(UART_NUM_1);
    vTaskDelay(100 / portTICK_PERIOD_MS);

    ESP_LOGI(TAG, "Mining stopped");
}

// applied_mhz / applied_mv: the loop's trackers (last_asic_frequency,
// last_core_voltage). They get the values the chip now runs, so the next loop
// pass ramps from there and not from the setting before the stop.
static uint8_t mining_start(GlobalState * GLOBAL_STATE, float * applied_mhz, uint16_t * applied_mv)
{
    ESP_LOGI(TAG, "Starting mining");
    power_off_retry = (retry_t) {0}; // the power goes on now

    // Together with the voltage, so a new setting can't come in between
    held_mhz = 0;
    POWER_MANAGEMENT_init_frequency(GLOBAL_STATE);
    *applied_mhz = GLOBAL_STATE->POWER_MANAGEMENT_MODULE.frequency_value;

    // Restore voltage from NVS
    uint16_t voltage = nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE);
    if (GLOBAL_STATE->DEVICE_CONFIG.bitair) {
        bitair_power_apply_caps(NULL, &voltage); // fuse-safe input power limiter
    }
    if (VCORE_set_voltage(GLOBAL_STATE, (double) voltage / 1000.0) != ESP_OK) {
        // The rail may be off or at an older, lower voltage: don't ramp the chip up on it
        GLOBAL_STATE->SYSTEM_MODULE.asic_status = "ASIC voltage not set";
        GLOBAL_STATE->SYSTEM_MODULE.mining_start_issue = "The mining chip could not be powered. Trying again.";
        ESP_LOGE(TAG, "Mining start failed - core voltage not set");
        return 0;
    }
    *applied_mv = voltage;

    // Wait for voltage to stabilize before touching the ASIC
    vTaskDelay(500 / portTICK_PERIOD_MS);

    // Clear any accumulated UART garbage before init
    uart_flush(UART_NUM_1);
    vTaskDelay(100 / portTICK_PERIOD_MS);

    // Stabilization delay of 2000ms prevents race conditions where tasks are
    // just starting to use the ASIC while power management tries to change frequency
    uint8_t chip_count = asic_initialize(GLOBAL_STATE, ASIC_INIT_RECOVERY, 2000);

    if (chip_count > 0) {
        ESP_LOGI(TAG, "Mining started successfully (%d chip(s))", chip_count);
    } else {
        ESP_LOGE(TAG, "Mining start failed - ASIC not detected");
        GLOBAL_STATE->SYSTEM_MODULE.mining_start_issue = "The mining chip did not answer. Trying again.";
    }

    return chip_count;
}

// mining_start(), or if that failed: power off again. False then: the loop
// stays paused and tries again when retry is due.
static bool try_mining_start(GlobalState * GLOBAL_STATE, float * applied_mhz, uint16_t * applied_mv, retry_t * retry)
{
    if (mining_start(GLOBAL_STATE, applied_mhz, applied_mv) > 0) {
        *retry = (retry_t) {0};
        GLOBAL_STATE->SYSTEM_MODULE.asic_status = NULL; // the error of an earlier try
        GLOBAL_STATE->SYSTEM_MODULE.mining_start_issue = NULL;
        return true;
    }
    mining_stop(GLOBAL_STATE);
    retry_after_failure(retry, START_RETRY_PASSES, START_RETRY_MAX_PASSES);
    ESP_LOGW(TAG, "ASIC power off, next start in %d s", retry->wait * POLL_RATE / 1000);
    return false;
}

static float expected_hashrate(GlobalState * GLOBAL_STATE)
{
    return GLOBAL_STATE->POWER_MANAGEMENT_MODULE.frequency_value * GLOBAL_STATE->DEVICE_CONFIG.family.asic.small_core_count * GLOBAL_STATE->DEVICE_CONFIG.family.asic_count / 1000.0;
}

void POWER_MANAGEMENT_init_frequency(GlobalState * GLOBAL_STATE)
{
    float frequency = nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);
    if (GLOBAL_STATE->DEVICE_CONFIG.bitair) {
        bitair_power_apply_caps(&frequency, NULL); // fuse-safe input power limiter
    }
    if (held_mhz > 0 && frequency > held_mhz) {
        frequency = held_mhz;
    }

    GLOBAL_STATE->POWER_MANAGEMENT_MODULE.frequency_value = frequency;
    GLOBAL_STATE->POWER_MANAGEMENT_MODULE.actual_frequency = 50.0;
    GLOBAL_STATE->POWER_MANAGEMENT_MODULE.expected_hashrate = expected_hashrate(GLOBAL_STATE);
    
    char expected_hashrate_str[16] = {0};
    suffixString(GLOBAL_STATE->POWER_MANAGEMENT_MODULE.expected_hashrate * 1e6, expected_hashrate_str, sizeof(expected_hashrate_str), 0);
    ESP_LOGI(TAG, "ASIC Frequency: %g MHz, Expected hashrate: %sH/s", frequency, expected_hashrate_str);
}

void POWER_MANAGEMENT_task(void * pvParameters)
{
    ESP_LOGI(TAG, "Starting");

    GlobalState * GLOBAL_STATE = (GlobalState *) pvParameters;

    PowerManagementModule * power_management = &GLOBAL_STATE->POWER_MANAGEMENT_MODULE;
    SystemModule * sys_module = &GLOBAL_STATE->SYSTEM_MODULE;

    // Bitair: a restart or power cut during an overheat cool-down skipped the
    // recovery. Do it now, and end overheat mode after the usual cool-down time.
    int overheat_left = 0;
    if (GLOBAL_STATE->DEVICE_CONFIG.bitair && !GLOBAL_STATE->SELF_TEST_MODULE.is_active &&
        nvs_config_get_bool(NVS_CONFIG_OVERHEAT_MODE)) {
        ESP_LOGW(TAG, "Restarted during an overheat cool-down");
        bitair_overheat_recovery();
        vTaskDelay(500 / portTICK_PERIOD_MS); // the settings cache updates asynchronously
        overheat_left = OVERHEAT_LEFT_PASSES;
    }

    POWER_MANAGEMENT_init_frequency(GLOBAL_STATE);
    
    float last_asic_frequency = power_management->frequency_value;

    vTaskDelay(500 / portTICK_PERIOD_MS);
    uint16_t last_core_voltage = 0.0;
    uint16_t failed_core_voltage = 0;
    retry_t vcore_retry = {0};

    uint16_t last_known_asic_voltage = 0;
    float last_known_asic_frequency = 0.0;
    bool is_paused = false;
    retry_t start_retry = {0};
    bool overheat_restart = false; // the start after an overheat found no chip yet

    while (1) {
        if (GLOBAL_STATE->SELF_TEST_MODULE.is_finished) {
            ESP_LOGI(TAG, "Stopped");
            vTaskDelete(NULL);
            return;
        }

        power_management->voltage = Power_get_input_voltage(GLOBAL_STATE);
        Power_get_output(GLOBAL_STATE, &power_management->power, &power_management->current);
        power_management->core_voltage = VCORE_get_voltage_mv(GLOBAL_STATE);

        power_management->chip_temp_avg = Thermal_get_chip_temp(GLOBAL_STATE);
        power_management->chip_temp2_avg = Thermal_get_chip_temp2(GLOBAL_STATE);

        power_management->vr_temp = Power_get_vreg_temp(GLOBAL_STATE);
        if (GLOBAL_STATE->DEVICE_CONFIG.bitair) {
            bitair_pm_sample_done(); // fresh readings for the fuse limiter
        }
        if (overheat_left > 1) {
            overheat_left--;
        } else if (overheat_left == 1 && power_management->vr_temp <= TPS546_THROTTLE_TEMP - 10 &&
                   power_management->chip_temp_avg <= THROTTLE_TEMP) {
            overheat_left = 0;
            nvs_config_set_bool(NVS_CONFIG_OVERHEAT_MODE, false);
        }
        // User pause, hardware fault, or all pools unreachable
        bool wants_stop = sys_module->mining_paused || sys_module->hardware_fault || sys_module->pools_unavailable;
        // Bitair: hard input power trip pauses mining (the fan keeps running)
        if (GLOBAL_STATE->DEVICE_CONFIG.bitair && bitair_power_wants_pause()) {
            wants_stop = true;
        }
        // After a failed cold boot there are no mining tasks: a chip started now would run without work
        if (sys_module->no_mining_tasks) {
            wants_stop = true;
        }
        if (wants_stop) {
            start_retry = (retry_t) {0}; // no start while stopped, the next resume starts at once
            sys_module->mining_start_issue =
                sys_module->no_mining_tasks ? "The mining chip did not answer at power-up. Restart the unit to try again." : NULL;
        }
        if (wants_stop && !is_paused) {
            mining_stop(GLOBAL_STATE);
            is_paused = true;
        } else if (!wants_stop && is_paused) {
            // Bitair: one owner for the first ASIC init. While app_main is in
            // its cold-boot block, stay paused and ask again next loop. If the
            // pause ended before app_main got there (still waiting for Wi-Fi),
            // this loop does the init and app_main skips its own.
            // A retry also waits until the unpowered chip and regulator are cool.
            bool too_hot = start_retry.next > 0 && (power_management->vr_temp > TPS546_THROTTLE_TEMP - 10 ||
                                                    power_management->chip_temp_avg > THROTTLE_TEMP ||
                                                    power_management->chip_temp2_avg > THROTTLE_TEMP);
            if (retry_due(&start_retry) && !too_hot &&
                (!GLOBAL_STATE->DEVICE_CONFIG.bitair || bitair_boot_init_loop_may_start())) {
                if (GLOBAL_STATE->DEVICE_CONFIG.bitair) {
                    bitair_take_init_deferred();
                }
                is_paused = !try_mining_start(GLOBAL_STATE, &last_asic_frequency, &last_core_voltage, &start_retry);
                if (!is_paused && overheat_restart) {
                    overheat_restart = false;
                    nvs_config_set_bool(NVS_CONFIG_OVERHEAT_MODE, false);
                }
            }
        } else if (!wants_stop && GLOBAL_STATE->DEVICE_CONFIG.bitair && !GLOBAL_STATE->ASIC_initalized &&
                   !bitair_boot_init_app_busy() && bitair_take_init_deferred()) {
            // Boot with mining paused (app_main deferred the cold-boot init),
            // and the pause ended before this loop saw it.
            is_paused = !try_mining_start(GLOBAL_STATE, &last_asic_frequency, &last_core_voltage, &start_retry);
        }

        // If we've paused or have a hardware fault, skip doing anything else
        if (is_paused || sys_module->hardware_fault) {
            sys_module->overheat_mode = nvs_config_get_bool(NVS_CONFIG_OVERHEAT_MODE);
            if (power_off_retry.next > 0 && retry_due(&power_off_retry)) {
                asic_power_off(GLOBAL_STATE);
            }
            vTaskDelay(POLL_RATE / portTICK_PERIOD_MS);
            continue;
        }

        bool asic_overheat =
            power_management->chip_temp_avg > THROTTLE_TEMP
            || power_management->chip_temp2_avg > THROTTLE_TEMP;

        if ((power_management->vr_temp > TPS546_THROTTLE_TEMP || asic_overheat) && (power_management->frequency_value > 50 || power_management->voltage > 1000)) {
            if (power_management->chip_temp2_avg > 0) {
                ESP_LOGE(TAG, "OVERHEAT! VR: %fC ASIC1: %fC ASIC2: %fC", power_management->vr_temp, power_management->chip_temp_avg, power_management->chip_temp2_avg);
            } else {
                ESP_LOGE(TAG, "OVERHEAT! VR: %fC ASIC: %fC", power_management->vr_temp, power_management->chip_temp_avg);
            }

            last_known_asic_voltage = nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE);
            last_known_asic_frequency = nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);
            nvs_config_set_bool(NVS_CONFIG_AUTO_FAN_SPEED, false);
            nvs_config_set_u16(NVS_CONFIG_MANUAL_FAN_SPEED, 100);
            nvs_config_set_bool(NVS_CONFIG_OVERHEAT_MODE, true);
            sys_module->overheat_mode = true; // for the API: the stop below takes a while
            overheat_left = 0; // this one ends by itself below
            ESP_LOGW(TAG, "Entering safe mode due to overheat condition. System operation halted.");
            mining_stop(GLOBAL_STATE);
            
            // Note: ASIC temperature readings are invalid when ASIC is powered down (returns -1)
            // For 600-series boards that use ASIC thermal diode, we rely on VR temp and fixed cooling time
            // For boards with EMC internal temp sensor, readings remain valid
            bool asic_temp_valid = GLOBAL_STATE->DEVICE_CONFIG.emc_internal_temp;
            int cooling_cycles = 0;
            const int MIN_COOLING_CYCLES = 6; // Minimum 30 seconds cooling
            
            while (cooling_cycles < MIN_COOLING_CYCLES || power_management->vr_temp > TPS546_THROTTLE_TEMP - 10) {
                vTaskDelay(5000 / portTICK_PERIOD_MS); // Wait 5 seconds
                cooling_cycles++;
                sys_module->overheat_mode = nvs_config_get_bool(NVS_CONFIG_OVERHEAT_MODE);
                if (power_off_retry.next > 0) asic_power_off(GLOBAL_STATE);
                
                power_management->vr_temp = Power_get_vreg_temp(GLOBAL_STATE);
                
                // Only check ASIC temps if they're valid (not using ASIC thermal diode)
                if (asic_temp_valid) {
                    power_management->chip_temp_avg = Thermal_get_chip_temp(GLOBAL_STATE);
                    power_management->chip_temp2_avg = Thermal_get_chip_temp2(GLOBAL_STATE);
                    ESP_LOGW(TAG, "Safe mode active (cycle %d) - VR: %.1f°C ASIC1: %.1f°C ASIC2: %.1f°C",
                             cooling_cycles, power_management->vr_temp, power_management->chip_temp_avg, power_management->chip_temp2_avg);
                    
                    // Continue if ASIC temps still too high
                    if (power_management->chip_temp_avg >  SAFE_TEMP || power_management->chip_temp2_avg > SAFE_TEMP) {
                        cooling_cycles = 0; // Reset cycle count if still hot
                    }
                } else {
                    // For boards using ASIC thermal diode (600 series), rely on VR temp and time
                    ESP_LOGW(TAG, "Safe mode active (cycle %d/%d) - VR: %.1f°C (ASIC temps unavailable while powered down)",
                             cooling_cycles, MIN_COOLING_CYCLES, power_management->vr_temp);
                }
            }
            ESP_LOGI(TAG, "Temperature normalized after %d cooling cycles. Reinitializing ASIC...", cooling_cycles);
            
            uint16_t reduced_voltage = last_known_asic_voltage > ASIC_REDUCTION ? last_known_asic_voltage - ASIC_REDUCTION : 1000;
            float reduced_asic_frequency = last_known_asic_frequency > ASIC_REDUCTION ? last_known_asic_frequency - ASIC_REDUCTION : 400.0;
            
            if (GLOBAL_STATE->DEVICE_CONFIG.bitair) {
                // Bitair: the 525 MHz / 1175 mV recovery point instead of -100 mV / -100 MHz, which
                // undervolts (and can fall below the regulator minimum).
                bitair_overheat_recovery();
            } else {
                nvs_config_set_u16(NVS_CONFIG_ASIC_VOLTAGE, reduced_voltage);
                nvs_config_set_float(NVS_CONFIG_ASIC_FREQUENCY, reduced_asic_frequency);

                ESP_LOGI(TAG, "Restoring at reduced settings: %umV (was %umV), %.0f MHz (was %.0f MHz)",
                         reduced_voltage, last_known_asic_voltage, reduced_asic_frequency, last_known_asic_frequency);
            }
            // The settings cache updates asynchronously: give it a moment
            // so mining_start() reads the new values.
            vTaskDelay(500 / portTICK_PERIOD_MS);

            is_paused = !try_mining_start(GLOBAL_STATE, &last_asic_frequency, &last_core_voltage, &start_retry);
            if (is_paused) {
                // Overheat mode stays on until a later start finds the chip
                overheat_restart = true;
                continue;
            }

            // Frequency reduction will now be applied by normal power management loop
            nvs_config_set_bool(NVS_CONFIG_OVERHEAT_MODE, false);
            ESP_LOGI(TAG, "Resuming normal operation. Reduced frequency (%.0f MHz) will be applied automatically.", reduced_asic_frequency);
        }

        uint16_t core_voltage = GLOBAL_STATE->SELF_TEST_MODULE.is_active
                                 ? GLOBAL_STATE->DEVICE_CONFIG.family.asic.default_voltage_mv
                                 : nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE);
        float asic_frequency = GLOBAL_STATE->SELF_TEST_MODULE.is_active
                                 ? GLOBAL_STATE-> DEVICE_CONFIG.family.asic.default_frequency_mhz
                                 : nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);
        // Bitair: the input power limiter caps manual and preset settings alike
        if (GLOBAL_STATE->DEVICE_CONFIG.bitair && !GLOBAL_STATE->SELF_TEST_MODULE.is_active) {
            bitair_power_apply_caps(&asic_frequency, &core_voltage);
        }

        // Bitair: a thermal step-down lowers frequency and voltage together.
        // Lower the frequency first so the chip never runs the old frequency
        // on the new, lower voltage (raising: voltage first, as before).
        bool freq_first = GLOBAL_STATE->DEVICE_CONFIG.bitair && last_core_voltage != 0 &&
                          core_voltage < last_core_voltage && asic_frequency < last_asic_frequency;
        // Bitair: at most one 25 MHz ramp step per loop, so the sensors are read
        // (and new caps apply) while the frequency changes, instead of one
        // blocking ramp of several seconds.
        float bitair_target_mhz = asic_frequency;
        if (GLOBAL_STATE->DEVICE_CONFIG.bitair && !GLOBAL_STATE->SELF_TEST_MODULE.is_active) {
            asic_frequency = bitair_ramp_next_mhz(last_asic_frequency, asic_frequency, BITAIR_RAMP_STEP_MHZ);
        }
        // last_core_voltage only takes what the regulator accepted: a failed set
        // is tried again, a new target voltage right away. It may have changed the
        // rail all the same, so going back to last_core_voltage needs a set too.
        if (core_voltage != failed_core_voltage) {
            vcore_retry = (retry_t) {0};
        }
        bool set_voltage = (core_voltage != last_core_voltage || failed_core_voltage != 0) && retry_due(&vcore_retry);
        esp_err_t voltage_err = ESP_OK;
        if (set_voltage && !freq_first) {
            ESP_LOGI(TAG, "setting new vcore voltage to %umV", core_voltage);
            voltage_err = VCORE_set_voltage(GLOBAL_STATE, (double) core_voltage / 1000.0);
            if (voltage_err == ESP_OK) last_core_voltage = core_voltage;
        }

        // No higher frequency until the regulator has accepted the voltage. Lowering is never held.
        bool hold = asic_frequency > last_asic_frequency && (voltage_err != ESP_OK || failed_core_voltage != 0);
        held_mhz = hold ? last_asic_frequency : 0;
        if (hold) {
            asic_frequency = last_asic_frequency;
        }

        if (asic_frequency != last_asic_frequency) {
            ESP_LOGI(TAG, "New ASIC frequency requested: %g MHz (current: %g MHz)", asic_frequency, last_asic_frequency);
            
            power_management->frequency_value = asic_frequency;
            power_management->expected_hashrate = expected_hashrate(GLOBAL_STATE);

            ASIC_set_frequency(GLOBAL_STATE);
            ASIC_set_nonce_space(GLOBAL_STATE);
            
            last_asic_frequency = asic_frequency;
        }

        // Frequency first: the lower voltage follows once the frequency has
        // reached its target (on Bitair that can take a few loops).
        if (set_voltage && freq_first && asic_frequency == bitair_target_mhz) {
            ESP_LOGI(TAG, "setting new vcore voltage to %umV", core_voltage);
            voltage_err = VCORE_set_voltage(GLOBAL_STATE, (double) core_voltage / 1000.0);
            if (voltage_err == ESP_OK) last_core_voltage = core_voltage;
        }
        if (voltage_err != ESP_OK) {
            failed_core_voltage = core_voltage;
            if (GLOBAL_STATE->DEVICE_CONFIG.bitair && last_core_voltage == 0) {
                // The rail never came on: app_main must leave the first init to this loop
                bitair_boot_init_note_stop();
            }
            retry_after_failure(&vcore_retry, VCORE_RETRY_PASSES, VCORE_RETRY_MAX_PASSES);
            ESP_LOGE(TAG, "Core voltage not set, next try in %d s", vcore_retry.wait * POLL_RATE / 1000);
        } else if (set_voltage && core_voltage == last_core_voltage) {
            failed_core_voltage = 0;
        }

        // Check for changing of overheat mode
        bool new_overheat_mode = nvs_config_get_bool(NVS_CONFIG_OVERHEAT_MODE);
        
        if (new_overheat_mode != sys_module->overheat_mode) {
            sys_module->overheat_mode = new_overheat_mode;
            ESP_LOGI(TAG, "Overheat mode updated to: %d", sys_module->overheat_mode);
        }

        VCORE_check_fault(GLOBAL_STATE);

        // looper:
        vTaskDelay(POLL_RATE / portTICK_PERIOD_MS);
    }
}
