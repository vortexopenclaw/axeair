/*
 * Heatbit app link: protocol logic. See hb_protocol.h for the origin and
 * license of the ported code (Copyright (C) 2025-2026 Heatbit Inc., GPL-3.0;
 * modified for AxeOS in 2026).
 */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "hb_protocol.h"

/* ------------------------------------------------------------------------
 * Identity (device_identity/device_id.c)
 * ------------------------------------------------------------------------ */
static bool is_hex_string(const char *s, size_t len, bool allow_dashes)
{
    if (s == NULL || strlen(s) != len) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        char c = s[i];
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (allow_dashes && c == '-');
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool hb_uuid_valid(const char *uuid)
{
    if (!is_hex_string(uuid, HB_UUID_LEN, true)) {
        return false;
    }
    /* Also require the RFC 4122 dash positions (stricter than the original). */
    for (int i = 0; i < HB_UUID_LEN; i++) {
        bool dash_pos = (i == 8 || i == 13 || i == 18 || i == 23);
        if (dash_pos != (uuid[i] == '-')) {
            return false;
        }
    }
    return true;
}

bool hb_worker_id_valid(const char *worker_id)
{
    return is_hex_string(worker_id, HB_WORKER_ID_LEN, false);
}

/* ------------------------------------------------------------------------
 * Fernet token (backend_auth/backend_auth.c)
 * ------------------------------------------------------------------------ */
static bool extract_uuid_hex(const char *uuid, char out_hex[33])
{
    if (uuid == NULL || out_hex == NULL) {
        return false;
    }
    size_t out_idx = 0;
    for (size_t i = 0; uuid[i] != '\0'; i++) {
        char c = uuid[i];
        if (c == '-') {
            continue;
        }
        if (!isxdigit((unsigned char)c) || out_idx >= 32) {
            return false;
        }
        out_hex[out_idx++] = (char)tolower((unsigned char)c);
    }
    if (out_idx != 32) {
        return false;
    }
    out_hex[32] = '\0';
    return true;
}

static void put_u64_be(uint8_t out[8], uint64_t value)
{
    for (int i = 7; i >= 0; i--) {
        out[i] = (uint8_t)(value & 0xffU);
        value >>= 8;
    }
}

static size_t pkcs7_pad(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_size)
{
    size_t pad = 16 - (in_len % 16);
    size_t total = in_len + pad;
    if (out == NULL || out_size < total) {
        return 0;
    }
    memcpy(out, in, in_len);
    for (size_t i = in_len; i < total; i++) {
        out[i] = (uint8_t)pad;
    }
    return total;
}

int hb_base64url(const uint8_t *in, size_t len, char *out, size_t out_size)
{
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    size_t need = ((len + 2) / 3) * 4 + 1;
    if (out == NULL || out_size < need || (in == NULL && len > 0)) {
        return HB_ERR_SIZE;
    }
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < len) v |= (uint32_t)in[i + 1] << 8;
        if (i + 2 < len) v |= in[i + 2];
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        out[o++] = (i + 1 < len) ? tbl[(v >> 6) & 63] : '=';
        out[o++] = (i + 2 < len) ? tbl[v & 63] : '=';
    }
    out[o] = '\0';
    return HB_OK;
}

int hb_fernet_token(const char *uuid, const char *worker_id, uint64_t ts,
                    const uint8_t iv[16], char *out, size_t out_size)
{
    if (uuid == NULL || worker_id == NULL || iv == NULL || out == NULL || out_size == 0) {
        return HB_ERR_ARG;
    }
    char uuid_hex[33] = {0};
    if (!extract_uuid_hex(uuid, uuid_hex)) {
        return HB_ERR_ARG;
    }
    const uint8_t *signing_key = (const uint8_t *)uuid_hex;
    const uint8_t *encryption_key = (const uint8_t *)uuid_hex + 16;

    uint8_t padded[64] = {0};
    size_t padded_len = pkcs7_pad((const uint8_t *)worker_id, strlen(worker_id), padded, sizeof(padded));
    if (padded_len == 0) {
        return HB_ERR_SIZE;
    }

    uint8_t token[1 + 8 + 16 + 64 + 32] = {0};
    size_t offset = 0;
    token[offset++] = 0x80;
    put_u64_be(token + offset, ts);
    offset += 8;
    memcpy(token + offset, iv, 16);
    offset += 16;
    if (hb_crypto_aes128_cbc_encrypt(encryption_key, iv, padded, padded_len, token + offset) != 0) {
        return HB_ERR_CRYPTO;
    }
    offset += padded_len;
    if (hb_crypto_hmac_sha256(signing_key, 16, token, offset, token + offset) != 0) {
        return HB_ERR_CRYPTO;
    }
    offset += 32;

    int ret = hb_base64url(token, offset, out, out_size);
    memset(padded, 0, sizeof(padded));
    memset(uuid_hex, 0, sizeof(uuid_hex));
    return ret;
}

int hb_ws_headers(const hb_identity_t *id, uint64_t ts, const uint8_t iv[16], char *out, size_t out_size)
{
    if (id == NULL || out == NULL || out_size == 0) {
        return HB_ERR_ARG;
    }
    if (!hb_uuid_valid(id->uuid) || !hb_worker_id_valid(id->worker_id)) {
        return HB_ERR_ARG;
    }
    char token[192];
    int err = hb_fernet_token(id->uuid, id->worker_id, ts, iv, token, sizeof(token));
    if (err != HB_OK) {
        return err;
    }
    /* Authentication header first, then the device identification. */
    int written = snprintf(out, out_size, "Auth: %s\r\nMiner: %s\r\nModel: %s\r\n",
                           token, id->uuid, HB_MODEL_BACKEND);
    memset(token, 0, sizeof(token));
    if (written <= 0 || (size_t)written >= out_size) {
        return HB_ERR_SIZE;
    }
    return HB_OK;
}

/* ------------------------------------------------------------------------
 * WebSocket status messages (heatbit/ws_backend_service.c)
 * ------------------------------------------------------------------------ */
/* Overall air quality from TVOC (raw) and CO2 (ppm): the worse of the two. */
const char *hb_air_quality_level(int tvoc_raw, int co2_ppm)
{
    int tvoc_level;
    if (tvoc_raw < 300) tvoc_level = 0;
    else if (tvoc_raw <= 600) tvoc_level = 1;
    else if (tvoc_raw <= 1200) tvoc_level = 2;
    else tvoc_level = 3;

    int co2_level;
    if (co2_ppm < 600) co2_level = 0;
    else if (co2_ppm <= 1000) co2_level = 1;
    else if (co2_ppm <= 1500) co2_level = 2;
    else co2_level = 3;

    int overall = (tvoc_level > co2_level) ? tvoc_level : co2_level;
    switch (overall) {
    case 0: return "good";
    case 1: return "moderate";
    case 2: return "fair";
    case 3: return "poor";
    default: return "--";
    }
}

void hb_air_quality_color(const char *level, uint8_t rgb[3])
{
    if (level != NULL && strcmp(level, "good") == 0) {
        rgb[0] = 0; rgb[1] = 178; rgb[2] = 62;
    } else if (level != NULL && strcmp(level, "moderate") == 0) {
        rgb[0] = 253; rgb[1] = 171; rgb[2] = 8;
    } else if (level != NULL && strcmp(level, "fair") == 0) {
        rgb[0] = 241; rgb[1] = 90; rgb[2] = 36;
    } else if (level != NULL && strcmp(level, "poor") == 0) {
        rgb[0] = 223; rgb[1] = 26; rgb[2] = 26;
    } else {
        rgb[0] = 255; rgb[1] = 255; rgb[2] = 255;
    }
}

static char *print_and_delete(cJSON *o)
{
    if (o == NULL) {
        return NULL;
    }
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}

char *hb_build_ws_air_msg(const char *miner_id, float voc_raw, float co2, float gas)
{
    cJSON *msg = cJSON_CreateObject();
    if (msg == NULL) {
        return NULL;
    }
    cJSON_AddNumberToObject(msg, "voc", voc_raw / 1000);
    cJSON_AddNumberToObject(msg, "co2", co2);
    cJSON_AddNumberToObject(msg, "gas", gas);
    const char *level = hb_air_quality_level((int)voc_raw, (int)co2);
    cJSON_AddStringToObject(msg, "air_quality_status", level);
    cJSON *color_array = cJSON_AddArrayToObject(msg, "color");
    uint8_t color[3];
    hb_air_quality_color(level, color);
    for (int i = 0; color_array != NULL && i < 3; i++) {
        cJSON_AddItemToArray(color_array, cJSON_CreateNumber(color[i]));
    }
    cJSON_AddStringToObject(msg, "miner_id", miner_id != NULL ? miner_id : "");
    return print_and_delete(msg);
}

char *hb_build_ws_miner_msg(const char *miner_id, float consumption_w, uint32_t mhs_5s)
{
    cJSON *msg = cJSON_CreateObject();
    if (msg == NULL) {
        return NULL;
    }
    cJSON_AddNumberToObject(msg, "miner_consumption", consumption_w);
    cJSON_AddNumberToObject(msg, "heater_consumption", consumption_w);
    cJSON_AddNumberToObject(msg, "mhs_5s", (double)mhs_5s);
    cJSON_AddStringToObject(msg, "miner_id", miner_id != NULL ? miner_id : "");
    return print_and_delete(msg);
}

char *hb_build_ws_power_msg(const char *miner_id, const char *work_mode, const char *fan_mode, bool power_pin)
{
    if (work_mode == NULL || fan_mode == NULL) {
        return NULL;
    }
    cJSON *msg = cJSON_CreateObject();
    if (msg == NULL) {
        return NULL;
    }
    cJSON_AddStringToObject(msg, "work_mode", work_mode);
    cJSON_AddStringToObject(msg, "fan_mode", fan_mode);
    cJSON_AddBoolToObject(msg, "power_pin", power_pin);
    cJSON_AddNumberToObject(msg, "power_mode", power_pin ? 1 : 0);
    cJSON_AddStringToObject(msg, "miner_id", miner_id != NULL ? miner_id : "");
    return print_and_delete(msg);
}

uint32_t hb_mhs_from_ghs(float ghs)
{
    if (!(ghs > 0.0f)) {
        return 0;
    }
    float mhs = ghs * 1000.0f;
    if (mhs >= (float)UINT32_MAX) {
        return UINT32_MAX;
    }
    return (uint32_t)(mhs + 0.5f);
}

/* ------------------------------------------------------------------------
 * Commands (heatbit/ws_backend_service.c)
 * ------------------------------------------------------------------------ */
cJSON *hb_command_parse(const char *json, size_t len, hb_command_t *cmd)
{
    if (json == NULL || cmd == NULL) {
        return NULL;
    }
    memset(cmd, 0, sizeof(*cmd));
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (root == NULL) {
        return NULL;
    }
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return NULL;
    }

    const cJSON *t = cJSON_GetObjectItemCaseSensitive(root, "task_uuid");
    if (cJSON_IsString(t) && t->valuestring != NULL) {
        snprintf(cmd->task_uuid, sizeof(cmd->task_uuid), "%s", t->valuestring);
    }

    const cJSON *wm = cJSON_GetObjectItemCaseSensitive(root, "work_mode");
    if (wm != NULL) {
        cmd->has_work_mode = true;
        if (cJSON_IsString(wm) && wm->valuestring != NULL) {
            cmd->work_mode_valid_type = true;
            snprintf(cmd->work_mode, sizeof(cmd->work_mode), "%s", wm->valuestring);
        }
    }
    const cJSON *fm = cJSON_GetObjectItemCaseSensitive(root, "fan_mode");
    if (fm != NULL) {
        cmd->has_fan_mode = true;
        if (cJSON_IsString(fm) && fm->valuestring != NULL) {
            cmd->fan_mode_valid_type = true;
            snprintf(cmd->fan_mode, sizeof(cmd->fan_mode), "%s", fm->valuestring);
        }
    }
    const cJSON *ml = cJSON_GetObjectItemCaseSensitive(root, "monitor_logging_enabled");
    if (ml != NULL) {
        cmd->has_monitor_logging = true;
        if (cJSON_IsBool(ml)) {
            cmd->monitor_logging_valid_type = true;
            cmd->monitor_logging = cJSON_IsTrue(ml);
        }
    }
    return root;
}

hb_cmd_result_t hb_command_check_work_mode(const hb_command_t *c, const char **error)
{
    if (c == NULL || !c->has_work_mode) {
        return HB_CMD_ABSENT;
    }
    if (!c->work_mode_valid_type) {
        *error = "invalid work_mode";
        return HB_CMD_FAILED;
    }
    if (strcmp(c->work_mode, "heater") != 0 && strcmp(c->work_mode, "air_purifier") != 0) {
        *error = "unsupported work_mode";
        return HB_CMD_FAILED;
    }
    return HB_CMD_APPLIED;
}

hb_cmd_result_t hb_command_check_fan_mode(const hb_command_t *c, const char **error)
{
    if (c == NULL || !c->has_fan_mode) {
        return HB_CMD_ABSENT;
    }
    if (!c->fan_mode_valid_type) {
        *error = "invalid fan_mode";
        return HB_CMD_FAILED;
    }
    if (strcmp(c->fan_mode, "off") == 0 || strcmp(c->fan_mode, "auto") == 0 ||
        strcmp(c->fan_mode, "silent") == 0 || strcmp(c->fan_mode, "turbo") == 0) {
        return HB_CMD_APPLIED;
    }
    *error = "unsupported fan_mode";
    return HB_CMD_FAILED;
}

hb_cmd_result_t hb_command_check_monitor_logging(const hb_command_t *c, const char **error)
{
    if (c == NULL || !c->has_monitor_logging) {
        return HB_CMD_ABSENT;
    }
    if (!c->monitor_logging_valid_type) {
        *error = "invalid monitor_logging_enabled";
        return HB_CMD_FAILED;
    }
    return HB_CMD_APPLIED;
}

void hb_command_aggregate(const hb_cmd_result_t results[3], const char *last_error,
                          bool *success, const char **error)
{
    bool any = false;
    bool failed = false;
    for (int i = 0; i < 3; i++) {
        any |= results[i] != HB_CMD_ABSENT;
        failed |= results[i] == HB_CMD_FAILED;
    }
    *success = any && !failed;
    *error = any ? last_error : "unsupported command";
}

char *hb_build_ack(const cJSON *message, bool success, const char *error, const char *miner_id)
{
    if (message == NULL) {
        return NULL;
    }
    cJSON *ack = cJSON_Duplicate((cJSON *)message, 1);
    if (ack == NULL) {
        return NULL;
    }
    cJSON_DeleteItemFromObjectCaseSensitive(ack, "success");
    cJSON_AddBoolToObject(ack, "success", success);
    cJSON_DeleteItemFromObjectCaseSensitive(ack, "error");
    if (!success && error != NULL) {
        cJSON_AddStringToObject(ack, "error", error);
    }
    cJSON_DeleteItemFromObjectCaseSensitive(ack, "miner_id");
    cJSON_AddStringToObject(ack, "miner_id", miner_id != NULL ? miner_id : "");
    return print_and_delete(ack);
}

/* ------------------------------------------------------------------------
 * Pool settings (heatbit/pool_config.c)
 * ------------------------------------------------------------------------ */
static const char *normalize_pool_url(const char *url, char *buffer, size_t buffer_size)
{
    if (url == NULL || buffer == NULL || buffer_size == 0) {
        return NULL;
    }
    while (*url != '\0' && (unsigned char)*url <= ' ') {
        url++;
    }
    size_t len = strlen(url);
    while (len > 0 && (unsigned char)url[len - 1] <= ' ') {
        len--;
    }
    if (len == 0 || len >= buffer_size) {
        return NULL;
    }
    memcpy(buffer, url, len);
    buffer[len] = '\0';
    return buffer;
}

static bool parse_pool_url_to_host_port(const char *url, char *out_host, size_t out_host_size, uint16_t *out_port)
{
    if (url == NULL || out_host == NULL || out_host_size == 0 || out_port == NULL) {
        return false;
    }
    const char *host_begin = url;
    const char *scheme_sep = strstr(url, "://");
    if (scheme_sep != NULL) {
        host_begin = scheme_sep + 3;
    }
    const char *url_end = host_begin + strlen(host_begin);
    const char *path_sep = strpbrk(host_begin, "/?#");
    if (path_sep != NULL) {
        url_end = path_sep;
    }
    const char *port_sep = NULL;
    for (const char *p = url_end; p > host_begin;) {
        --p;
        if (*p == ':') {
            port_sep = p;
            break;
        }
    }
    if (port_sep == NULL || port_sep == host_begin || (port_sep + 1) >= url_end) {
        return false;
    }
    size_t host_len = (size_t)(port_sep - host_begin);
    if (host_len == 0 || host_len >= out_host_size) {
        return false;
    }
    memcpy(out_host, host_begin, host_len);
    out_host[host_len] = '\0';

    char *endptr = NULL;
    long parsed_port = strtol(port_sep + 1, &endptr, 10);
    if (endptr == (port_sep + 1) || endptr != url_end || parsed_port < 1 || parsed_port > UINT16_MAX) {
        return false;
    }
    *out_port = (uint16_t)parsed_port;
    return true;
}

static bool parse_pool_url_to_tls(const char *url, uint16_t *out_tls)
{
    if (url == NULL || out_tls == NULL) {
        return false;
    }
    static const char *scheme_tcp = "stratum+tcp://";
    static const char *scheme_ssl = "stratum+ssl://";
    static const char *scheme_tls = "stratum+tls://";
    static const char *scheme_plain = "stratum://";

    if (strncmp(url, scheme_ssl, strlen(scheme_ssl)) == 0 || strncmp(url, scheme_tls, strlen(scheme_tls)) == 0) {
        *out_tls = 1;
        return true;
    }
    if (strncmp(url, scheme_tcp, strlen(scheme_tcp)) == 0 || strncmp(url, scheme_plain, strlen(scheme_plain)) == 0) {
        *out_tls = 0;
        return true;
    }
    /* host:port without a scheme: plain SV1/TCP. */
    if (strstr(url, "://") == NULL) {
        *out_tls = 0;
        return true;
    }
    return false;
}

/* Hostname or IPv4 address. */
static bool valid_host(const char *host)
{
    if (host[0] == '\0' || host[0] == '.' || host[0] == '-') {
        return false;
    }
    for (const char *p = host; *p != '\0'; p++) {
        if (!isalnum((unsigned char)*p) && *p != '.' && *p != '-') {
            return false;
        }
    }
    return true;
}

/* "<address>.<worker>" style stratum user names. */
static bool valid_worker(const char *worker)
{
    size_t len = strlen(worker);
    if (len == 0 || len >= HB_POOL_WORKER_MAX) {
        return false;
    }
    for (const char *p = worker; *p != '\0'; p++) {
        if (!isalnum((unsigned char)*p) && *p != '.' && *p != '_' && *p != '-') {
            return false;
        }
    }
    return true;
}

/* Printable ASCII without characters that need escaping in stratum JSON. */
static bool valid_password(const char *password)
{
    if (strlen(password) >= HB_POOL_PASSWORD_MAX) {
        return false;
    }
    for (const char *p = password; *p != '\0'; p++) {
        if (*p < 0x20 || *p > 0x7e || *p == '"' || *p == '\\') {
            return false;
        }
    }
    return true;
}

int hb_pool_config_parse(const char *response_json, hb_pool_config_t *out)
{
    if (response_json == NULL || response_json[0] == '\0' || out == NULL) {
        return HB_ERR_ARG;
    }
    memset(out, 0, sizeof(*out));

    cJSON *root = cJSON_Parse(response_json);
    if (root == NULL) {
        return HB_ERR_FORMAT;
    }
    const cJSON *body = cJSON_GetObjectItemCaseSensitive(root, "body");
    if (!cJSON_IsObject(body)) {
        cJSON_Delete(root);
        return HB_ERR_FORMAT;
    }

    const cJSON *url_item = cJSON_GetObjectItemCaseSensitive(body, "url");
    const cJSON *worker_item = cJSON_GetObjectItemCaseSensitive(body, "worker");
    const cJSON *password_item = cJSON_GetObjectItemCaseSensitive(body, "password");
    const cJSON *power_limit_item = cJSON_GetObjectItemCaseSensitive(body, "psu_power_limit");

    if (cJSON_IsString(url_item) && url_item->valuestring != NULL && url_item->valuestring[0] != '\0') {
        char normalized_url[256] = {0};
        const char *pool_url = normalize_pool_url(url_item->valuestring, normalized_url, sizeof(normalized_url));
        if (pool_url != NULL && parse_pool_url_to_host_port(pool_url, out->host, sizeof(out->host), &out->port)
            && parse_pool_url_to_tls(pool_url, &out->tls) && valid_host(out->host)) {
            out->has_pool = true;
        } else {
            out->host[0] = '\0';
            out->port = 0;
            out->tls = 0;
        }
    }
    if (cJSON_IsString(worker_item) && worker_item->valuestring != NULL && valid_worker(worker_item->valuestring)) {
        snprintf(out->worker, sizeof(out->worker), "%s", worker_item->valuestring);
        out->has_worker = true;
    }
    if (cJSON_IsString(password_item) && password_item->valuestring != NULL && valid_password(password_item->valuestring)) {
        snprintf(out->password, sizeof(out->password), "%s", password_item->valuestring);
        out->has_password = true;
    }
    if (cJSON_IsNumber(power_limit_item)) {
        double raw = power_limit_item->valuedouble;
        if (raw >= 0.0 && raw <= (double)UINT16_MAX) {
            out->power_limit_w = (uint16_t)raw;
            out->has_power_limit = true;
        }
    }
    cJSON_Delete(root);
    return HB_OK;
}

int hb_response_code(const char *response_json)
{
    if (response_json == NULL || response_json[0] == '\0') {
        return 0;
    }
    cJSON *root = cJSON_Parse(response_json);
    if (root == NULL) {
        return 0;
    }
    int code = 0;
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(root, "code");
    if (cJSON_IsNumber(c)) {
        code = c->valueint;
    } else if (cJSON_IsString(c) && c->valuestring != NULL) {
        code = atoi(c->valuestring);
    }
    cJSON_Delete(root);
    return code;
}

/* ------------------------------------------------------------------------
 * Metrics and security block (heatbit/metrics_service.c, security_info.c)
 * ------------------------------------------------------------------------ */
void hb_security_add_to_json(cJSON *root, const hb_security_info_t *s)
{
    if (root == NULL || s == NULL) {
        return;
    }
    cJSON *sec = cJSON_AddObjectToObject(root, "security");
    if (sec == NULL) {
        return;
    }
    cJSON *cert = cJSON_AddObjectToObject(sec, "device_cert");
    if (cert != NULL) {
        /* No client certificate on this unit: stock reports enrolled=false and no not_after. */
        cJSON_AddBoolToObject(cert, "enrolled", s->cert_enrolled);
    }
    cJSON_AddBoolToObject(sec, "secure_boot", s->secure_boot);
    cJSON_AddBoolToObject(sec, "flash_encryption", s->flash_encryption);
    cJSON_AddItemToObject(sec, "key_purposes", cJSON_CreateIntArray(s->key_purpose, 6));
    cJSON *revoked = cJSON_AddArrayToObject(sec, "sb_key_revoked");
    for (int i = 0; revoked != NULL && i < 3; i++) {
        cJSON_AddItemToArray(revoked, cJSON_CreateBool(s->sb_key_revoked[i]));
    }
    cJSON_AddBoolToObject(sec, "dis_pad_jtag", s->dis_pad_jtag);
    cJSON_AddBoolToObject(sec, "dis_usb_jtag", s->dis_usb_jtag);
    cJSON_AddBoolToObject(sec, "dis_download_mode", s->dis_download_mode);
    cJSON_AddBoolToObject(sec, "security_download", s->security_download);
    cJSON_AddNumberToObject(sec, "app_secure_version", s->app_secure_version);
    cJSON_AddStringToObject(sec, "running_partition", s->running_partition);
    if (s->bootloader_desc_ok) {
        cJSON *bl = cJSON_AddObjectToObject(sec, "bootloader");
        if (bl != NULL) {
            cJSON_AddNumberToObject(bl, "version", s->bootloader_version);
            cJSON_AddStringToObject(bl, "idf", s->bootloader_idf);
            cJSON_AddNumberToObject(bl, "secure_version", s->bootloader_secure_version);
        }
    } else {
        cJSON_AddNullToObject(sec, "bootloader");
    }
}

char *hb_build_metrics(const hb_metrics_t *m)
{
    if (m == NULL || m->miner_id == NULL) {
        return NULL;
    }
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    cJSON_AddStringToObject(root, "miner_id", m->miner_id);
    cJSON_AddStringToObject(root, "ssid", m->ssid != NULL ? m->ssid : "");
    cJSON_AddNumberToObject(root, "mhs_5s", (double)m->mhs_5s);
    cJSON_AddStringToObject(root, "fan_mode", m->fan_mode != NULL ? m->fan_mode : "auto");
    cJSON_AddStringToObject(root, "work_mode", m->work_mode != NULL ? m->work_mode : "heater");
    cJSON_AddBoolToObject(root, "power_pin", m->power_pin);
    cJSON_AddStringToObject(root, "firmware_version", m->firmware_version != NULL ? m->firmware_version : "unknown");
    cJSON *sensor_data = cJSON_AddObjectToObject(root, "sensor_data");
    if (sensor_data != NULL) {
        cJSON_AddNumberToObject(sensor_data, "voc", (double)m->voc);
        cJSON_AddNumberToObject(sensor_data, "gas", (double)m->gas);
        cJSON_AddNumberToObject(sensor_data, "co2", (double)m->co2);
    }
    cJSON_AddNumberToObject(root, "miner_consumption", (int)m->miner_consumption);
    cJSON_AddBoolToObject(root, "temp_sensor_fault", m->temp_sensor_fault);
    if (m->security != NULL) {
        hb_security_add_to_json(root, m->security);
    }
    return print_and_delete(root);
}

/* ------------------------------------------------------------------------
 * MQTT telemetry (heatbit/mqtt_service.c build_state_payload)
 * ------------------------------------------------------------------------ */
static double r2(double v)
{
    if (!isfinite(v)) {
        return 0.0;
    }
    return round(v * 100.0) / 100.0;
}

char *hb_build_telemetry(const hb_telemetry_t *t)
{
    if (t == NULL) {
        return NULL;
    }
    cJSON *o = cJSON_CreateObject();
    if (o == NULL) {
        return NULL;
    }
    cJSON_AddNumberToObject(o, "uptime", (double)t->uptime_s);
    cJSON_AddNumberToObject(o, "power_pin", t->power_pin ? 1 : 0);
    cJSON_AddStringToObject(o, "work_mode", t->work_mode != NULL ? t->work_mode : "heater");
    cJSON_AddStringToObject(o, "fan_mode", t->fan_mode != NULL ? t->fan_mode : "auto");
    cJSON_AddNumberToObject(o, "pwm_in", r2(t->pwm_in));
    cJSON_AddNumberToObject(o, "pwm_fan", r2(t->pwm_fan));
    cJSON_AddNumberToObject(o, "rssi", t->rssi);
    cJSON_AddNumberToObject(o, "mining", t->mining ? 1 : 0);
    cJSON_AddNumberToObject(o, "mining_uptime", (double)t->mining_uptime_s);
    cJSON_AddNumberToObject(o, "mhs_5s", (double)t->mhs_5s);
    cJSON_AddNumberToObject(o, "asic_efficiency", round((double)t->asic_efficiency * 1000.0) / 1000.0);
    cJSON_AddNumberToObject(o, "asic_frequency", r2(t->asic_frequency));
    cJSON_AddNumberToObject(o, "vcore", round((double)t->vcore_mv));
    cJSON_AddNumberToObject(o, "iout", round((double)t->iout_ma));
    cJSON_AddNumberToObject(o, "power_total", round((double)t->power_total_w * 1000.0) / 1000.0);
    cJSON_AddNumberToObject(o, "temp_chip", r2(t->temp_chip));
    cJSON_AddNumberToObject(o, "temp_vr", r2(t->temp_vr));
    cJSON_AddNumberToObject(o, "shares_count", (double)t->shares_accepted);
    cJSON_AddNumberToObject(o, "shares_submitted", (double)t->shares_submitted);
    cJSON_AddNumberToObject(o, "shares_accepted", (double)t->shares_accepted);
    cJSON_AddNumberToObject(o, "shares_rejected", (double)t->shares_rejected);
    cJSON_AddObjectToObject(o, "share_reject_reasons");
    cJSON_AddNumberToObject(o, "last_share_submitted", (double)t->last_share_submitted_s);
    cJSON_AddNumberToObject(o, "last_share_accepted", (double)t->last_share_accepted_s);
    cJSON_AddNumberToObject(o, "stratum_connected", t->stratum_connected ? 1 : 0);
    cJSON_AddNumberToObject(o, "pool_difficulty", isfinite(t->pool_difficulty) ? t->pool_difficulty : 0.0);
    cJSON_AddNumberToObject(o, "timestamp", (double)t->timestamp);
    cJSON_AddStringToObject(o, "app_version", t->app_version != NULL ? t->app_version : "unknown");
    cJSON_AddNumberToObject(o, "websocket_connected", t->websocket_connected ? 1 : 0);
    /* No Heatbit OTA client in this build: report the idle values stock shows before a check. */
    cJSON_AddNumberToObject(o, "ota_last_check_unix_s", 0);
    cJSON_AddStringToObject(o, "ota_check_status", "unknown");
    cJSON_AddStringToObject(o, "ota_update_needed", "unknown");
    cJSON_AddStringToObject(o, "ota_process_status", "idle");
    cJSON_AddStringToObject(o, "wifi_ssid", t->wifi_ssid != NULL ? t->wifi_ssid : "");
    cJSON_AddStringToObject(o, "local_ip", t->local_ip != NULL ? t->local_ip : "");
    cJSON_AddNumberToObject(o, "sensor_temp", r2(t->sensor_temp));
    cJSON_AddNumberToObject(o, "sensor_humidity", r2(t->sensor_humidity));
    cJSON_AddNumberToObject(o, "air_sensor_available", t->air_sensor_available ? 1 : 0);
    cJSON_AddNumberToObject(o, "air_sensor_tvoc", r2(t->air_sensor_tvoc));
    cJSON_AddNumberToObject(o, "air_sensor_co2", r2(t->air_sensor_co2));
    return print_and_delete(o);
}

bool hb_format_topic(char *out, size_t out_size, const char *tmpl, const char *device_id)
{
    if (out == NULL || out_size == 0 || tmpl == NULL || device_id == NULL || device_id[0] == '\0') {
        return false;
    }
    const char *placeholder = strstr(tmpl, "%s");
    if (placeholder == NULL || strstr(placeholder + 2, "%") != NULL) {
        return false;
    }
    int len = snprintf(out, out_size, "%.*s%s%s", (int)(placeholder - tmpl), tmpl, device_id, placeholder + 2);
    return len > 0 && (size_t)len < out_size;
}

/* ------------------------------------------------------------------------
 * Allowlist and OTA block (endpoints are runtime settings)
 * ------------------------------------------------------------------------ */
static bool nonempty(const char *s)
{
    return s != NULL && s[0] != '\0';
}

static bool contains_ci(const char *haystack, const char *needle)
{
    size_t n = strlen(needle);
    for (const char *p = haystack; *p != '\0'; p++) {
        size_t i = 0;
        while (i < n && p[i] != '\0' && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == n) {
            return true;
        }
    }
    return false;
}

bool hb_url_is_ota_like(const char *url)
{
    if (url == NULL) {
        return true;
    }
    static const char *const bad[] = {
        "/download", "/version", "ota", "firmware", "/fw", "fw.", ".bin", "update-firmware", "..",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        if (contains_ci(url, bad[i])) {
            return true;
        }
    }
    return false;
}

static bool host_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
}

static bool path_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/' || c == '-' ||
           c == '_' || c == '.' || c == '~';
}

static bool host_valid(const char *host)
{
    size_t n = host != NULL ? strlen(host) : 0;
    if (n == 0 || n > 95 || host[0] == '.' || host[0] == '-' || host[n - 1] == '.' || host[n - 1] == '-') {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (!host_char(host[i]) || (host[i] == '.' && host[i + 1] == '.')) {
            return false;
        }
    }
    /* Firmware hosts are never allowed, whatever the path. */
    return strncasecmp(host, "fw.", 3) != 0 && !hb_url_is_ota_like(host);
}

static bool path_valid(const char *path)
{
    size_t n = path != NULL ? strlen(path) : 0;
    if (n == 0 || n > 95 || path[0] != '/') {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (!path_char(path[i])) {
            return false;
        }
    }
    return !hb_url_is_ota_like(path);
}

bool hb_url_split(const char *url, const char *scheme, char *host, size_t host_size, uint16_t *port,
                  char *path, size_t path_size)
{
    if (url == NULL || scheme == NULL || host == NULL || port == NULL || path == NULL || host_size == 0 ||
        path_size == 0) {
        return false;
    }
    size_t ls = strlen(scheme);
    if (strncmp(url, scheme, ls) != 0 || strncmp(url + ls, "://", 3) != 0) {
        return false;
    }
    const char *p = url + ls + 3;
    size_t hl = 0;
    while (p[hl] != '\0' && p[hl] != ':' && p[hl] != '/') {
        hl++;
    }
    if (hl == 0 || hl >= host_size) {
        return false;
    }
    memcpy(host, p, hl);
    host[hl] = '\0';
    p += hl;
    *port = 443;
    if (*p == ':') {
        char *end = NULL;
        long v = strtol(p + 1, &end, 10);
        if (end == p + 1 || v < 1 || v > 65535) {
            return false;
        }
        *port = (uint16_t)v;
        p = end;
    }
    if (*p == '\0') {
        p = "/";
    }
    int n = snprintf(path, path_size, "%s", p);
    if (n <= 0 || (size_t)n >= path_size) {
        return false;
    }
    if (!host_valid(host)) {
        return false;
    }
    /* "/" alone is fine for a base URL; anything else must be a clean path. */
    return strcmp(path, "/") == 0 || path_valid(path);
}

static bool topic_valid(const char *t)
{
    size_t n = t != NULL ? strlen(t) : 0;
    if (n == 0 || n > 95) {
        return false;
    }
    const char *ph = strstr(t, "%s");
    if (ph == NULL || strchr(ph + 2, '%') != NULL || (strchr(t, '%') != ph)) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        char c = t[i];
        if (!(path_char(c) || c == '%') || c == '+' || c == '#') {
            return false;
        }
    }
    return true;
}

hb_ep_change_t hb_endpoint_change_allowed(bool power_on_boot, int64_t uptime_us, const char *current,
                                          const char *requested)
{
    if (requested == NULL) {
        return HB_EP_CHANGE_OK;
    }
    if (current != NULL && strcmp(current, requested) == 0) {
        return HB_EP_CHANGE_OK;
    }
    if (requested[0] == '\0') {
        return HB_EP_CHANGE_OK;
    }
    if (power_on_boot && uptime_us >= 0 && uptime_us < HB_ENDPOINT_EDIT_WINDOW_US) {
        return HB_EP_CHANGE_OK;
    }
    return HB_EP_CHANGE_NEEDS_POWER_ON;
}

int hb_endpoint_edit_window_left_s(bool power_on_boot, int64_t uptime_us)
{
    if (!power_on_boot || uptime_us < 0 || uptime_us >= HB_ENDPOINT_EDIT_WINDOW_US) {
        return 0;
    }
    return (int)((HB_ENDPOINT_EDIT_WINDOW_US - uptime_us + 999999) / 1000000);
}

bool hb_endpoint_value_valid(hb_endpoint_field_t field, const char *value)
{
    if (value == NULL) {
        return false;
    }
    if (value[0] == '\0') {
        return true;   /* empty = unset */
    }
    char host[96], path[128];
    uint16_t port;
    switch (field) {
    case HB_FIELD_API_URL:
        /* Base URL only: the paths are separate settings. */
        return hb_url_split(value, "https", host, sizeof(host), &port, path, sizeof(path)) && strcmp(path, "/") == 0 &&
               value[strlen(value) - 1] != '/';
    case HB_FIELD_WS_URL:
        return hb_url_split(value, "wss", host, sizeof(host), &port, path, sizeof(path)) && strcmp(path, "/") != 0;
    case HB_FIELD_METRICS_PATH:
    case HB_FIELD_POOL_CONFIG_PATH:
        return path_valid(value);
    case HB_FIELD_MQTT_HOST:
        return host_valid(value);
    case HB_FIELD_TOPIC:
        return topic_valid(value);
    default:
        return false;
    }
}

bool hb_endpoints_configured(const hb_endpoints_t *e)
{
    return e != NULL && nonempty(e->api_url) && nonempty(e->metrics_path) && nonempty(e->pool_config_path) &&
           nonempty(e->ws_url) && hb_endpoint_value_valid(HB_FIELD_API_URL, e->api_url) &&
           hb_endpoint_value_valid(HB_FIELD_METRICS_PATH, e->metrics_path) &&
           hb_endpoint_value_valid(HB_FIELD_POOL_CONFIG_PATH, e->pool_config_path) &&
           hb_endpoint_value_valid(HB_FIELD_WS_URL, e->ws_url);
}

bool hb_mqtt_configured(const hb_endpoints_t *e)
{
    return e != NULL && nonempty(e->mqtt_host) && e->mqtt_port > 0 && hb_endpoint_value_valid(HB_FIELD_MQTT_HOST, e->mqtt_host) &&
           nonempty(e->telemetry_topic) && nonempty(e->commands_topic) &&
           hb_endpoint_value_valid(HB_FIELD_TOPIC, e->telemetry_topic) &&
           hb_endpoint_value_valid(HB_FIELD_TOPIC, e->commands_topic);
}

static bool url_is(const char *url, const char *base, const char *path)
{
    size_t lb = strlen(base), lp = strlen(path);
    return strlen(url) == lb + lp && strncmp(url, base, lb) == 0 && strcmp(url + lb, path) == 0;
}

bool hb_url_allowed(const hb_endpoints_t *e, const char *url)
{
    if (!hb_endpoints_configured(e) || url == NULL || hb_url_is_ota_like(url)) {
        return false;
    }
    char host[96], path[128];
    uint16_t port;
    bool https = hb_url_split(url, "https", host, sizeof(host), &port, path, sizeof(path));
    bool wss = !https && hb_url_split(url, "wss", host, sizeof(host), &port, path, sizeof(path));
    if (!https && !wss) {
        return false;
    }
    if (https) {
        return url_is(url, e->api_url, e->metrics_path) || url_is(url, e->api_url, e->pool_config_path);
    }
    return strcmp(url, e->ws_url) == 0;
}

bool hb_mqtt_host_allowed(const hb_endpoints_t *e, const char *host)
{
    return hb_mqtt_configured(e) && host != NULL && strcmp(host, e->mqtt_host) == 0;
}

/* ------------------------------------------------------------------------
 * Backoff (heatbit/backoff.c)
 * ------------------------------------------------------------------------ */
uint32_t hb_backoff_next_ms(hb_backoff_t *b, uint32_t random_value)
{
    uint32_t base = b->current_ms;
    uint64_t doubled = (uint64_t)b->current_ms * 2;
    b->current_ms = doubled > b->max_ms ? b->max_ms : (uint32_t)doubled;
    /* +/-20% jitter, never above the maximum. */
    uint32_t span = base / 5;
    uint32_t delay = base - span + (span > 0 ? random_value % (2 * span + 1) : 0);
    return delay > b->max_ms ? b->max_ms : delay;
}

void hb_backoff_reset(hb_backoff_t *b)
{
    b->current_ms = b->min_ms;
}

bool hb_cloud_wants_pause(bool app_power_on, const char *work_mode)
{
    return !app_power_on || (work_mode != NULL && strcmp(work_mode, "air_purifier") == 0);
}

hb_pause_action_t hb_power_pause_eval(bool want_pause, bool mining_paused, bool from_command, bool pool_idle,
                                      bool *user_paused, bool *we_paused)
{
    if (want_pause) {
        *we_paused = true;   /* also over the owner's pause: the release below checks user_paused */
        return mining_paused ? HB_PAUSE_KEEP : HB_PAUSE_SET;
    }
    if (from_command) {
        *user_paused = false;
    }
    if (!mining_paused || *user_paused) {
        *we_paused = false;
        return HB_PAUSE_KEEP;
    }
    if (from_command) {
        *we_paused = true;
    }
    if (!*we_paused || !pool_idle) {
        return HB_PAUSE_KEEP;
    }
    *we_paused = false;
    return HB_PAUSE_CLEAR;
}

bool hb_app_power_restore(bool app_power_on, const char *axeos_mode)
{
    return !app_power_on && (axeos_mode == NULL || strcmp(axeos_mode, "off") != 0);
}

const char *hb_app_fan_mode(const char *m)
{
    if (m != NULL) {
        if (strcmp(m, "off") == 0) return "off";
        if (strcmp(m, "silent") == 0) return "silent";
        if (strcmp(m, "turbo") == 0) return "turbo";
    }
    return "auto";
}

bool hb_ws_frame_is_heartbeat(const char *buf, size_t len)
{
    if (len == 0) return true;
    if (buf == NULL || len > HB_WS_HEARTBEAT_MAX_LEN) return false;
    for (size_t i = 0; i < len; i++) {
        if (buf[i] == '{') return false;
    }
    return true;
}

bool hb_ws_close_is_error(bool have_code, unsigned code)
{
    return !(have_code && code == 1000);
}
