/*
 * Host unit tests for main/heatbit_cloud/hb_protocol.c.
 * Uses a FAKE device identity and FAKE hosts only (example.invalid).
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hb_protocol.h"
#include "bitair_logic.h"

static int s_failures;
static int s_checks;

#define CHECK(cond) do { s_checks++; if (!(cond)) { s_failures++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_STR(a, b) do { s_checks++; const char *_a = (a); const char *_b = (b); \
    if (_a == NULL || _b == NULL || strcmp(_a, _b) != 0) { s_failures++; \
    fprintf(stderr, "FAIL %s:%d:\n  got:  %s\n  want: %s\n", __FILE__, __LINE__, _a ? _a : "(null)", _b ? _b : "(null)"); } } while (0)

static const char *FAKE_UUID = "12345678-90ab-4cde-8f01-234567890abc";
static const char *FAKE_WORKER = "0123456789abcd";

static const hb_endpoints_t EP = {
    .api_url = "https://api.example.invalid",
    .metrics_path = "/api/v9/things/update/",
    .pool_config_path = "/api/v9/things/config/",
    .ws_url = "wss://api.example.invalid:8443/ws/thing",
    .mqtt_host = "192.0.2.10",
    .mqtt_port = 1883,
    .telemetry_topic = "things/%s/up",
    .commands_topic = "things/%s/down",
};

static void test_identity(void)
{
    CHECK(hb_uuid_valid(FAKE_UUID));
    CHECK(!hb_uuid_valid("12345678-90AB-4cde-8f01-234567890abc"));   /* upper case */
    CHECK(!hb_uuid_valid("1234567890ab-4cde-8f01-234567890abc"));
    CHECK(!hb_uuid_valid("12345678-90ab-4cde-8f01-234567890ab"));
    CHECK(!hb_uuid_valid("1234567--90ab-4cde-8f01-234567890abc"));
    CHECK(!hb_uuid_valid(NULL));
    CHECK(hb_worker_id_valid(FAKE_WORKER));
    CHECK(!hb_worker_id_valid("0123456789abc"));
    CHECK(!hb_worker_id_valid("0123456789abcg"));
    CHECK(!hb_worker_id_valid("0123456789ABCD"));
}

static void test_base64url(void)
{
    char out[32];
    CHECK(hb_base64url((const uint8_t *)"\xfb\xff", 2, out, sizeof(out)) == HB_OK);
    CHECK_STR(out, "-_8=");
    CHECK(hb_base64url((const uint8_t *)"foobar", 6, out, sizeof(out)) == HB_OK);
    CHECK_STR(out, "Zm9vYmFy");
    CHECK(hb_base64url((const uint8_t *)"f", 1, out, sizeof(out)) == HB_OK);
    CHECK_STR(out, "Zg==");
    CHECK(hb_base64url((const uint8_t *)"foobar", 6, out, 8) == HB_ERR_SIZE);
}

static void test_fernet(const char *token_file)
{
    const uint8_t iv[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    char tok[192];
    CHECK(hb_fernet_token(FAKE_UUID, FAKE_WORKER, 123456, iv, tok, sizeof(tok)) == HB_OK);
    /* 1 + 8 + 16 + 16 + 32 = 73 bytes -> 100 base64 chars */
    CHECK(strlen(tok) == 100);
    CHECK(strncmp(tok, "gAAAAAAAAeJA", 12) == 0);  /* 0x80 | ts=123456 big endian */
    CHECK(hb_fernet_token("not-a-uuid", FAKE_WORKER, 1, iv, tok, sizeof(tok)) == HB_ERR_ARG);
    CHECK(hb_fernet_token(FAKE_UUID, FAKE_WORKER, 1, iv, tok, 50) == HB_ERR_SIZE);

    /* Deterministic: same input -> same token; different IV -> different token. */
    char tok2[192];
    CHECK(hb_fernet_token(FAKE_UUID, FAKE_WORKER, 123456, iv, tok, sizeof(tok)) == HB_OK);
    CHECK(hb_fernet_token(FAKE_UUID, FAKE_WORKER, 123456, iv, tok2, sizeof(tok2)) == HB_OK);
    CHECK_STR(tok, tok2);
    uint8_t iv2[16];
    memcpy(iv2, iv, 16);
    iv2[0] = 0xff;
    CHECK(hb_fernet_token(FAKE_UUID, FAKE_WORKER, 123456, iv2, tok2, sizeof(tok2)) == HB_OK);
    CHECK(strcmp(tok, tok2) != 0);

    FILE *f = fopen(token_file, "w");
    CHECK(f != NULL);
    if (f != NULL) {
        fprintf(f, "%s %s %s %d\n", FAKE_UUID, FAKE_WORKER, tok, 123456);
        /* A second token with a large uptime (30 days). */
        CHECK(hb_fernet_token(FAKE_UUID, FAKE_WORKER, 2592000, iv2, tok2, sizeof(tok2)) == HB_OK);
        fprintf(f, "%s %s %s %d\n", FAKE_UUID, FAKE_WORKER, tok2, 2592000);
        fclose(f);
    }

    hb_identity_t id;
    snprintf(id.uuid, sizeof(id.uuid), "%s", FAKE_UUID);
    snprintf(id.worker_id, sizeof(id.worker_id), "%s", FAKE_WORKER);
    char hdr[512];
    CHECK(hb_ws_headers(&id, 123456, iv, hdr, sizeof(hdr)) == HB_OK);
    char want[512];
    snprintf(want, sizeof(want), "Auth: %s\r\nMiner: %s\r\nModel: bitair\r\n", tok, FAKE_UUID);
    CHECK_STR(hdr, want);
    CHECK(hb_ws_headers(&id, 1, iv, hdr, 64) == HB_ERR_SIZE);
    id.worker_id[0] = 'X';
    CHECK(hb_ws_headers(&id, 1, iv, hdr, sizeof(hdr)) == HB_ERR_ARG);
}

static void test_ws_status(void)
{
    CHECK_STR(hb_air_quality_level(0, 400), "good");
    CHECK_STR(hb_air_quality_level(299, 599), "good");
    CHECK_STR(hb_air_quality_level(300, 400), "moderate");
    CHECK_STR(hb_air_quality_level(10, 600), "moderate");
    CHECK_STR(hb_air_quality_level(601, 400), "fair");
    CHECK_STR(hb_air_quality_level(10, 1001), "fair");
    CHECK_STR(hb_air_quality_level(1201, 400), "poor");
    CHECK_STR(hb_air_quality_level(10, 1501), "poor");

    char *s = hb_build_ws_air_msg(FAKE_UUID, 250, 450, 0.012f);
    CHECK_STR(s, "{\"voc\":0.25,\"co2\":450,\"gas\":0.012000000104308128,\"air_quality_status\":\"good\","
                 "\"color\":[0,178,62],\"miner_id\":\"12345678-90ab-4cde-8f01-234567890abc\"}");
    free(s);
    s = hb_build_ws_air_msg(FAKE_UUID, 700, 1600, 0);
    CHECK(s != NULL && strstr(s, "\"air_quality_status\":\"poor\",\"color\":[223,26,26]") != NULL);
    free(s);

    s = hb_build_ws_miner_msg(FAKE_UUID, 18.5f, 1234567);
    CHECK_STR(s, "{\"miner_consumption\":18.5,\"heater_consumption\":18.5,\"mhs_5s\":1234567,"
                 "\"miner_id\":\"12345678-90ab-4cde-8f01-234567890abc\"}");
    free(s);

    s = hb_build_ws_power_msg(FAKE_UUID, "heater", "turbo", true);
    CHECK_STR(s, "{\"work_mode\":\"heater\",\"fan_mode\":\"turbo\",\"power_pin\":true,\"power_mode\":1,"
                 "\"miner_id\":\"12345678-90ab-4cde-8f01-234567890abc\"}");
    free(s);
    s = hb_build_ws_power_msg(FAKE_UUID, "air_purifier", "off", false);
    CHECK(s != NULL && strstr(s, "\"power_pin\":false,\"power_mode\":0") != NULL);
    free(s);
    CHECK(hb_build_ws_power_msg(FAKE_UUID, NULL, "off", false) == NULL);

    CHECK(hb_mhs_from_ghs(1200.4f) == 1200400);
    CHECK(hb_mhs_from_ghs(0.0f) == 0);
    CHECK(hb_mhs_from_ghs(-5.0f) == 0);
    CHECK(hb_mhs_from_ghs(1e12f) == UINT32_MAX);
}

/* Runs one frame through parse/check/aggregate/ack like the firmware does. */
static char *run_command(const char *frame, hb_command_t *cmd_out)
{
    hb_command_t cmd;
    cJSON *root = hb_command_parse(frame, strlen(frame), &cmd);
    if (root == NULL) {
        return NULL;
    }
    const char *err = NULL;
    hb_cmd_result_t r[3];
    r[0] = hb_command_check_work_mode(&cmd, &err);
    r[1] = hb_command_check_fan_mode(&cmd, &err);
    r[2] = hb_command_check_monitor_logging(&cmd, &err);
    bool ok;
    const char *e;
    hb_command_aggregate(r, err, &ok, &e);
    char *ack = hb_build_ack(root, ok, e, FAKE_UUID);
    cJSON_Delete(root);
    if (cmd_out) *cmd_out = cmd;
    return ack;
}

static void test_commands(void)
{
    hb_command_t c;
    char *ack = run_command("{\"fan_mode\":\"turbo\",\"task_uuid\":\"t-1\"}", &c);
    CHECK_STR(ack, "{\"fan_mode\":\"turbo\",\"task_uuid\":\"t-1\",\"success\":true,"
                   "\"miner_id\":\"12345678-90ab-4cde-8f01-234567890abc\"}");
    CHECK(c.has_fan_mode && strcmp(c.fan_mode, "turbo") == 0 && strcmp(c.task_uuid, "t-1") == 0);
    free(ack);

    ack = run_command("{\"fan_mode\":\"max\",\"task_uuid\":\"t-2\"}", NULL);
    CHECK_STR(ack, "{\"fan_mode\":\"max\",\"task_uuid\":\"t-2\",\"success\":false,\"error\":\"unsupported fan_mode\","
                   "\"miner_id\":\"12345678-90ab-4cde-8f01-234567890abc\"}");
    free(ack);

    ack = run_command("{\"fan_mode\":3}", NULL);
    CHECK(ack != NULL && strstr(ack, "\"error\":\"invalid fan_mode\"") != NULL);
    free(ack);

    ack = run_command("{\"work_mode\":\"air_purifier\",\"task_uuid\":\"t-3\"}", &c);
    CHECK(ack != NULL && strstr(ack, "\"success\":true") != NULL && strstr(ack, "error") == NULL);
    CHECK(c.has_work_mode && strcmp(c.work_mode, "air_purifier") == 0);
    free(ack);

    ack = run_command("{\"work_mode\":\"sauna\"}", NULL);
    CHECK(ack != NULL && strstr(ack, "\"error\":\"unsupported work_mode\"") != NULL);
    free(ack);
    ack = run_command("{\"work_mode\":null}", NULL);
    CHECK(ack != NULL && strstr(ack, "\"error\":\"invalid work_mode\"") != NULL);
    free(ack);

    ack = run_command("{\"monitor_logging_enabled\":true}", &c);
    CHECK(ack != NULL && strstr(ack, "\"success\":true") != NULL);
    CHECK(c.has_monitor_logging && c.monitor_logging);
    free(ack);
    ack = run_command("{\"monitor_logging_enabled\":\"yes\"}", NULL);
    CHECK(ack != NULL && strstr(ack, "\"error\":\"invalid monitor_logging_enabled\"") != NULL);
    free(ack);

    /* Nothing we know: stock answers "unsupported command". */
    ack = run_command("{\"reboot\":true,\"task_uuid\":\"t-4\"}", NULL);
    CHECK_STR(ack, "{\"reboot\":true,\"task_uuid\":\"t-4\",\"success\":false,\"error\":\"unsupported command\","
                   "\"miner_id\":\"12345678-90ab-4cde-8f01-234567890abc\"}");
    free(ack);

    /* Combined: one valid, one invalid -> failure with the failing message. */
    ack = run_command("{\"work_mode\":\"heater\",\"fan_mode\":\"warp\"}", NULL);
    CHECK(ack != NULL && strstr(ack, "\"success\":false,\"error\":\"unsupported fan_mode\"") != NULL);
    free(ack);

    /* The ack replaces stale success/error/miner_id fields sent by the server. */
    ack = run_command("{\"fan_mode\":\"silent\",\"success\":false,\"error\":\"x\",\"miner_id\":\"other\"}", NULL);
    CHECK_STR(ack, "{\"fan_mode\":\"silent\",\"success\":true,\"miner_id\":\"12345678-90ab-4cde-8f01-234567890abc\"}");
    free(ack);

    /* Not JSON / not an object: ignored (no ack), like stock. */
    CHECK(run_command("hello", NULL) == NULL);
    CHECK(run_command("[1,2]", NULL) == NULL);
    CHECK(hb_command_parse("{\"fan_mode\":\"off\"}", 5, &c) == NULL);  /* truncated length */
}

static void test_pool_config(void)
{
    hb_pool_config_t p;
    CHECK(hb_pool_config_parse("{\"body\":{\"url\":\"stratum+tcp://pool.example.invalid:3333\",\"worker\":\"bc1qexample.bitair\","
                               "\"password\":\"x\",\"psu_power_limit\":40}}", &p) == HB_OK);
    CHECK(p.has_pool && strcmp(p.host, "pool.example.invalid") == 0 && p.port == 3333 && p.tls == 0);
    CHECK(p.has_worker && strcmp(p.worker, "bc1qexample.bitair") == 0);
    CHECK(p.has_password && strcmp(p.password, "x") == 0);
    CHECK(p.has_power_limit && p.power_limit_w == 40);

    CHECK(hb_pool_config_parse("{\"body\":{\"url\":\"  stratum+ssl://pool.example.invalid:4333/ \"}}", &p) == HB_OK);
    CHECK(p.has_pool && p.tls == 1 && p.port == 4333);
    CHECK(hb_pool_config_parse("{\"body\":{\"url\":\"pool.example.invalid:3333\"}}", &p) == HB_OK);
    CHECK(p.has_pool && p.tls == 0);
    CHECK(hb_pool_config_parse("{\"body\":{\"url\":\"http://pool.example.invalid:3333\"}}", &p) == HB_OK);
    CHECK(!p.has_pool);
    CHECK(hb_pool_config_parse("{\"body\":{\"url\":\"stratum+tcp://pool example:3333\"}}", &p) == HB_OK);
    CHECK(!p.has_pool);
    CHECK(hb_pool_config_parse("{\"body\":{\"url\":\"stratum+tcp://pool.example.invalid\"}}", &p) == HB_OK);
    CHECK(!p.has_pool);
    CHECK(hb_pool_config_parse("{\"body\":{\"url\":\"stratum+tcp://pool.example.invalid:70000\"}}", &p) == HB_OK);
    CHECK(!p.has_pool);
    CHECK(hb_pool_config_parse("{\"body\":{\"worker\":\"bad\\\"worker\",\"password\":\"p\\\"q\"}}", &p) == HB_OK);
    CHECK(!p.has_worker && !p.has_password && !p.has_pool);
    CHECK(hb_pool_config_parse("{\"body\":{\"psu_power_limit\":-1}}", &p) == HB_OK);
    CHECK(!p.has_power_limit);
    CHECK(hb_pool_config_parse("{\"nobody\":{}}", &p) == HB_ERR_FORMAT);
    CHECK(hb_pool_config_parse("not json", &p) == HB_ERR_FORMAT);
    CHECK(hb_pool_config_parse("", &p) == HB_ERR_ARG);

    CHECK(hb_response_code("{\"code\":40502,\"detail\":\"x\"}") == 40502);
    CHECK(hb_response_code("{\"code\":\"40502\"}") == 40502);
    CHECK(hb_response_code("{}") == 0);
    CHECK(hb_response_code("oops") == 0);
}

static void test_metrics(void)
{
    hb_security_info_t sec = {
        .cert_enrolled = false,
        .secure_boot = false,
        .flash_encryption = false,
        .key_purpose = {0, 0, 0, 0, 0, 0},
        .running_partition = "ota_1",
        .bootloader_desc_ok = true,
        .bootloader_version = 1,
        .bootloader_idf = "v5.5.4",
        .bootloader_secure_version = 0,
    };
    hb_metrics_t m = {
        .miner_id = FAKE_UUID,
        .ssid = "home",
        .mhs_5s = 1180000,
        .fan_mode = "auto",
        .work_mode = "heater",
        .power_pin = true,
        .firmware_version = "0.0.38",
        .voc = 120,
        .gas = 0.01f,
        .co2 = 520,
        .miner_consumption = 18.9f,
        .temp_sensor_fault = false,
        .security = &sec,
    };
    char *s = hb_build_metrics(&m);
    CHECK_STR(s, "{\"miner_id\":\"12345678-90ab-4cde-8f01-234567890abc\",\"ssid\":\"home\",\"mhs_5s\":1180000,"
                 "\"fan_mode\":\"auto\",\"work_mode\":\"heater\",\"power_pin\":true,\"firmware_version\":\"0.0.38\","
                 "\"sensor_data\":{\"voc\":120,\"gas\":0.00999999977648258,\"co2\":520},\"miner_consumption\":18,"
                 "\"temp_sensor_fault\":false,\"security\":{\"device_cert\":{\"enrolled\":false},\"secure_boot\":false,"
                 "\"flash_encryption\":false,\"key_purposes\":[0,0,0,0,0,0],\"sb_key_revoked\":[false,false,false],"
                 "\"dis_pad_jtag\":false,\"dis_usb_jtag\":false,\"dis_download_mode\":false,\"security_download\":false,"
                 "\"app_secure_version\":0,\"running_partition\":\"ota_1\",\"bootloader\":{\"version\":1,\"idf\":\"v5.5.4\","
                 "\"secure_version\":0}}}");
    free(s);
    m.security = NULL;
    m.ssid = "a\"b";   /* escaped, unlike stock's printf */
    s = hb_build_metrics(&m);
    CHECK(s != NULL && strstr(s, "\"ssid\":\"a\\\"b\"") != NULL && strstr(s, "security") == NULL);
    free(s);
    sec.bootloader_desc_ok = false;
    cJSON *o = cJSON_CreateObject();
    hb_security_add_to_json(o, &sec);
    s = cJSON_PrintUnformatted(o);
    CHECK(s != NULL && strstr(s, "\"bootloader\":null") != NULL);
    free(s);
    cJSON_Delete(o);
}

static void test_telemetry(void)
{
    hb_telemetry_t t = {
        .uptime_s = 3600, .power_pin = true, .work_mode = "heater", .fan_mode = "silent",
        .pwm_in = 45.123f, .pwm_fan = 36.5f, .rssi = -55, .mining = true, .mining_uptime_s = 3500,
        .mhs_5s = 1200000, .asic_efficiency = 15.6789f, .asic_frequency = 600.0f, .vcore_mv = 1150.4f,
        .iout_ma = 16000.6f, .power_total_w = 18.8126f, .temp_chip = 40.256f, .temp_vr = 50.0f,
        .shares_submitted = 10, .shares_accepted = 9, .shares_rejected = 1,
        .last_share_submitted_s = 12, .last_share_accepted_s = 12, .stratum_connected = true,
        .pool_difficulty = 4096, .timestamp = 1790000000, .app_version = "0.0.38",
        .websocket_connected = true, .wifi_ssid = "home", .local_ip = "192.0.2.5",
        .sensor_temp = 21.25f, .sensor_humidity = 40.5f, .air_sensor_available = true,
        .air_sensor_tvoc = 120, .air_sensor_co2 = 520,
    };
    char *s = hb_build_telemetry(&t);
    CHECK(s != NULL);
    if (s != NULL) {
        const char *prefix = "{\"uptime\":3600,\"power_pin\":1,\"work_mode\":\"heater\",\"fan_mode\":\"silent\",\"pwm_in\":45.12,\"pwm_fan\":36.5,\"rssi\":-55,";
        CHECK(strncmp(s, prefix, strlen(prefix)) == 0);
        CHECK(strstr(s, "\"vcore\":1150,\"iout\":16001,\"power_total\":18.813,\"temp_chip\":40.26") != NULL);
        CHECK(strstr(s, "\"asic_efficiency\":15.679") != NULL);
        CHECK(strstr(s, "\"shares_count\":9,\"shares_submitted\":10,\"shares_accepted\":9,\"shares_rejected\":1,\"share_reject_reasons\":{}") != NULL);
        CHECK(strstr(s, "\"app_version\":\"0.0.38\",\"websocket_connected\":1,\"ota_last_check_unix_s\":0,"
                        "\"ota_check_status\":\"unknown\",\"ota_update_needed\":\"unknown\",\"ota_process_status\":\"idle\"") != NULL);
        CHECK(strstr(s, "\"air_sensor_available\":1,\"air_sensor_tvoc\":120,\"air_sensor_co2\":520}") != NULL);
        cJSON *p = cJSON_Parse(s);
        CHECK(p != NULL);
        cJSON_Delete(p);
        free(s);
    }

    char topic[96];
    CHECK(hb_format_topic(topic, sizeof(topic), "things/%s/up", FAKE_UUID));
    CHECK_STR(topic, "things/12345678-90ab-4cde-8f01-234567890abc/up");
    CHECK(!hb_format_topic(topic, sizeof(topic), "things/up", FAKE_UUID));
    CHECK(!hb_format_topic(topic, sizeof(topic), "", FAKE_UUID));
    CHECK(!hb_format_topic(topic, sizeof(topic), "d/%s/%d", FAKE_UUID));
    CHECK(!hb_format_topic(topic, 20, "things/%s/up", FAKE_UUID));
}

static void test_allowlist(void)
{
    CHECK(hb_endpoints_configured(&EP));
    CHECK(hb_mqtt_configured(&EP));
    CHECK(hb_url_allowed(&EP, "https://api.example.invalid/api/v9/things/update/"));
    CHECK(hb_url_allowed(&EP, "https://api.example.invalid/api/v9/things/config/"));
    CHECK(hb_url_allowed(&EP, "wss://api.example.invalid:8443/ws/thing"));
    CHECK(!hb_url_allowed(&EP, "wss://api.example.invalid/ws/thing"));          /* port differs */
    CHECK(!hb_url_allowed(&EP, "http://api.example.invalid/api/v9/things/update/"));
    CHECK(!hb_url_allowed(&EP, "https://api.example.invalid/api/v9/things/update/x"));
    CHECK(!hb_url_allowed(&EP, "https://api.example.invalid/api/v9/things/create/key/"));
    CHECK(!hb_url_allowed(&EP, "https://evil.example.invalid/api/v9/things/update/"));
    CHECK(!hb_url_allowed(&EP, "https://api.example.invalid.evil/api/v9/things/update/"));
    CHECK(!hb_url_allowed(&EP, "https://api.example.invalid@evil.example.invalid/api/v9/things/update/"));
    CHECK(!hb_url_allowed(&EP, "https://fw.example.invalid/version"));
    CHECK(!hb_url_allowed(&EP, "https://fw.example.invalid/download?v=latest"));
    CHECK(!hb_url_allowed(&EP, "https://api.example.invalid/api/v9/things/update/../ota"));
    CHECK(!hb_url_allowed(&EP, NULL));
    CHECK(hb_url_is_ota_like("https://fw.example.invalid/version"));
    CHECK(hb_url_is_ota_like("https://x.example.invalid/firmware.bin"));
    CHECK(hb_url_is_ota_like("/DOWNLOAD"));
    CHECK(!hb_url_is_ota_like("https://api.example.invalid/api/v9/things/update/"));

    /* Per-setting validation (PATCH /api/system). Empty = unset is valid. */
    CHECK(hb_endpoint_value_valid(HB_FIELD_API_URL, ""));
    CHECK(hb_endpoint_value_valid(HB_FIELD_API_URL, "https://api.example.invalid"));
    CHECK(hb_endpoint_value_valid(HB_FIELD_API_URL, "https://api.example.invalid:8443"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_API_URL, "https://api.example.invalid/"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_API_URL, "https://api.example.invalid/api"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_API_URL, "http://api.example.invalid"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_API_URL, "https://fw.example.invalid"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_API_URL, "https://user@api.example.invalid"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_API_URL, "https://api.example.invalid:0"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_API_URL, "https://"));
    CHECK(hb_endpoint_value_valid(HB_FIELD_WS_URL, "wss://api.example.invalid:8443/ws/thing"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_WS_URL, "wss://api.example.invalid"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_WS_URL, "ws://api.example.invalid/ws"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_WS_URL, "wss://api.example.invalid/ws?x=1"));
    CHECK(hb_endpoint_value_valid(HB_FIELD_METRICS_PATH, "/api/v9/things/update/"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_METRICS_PATH, "api/v9"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_METRICS_PATH, "/version"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_METRICS_PATH, "/a/../b"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_POOL_CONFIG_PATH, "/download/x"));
    CHECK(hb_endpoint_value_valid(HB_FIELD_MQTT_HOST, "192.0.2.10"));
    CHECK(hb_endpoint_value_valid(HB_FIELD_MQTT_HOST, "mqtt.example.invalid"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_MQTT_HOST, "mqtt.example.invalid:1883"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_MQTT_HOST, "fw.example.invalid"));
    CHECK(hb_endpoint_value_valid(HB_FIELD_TOPIC, "things/%s/up"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_TOPIC, "things/up"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_TOPIC, "things/%s/%s"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_TOPIC, "things/%d/%s"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_TOPIC, "things/#/%s"));
    CHECK(!hb_endpoint_value_valid(HB_FIELD_TOPIC, "things/+/%s"));

    /* A configured OTA-like path is still refused. */
    hb_endpoints_t bad = EP;
    bad.metrics_path = "/download";
    CHECK(!hb_endpoints_configured(&bad));
    CHECK(!hb_url_allowed(&bad, "https://api.example.invalid/download"));
    bad = EP;
    bad.ws_url = "wss://fw.example.invalid/ws";
    CHECK(!hb_endpoints_configured(&bad));
    /* Unconfigured -> nothing allowed. */
    hb_endpoints_t empty = {.api_url = "", .metrics_path = "", .pool_config_path = "", .ws_url = "", .mqtt_host = "",
                            .mqtt_port = 0, .telemetry_topic = "", .commands_topic = ""};
    CHECK(!hb_endpoints_configured(&empty));
    CHECK(!hb_mqtt_configured(&empty));
    CHECK(!hb_url_allowed(&empty, "https:///"));
    CHECK(!hb_mqtt_host_allowed(&empty, ""));

    CHECK(hb_mqtt_host_allowed(&EP, "192.0.2.10"));
    CHECK(!hb_mqtt_host_allowed(&EP, "192.0.2.11"));
    hb_endpoints_t noport = EP;
    noport.mqtt_port = 0;
    CHECK(!hb_mqtt_host_allowed(&noport, "192.0.2.10"));

    char host[96], path[64];
    uint16_t port;
    CHECK(hb_url_split("wss://api.example.invalid:8443/ws/thing", "wss", host, sizeof(host), &port, path, sizeof(path)) &&
          port == 8443 && strcmp(path, "/ws/thing") == 0 && strcmp(host, "api.example.invalid") == 0);
    CHECK(hb_url_split("wss://api.example.invalid/ws", "wss", host, sizeof(host), &port, path, sizeof(path)) && port == 443);
    CHECK(!hb_url_split("wss://api.example.invalid:0/ws", "wss", host, sizeof(host), &port, path, sizeof(path)));
    CHECK(!hb_url_split("wss://api.example.invalid:99999/ws", "wss", host, sizeof(host), &port, path, sizeof(path)));
    CHECK(!hb_url_split("https://api.example.invalid/ws", "wss", host, sizeof(host), &port, path, sizeof(path)));
}

/* L5-3: deep JSON is refused before it can use up the task stack. */
static void test_deep_json(void)
{
    char js[512];
    hb_command_t cmd;
    for (int depth = 10; depth <= 200; depth += 190) {
        int n = snprintf(js, sizeof(js), "{\"a\":");
        memset(js + n, '[', (size_t)depth);
        memset(js + n + depth, ']', (size_t)depth);
        snprintf(js + n + 2 * depth, sizeof(js) - (size_t)(n + 2 * depth), "}");
        cJSON *root = hb_command_parse(js, strlen(js), &cmd);
        CHECK((root != NULL) == (depth == 10));
        cJSON_Delete(root);
    }
}

static void test_backoff_and_fan(void)
{
    hb_backoff_t b = HB_BACKOFF_INIT(5000, 30000);
    /* random 0 -> lower edge of the jitter window */
    CHECK(hb_backoff_next_ms(&b, 0) == 4000);
    CHECK(hb_backoff_next_ms(&b, 0) == 8000);
    CHECK(hb_backoff_next_ms(&b, 0) == 16000);
    CHECK(hb_backoff_next_ms(&b, 0) == 24000);
    CHECK(hb_backoff_next_ms(&b, 0) == 24000);   /* capped at 30 s, -20 % */
    CHECK(hb_backoff_next_ms(&b, 12000) == 30000); /* never above the max */
    hb_backoff_reset(&b);
    CHECK(b.current_ms == 5000);
    CHECK(hb_backoff_next_ms(&b, 1000) == 5000);  /* 4000 + 1000 % 2001 */

    CHECK_STR(hb_app_fan_mode("off"), "off");
    CHECK_STR(hb_app_fan_mode("silent"), "silent");
    CHECK_STR(hb_app_fan_mode("auto"), "auto");
    CHECK_STR(hb_app_fan_mode("turbo"), "turbo");
    CHECK_STR(hb_app_fan_mode("manual"), "auto");
    CHECK_STR(hb_app_fan_mode("autotemp"), "auto");
    CHECK_STR(hb_app_fan_mode(NULL), "auto");
}

/* ------------------------------------------------------------------------
 * App Off and the purifier Off logic (bitair_logic.c) together. Models the
 * heatbit_cloud.c handlers: fan_mode command, apply_power_state,
 * sync_local_power, release_pause, and the Bitair fan task.
 * ------------------------------------------------------------------------ */
typedef struct {
    bool power;              /* app power flag */
    char work_mode[16];
    bool app_we_paused;
    bool link;
    char mode[16];           /* AxeOS purifierFanMode */
    bool mining_paused;
    bool user_paused;
    bool hashing;
    bitair_off_t off;
    int64_t t;
} sim_t;

static void sim_init(sim_t *s)
{
    memset(s, 0, sizeof(*s));
    s->power = true;
    snprintf(s->work_mode, sizeof(s->work_mode), "heater");
    s->link = true;
    snprintf(s->mode, sizeof(s->mode), "auto");
    s->hashing = true;
    bitair_off_init(&s->off);
    s->t = 1000000000LL;
}

static void sim_apply_power_state(sim_t *s, bool from_command)
{
    hb_pause_action_t a = hb_power_pause_eval(hb_cloud_wants_pause(s->power, s->work_mode), s->mining_paused,
                                              from_command, true, &s->user_paused, &s->app_we_paused);
    if (a == HB_PAUSE_SET) s->mining_paused = true;
    if (a == HB_PAUSE_CLEAR) s->mining_paused = false;
}

static const char *sim_app_reported_fan(const sim_t *s)
{
    return s->power ? hb_app_fan_mode(s->mode) : "off";
}

static void sim_app_fan(sim_t *s, const char *fan)
{
    if (strcmp(fan, "off") == 0) {
        s->power = false;
        sim_apply_power_state(s, true);
        snprintf(s->mode, sizeof(s->mode), "off");
    } else {
        bool was_on = strcmp(sim_app_reported_fan(s), "off") != 0;
        snprintf(s->mode, sizeof(s->mode), "%s", fan);
        s->power = true;
        sim_apply_power_state(s, !was_on);
    }
}

/* One second: the cloud task (sync_local_power) and the Bitair fan task. */
static void sim_tick(sim_t *s)
{
    s->t += 1000000LL;
    if (hb_app_power_restore(s->power, s->mode)) {
        s->power = true;
        if (s->link) sim_apply_power_state(s, false);
    }
    bitair_off_in_t in = {
        .now_us = s->t, .mode_off = strcmp(s->mode, "off") == 0, .mining_paused = s->mining_paused,
        .asic_hashing = s->hashing, .chip_temp = s->hashing ? 44.0f : -1.0f, .vr_temp = 48.0f,
        .keep_paused = s->user_paused || (s->link && hb_cloud_wants_pause(s->power, s->work_mode)),
    };
    bitair_off_event_t ev;
    bitair_off_action_t a = bitair_off_update(&s->off, &in, &ev);
    if (a == BITAIR_OFF_ACT_PAUSE) s->mining_paused = true;
    if (a == BITAIR_OFF_ACT_RESUME) s->mining_paused = false;
    s->hashing = !s->mining_paused;
}

static void sim_ticks(sim_t *s, int n)
{
    for (int i = 0; i < n; i++) sim_tick(s);
}

static void test_off_interplay(void)
{
    sim_t s;

    CHECK(hb_cloud_wants_pause(false, "heater"));
    CHECK(hb_cloud_wants_pause(true, "air_purifier"));
    CHECK(!hb_cloud_wants_pause(true, "heater"));
    CHECK(!hb_cloud_wants_pause(true, NULL));
    CHECK(hb_app_power_restore(false, "auto"));
    CHECK(hb_app_power_restore(false, NULL));
    CHECK(!hb_app_power_restore(false, "off"));
    CHECK(!hb_app_power_restore(true, "auto"));

    /* App Off: app link pauses, the fan cools down, then stops. App resumes. */
    sim_init(&s);
    sim_app_fan(&s, "off");
    CHECK(s.mining_paused && s.app_we_paused && !s.power);
    sim_tick(&s);
    CHECK(s.off.phase == BITAIR_OFF_COOLDOWN && !s.off.we_paused && !s.hashing);
    CHECK_STR(sim_app_reported_fan(&s), "off");
    sim_ticks(&s, 40);
    CHECK(s.off.phase == BITAIR_OFF_STOPPED && s.mining_paused && !s.power);   /* power stays off */
    sim_app_fan(&s, "silent");
    CHECK(!s.mining_paused && s.power);
    sim_tick(&s);
    CHECK(s.off.phase == BITAIR_OFF_NONE && s.hashing);
    CHECK_STR(sim_app_reported_fan(&s), "silent");

    /* App Off, then AxeOS (or the purifier buttons) picks Auto: the app power
     * flag returns to on and mining resumes. */
    sim_init(&s);
    sim_app_fan(&s, "off");
    sim_ticks(&s, 40);
    snprintf(s.mode, sizeof(s.mode), "auto");
    sim_tick(&s);
    CHECK(s.power && !s.mining_paused && !s.app_we_paused && s.off.phase == BITAIR_OFF_NONE);
    sim_tick(&s);
    CHECK(s.hashing);
    CHECK_STR(sim_app_reported_fan(&s), "auto");

    /* AxeOS Off: the app sees fan_mode off (power flag stays on), the app's
     * Light resumes. */
    sim_init(&s);
    snprintf(s.mode, sizeof(s.mode), "off");
    sim_tick(&s);
    CHECK(s.mining_paused && s.off.we_paused && s.power);
    CHECK_STR(sim_app_reported_fan(&s), "off");
    sim_ticks(&s, 40);
    sim_app_fan(&s, "silent");
    CHECK(!s.mining_paused);
    sim_tick(&s);
    CHECK(!s.mining_paused && s.hashing && s.off.phase == BITAIR_OFF_NONE);

    /* AxeOS Off, then app Off, then AxeOS Auto: resumes once. */
    sim_init(&s);
    snprintf(s.mode, sizeof(s.mode), "off");
    sim_tick(&s);
    sim_app_fan(&s, "off");
    CHECK(s.app_we_paused && s.mining_paused);
    sim_ticks(&s, 5);
    snprintf(s.mode, sizeof(s.mode), "auto");
    sim_tick(&s);
    CHECK(s.power && !s.mining_paused);

    /* App in air_purifier (fan only): leaving the local Off keeps that pause. */
    sim_init(&s);
    snprintf(s.mode, sizeof(s.mode), "off");
    sim_tick(&s);
    CHECK(s.off.we_paused);
    snprintf(s.work_mode, sizeof(s.work_mode), "air_purifier");
    sim_apply_power_state(&s, true);
    CHECK(s.app_we_paused && s.mining_paused);
    snprintf(s.mode, sizeof(s.mode), "auto");
    sim_tick(&s);
    CHECK(s.mining_paused && s.off.phase == BITAIR_OFF_NONE);

    /* App Off, link turned off (release_pause): the local Off keeps mining
     * paused. A local mode change while the link is off restores the power
     * flag without touching the pause, so turning the link on later does not
     * pause mining again. */
    sim_init(&s);
    sim_app_fan(&s, "off");
    sim_ticks(&s, 5);
    s.link = false;
    s.mining_paused = false;           /* release_pause() */
    s.app_we_paused = false;
    sim_tick(&s);
    CHECK(s.mining_paused && s.off.we_paused);
    snprintf(s.mode, sizeof(s.mode), "turbo");
    sim_tick(&s);
    CHECK(s.power && !s.mining_paused);
    s.link = true;
    sim_apply_power_state(&s, false);  /* link on: restore the app state */
    CHECK(!s.mining_paused);
}

/* Endpoint changes over the API: only right after plugging the unit in (any
 * LAN client can PATCH /api/system). */
static void test_ws_quiet_frames(void)
{
    /* short non-JSON frames are heartbeats, JSON and longer text are not */
    CHECK(hb_ws_frame_is_heartbeat("abc", 3));
    CHECK(hb_ws_frame_is_heartbeat("\r\n", 2));
    CHECK(hb_ws_frame_is_heartbeat("", 0));
    CHECK(hb_ws_frame_is_heartbeat(NULL, 0));
    CHECK(!hb_ws_frame_is_heartbeat(NULL, 3));
    CHECK(!hb_ws_frame_is_heartbeat("{}", 2));
    CHECK(!hb_ws_frame_is_heartbeat("a{b", 3));
    CHECK(!hb_ws_frame_is_heartbeat("hello", 5));
    CHECK(!hb_ws_frame_is_heartbeat("{\"cmd\":1}", 9));
    /* a normal close is not an error, other codes and a missing code are */
    CHECK(!hb_ws_close_is_error(true, 1000));
    CHECK(hb_ws_close_is_error(true, 1001));
    CHECK(hb_ws_close_is_error(true, 1011));
    CHECK(hb_ws_close_is_error(false, 1000));
}

static void test_endpoint_change_policy(void)
{
    const int64_t MIN = 60LL * 1000 * 1000;
    const char *cur = "https://api.example.invalid";
    const char *evil = "https://attacker.example.invalid";
    /* Same value (the settings page always resends every field): fine. */
    CHECK(hb_endpoint_change_allowed(false, 99 * MIN, cur, cur) == HB_EP_CHANGE_OK);
    CHECK(hb_endpoint_change_allowed(true, 99 * MIN, cur, cur) == HB_EP_CHANGE_OK);
    /* Within 10 min of a power-on reset only. */
    CHECK(hb_endpoint_change_allowed(true, 1 * MIN, "", evil) == HB_EP_CHANGE_OK);
    CHECK(hb_endpoint_change_allowed(true, 9 * MIN, cur, evil) == HB_EP_CHANGE_OK);
    CHECK(hb_endpoint_change_allowed(true, 10 * MIN, cur, evil) == HB_EP_CHANGE_NEEDS_POWER_ON);
    /* A software restart (API) or a crash doesn't open the window. */
    CHECK(hb_endpoint_change_allowed(false, 1 * MIN, "", evil) == HB_EP_CHANGE_NEEDS_POWER_ON);
    CHECK(hb_endpoint_change_allowed(false, 1 * MIN, cur, evil) == HB_EP_CHANGE_NEEDS_POWER_ON);
    /* Clearing is always allowed (it only switches the link off). */
    CHECK(hb_endpoint_change_allowed(false, 99 * MIN, cur, "") == HB_EP_CHANGE_OK);
    CHECK(hb_endpoint_change_allowed(false, 99 * MIN, cur, NULL) == HB_EP_CHANGE_OK);
    CHECK(hb_endpoint_change_allowed(true, -1, cur, evil) == HB_EP_CHANGE_NEEDS_POWER_ON);
    /* Window left, for the settings page. */
    CHECK(hb_endpoint_edit_window_left_s(true, 0) == 600);
    CHECK(hb_endpoint_edit_window_left_s(true, 9 * MIN + 500000) == 60);
    CHECK(hb_endpoint_edit_window_left_s(true, 10 * MIN) == 0);
    CHECK(hb_endpoint_edit_window_left_s(false, 1 * MIN) == 0);
}

int main(int argc, char **argv)
{
    const char *token_file = argc > 1 ? argv[1] : "hb_tokens.txt";
    test_identity();
    test_base64url();
    test_fernet(token_file);
    test_ws_status();
    test_commands();
    test_pool_config();
    test_metrics();
    test_telemetry();
    test_allowlist();
    test_deep_json();
    test_backoff_and_fan();
    test_off_interplay();
    test_endpoint_change_policy();
    test_ws_quiet_frames();
    printf("hb_protocol host tests: %d checks, %d failures\n", s_checks, s_failures);
    return s_failures == 0 ? 0 : 1;
}
