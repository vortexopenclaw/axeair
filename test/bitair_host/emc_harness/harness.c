// Host harness for main/thermal/EMC2101.c: the real fan controller driver
// against a fake EMC2101 on the I2C bus (stubs shared with tps_harness).
//
// The chip starts a stopped fan with a kick of its own: 100 % for 3.2 s by
// default, whatever the fan setting or the board's fan cap says.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "tps_stubs.h"
#include "EMC2101.c"

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

void harness_log(const char *fmt, ...) { (void)fmt; }
const char *esp_err_to_name(esp_err_t e) { return e == ESP_OK ? "ESP_OK" : "ESP_ERR"; }

static uint8_t g_reg[256];
static bool g_write_fails[256], g_read_fails[256];
static int g_stuck_reg = -1;       // accepts writes on the bus but keeps its value
static float g_peak_drive;         // highest fan drive in percent, the kick included

esp_err_t i2c_bitaxe_add_device(uint8_t address, i2c_master_dev_handle_t *dev, const char *tag)
{
    (void)tag;
    *dev = address;
    return ESP_OK;
}
esp_err_t i2c_bitaxe_register_read(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *buf, size_t len)
{
    (void)dev;
    if (g_read_fails[reg]) return ESP_FAIL;
    memset(buf, 0, len);
    buf[0] = g_reg[reg];
    return ESP_OK;
}
esp_err_t i2c_bitaxe_register_write_byte(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t data)
{
    (void)dev;
    if (g_write_fails[reg]) return ESP_FAIL;
    if (reg == EMC2101_REG_FAN_SETTING && g_reg[reg] == 0 && data != 0) {
        static const float kick[] = {0.0f, 50.0f, 75.0f, 100.0f};
        uint8_t s = g_reg[EMC2101_FAN_SPINUP];
        float d = (s & 7) != 0 ? kick[(s >> 3) & 3] : 0.0f;
        if (d > g_peak_drive) g_peak_drive = d;
    }
    if (reg != g_stuck_reg) g_reg[reg] = data;
    if (reg == EMC2101_REG_FAN_SETTING && data * 100.0f / 63.0f > g_peak_drive) g_peak_drive = data * 100.0f / 63.0f;
    return ESP_OK;
}

static void power_on(void)
{
    memset(g_reg, 0, sizeof(g_reg));
    memset(g_write_fails, 0, sizeof(g_write_fails));
    memset(g_read_fails, 0, sizeof(g_read_fails));
    g_reg[EMC2101_FAN_SPINUP] = 0x3F;   // chip default: 100 %, 3.2 s
    g_stuck_reg = -1;
    g_peak_drive = 0.0f;
    max_fan_reg = EMC2101_FAN_REG_MAX;
}

int main(void)
{
    // A board without a fan cap keeps the chip's own kick
    power_on();
    CHECK(EMC2101_init(0) == ESP_OK && g_reg[EMC2101_FAN_SPINUP] == 0x3F);

    // Bitair: cap first, then init (Thermal_init)
    power_on();
    EMC2101_set_max_fan_reg(0x2F);
    CHECK(EMC2101_init(0) == ESP_OK);
    CHECK(EMC2101_set_fan_reg_checked(0x17) == ESP_OK && g_reg[EMC2101_REG_FAN_SETTING] == 0x17);   // Light
    CHECK(g_peak_drive == 50.0f);
    // Off and on again
    g_peak_drive = 0.0f;
    CHECK(EMC2101_set_fan_reg_checked(0) == ESP_OK && EMC2101_set_fan_reg_checked(0x17) == ESP_OK && g_peak_drive == 50.0f);
    // The cap still holds, and a capped value is not a failed check
    CHECK(EMC2101_set_fan_reg_checked(0x3F) == ESP_OK && g_reg[EMC2101_REG_FAN_SETTING] == 0x2F);

    // The kick can't be set: not worth stopping the unit for
    power_on();
    EMC2101_set_max_fan_reg(0x2F);
    g_write_fails[EMC2101_FAN_SPINUP] = true;
    CHECK(EMC2101_init(0) == ESP_OK);

    // The fan check: refused, not readable, or not taken over by the chip
    g_write_fails[EMC2101_REG_FAN_SETTING] = true;
    CHECK(EMC2101_set_fan_reg_checked(0x17) != ESP_OK);
    g_write_fails[EMC2101_REG_FAN_SETTING] = false;
    g_read_fails[EMC2101_REG_FAN_SETTING] = true;
    CHECK(EMC2101_set_fan_reg_checked(0x17) != ESP_OK);
    g_read_fails[EMC2101_REG_FAN_SETTING] = false;
    g_reg[EMC2101_REG_FAN_SETTING] = 0;
    g_stuck_reg = EMC2101_REG_FAN_SETTING;
    CHECK(EMC2101_set_fan_reg_checked(0x17) != ESP_OK);
    g_stuck_reg = -1;
    CHECK(EMC2101_set_fan_reg_checked(0x17) == ESP_OK);

    printf("emc_harness: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
