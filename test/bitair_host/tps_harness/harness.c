// Host harness for main/power/TPS546.c: the real regulator driver against a
// fake TPS546 on the I2C bus.
//
// VOUT_MODE holds the exponent of every ULINEAR16 voltage. Its read result was
// ignored, so a failed read turned a stack value into the voltage reading, and
// into the VOUT_COMMAND and the voltage limits sent to the regulator.
#include <stdarg.h>
#include <stdio.h>
#include "tps_stubs.h"
// TPS546.c is firmware code, compiled as it is.
#include "TPS546.c"

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

void harness_log(const char *fmt, ...) { (void)fmt; }
const char *esp_err_to_name(esp_err_t e) { return e == ESP_OK ? "ESP_OK" : "ESP_ERR"; }

// ---------------------------------------------------------------------------
// The regulator: registers, and which of them don't answer
// ---------------------------------------------------------------------------
#define VOUT_MODE_LINEAR_M9 0x17   // exponent -9: 1 V = 512
static uint16_t g_reg[256];
static int g_writes[256];
static int g_read_fails[256];      // this many reads of the register fail (-1 = all)
static bool g_write_fails[256];
static TickType_t g_ticks;

void vTaskDelay(TickType_t ticks) { g_ticks += ticks; }
TickType_t xTaskGetTickCount(void) { return g_ticks; }

esp_err_t i2c_bitaxe_add_device(uint8_t address, i2c_master_dev_handle_t *dev, const char *tag)
{
    (void)tag;
    *dev = address;
    return ESP_OK;
}
esp_err_t i2c_master_receive(i2c_master_dev_handle_t dev, uint8_t *buf, size_t len, int timeout_ms)
{
    (void)dev; (void)buf; (void)len; (void)timeout_ms;
    return ESP_FAIL;   // no alert pending
}
esp_err_t i2c_bitaxe_register_read(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *buf, size_t len)
{
    (void)dev;
    if (g_read_fails[reg] != 0) {
        if (g_read_fails[reg] > 0) g_read_fails[reg]--;
        memset(buf, 0x0A, len);    // an aborted transfer leaves anything in the buffer
        return ESP_FAIL;
    }
    if (reg == PMBUS_IC_DEVICE_ID && len == 7) {
        buf[0] = 6;
        memcpy(buf + 1, DEVICE_ID_TPS546D24A, 6);
        return ESP_OK;
    }
    memset(buf, 0, len);
    buf[0] = (uint8_t)g_reg[reg];
    if (len > 1) buf[1] = (uint8_t)(g_reg[reg] >> 8);
    return ESP_OK;
}
static esp_err_t reg_write(uint8_t reg, uint16_t v)
{
    if (g_write_fails[reg]) return ESP_FAIL;
    g_reg[reg] = v;
    g_writes[reg]++;
    return ESP_OK;
}
esp_err_t i2c_bitaxe_register_write_addr(i2c_master_dev_handle_t dev, uint8_t reg) { (void)dev; return reg_write(reg, 0); }
esp_err_t i2c_bitaxe_register_write_byte(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t v) { (void)dev; return reg_write(reg, v); }
esp_err_t i2c_bitaxe_register_write_word(i2c_master_dev_handle_t dev, uint8_t reg, uint16_t v) { (void)dev; return reg_write(reg, v); }
esp_err_t i2c_bitaxe_register_write_bytes(i2c_master_dev_handle_t dev, uint8_t *d, uint8_t len)
{
    (void)dev;
    return reg_write(d[0], len > 1 ? d[1] : 0);
}

static void regulator_reset(void)
{
    memset(g_reg, 0, sizeof(g_reg));
    memset(g_writes, 0, sizeof(g_writes));
    memset(g_read_fails, 0, sizeof(g_read_fails));
    memset(g_write_fails, 0, sizeof(g_write_fails));
    g_reg[PMBUS_VOUT_MODE] = VOUT_MODE_LINEAR_M9;
}

static const uint8_t VOLTAGE_REGS[] = {
    PMBUS_VOUT_COMMAND, PMBUS_VOUT_MAX, PMBUS_VOUT_MIN, PMBUS_VOUT_OV_FAULT_LIMIT, PMBUS_VOUT_OV_WARN_LIMIT,
    PMBUS_VOUT_MARGIN_HIGH, PMBUS_VOUT_MARGIN_LOW, PMBUS_VOUT_UV_WARN_LIMIT, PMBUS_VOUT_UV_FAULT_LIMIT,
};
static int voltage_writes(void)
{
    int n = 0;
    for (size_t i = 0; i < sizeof(VOLTAGE_REGS); i++) n += g_writes[VOLTAGE_REGS[i]];
    return n;
}
static bool reg_is(uint8_t reg, float volts) { return fabsf(g_reg[reg] / 512.0f - volts) < 0.003f; }

// ---------------------------------------------------------------------------
// Tests. "Never read" is a state of the driver from power-up: those come first.
// ---------------------------------------------------------------------------
static void test_mode_never_read(void)
{
    // The regulator answers, only VOUT_MODE doesn't.
    regulator_reset();
    g_read_fails[PMBUS_VOUT_MODE] = -1;
    CHECK(TPS546_init(TPS546_CONFIG_DEFAULT) != ESP_OK);
    CHECK(voltage_writes() == 0);
    CHECK(g_writes[PMBUS_OPERATION] == 1 && g_reg[PMBUS_OPERATION] == OPERATION_OFF);
    CHECK(g_ticks < 200);   // gives up quickly

    // A reading is a failed reading, as the limiter's sensor check expects.
    g_reg[PMBUS_READ_VOUT] = 614;
    uint32_t fails = TPS546_get_read_fail_count();
    CHECK(TPS546_get_vout() == 0.0f);
    CHECK(TPS546_get_read_fail_count() == fails + 1);

    // No voltage is sent and the output isn't switched on. Off always works.
    CHECK(TPS546_set_vout(1.2f) != ESP_OK);
    CHECK(voltage_writes() == 0 && g_reg[PMBUS_OPERATION] == OPERATION_OFF);
    CHECK(TPS546_set_vout(0.0f) == ESP_OK && g_writes[PMBUS_OPERATION] == 2);
}

static void test_init_retries(void)
{
    regulator_reset();
    g_read_fails[PMBUS_VOUT_MODE] = 3;
    CHECK(TPS546_init(TPS546_CONFIG_DEFAULT) == ESP_OK);
    CHECK(reg_is(PMBUS_VOUT_COMMAND, 1.2f) && reg_is(PMBUS_VOUT_MAX, 2.0f) && reg_is(PMBUS_VOUT_MIN, 1.0f));
    CHECK(reg_is(PMBUS_VOUT_OV_FAULT_LIMIT, 1.25f) && reg_is(PMBUS_VOUT_UV_FAULT_LIMIT, 0.75f));
    CHECK(g_reg[PMBUS_OPERATION] == OPERATION_OFF);
}

static void test_mode_read_fails_later(void)
{
    regulator_reset();
    CHECK(TPS546_init(TPS546_CONFIG_DEFAULT) == ESP_OK);
    CHECK(TPS546_set_vout(1.2f) == ESP_OK && reg_is(PMBUS_VOUT_COMMAND, 1.2f) && g_reg[PMBUS_OPERATION] == OPERATION_ON);
    // From now on every VOUT_MODE read fails: the last good one counts.
    g_read_fails[PMBUS_VOUT_MODE] = -1;
    g_reg[PMBUS_READ_VOUT] = 602;
    uint32_t fails = TPS546_get_read_fail_count();
    CHECK(fabsf(TPS546_get_vout() - 602 / 512.0f) < 0.001f);
    CHECK(TPS546_get_read_fail_count() == fails);
    CHECK(TPS546_set_vout(1.175f) == ESP_OK && reg_is(PMBUS_VOUT_COMMAND, 1.175f));
    CHECK(reg_is(PMBUS_VOUT_OV_FAULT_LIMIT, 1.25f) && reg_is(PMBUS_VOUT_MARGIN_LOW, 0.9f));
    // A failed READ_VOUT keeps the last reading and is counted, as before.
    g_read_fails[PMBUS_READ_VOUT] = 1;
    CHECK(fabsf(TPS546_get_vout() - 602 / 512.0f) < 0.001f && TPS546_get_read_fail_count() == fails + 1);
}

// The caller retries a set that failed, so every failure must be reported.
static void test_failed_set_is_reported(void)
{
    regulator_reset();
    CHECK(TPS546_init(TPS546_CONFIG_DEFAULT) == ESP_OK);
    g_write_fails[PMBUS_VOUT_COMMAND] = true;
    CHECK(TPS546_set_vout(1.2f) != ESP_OK && g_reg[PMBUS_OPERATION] == OPERATION_OFF);
    g_write_fails[PMBUS_VOUT_COMMAND] = false;
    g_write_fails[PMBUS_VOUT_OV_FAULT_LIMIT] = true;
    CHECK(TPS546_set_vout(1.2f) != ESP_OK && g_reg[PMBUS_OPERATION] == OPERATION_OFF);
    g_write_fails[PMBUS_VOUT_OV_FAULT_LIMIT] = false;
    CHECK(TPS546_set_vout(1.2f) == ESP_OK && g_reg[PMBUS_OPERATION] == OPERATION_ON);
    CHECK(TPS546_set_vout(2.5f) != ESP_OK && reg_is(PMBUS_VOUT_COMMAND, 1.2f));
}

int main(void)
{
    test_mode_never_read();
    test_init_retries();
    test_mode_read_fails_later();
    test_failed_set_is_reported();
    printf("tps_harness: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
