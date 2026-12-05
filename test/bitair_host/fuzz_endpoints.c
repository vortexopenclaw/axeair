// Heatbit endpoint edit window (so no LAN client can redirect the identity).
// Uses the repository's hb_protocol.c and the real cJSON.
// FUZZ_SCALE (percent, default 100) scales the random iteration count.
//
//  1. hb_endpoint_change_allowed / hb_endpoint_edit_window_left_s: properties
//     over random inputs.
//  2. The PATCH check of heatbit_cloud_validate_patch (heatbit_cloud.c:1503-
//     1555), transcribed over a plain store, against hostile request bodies:
//     duplicate keys, key case, type confusion, port wrap. The transcription
//     keeps the same cJSON lookups as the firmware (cJSON_GetObjectItem, which
//     is also what the settings writer in http_server.c uses).
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "hb_protocol.h"

static long checks, failures;
#define CHECK(c, ...)                                                    \
    do {                                                                 \
        checks++;                                                        \
        if (!(c)) {                                                      \
            failures++;                                                  \
            if (failures <= 40) {                                        \
                printf("  FAIL %s:%d: ", __FILE__, __LINE__);            \
                printf(__VA_ARGS__);                                     \
                printf("\n");                                            \
            }                                                            \
        }                                                                \
    } while (0)

static uint64_t rs = 0xD1B54A32D192ED03ULL;
static uint64_t rnd(void)
{
    rs ^= rs >> 12;
    rs ^= rs << 25;
    rs ^= rs >> 27;
    return rs * 2685821657736338717ULL;
}

#define WINDOW HB_ENDPOINT_EDIT_WINDOW_US

static void test_window_properties(void)
{
    printf("1. Edit window properties\n");
    const char *vals[] = {NULL, "", "https://api.example.org", "https://evil.example", "/v1/m", "x"};
    const int nv = (int)(sizeof(vals) / sizeof(vals[0]));
    const int64_t ups[] = {INT64_MIN, -1, 0, 1, WINDOW - 1, WINDOW, WINDOW + 1, 3600LL * 1000000, INT64_MAX};
    const int nu = (int)(sizeof(ups) / sizeof(ups[0]));
    long iters = 400000;
    const char *scale = getenv("FUZZ_SCALE");
    if (scale != NULL && atol(scale) > 0) iters = iters * atol(scale) / 100;
    if (iters < 1) iters = 1;
    for (long it = 0; it < iters; it++) {
        bool fixed = rnd() & 1, pob = rnd() & 1;
        int64_t up = (rnd() % 4 == 0) ? ups[rnd() % (uint64_t)nu] : (int64_t)(rnd() % (uint64_t)(2 * WINDOW));
        const char *cur = vals[rnd() % (uint64_t)nv];
        const char *req = vals[rnd() % (uint64_t)nv];
        hb_ep_change_t ch = hb_endpoint_change_allowed(fixed, pob, up, cur, req);
        bool same = req == NULL || (cur != NULL && strcmp(cur, req) == 0);
        bool in_window = pob && up >= 0 && up < WINDOW;
        if (same) {
            CHECK(ch == HB_EP_CHANGE_OK, "an absent or unchanged value must pass");
            continue;
        }
        if (fixed) {
            CHECK(ch == HB_EP_CHANGE_FIXED, "fixed build accepted a change (cur %s req %s)", cur ? cur : "NULL", req);
            continue;
        }
        if (req[0] == '\0') {
            CHECK(ch == HB_EP_CHANGE_OK, "clearing must pass in a public build");
            continue;
        }
        CHECK((ch == HB_EP_CHANGE_OK) == in_window, "window decision wrong: pob %d up %lld -> %d", pob, (long long)up, (int)ch);
        if (!in_window) CHECK(ch == HB_EP_CHANGE_NEEDS_POWER_ON, "reason");
        // the UI indicator agrees with the decision
        int left = hb_endpoint_edit_window_left_s(fixed, pob, up);
        CHECK((left > 0) == in_window, "window indicator %d disagrees (pob %d up %lld)", left, pob, (long long)up);
        CHECK(left >= 0 && left <= (int)(WINDOW / 1000000), "indicator out of range: %d", left);
    }
    CHECK(hb_endpoint_edit_window_left_s(true, true, 0) == 0, "fixed build never shows a window");
    int prev = 1 << 30;
    for (int64_t up = 0; up <= WINDOW + 2000000; up += 250000) {
        int left = hb_endpoint_edit_window_left_s(false, true, up);
        CHECK(left <= prev, "window grows with uptime");
        prev = left;
    }
}

// ---------------------------------------------------------------------------
// Transcription of the endpoint part of heatbit_cloud_validate_patch
// ---------------------------------------------------------------------------
typedef struct {
    char api_url[160], metrics_path[96], pool_config_path[96], ws_url[200], mqtt_host[96], telemetry_topic[96],
        commands_topic[96];
    uint16_t mqtt_port;
} store_t;

static const struct {
    const char *rest;
    hb_endpoint_field_t field;
} SETTINGS[] = {
    {"heatbitApiUrl", HB_FIELD_API_URL},           {"heatbitMetricsPath", HB_FIELD_METRICS_PATH},
    {"heatbitPoolConfigPath", HB_FIELD_POOL_CONFIG_PATH}, {"heatbitWsUrl", HB_FIELD_WS_URL},
    {"heatbitMqttHost", HB_FIELD_MQTT_HOST},       {"heatbitMqttTelemetryTopic", HB_FIELD_TOPIC},
    {"heatbitMqttCommandsTopic", HB_FIELD_TOPIC},
};
#define NSET ((int)(sizeof(SETTINGS) / sizeof(SETTINGS[0])))

static bool validate_patch(const cJSON *root, const store_t *nvs, bool fixed, bool pob, int64_t up)
{
    bool ok = true;
    store_t merged = *nvs;
    char *dst[] = {merged.api_url, merged.metrics_path, merged.pool_config_path, merged.ws_url,
                   merged.mqtt_host, merged.telemetry_topic, merged.commands_topic};
    size_t dst_len[] = {sizeof(merged.api_url), sizeof(merged.metrics_path), sizeof(merged.pool_config_path),
                        sizeof(merged.ws_url), sizeof(merged.mqtt_host), sizeof(merged.telemetry_topic),
                        sizeof(merged.commands_topic)};
    for (int i = 0; i < NSET; i++) {
        const cJSON *item = cJSON_GetObjectItem(root, SETTINGS[i].rest);
        if (item == NULL) continue;
        if (!cJSON_IsString(item) || !hb_endpoint_value_valid(SETTINGS[i].field, item->valuestring)) {
            ok = false;
            continue;
        }
        if (hb_endpoint_change_allowed(fixed, pob, up, dst[i], item->valuestring) != HB_EP_CHANGE_OK) {
            ok = false;
            continue;
        }
        snprintf(dst[i], dst_len[i], "%s", item->valuestring);
    }
    const cJSON *port = cJSON_GetObjectItem(root, "heatbitMqttPort");
    if (cJSON_IsNumber(port)) {
        char cur[8], req[8];
        snprintf(cur, sizeof(cur), "%u", (unsigned)merged.mqtt_port);
        snprintf(req, sizeof(req), "%u", (unsigned)(uint16_t)port->valueint);
        if (hb_endpoint_change_allowed(fixed, pob, up, cur, (uint16_t)port->valueint == 0 ? "" : req) != HB_EP_CHANGE_OK) ok = false;
    }
    return ok;
}

// What check_settings_and_update (http_server.c) would then store: the same
// lookup, per key, string values as they are, u16 as (uint16_t)valueint.
static void apply_patch(const cJSON *root, store_t *nvs)
{
    char *dst[] = {nvs->api_url, nvs->metrics_path, nvs->pool_config_path, nvs->ws_url,
                   nvs->mqtt_host, nvs->telemetry_topic, nvs->commands_topic};
    size_t dst_len[] = {sizeof(nvs->api_url), sizeof(nvs->metrics_path), sizeof(nvs->pool_config_path),
                        sizeof(nvs->ws_url), sizeof(nvs->mqtt_host), sizeof(nvs->telemetry_topic),
                        sizeof(nvs->commands_topic)};
    for (int i = 0; i < NSET; i++) {
        const cJSON *item = cJSON_GetObjectItem(root, SETTINGS[i].rest);
        if (item != NULL && cJSON_IsString(item)) snprintf(dst[i], dst_len[i], "%s", item->valuestring);
    }
    const cJSON *port = cJSON_GetObjectItem(root, "heatbitMqttPort");
    if (cJSON_IsNumber(port)) nvs->mqtt_port = (uint16_t)port->valueint;
}

static bool redirected(const store_t *before, const store_t *after)
{
    // An attack succeeded if any endpoint now holds a non-empty value it did not hold before.
    const char *b[] = {before->api_url, before->metrics_path, before->pool_config_path, before->ws_url,
                       before->mqtt_host, before->telemetry_topic, before->commands_topic};
    const char *a[] = {after->api_url, after->metrics_path, after->pool_config_path, after->ws_url,
                       after->mqtt_host, after->telemetry_topic, after->commands_topic};
    for (int i = 0; i < NSET; i++) {
        if (a[i][0] != '\0' && strcmp(a[i], b[i]) != 0) return true;
    }
    return after->mqtt_port != 0 && after->mqtt_port != before->mqtt_port;
}

static void test_hostile_bodies(void)
{
    printf("2. Hostile PATCH bodies outside the window (software reset, or 11 min after power-on)\n");
    store_t base;
    memset(&base, 0, sizeof(base));
    strcpy(base.api_url, "https://api.example.org");
    strcpy(base.metrics_path, "/v1/metrics");
    strcpy(base.pool_config_path, "/v1/pool");
    strcpy(base.ws_url, "wss://api.example.org:8083/ws/dev");
    strcpy(base.mqtt_host, "mqtt.example.org");
    strcpy(base.telemetry_topic, "t/%s/up");
    strcpy(base.commands_topic, "t/%s/down");
    base.mqtt_port = 1883;

    const char *bodies[] = {
        "{\"heatbitApiUrl\":\"https://evil.example\"}",
        "{\"heatbitWsUrl\":\"wss://evil.example/ws\"}",
        "{\"heatbitMqttHost\":\"evil.example\"}",
        "{\"heatbitMqttPort\":1884}",
        "{\"heatbitMetricsPath\":\"/x\"}",
        "{\"heatbitMqttTelemetryTopic\":\"x/%s/y\"}",
        // duplicate keys: current value first, hostile value second (and the other way round)
        "{\"heatbitApiUrl\":\"https://api.example.org\",\"heatbitApiUrl\":\"https://evil.example\"}",
        "{\"heatbitApiUrl\":\"https://evil.example\",\"heatbitApiUrl\":\"https://api.example.org\"}",
        // key case (cJSON_GetObjectItem is case-insensitive)
        "{\"HEATBITAPIURL\":\"https://evil.example\"}",
        "{\"heatbitApiUrl\":\"https://api.example.org\",\"HeatbitApiUrl\":\"https://evil.example\"}",
        "{\"heatbitapiurl\":\"https://evil.example\",\"heatbitApiUrl\":\"https://api.example.org\"}",
        // type confusion
        "{\"heatbitApiUrl\":[\"https://evil.example\"]}",
        "{\"heatbitApiUrl\":{\"a\":\"https://evil.example\"}}",
        "{\"heatbitApiUrl\":null}",
        "{\"heatbitMqttPort\":\"1884\"}",
        // port wrap: 65536 + 1884, 65536 (= 0 after the cast), negative, fraction, exponent
        "{\"heatbitMqttPort\":67420}",
        "{\"heatbitMqttPort\":65536}",
        "{\"heatbitMqttPort\":-63652}",
        "{\"heatbitMqttPort\":1884.9}",
        "{\"heatbitMqttPort\":1.884e3}",
        // clear one field and set another in the same request
        "{\"heatbitApiUrl\":\"\",\"heatbitWsUrl\":\"wss://evil.example/ws\"}",
        // unchanged values plus a hostile one hidden behind them
        "{\"heatbitMetricsPath\":\"/v1/metrics\",\"heatbitPoolConfigPath\":\"/v1/pool\",\"heatbitMqttHost\":\"evil.example\"}",
        // trailing/leading whitespace and case variants of the current value
        "{\"heatbitApiUrl\":\"https://API.example.org\"}",
        "{\"heatbitApiUrl\":\"https://api.example.org \"}",
        "{\"heatbitApiUrl\":\"https://api.example.org:443\"}",
        "{\"heatbitApiUrl\":\"https://evil.example#api.example.org\"}",
    };
    const int nb = (int)(sizeof(bodies) / sizeof(bodies[0]));
    struct {
        const char *name;
        bool fixed, pob;
        int64_t up;
    } modes[] = {
        {"public build, software reset", false, false, 5 * 1000000LL},
        {"public build, 11 min after power-on", false, true, WINDOW + 60 * 1000000LL},
        {"private build, 1 min after power-on", true, true, 60 * 1000000LL},
    };
    for (int mi = 0; mi < 3; mi++) {
        int refused = 0, accepted_harmless = 0;
        for (int i = 0; i < nb; i++) {
            cJSON *root = cJSON_Parse(bodies[i]);
            CHECK(root != NULL, "body %d does not parse", i);
            if (root == NULL) continue;
            store_t s = base;
            if (validate_patch(root, &s, modes[mi].fixed, modes[mi].pob, modes[mi].up)) {
                apply_patch(root, &s);
                CHECK(!redirected(&base, &s), "%s: body %d changed an endpoint: %s", modes[mi].name, i, bodies[i]);
                accepted_harmless++;
            } else {
                refused++;
            }
            cJSON_Delete(root);
        }
        printf("  NOTE %s: %d hostile bodies refused, %d accepted without changing any endpoint\n", modes[mi].name, refused,
               accepted_harmless);
    }

    // Inside the window in a public build the owner can set them.
    cJSON *root = cJSON_Parse("{\"heatbitApiUrl\":\"https://other.example\",\"heatbitMqttPort\":8883}");
    store_t s = base;
    CHECK(validate_patch(root, &s, false, true, 60 * 1000000LL), "owner change inside the window refused");
    CHECK(!validate_patch(root, &s, true, true, 60 * 1000000LL), "private build accepted a change inside the window");
    cJSON_Delete(root);
    // Resending everything unchanged (what a settings form does) always passes.
    root = cJSON_Parse("{\"heatbitApiUrl\":\"https://api.example.org\",\"heatbitMetricsPath\":\"/v1/metrics\","
                       "\"heatbitPoolConfigPath\":\"/v1/pool\",\"heatbitWsUrl\":\"wss://api.example.org:8083/ws/dev\","
                       "\"heatbitMqttHost\":\"mqtt.example.org\",\"heatbitMqttPort\":1883,"
                       "\"heatbitMqttTelemetryTopic\":\"t/%s/up\",\"heatbitMqttCommandsTopic\":\"t/%s/down\"}");
    CHECK(validate_patch(root, &s, true, false, 5000000LL) && validate_patch(root, &s, false, false, 5000000LL),
          "resending the current values refused");
    cJSON_Delete(root);
}

int main(void)
{
    test_window_properties();
    test_hostile_bodies();
    printf("fuzz_endpoints: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}
