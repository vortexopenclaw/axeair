/*
 * Static string search for the Heatbit app link endpoints in a stock Heatbit
 * firmware image. Port of tools/extract_heatbit_endpoints.py (extract()),
 * see hb_stock_scan.h. Pure logic: no ESP-IDF, no network, no logging.
 *
 * GPL-3.0, see LICENSE.
 */
#include "hb_stock_scan.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "hb_protocol.h"

/* Ports the stock firmware may use for MQTT. The port is a compiled integer,
 * not a string, so it's found as a 32-bit little-endian literal. */
static const uint16_t PORTS[HB_SCAN_NPORTS] = {1883, 8883, 1884, 8884, 8083, 8084};

/* ------------------------------------------------------------------------
 * String classes (the regular expressions of the Python tool)
 * ------------------------------------------------------------------------ */
static bool starts_ci(const char *s, const char *prefix)
{
    for (; *prefix != '\0'; s++, prefix++) {
        if (*s == '\0' || tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) {
            return false;
        }
    }
    return true;
}

static bool contains_ci(const char *s, const char *needle)
{
    for (; *s != '\0'; s++) {
        if (starts_ci(s, needle)) {
            return true;
        }
    }
    return false;
}

/* OTA_RE: (/download|/version|ota|firmware|/fw|fw\.|\.bin), case-insensitive */
static bool scan_ota_like(const char *s)
{
    static const char *const bad[] = {"/download", "/version", "ota", "firmware", "/fw", "fw.", ".bin"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        if (contains_ci(s, bad[i])) {
            return true;
        }
    }
    return false;
}

static bool word_char(char c)   /* [\w-] on ASCII */
{
    return isalnum((unsigned char)c) || c == '_' || c == '-';
}

static bool path_char(char c)   /* [\w.~-] */
{
    return word_char(c) || c == '.' || c == '~';
}

/* DOMAIN_RE: ^[a-z0-9-]+(\.[a-z0-9-]+)+\.[a-z]{2,}$ (case-insensitive) */
static bool is_domain(const char *s)
{
    int labels = 0;
    size_t len = 0;
    const char *last = s;
    for (const char *p = s;; p++) {
        if (*p == '.' || *p == '\0') {
            if (len == 0) {
                return false;
            }
            labels++;
            if (*p == '\0') {
                break;
            }
            last = p + 1;
            len = 0;
            continue;
        }
        if (!(isalnum((unsigned char)*p) || *p == '-')) {
            return false;
        }
        len++;
    }
    if (labels < 3) {
        return false;
    }
    size_t tl = 0;
    for (const char *p = last; *p != '\0'; p++, tl++) {
        if (!isalpha((unsigned char)*p)) {
            return false;
        }
    }
    return tl >= 2;
}

/* GENERIC_HOSTS: (^|\.)(pool\.ntp\.org|ntp\.org|time\.|google|cloudflare|espressif|github|amazonaws\.com$) */
static bool is_generic_host(const char *s)
{
    static const char *const gen[] = {"pool.ntp.org", "ntp.org", "time.", "google", "cloudflare", "espressif", "github"};
    for (const char *p = s; *p != '\0'; p++) {
        if (p != s && p[-1] != '.') {
            continue;
        }
        for (size_t i = 0; i < sizeof(gen) / sizeof(gen[0]); i++) {
            if (starts_ci(p, gen[i])) {
                return true;
            }
        }
        if (strlen(p) == 13 && starts_ci(p, "amazonaws.com")) {
            return true;
        }
    }
    return false;
}

/* PATH_RE: ^/[\w.~-]+(/[\w.~-]*)*$ */
static bool is_path(const char *s)
{
    if (s[0] != '/' || !path_char(s[1])) {
        return false;
    }
    for (const char *p = s + 1; *p != '\0'; p++) {
        if (!path_char(*p) && *p != '/') {
            return false;
        }
    }
    return true;
}

/* WS_PORT_PATH_RE: ^:\d{2,5}/[\w/.~-]+$ */
static bool is_ws_port_path(const char *s)
{
    if (s[0] != ':') {
        return false;
    }
    size_t d = 0;
    while (isdigit((unsigned char)s[1 + d])) {
        d++;
    }
    if (d < 2 || d > 5 || s[1 + d] != '/' || s[2 + d] == '\0') {
        return false;
    }
    for (const char *p = s + 2 + d; *p != '\0'; p++) {
        if (!path_char(*p) && *p != '/') {
            return false;
        }
    }
    return true;
}

/* A dotted-quad IPv4 address that is globally routable (Python's
 * ipaddress.IPv4Address(s).is_global, plus multicast refused: a broker is
 * never a multicast address). Leading zeros are refused like Python. */
static bool is_public_ipv4(const char *s)
{
    unsigned o[4];
    const char *p = s;
    for (int i = 0; i < 4; i++) {
        size_t d = 0;
        unsigned v = 0;
        while (isdigit((unsigned char)p[d])) {
            v = v * 10 + (unsigned)(p[d] - '0');
            d++;
            if (d > 3) {
                return false;
            }
        }
        if (d == 0 || (d > 1 && p[0] == '0') || v > 255) {
            return false;
        }
        o[i] = v;
        p += d;
        if (i < 3) {
            if (*p != '.') {
                return false;
            }
            p++;
        }
    }
    if (*p != '\0') {
        return false;
    }
    if (o[0] == 0 || o[0] == 10 || o[0] == 127 || o[0] >= 224) {
        return false;   /* this network, private, loopback, multicast, reserved, broadcast */
    }
    if ((o[0] == 100 && (o[1] & 0xC0) == 64) ||     /* 100.64/10 shared */
        (o[0] == 169 && o[1] == 254) ||             /* link local */
        (o[0] == 172 && (o[1] & 0xF0) == 16) ||     /* 172.16/12 */
        (o[0] == 192 && o[1] == 0 && o[2] == 0) ||  /* 192.0.0/24 */
        (o[0] == 192 && o[1] == 0 && o[2] == 2) ||  /* documentation */
        (o[0] == 192 && o[1] == 168) ||
        (o[0] == 198 && (o[1] & 0xFE) == 18) ||     /* 198.18/15 benchmarking */
        (o[0] == 198 && o[1] == 51 && o[2] == 100) ||
        (o[0] == 203 && o[1] == 0 && o[2] == 113)) {
        return false;
    }
    return true;
}

/* [\w-] and '/' only */
static bool topic_chars(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (!word_char(s[i]) && s[i] != '/') {
            return false;
        }
    }
    return true;
}

/* TOPIC_RE with exactly one "%s":
 *   ^[\w-]+(/[\w-]*)*%s(/[\w-]+)+$   or   ^[\w-]+(/[\w-]+)+/%s$ */
static bool is_topic(const char *s)
{
    const char *ph = strstr(s, "%s");
    if (ph == NULL || strstr(ph + 2, "%s") != NULL) {
        return false;
    }
    size_t pre = (size_t)(ph - s);
    const char *post = ph + 2;
    size_t postn = strlen(post);
    if (pre == 0 || !word_char(s[0]) || !topic_chars(s, pre) || !topic_chars(post, postn)) {
        return false;
    }
    if (postn > 0) {
        /* (/[\w-]+)+ : starts with '/', no empty segment, no trailing '/' */
        if (post[0] != '/' || post[postn - 1] == '/' || strstr(post, "//") != NULL) {
            return false;
        }
        return true;
    }
    /* [\w-]+(/[\w-]+)+/ before a trailing %s */
    if (s[pre - 1] != '/' || pre < 4) {
        return false;
    }
    bool has_inner_slash = false;
    for (size_t i = 0; i + 1 < pre; i++) {
        if (s[i] == '/') {
            if (s[i + 1] == '/') {
                return false;
            }
            has_inner_slash = true;
        }
    }
    return has_inner_slash;
}

/* urlsplit() parts: netloc, path (until ? or #), lower-case host name. */
static void url_split(const char *u, char *netloc, size_t nl, char *path, size_t pl, char *host, size_t hl)
{
    netloc[0] = path[0] = host[0] = '\0';
    const char *p = strstr(u, "://");
    if (p == NULL) {
        return;
    }
    p += 3;
    size_t n = strcspn(p, "/?#");
    snprintf(netloc, nl, "%.*s", (int)n, p);
    if (p[n] == '/') {
        size_t m = strcspn(p + n, "?#");
        snprintf(path, pl, "%.*s", (int)m, p + n);
    }
    const char *at = strrchr(netloc, '@');
    const char *h = at != NULL ? at + 1 : netloc;
    size_t k = strcspn(h, ":");
    snprintf(host, hl, "%.*s", (int)k, h);
    for (char *c = host; *c != '\0'; c++) {
        *c = (char)tolower((unsigned char)*c);
    }
}

/* Keeps the smallest string in byte order (sorted() in the Python tool). */
static void keep_min(char *slot, const char *s)
{
    if (slot[0] == '\0' || strcmp(s, slot) < 0) {
        snprintf(slot, HB_SCAN_STR_MAX, "%s", s);
    }
}

static void keep_wss(hb_scan_t *sc, const char *s)
{
    int pos = 0;
    while (pos < sc->n_wss) {
        int c = strcmp(s, sc->wss[pos]);
        if (c == 0) {
            return;
        }
        if (c < 0) {
            break;
        }
        pos++;
    }
    if (pos >= HB_SCAN_WSS_MAX) {
        return;
    }
    int last = sc->n_wss < HB_SCAN_WSS_MAX ? sc->n_wss : HB_SCAN_WSS_MAX - 1;
    for (int i = last; i > pos; i--) {
        memcpy(sc->wss[i], sc->wss[i - 1], HB_SCAN_STR_MAX);
    }
    snprintf(sc->wss[pos], HB_SCAN_STR_MAX, "%s", s);
    if (sc->n_wss < HB_SCAN_WSS_MAX) {
        sc->n_wss++;
    }
}

static void classify(hb_scan_t *sc, const char *s, size_t len)
{
    if (len >= HB_SCAN_STR_MAX) {
        return;   /* too long for any setting */
    }
    bool https = strncmp(s, "https://", 8) == 0;
    bool wss = strncmp(s, "wss://", 6) == 0;
    if ((https || wss) && strchr(s, ' ') == NULL && strchr(s, '%') == NULL) {
        if (scan_ota_like(s)) {
            sc->ota_skipped++;
        } else if (https) {
            char netloc[HB_SCAN_STR_MAX], path[HB_SCAN_STR_MAX], host[HB_SCAN_STR_MAX];
            url_split(s, netloc, sizeof(netloc), path, sizeof(path), host, sizeof(host));
            if (strstr(path, "update-info") != NULL) {
                keep_min(sc->upd_url, s);
            } else if (strstr(path, "config-info") != NULL) {
                keep_min(sc->cfg_url, s);
            }
        } else {
            keep_wss(sc, s);
        }
    }
    if (is_domain(s)) {
        if (!scan_ota_like(s) && !is_generic_host(s)) {
            keep_min(sc->dom_any, s);
            if (starts_ci(s, "api.")) {
                keep_min(sc->dom_api, s);
            }
        }
        if (starts_ci(s, "mqtt") || starts_ci(s, "broker")) {
            keep_min(sc->mq_dom, s);
        }
    }
    if (is_path(s)) {
        if (strstr(s, "update-info") != NULL) {
            keep_min(sc->path_upd, s);
        } else if (strstr(s, "config-info") != NULL) {
            keep_min(sc->path_cfg, s);
        }
    }
    if (is_ws_port_path(s)) {
        keep_min(sc->ws_port_path, s);
    }
    if (is_public_ipv4(s)) {
        keep_min(sc->ip, s);
    }
    if (is_topic(s)) {
        if (contains_ci(s, "command")) {
            keep_min(sc->topic_cmd, s);
        } else if (contains_ci(s, "telemetry") || contains_ci(s, "state") || contains_ci(s, "status") ||
                   contains_ci(s, "data")) {
            keep_min(sc->topic_tel, s);
        }
    }
}

/* ------------------------------------------------------------------------
 * Streaming
 * ------------------------------------------------------------------------ */
void hb_scan_init(hb_scan_t *s)
{
    memset(s, 0, sizeof(*s));
}

static void end_run(hb_scan_t *s)
{
    if (!s->run_overflow && s->run_len >= 4) {
        s->run[s->run_len] = '\0';
        classify(s, s->run, s->run_len);
    }
    s->run_len = 0;
    s->run_overflow = false;
}

void hb_scan_feed(hb_scan_t *s, const uint8_t *buf, size_t len)
{
    if (s == NULL || buf == NULL) {
        return;
    }
    /* Port literals, including those that straddle the previous chunk. */
    for (long i = -(long)s->tail_len; i + 3 < (long)len; i++) {
        uint8_t b[4];
        for (int j = 0; j < 4; j++) {
            long at = i + j;
            b[j] = at < 0 ? s->tail[s->tail_len + at] : buf[at];
        }
        if (b[2] != 0 || b[3] != 0) {
            continue;
        }
        uint16_t v = (uint16_t)(b[0] | (b[1] << 8));
        for (size_t k = 0; k < HB_SCAN_NPORTS; k++) {
            if (v == PORTS[k]) {
                s->port_count[k]++;
            }
        }
    }
    if (len >= 3) {
        memcpy(s->tail, buf + len - 3, 3);
        s->tail_len = 3;
    } else {
        uint8_t t[6];
        memcpy(t, s->tail, s->tail_len);
        memcpy(t + s->tail_len, buf, len);
        size_t n = s->tail_len + len;
        size_t keep = n < 3 ? n : 3;
        memcpy(s->tail, t + n - keep, keep);
        s->tail_len = keep;
    }

    for (size_t i = 0; i < len; i++) {
        uint8_t c = buf[i];
        if (c >= 0x20 && c <= 0x7e) {
            if (s->run_len < HB_SCAN_RUN_MAX) {
                s->run[s->run_len++] = (char)c;
            } else {
                s->run_overflow = true;
            }
        } else {
            end_run(s);
        }
    }
}

static void set_checked(char *dst, size_t n, hb_endpoint_field_t field, const char *v)
{
    dst[0] = '\0';
    if (v == NULL || v[0] == '\0' || strlen(v) >= n || !hb_endpoint_value_valid(field, v)) {
        return;
    }
    snprintf(dst, n, "%s", v);
}

int hb_scan_finish(hb_scan_t *s, hb_scan_result_t *r)
{
    memset(r, 0, sizeof(*r));
    end_run(s);

    char api[HB_SCAN_STR_MAX + 8] = "", metrics[HB_SCAN_STR_MAX] = "", pool[HB_SCAN_STR_MAX] = "";
    char ws[HB_SCAN_STR_MAX * 2 + 8] = "";
    char netloc[HB_SCAN_STR_MAX], path[HB_SCAN_STR_MAX], host[HB_SCAN_STR_MAX];

    /* API: the update-info and config-info URLs on one host. The base comes
     * from whichever sorts first, like the tool's setdefault() walk. */
    const char *first = s->upd_url[0] == '\0' ? s->cfg_url
                        : (s->cfg_url[0] == '\0' || strcmp(s->upd_url, s->cfg_url) < 0) ? s->upd_url
                                                                                       : s->cfg_url;
    if (first[0] != '\0') {
        url_split(first, netloc, sizeof(netloc), path, sizeof(path), host, sizeof(host));
        snprintf(api, sizeof(api), "https://%s", netloc);
    }
    if (s->upd_url[0] != '\0') {
        url_split(s->upd_url, netloc, sizeof(netloc), metrics, sizeof(metrics), host, sizeof(host));
    }
    if (s->cfg_url[0] != '\0') {
        url_split(s->cfg_url, netloc, sizeof(netloc), pool, sizeof(pool), host, sizeof(host));
    }
    if (s->n_wss > 0) {
        char api_host[HB_SCAN_STR_MAX] = "";
        if (api[0] != '\0') {
            url_split(api, netloc, sizeof(netloc), path, sizeof(path), api_host, sizeof(api_host));
        }
        const char *pick = s->wss[0];
        for (int i = 0; i < s->n_wss && api_host[0] != '\0'; i++) {
            url_split(s->wss[i], netloc, sizeof(netloc), path, sizeof(path), host, sizeof(host));
            if (strcmp(host, api_host) == 0) {
                pick = s->wss[i];
                break;
            }
        }
        snprintf(ws, sizeof(ws), "%s", pick);
    }

    /* Newer builds keep the host and the paths as separate strings. */
    if (api[0] == '\0' || ws[0] == '\0') {
        const char *dom = s->dom_api[0] != '\0' ? s->dom_api : s->dom_any;
        if (dom[0] != '\0') {
            if (api[0] == '\0') {
                snprintf(api, sizeof(api), "https://%s", dom);
            }
            if (metrics[0] == '\0') {
                snprintf(metrics, sizeof(metrics), "%s", s->path_upd);
            }
            if (pool[0] == '\0') {
                snprintf(pool, sizeof(pool), "%s", s->path_cfg);
            }
            if (ws[0] == '\0' && s->ws_port_path[0] != '\0') {
                snprintf(ws, sizeof(ws), "wss://%s%s", dom, s->ws_port_path);
            }
        }
    }

    set_checked(r->api_url, sizeof(r->api_url), HB_FIELD_API_URL, api);
    set_checked(r->metrics_path, sizeof(r->metrics_path), HB_FIELD_METRICS_PATH, metrics);
    set_checked(r->pool_config_path, sizeof(r->pool_config_path), HB_FIELD_POOL_CONFIG_PATH, pool);
    set_checked(r->ws_url, sizeof(r->ws_url), HB_FIELD_WS_URL, ws);
    set_checked(r->mqtt_host, sizeof(r->mqtt_host), HB_FIELD_MQTT_HOST, s->ip[0] != '\0' ? s->ip : s->mq_dom);
    set_checked(r->telemetry_topic, sizeof(r->telemetry_topic), HB_FIELD_TOPIC, s->topic_tel);
    set_checked(r->commands_topic, sizeof(r->commands_topic), HB_FIELD_TOPIC, s->topic_cmd);

    /* MQTT port: the one candidate stored as a literal exactly once, else
     * the only candidate present at all. Never a guess. */
    int once = -1, n_once = 0, present = -1, n_present = 0;
    for (int k = 0; k < HB_SCAN_NPORTS; k++) {
        if (s->port_count[k] == 1) {
            once = k;
            n_once++;
        }
        if (s->port_count[k] >= 1) {
            present = k;
            n_present++;
        }
    }
    if (n_once == 1) {
        r->mqtt_port = PORTS[once];
    } else if (n_present == 1) {
        r->mqtt_port = PORTS[present];
    }

    memset(api, 0, sizeof(api));
    memset(ws, 0, sizeof(ws));
    return hb_scan_count(r);
}

int hb_scan_count(const hb_scan_result_t *r)
{
    return (r->api_url[0] != '\0') + (r->metrics_path[0] != '\0') + (r->pool_config_path[0] != '\0') +
           (r->ws_url[0] != '\0') + (r->mqtt_host[0] != '\0') + (r->mqtt_port != 0) +
           (r->telemetry_topic[0] != '\0') + (r->commands_topic[0] != '\0');
}

static void bind(hb_endpoints_t *e, const hb_scan_result_t *r)
{
    e->api_url = r->api_url;
    e->metrics_path = r->metrics_path;
    e->pool_config_path = r->pool_config_path;
    e->ws_url = r->ws_url;
    e->mqtt_host = r->mqtt_host;
    e->mqtt_port = r->mqtt_port;
    e->telemetry_topic = r->telemetry_topic;
    e->commands_topic = r->commands_topic;
}

bool hb_scan_rest_complete(const hb_scan_result_t *r)
{
    hb_endpoints_t e;
    bind(&e, r);
    return hb_endpoints_configured(&e);
}

bool hb_scan_mqtt_complete(const hb_scan_result_t *r)
{
    hb_endpoints_t e;
    bind(&e, r);
    return hb_mqtt_configured(&e);
}

/* ------------------------------------------------------------------------
 * Choosing between stock images
 * ------------------------------------------------------------------------ */
/* One part of a version: digits only count, anything else is 0 (the tool's
 * version_key()). Returns the separator or the end. */
static const char *version_part(const char *p, unsigned long *v)
{
    bool digits = true;
    size_t n = 0;
    *v = 0;
    for (; *p != '\0' && *p != '.' && *p != '-' && *p != '+'; p++, n++) {
        if (!isdigit((unsigned char)*p)) {
            digits = false;
        } else if (*v < 100000000UL) {
            *v = *v * 10 + (unsigned long)(*p - '0');
        }
    }
    if (!digits || n == 0) {
        *v = 0;
    }
    return p;
}

int hb_scan_version_cmp(const char *a, const char *b)
{
    a = a != NULL ? a : "";
    b = b != NULL ? b : "";
    if (*a == 'v') a++;
    if (*b == 'v') b++;
    while (*a != '\0' || *b != '\0') {
        unsigned long x = 0, y = 0;
        if (*a == '\0') return -1;   /* a shorter, equal prefix sorts first */
        if (*b == '\0') return 1;
        a = version_part(a, &x);
        b = version_part(b, &y);
        if (x != y) {
            return x < y ? -1 : 1;
        }
        if (*a != '\0') a++;
        if (*b != '\0') b++;
    }
    return 0;
}

const char *hb_detect_state_name(hb_detect_state_t s)
{
    switch (s) {
        case HB_DETECT_NOT_RUN:        return "not run";
        case HB_DETECT_RUNNING:        return "running";
        case HB_DETECT_SAVED:          return "saved";
        case HB_DETECT_KEPT:           return "kept";
        case HB_DETECT_NOT_FOUND:      return "not found";
        case HB_DETECT_NO_STOCK:       return "no stock image";
        case HB_DETECT_SCANNED_BEFORE: return "scanned before";
        case HB_DETECT_NOT_NEEDED:     return "not needed";
        case HB_DETECT_UPDATE_RUNNING: return "update running, try later";
        case HB_DETECT_FAILED_MEMORY:  return "failed (out of memory)";
        case HB_DETECT_FAILED_READ:    return "failed (flash read)";
        case HB_DETECT_STATE_COUNT:    break;
    }
    return "not run";
}

int hb_scan_pick(const hb_scan_rank_t *c, int n)
{
    int best = -1;
    for (int i = 0; i < n; i++) {
        if (c[i].fields <= 0) {
            continue;
        }
        if (best < 0 || c[i].fields > c[best].fields ||
            (c[i].fields == c[best].fields && hb_scan_version_cmp(c[i].version, c[best].version) > 0)) {
            best = i;
        }
    }
    return best;
}
