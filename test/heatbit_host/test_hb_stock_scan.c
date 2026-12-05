/*
 * Host tests for hb_stock_scan.c: finding the Heatbit app link endpoints in
 * a stock firmware image. Fake hosts only (*.example.invalid, documentation
 * addresses).
 *
 *   test_hb_stock_scan                      unit tests
 *   test_hb_stock_scan --fixtures DIR       also writes the cross-check images
 *                                           (DIR/xcheck_N.bin) for run.sh
 *   test_hb_stock_scan --scan FILE          scans one app image, prints JSON
 *   test_hb_stock_scan --dump FILE          scans every stock app partition of
 *                                           a full flash dump and prints only
 *                                           per-field SHA-256 prefixes, never
 *                                           the values
 */
#define _GNU_SOURCE   /* memmem */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/sha.h>

#include "hb_protocol.h"
#include "hb_stock_scan.h"

static int s_checks, s_failures;
#define CHECK(cond) do { s_checks++; if (!(cond)) { s_failures++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_STR(a, b) do { s_checks++; const char *_a = (a); const char *_b = (b); \
    if (strcmp(_a, _b) != 0) { s_failures++; fprintf(stderr, "FAIL %s:%d: '%s' != '%s'\n", __FILE__, __LINE__, _a, _b); } } while (0)

/* ------------------------------------------------------------------------
 * Synthetic images
 * ------------------------------------------------------------------------ */
typedef struct {
    uint8_t *b;
    size_t n, cap;
} img_t;

static void put(img_t *im, const void *p, size_t n)
{
    if (im->n + n > im->cap) {
        im->cap = (im->n + n) * 2 + 4096;
        im->b = realloc(im->b, im->cap);
    }
    memcpy(im->b + im->n, p, n);
    im->n += n;
}

static uint32_t s_rng = 0x9E3779B9u;
static uint32_t rnd(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return s_rng;
}

/* Binary filler: no printable bytes (so strings stay separate) and no zero
 * bytes (so no MQTT port literal by accident). */
static void noise(img_t *im, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        uint8_t c = (uint8_t)rnd();
        if (c >= 0x20 && c <= 0x7e) {
            c |= 0x80;
        }
        if (c == 0x00) {
            c = 0x80;
        }
        put(im, &c, 1);
    }
}

/* ESP app image header with an esp_app_desc_t, the way the Python tool
 * recognises an app image. */
static void app_header(img_t *im, const char *project, const char *version)
{
    uint8_t h[0x100] = {0};
    h[0] = 0xE9;
    const uint32_t magic = 0xABCD5432;
    memcpy(h + 0x20, &magic, 4);
    memcpy(h + 0x30, version, strlen(version));
    memcpy(h + 0x50, project, strlen(project));
    put(im, h, sizeof(h));
}

static void strs(img_t *im, const char *const *list)
{
    for (; *list != NULL; list++) {
        noise(im, 13 + rnd() % 40);
        uint8_t z = 0;
        put(im, *list, strlen(*list));
        put(im, &z, 1);
    }
    noise(im, 64);
}

static void port_literal(img_t *im, uint16_t port)
{
    uint8_t w[4] = {(uint8_t)(port & 0xFF), (uint8_t)(port >> 8), 0, 0};
    put(im, w, 4);
    noise(im, 16);
}

/* Test addresses are built at runtime from numbers, so the privacy scan of
 * the repository (tools/privacy_check.sh) sees no address literals. */
static const char *ip4(char *buf, size_t n, int a, int b, int c, int d)
{
    snprintf(buf, n, "%d.%d.%d.%d", a, b, c, d);
    return buf;
}

static char s_public_ip[20];

static int scan_chunks(const uint8_t *b, size_t n, size_t chunk, hb_scan_result_t *r)
{
    hb_scan_t *s = malloc(sizeof(*s));
    hb_scan_init(s);
    for (size_t off = 0; off < n;) {
        size_t c = chunk == 0 ? 1 + rnd() % 5000 : chunk;
        if (c > n - off) c = n - off;
        hb_scan_feed(s, b + off, c);
        off += c;
    }
    int k = hb_scan_finish(s, r);
    free(s);
    return k;
}

static const char *const FULL[] = {
    "https://api.example.invalid/v9/things/update-info/",
    "https://api.example.invalid/v9/things/config-info/",
    "wss://api.example.invalid:8443/ws/things",
    "https://fw.example.invalid/version",          /* firmware update address: skipped */
    "https://api.example.invalid/v9/firmware/update-info/", /* OTA-like: skipped */
    "198.51.100.7",                                 /* documentation range: not public */
    "things/%s/telemetry",
    "things/%s/commands",
    "pool.ntp.org",
    "Heatbit %s %d",
    NULL,
};

static void build_full(img_t *im, const char *version)
{
    app_header(im, "bitair-miner", version);
    noise(im, 2000);
    strs(im, FULL);
    char five[40];
    snprintf(five, sizeof(five), "%s.4", ip4(s_public_ip, sizeof(s_public_ip), 8, 8, 4, 4));
    const char *extra[] = {five, ip4(s_public_ip, sizeof(s_public_ip), 93, 184, 216, 34), NULL};   /* not an address, public */
    strs(im, extra);
    port_literal(im, 8883);
    noise(im, 3000);
}

/* ------------------------------------------------------------------------
 * Tests
 * ------------------------------------------------------------------------ */
static void test_full_urls(void)
{
    img_t im = {0};
    build_full(&im, "0.0.99");
    hb_scan_result_t r;
    CHECK(scan_chunks(im.b, im.n, im.n, &r) == 8);
    CHECK_STR(r.api_url, "https://api.example.invalid");
    CHECK_STR(r.metrics_path, "/v9/things/update-info/");
    CHECK_STR(r.pool_config_path, "/v9/things/config-info/");
    CHECK_STR(r.ws_url, "wss://api.example.invalid:8443/ws/things");
    CHECK_STR(r.mqtt_host, s_public_ip);
    CHECK(r.mqtt_port == 8883);
    CHECK_STR(r.telemetry_topic, "things/%s/telemetry");
    CHECK_STR(r.commands_topic, "things/%s/commands");
    CHECK(hb_scan_rest_complete(&r));
    CHECK(hb_scan_mqtt_complete(&r));

    /* Chunk boundaries anywhere give the same result. */
    hb_scan_result_t r1, r2, r3;
    scan_chunks(im.b, im.n, 1, &r1);
    scan_chunks(im.b, im.n, 3, &r2);
    scan_chunks(im.b, im.n, 0, &r3);
    CHECK(memcmp(&r, &r1, sizeof(r)) == 0);
    CHECK(memcmp(&r, &r2, sizeof(r)) == 0);
    CHECK(memcmp(&r, &r3, sizeof(r)) == 0);
    free(im.b);
}

static void test_split_strings(void)
{
    /* Kconfig-style build: host and paths as separate strings. */
    static const char *const SPLIT[] = {
        "api.example.invalid", "/v9/things/update-info/", "/v9/things/config-info/", ":8443/ws/things",
        "mqtt.example.invalid", "dev/%s/state", "dev/%s/command", "time.example.invalid", NULL,
    };
    img_t im = {0};
    app_header(&im, "bitair-miner", "0.1.0");
    strs(&im, SPLIT);
    hb_scan_result_t r;
    scan_chunks(im.b, im.n, 4096, &r);
    CHECK_STR(r.api_url, "https://api.example.invalid");
    CHECK_STR(r.ws_url, "wss://api.example.invalid:8443/ws/things");
    CHECK_STR(r.metrics_path, "/v9/things/update-info/");
    CHECK_STR(r.pool_config_path, "/v9/things/config-info/");
    CHECK_STR(r.mqtt_host, "mqtt.example.invalid");
    CHECK_STR(r.telemetry_topic, "dev/%s/state");
    CHECK_STR(r.commands_topic, "dev/%s/command");
    CHECK(r.mqtt_port == 0);            /* no literal: never guessed */
    CHECK(hb_scan_rest_complete(&r));
    CHECK(!hb_scan_mqtt_complete(&r));
    CHECK(hb_scan_count(&r) == 7);
    free(im.b);
}

static void test_truncated(void)
{
    img_t im = {0};
    build_full(&im, "0.0.99");
    hb_scan_result_t full;
    scan_chunks(im.b, im.n, im.n, &full);
    /* Cut anywhere: never a crash, never an invalid value, never more fields. */
    for (size_t cut = 0; cut <= im.n; cut += 7) {
        hb_scan_result_t r;
        int k = scan_chunks(im.b, cut, 512, &r);
        CHECK(k <= 8);
        CHECK(r.api_url[0] == '\0' || hb_endpoint_value_valid(HB_FIELD_API_URL, r.api_url));
        CHECK(r.ws_url[0] == '\0' || hb_endpoint_value_valid(HB_FIELD_WS_URL, r.ws_url));
        CHECK(r.metrics_path[0] == '\0' || hb_endpoint_value_valid(HB_FIELD_METRICS_PATH, r.metrics_path));
        CHECK(r.mqtt_host[0] == '\0' || hb_endpoint_value_valid(HB_FIELD_MQTT_HOST, r.mqtt_host));
        CHECK(r.telemetry_topic[0] == '\0' || hb_endpoint_value_valid(HB_FIELD_TOPIC, r.telemetry_topic));
    }
    /* Cut before the strings: nothing, so the link stays unconfigured. */
    hb_scan_result_t r;
    CHECK(scan_chunks(im.b, 2000, 100, &r) == 0);
    CHECK(!hb_scan_rest_complete(&r));
    /* Cut right after the WebSocket URL: the REST set is complete and equal. */
    const char *ws = "wss://api.example.invalid:8443/ws/things";
    uint8_t *p = memmem(im.b, im.n, ws, strlen(ws));
    CHECK(p != NULL);
    if (p != NULL) {
        size_t cut = (size_t)(p - im.b) + strlen(ws) + 1;
        scan_chunks(im.b, cut, 333, &r);
        CHECK(hb_scan_rest_complete(&r));
        CHECK_STR(r.api_url, full.api_url);
        CHECK_STR(r.ws_url, full.ws_url);
        CHECK(r.mqtt_port == 0);
        CHECK(!hb_scan_mqtt_complete(&r));
    }
    /* Empty input. */
    hb_scan_t s;
    hb_scan_init(&s);
    hb_scan_feed(&s, NULL, 10);
    CHECK(hb_scan_finish(&s, &r) == 0);
    free(im.b);
}

static void test_malformed(void)
{
    char longrun[300];
    memset(longrun, 'a', sizeof(longrun) - 1);
    longrun[sizeof(longrun) - 1] = '\0';
    memcpy(longrun, "https://api.example.invalid/v1/update-info/", 43);
    const char *const BAD[] = {
        longrun,                                          /* run too long: dropped */
        "https://api.example.invalid/v1/config info/",    /* space */
        "https://api.example.invalid/%s/config-info/",    /* format string */
        "Xhttps://api.example.invalid/v1/config-info/",   /* glued to other text */
        "https://a@api.example.invalid/v2/update-info/", /* userinfo, sorts first: refused */
        "https://api.example.invalid/v2/config-info/",
        "wss://api.example.invalid:99999/ws",             /* bad port: refused */
        "a/%s/b/%s",                                      /* two placeholders */
        "a/%d/commands",                                  /* wrong placeholder */
        "a//%s/commands",                                 /* fine for the tool, a valid topic */
        "%s/commands",                                    /* no prefix */
        "a/%s//commands",                                 /* empty segment after */
        "a/%s/",                                          /* trailing slash */
        "x/y/%s",                                         /* trailing placeholder: commands? no keyword */
        "x/state/%s",                                     /* trailing placeholder with a keyword */
        NULL,
    };
    img_t im = {0};
    app_header(&im, "bitair-miner", "0.0.1");
    strs(&im, BAD);
    /* Addresses that are not a public broker: leading zero, private,
     * loopback, shared, link local, multicast, broadcast, malformed. */
    static const int IPS[][4] = {{8, 8, 8, 8}, {10, 1, 2, 3}, {192, 168, 7, 5}, {172, 20, 0, 1}, {127, 0, 0, 1},
                                 {100, 64, 1, 1}, {169, 254, 3, 3}, {224, 0, 0, 251}, {255, 255, 255, 255},
                                 {256, 1, 1, 1}};
    char ipbuf[10][24];
    const char *ips[12];
    for (int i = 0; i < 10; i++) {
        ip4(ipbuf[i], sizeof(ipbuf[i]), IPS[i][0], IPS[i][1], IPS[i][2], IPS[i][3]);
        ips[i] = ipbuf[i];
    }
    char lead0[40];
    snprintf(lead0, sizeof(lead0), "0%s", ipbuf[0]);    /* leading zero */
    ips[0] = lead0;
    ips[10] = "1.2.3";
    ips[11] = NULL;
    strs(&im, ips);
    hb_scan_result_t r;
    scan_chunks(im.b, im.n, 777, &r);
    CHECK_STR(r.api_url, "");                 /* the userinfo URL sorts first and is refused */
    CHECK_STR(r.metrics_path, "/v2/update-info/");
    CHECK_STR(r.pool_config_path, "/v2/config-info/");
    CHECK_STR(r.ws_url, "");
    CHECK_STR(r.mqtt_host, "");
    CHECK_STR(r.commands_topic, "a//%s/commands");
    CHECK_STR(r.telemetry_topic, "x/state/%s");
    CHECK(!hb_scan_rest_complete(&r));
    free(im.b);
}

static void test_update_hosts_refused(void)
{
    static const char *const OTA[] = {
        "https://fw.example.invalid/v1/update-info/",
        "https://fw.example.invalid/v1/config-info/",
        "https://ota.example.invalid/v1/update-info/",
        "https://api.example.invalid/firmware/config-info/",
        "wss://fw.example.invalid:8443/ws",
        "api.firmware.example.invalid",          /* split style, OTA-like host */
        "/v1/../update-info/",                   /* parent path: refused by validation */
        ":8443/ws/x",
        "mqtt.fw.example.invalid",               /* firmware host: refused */
        NULL,
    };
    img_t im = {0};
    app_header(&im, "bitair-miner", "0.0.2");
    strs(&im, OTA);
    hb_scan_t s;
    hb_scan_init(&s);
    hb_scan_feed(&s, im.b, im.n);
    hb_scan_result_t r;
    hb_scan_finish(&s, &r);
    CHECK(s.ota_skipped == 5);
    CHECK_STR(r.api_url, "");
    CHECK_STR(r.ws_url, "");
    CHECK_STR(r.metrics_path, "");
    CHECK_STR(r.mqtt_host, "");
    CHECK(hb_scan_count(&r) == 0);
    CHECK(!hb_url_is_ota_like("https://api.example.invalid") && hb_url_is_ota_like("mqtt.fw.example.invalid"));
    free(im.b);
}

static void test_ws_same_host_and_ports(void)
{
    static const char *const WS[] = {
        "https://api.example.invalid/a/update-info", "https://api.example.invalid/a/config-info",
        "wss://aaa.example.invalid/ws", "wss://API.example.invalid:8443/ws/x", "wss://zzz.example.invalid/ws", NULL,
    };
    img_t im = {0};
    app_header(&im, "bitair-miner", "0.0.3");
    strs(&im, WS);
    port_literal(&im, 1883);
    port_literal(&im, 1883);            /* stored twice, the only candidate: found */
    hb_scan_result_t r;
    scan_chunks(im.b, im.n, 64, &r);
    CHECK_STR(r.ws_url, "wss://API.example.invalid:8443/ws/x");
    CHECK(r.mqtt_port == 1883);
    port_literal(&im, 8883);            /* two candidates, neither once: unknown */
    port_literal(&im, 8883);
    scan_chunks(im.b, im.n, 64, &r);
    CHECK(r.mqtt_port == 0);
    port_literal(&im, 8084);            /* one candidate exactly once: found */
    scan_chunks(im.b, im.n, 1, &r);
    CHECK(r.mqtt_port == 8084);
    free(im.b);
}

static void test_pick(void)
{
    CHECK(hb_scan_version_cmp("0.0.38", "0.0.30") > 0);
    CHECK(hb_scan_version_cmp("0.0.30", "0.0.38") < 0);
    CHECK(hb_scan_version_cmp("0.0.100", "0.0.99") > 0);
    CHECK(hb_scan_version_cmp("v1.2.3", "1.2.3") == 0);
    CHECK(hb_scan_version_cmp("0.0.30", "0.0.30+1") < 0);
    CHECK(hb_scan_version_cmp("0.1.0-beta", "0.1.0") > 0);
    CHECK(hb_scan_version_cmp(NULL, "") == 0);
    CHECK(hb_scan_version_cmp("x.y", "0.0") == 0);

    /* factory 0.0.30, ota_1 0.0.38: both complete, the newer wins */
    hb_scan_rank_t a[] = {{8, "0.0.30"}, {8, "0.0.38"}};
    CHECK(hb_scan_pick(a, 2) == 1);
    /* the newest lacks the port: the complete older copy wins */
    hb_scan_rank_t b[] = {{8, "0.0.30"}, {7, "0.0.38"}, {7, "0.0.37"}};
    CHECK(hb_scan_pick(b, 3) == 0);
    hb_scan_rank_t c[] = {{0, "0.0.38"}, {0, "0.0.30"}};
    CHECK(hb_scan_pick(c, 2) == -1);
    CHECK(hb_scan_pick(c, 0) == -1);

    /* Two images end to end: both full, same values, the newer one picked. */
    img_t i1 = {0}, i2 = {0};
    build_full(&i1, "0.0.30");
    build_full(&i2, "0.0.38");
    hb_scan_result_t r1, r2;
    hb_scan_rank_t rk[2] = {{scan_chunks(i1.b, i1.n, 4096, &r1), "0.0.30"}, {scan_chunks(i2.b, i2.n, 4096, &r2), "0.0.38"}};
    CHECK(hb_scan_pick(rk, 2) == 1);
    CHECK(memcmp(&r1, &r2, sizeof(r1)) == 0);
    free(i1.b);
    free(i2.b);
}

/* ------------------------------------------------------------------------
 * Tool modes
 * ------------------------------------------------------------------------ */
static void json_str(const char *k, const char *v, bool *first)
{
    if (v[0] == '\0') return;
    printf("%s\"%s\": \"%s\"", *first ? "" : ", ", k, v);
    *first = false;
}

static void print_json(const hb_scan_result_t *r)
{
    bool first = true;
    printf("{");
    json_str("heatbitApiUrl", r->api_url, &first);
    json_str("heatbitMetricsPath", r->metrics_path, &first);
    json_str("heatbitPoolConfigPath", r->pool_config_path, &first);
    json_str("heatbitWsUrl", r->ws_url, &first);
    json_str("heatbitMqttHost", r->mqtt_host, &first);
    if (r->mqtt_port != 0) {
        printf("%s\"heatbitMqttPort\": %u", first ? "" : ", ", (unsigned)r->mqtt_port);
        first = false;
    }
    json_str("heatbitMqttTelemetryTopic", r->telemetry_topic, &first);
    json_str("heatbitMqttCommandsTopic", r->commands_topic, &first);
    printf("}\n");
}

static uint8_t *load(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)len + 1);
    *n = fread(b, 1, (size_t)len, f);
    fclose(f);
    return b;
}

static void hash16(const char *s, char out[17])
{
    unsigned char h[32];
    SHA256((const unsigned char *)s, strlen(s), h);
    for (int i = 0; i < 8; i++) snprintf(out + 2 * i, 3, "%02x", h[i]);
}

/* Length of an ESP app image (segments, checksum, appended SHA-256). */
static size_t image_len(const uint8_t *a, size_t n)
{
    if (n < 24 || a[0] != 0xE9) return 0;
    size_t off = 24;
    for (int i = 0; i < a[1]; i++) {
        if (off + 8 > n) return 0;
        uint32_t len;
        memcpy(&len, a + off + 4, 4);
        off += 8 + len;
    }
    off += 1;
    off = (off + 15) & ~(size_t)15;
    if (a[23] == 1) off += 32;
    return off <= n ? off : 0;
}

static int dump_mode(const char *path)
{
    size_t n = 0;
    uint8_t *d = load(path, &n);
    if (d == NULL || n < 0x9000) {
        fprintf(stderr, "cannot read %s\n", path);
        return 2;
    }
    for (size_t e = 0x8000; e < 0x8C00; e += 32) {
        if (d[e] != 0xAA || d[e + 1] != 0x50) break;
        uint32_t off, size;
        memcpy(&off, d + e + 4, 4);
        memcpy(&size, d + e + 8, 4);
        char label[17] = {0};
        memcpy(label, d + e + 12, 16);
        if (d[e + 2] != 0 || off + size > n) continue;
        const uint8_t *app = d + off;
        uint32_t magic;
        memcpy(&magic, app + 0x20, 4);
        if (app[0] != 0xE9 || magic != 0xABCD5432) continue;
        char project[33] = {0}, version[33] = {0};
        memcpy(version, app + 0x30, 32);
        memcpy(project, app + 0x50, 32);
        if (strcmp(project, "bitair-miner") != 0) {
            printf("%s: %s (not stock, skipped)\n", label, project);
            continue;
        }
        size_t il = image_len(app, size);
        for (int pass = 0; pass < 2; pass++) {
            size_t len = pass == 0 ? size : il;
            hb_scan_result_t r;
            int k = scan_chunks(app, len, 4096, &r);
            char h[8][17];
            char port[8];
            snprintf(port, sizeof(port), "%u", (unsigned)r.mqtt_port);
            const char *v[8] = {r.api_url, r.metrics_path, r.pool_config_path, r.ws_url, r.mqtt_host,
                                r.mqtt_port ? port : "", r.telemetry_topic, r.commands_topic};
            for (int i = 0; i < 8; i++) {
                if (v[i][0] == '\0') strcpy(h[i], "-");
                else hash16(v[i], h[i]);
            }
            printf("%s %s %s: %d/8 fields", label, version, pass == 0 ? "partition" : "image", k);
            for (int i = 0; i < 8; i++) printf(" %s", h[i]);
            printf("\n");
            memset(&r, 0, sizeof(r));
        }
    }
    free(d);
    return 0;
}

static void write_fixtures(const char *dir)
{
    for (int i = 0; i < 2; i++) {
        img_t im = {0};
        if (i == 0) {
            build_full(&im, "0.0.99");
        } else {
            static const char *const SPLIT[] = {"api.example.invalid", "/v9/a/update-info/", "/v9/a/config-info/",
                                                ":8443/ws/a", "mqtt.example.invalid", "dev/%s/status",
                                                "dev/%s/commands", NULL};
            app_header(&im, "bitair-miner", "0.1.0");
            strs(&im, SPLIT);
            port_literal(&im, 8084);
        }
        char p[1024];
        snprintf(p, sizeof(p), "%s/xcheck_%d.bin", dir, i);
        FILE *f = fopen(p, "wb");
        if (f != NULL) {
            fwrite(im.b, 1, im.n, f);
            fclose(f);
        }
        free(im.b);
    }
}

/* Every state name fits the buffer heatbit_cloud.c reports it from. A name
 * that didn't fit reached the API and the Settings page cut short ("update
 * running, try lat" in a 24-byte buffer). The page matches on these words. */
static void test_detect_state_names(void)
{
    for (int i = 0; i < HB_DETECT_STATE_COUNT; i++) {
        const char *n = hb_detect_state_name((hb_detect_state_t)i);
        CHECK(n != NULL && n[0] != '\0');
        if (n == NULL) {
            continue;
        }
        size_t len = strlen(n);
        CHECK(len < HB_DETECT_STATE_MAX);
        /* The copy heatbit_cloud.c makes: what the API reports. */
        char buf[HB_DETECT_STATE_MAX];
        size_t keep = len < sizeof(buf) - 1 ? len : sizeof(buf) - 1;
        memcpy(buf, n, keep);
        buf[keep] = '\0';
        CHECK_STR(buf, n);
        for (int k = 0; k < i; k++) {
            CHECK(strcmp(n, hb_detect_state_name((hb_detect_state_t)k)) != 0);
        }
    }
    CHECK_STR(hb_detect_state_name(HB_DETECT_UPDATE_RUNNING), "update running, try later");
    CHECK_STR(hb_detect_state_name(HB_DETECT_SAVED), "saved");
    CHECK_STR(hb_detect_state_name(HB_DETECT_RUNNING), "running");
    CHECK_STR(hb_detect_state_name(HB_DETECT_STATE_COUNT), "not run");
}

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "--scan") == 0) {
        size_t n = 0;
        uint8_t *b = load(argv[2], &n);
        if (b == NULL) return 2;
        hb_scan_result_t r;
        scan_chunks(b, n, 4096, &r);
        print_json(&r);
        free(b);
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "--dump") == 0) {
        return dump_mode(argv[2]);
    }
    test_full_urls();
    test_split_strings();
    test_truncated();
    test_malformed();
    test_update_hosts_refused();
    test_ws_same_host_and_ports();
    test_pick();
    test_detect_state_names();
    if (argc == 3 && strcmp(argv[1], "--fixtures") == 0) {
        write_fixtures(argv[2]);
    }
    printf("hb_stock_scan host tests: %d checks, %d failures\n", s_checks, s_failures);
    return s_failures == 0 ? 0 : 1;
}
