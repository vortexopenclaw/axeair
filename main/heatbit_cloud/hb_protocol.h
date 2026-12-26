/*
 * Heatbit app link: protocol logic (no networking, no ESP-IDF dependency).
 *
 * Portions are derived from the Bitair firmware published by Heatbit Inc.
 * (https://github.com/heatbitinc/bitair-firmware, commit 14ec84b,
 * components/heatbit, components/backend_auth, components/device_identity),
 * Copyright (C) 2025-2026 Heatbit Inc., licensed under the GNU General Public
 * License version 3. Modified in 2026 for AxeOS (ESP-Miner) on the Bitair:
 * split into host-testable functions, crypto behind hb_crypto_* hooks, and the
 * no-certificate (HTTP Basic) path that the stock v0.0.38 firmware uses.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 3. It is
 * distributed WITHOUT ANY WARRANTY. See the LICENSE file.
 *
 * Backend hosts and paths are NOT in this source. They are runtime settings,
 * found in the stock Heatbit image on the unit (hb_stock_scan.h) or entered
 * by the owner, see README.md.
 */
#ifndef HB_PROTOCOL_H_
#define HB_PROTOCOL_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HB_UUID_LEN       36   /* device_identity: DEVICE_UUID4_STR_LEN - 1 */
#define HB_WORKER_ID_LEN  14   /* device_identity: WORKER_ID_STR_LEN - 1 */
#define HB_MODEL_BACKEND  "bitair"   /* app_config.h HEATBIT_DEVICE_MODEL_BACKEND */

/* Status codes (0 = OK). */
#define HB_OK            0
#define HB_ERR_ARG      -1
#define HB_ERR_SIZE     -2
#define HB_ERR_CRYPTO   -3
#define HB_ERR_NOMEM    -4
#define HB_ERR_FORMAT   -5

/* ------------------------------------------------------------------------
 * Crypto hooks, implemented per platform (PSA on the ESP32, OpenSSL in the
 * host tests). Return 0 on success.
 * ------------------------------------------------------------------------ */
/* AES-128-CBC, no padding; len is a multiple of 16; out may equal in. */
int hb_crypto_aes128_cbc_encrypt(const uint8_t key[16], const uint8_t iv[16],
                                 const uint8_t *in, size_t len, uint8_t *out);
int hb_crypto_hmac_sha256(const uint8_t *key, size_t key_len,
                          const uint8_t *msg, size_t msg_len, uint8_t out[32]);

/* ------------------------------------------------------------------------
 * Identity (NVS "device"/"uuid", "device"/"worker_id", written by Heatbit).
 * ------------------------------------------------------------------------ */
typedef struct {
    char uuid[HB_UUID_LEN + 1];
    char worker_id[HB_WORKER_ID_LEN + 1];
} hb_identity_t;

/* Lower-case hex with dashes at 8/13/18/23 (device_id.c is_hex_string). */
bool hb_uuid_valid(const char *uuid);
/* 14 lower-case hex characters. */
bool hb_worker_id_valid(const char *worker_id);

/* ------------------------------------------------------------------------
 * WebSocket "Auth" header: a Fernet token (backend_auth.c encrypt_auth_token).
 *   key        = the 32 lower-case hex characters of the UUID (ASCII bytes)
 *   signing    = key[0..15]   (HMAC-SHA256)
 *   encryption = key[16..31]  (AES-128-CBC)
 *   plaintext  = worker_id, PKCS#7 padded
 *   timestamp  = seconds since boot (esp_timer), NOT wall clock: both the
 *                published client and stock v0.0.38 do this
 *   token      = base64url(0x80 | ts_be64 | iv16 | ciphertext | hmac32), padded
 * ------------------------------------------------------------------------ */
int hb_fernet_token(const char *uuid, const char *worker_id, uint64_t ts,
                    const uint8_t iv[16], char *out, size_t out_size);

/* "Auth: <token>\r\nMiner: <uuid>\r\nModel: bitair\r\n" (build_ws_headers). */
int hb_ws_headers(const hb_identity_t *id, uint64_t ts, const uint8_t iv[16],
                  char *out, size_t out_size);

/* Standard base64 (with padding) then '+'->'-', '/'->'_' (Fernet urlsafe). */
int hb_base64url(const uint8_t *in, size_t len, char *out, size_t out_size);

/* ------------------------------------------------------------------------
 * WebSocket status messages (ws_backend_service_publish_status).
 * voc is the raw TPM300A TVOC word (ug/m3); the message carries voc/1000.
 * ------------------------------------------------------------------------ */
const char *hb_air_quality_level(int tvoc_raw, int co2_ppm);
void hb_air_quality_color(const char *level, uint8_t rgb[3]);

char *hb_build_ws_air_msg(const char *miner_id, float voc_raw, float co2, float gas);
char *hb_build_ws_miner_msg(const char *miner_id, float consumption_w, uint32_t mhs_5s);
char *hb_build_ws_power_msg(const char *miner_id, const char *work_mode,
                            const char *fan_mode, bool power_pin);

/* Hashrate in GH/s to the backend's mhs_5s (MH/s, rounded, saturating). */
uint32_t hb_mhs_from_ghs(float ghs);

/* ------------------------------------------------------------------------
 * Commands (ws_backend_service handle_backend_message).
 * One JSON object per text frame, e.g. {"fan_mode":"turbo","task_uuid":"..."}.
 * ------------------------------------------------------------------------ */
typedef enum {
    HB_CMD_ABSENT = 0,  /* the message does not carry this command */
    HB_CMD_APPLIED,
    HB_CMD_FAILED,
} hb_cmd_result_t;

typedef struct {
    /* work_mode: "heater" | "air_purifier" */
    bool has_work_mode;
    bool work_mode_valid_type;      /* string */
    char work_mode[24];
    /* fan_mode: "off" | "silent" | "auto" | "turbo" */
    bool has_fan_mode;
    bool fan_mode_valid_type;
    char fan_mode[24];
    /* monitor_logging_enabled: bool */
    bool has_monitor_logging;
    bool monitor_logging_valid_type;
    bool monitor_logging;
    char task_uuid[64];
} hb_command_t;

/* Parses one frame. Returns the cJSON root (caller deletes) or NULL if the
 * frame is not a JSON object. */
cJSON *hb_command_parse(const char *json, size_t len, hb_command_t *cmd);

/* Validation exactly as the published handlers, before anything is applied.
 * Returns HB_CMD_ABSENT, HB_CMD_APPLIED (= valid, go ahead) or HB_CMD_FAILED
 * with *error set to the stock error string. */
hb_cmd_result_t hb_command_check_work_mode(const hb_command_t *c, const char **error);
hb_cmd_result_t hb_command_check_fan_mode(const hb_command_t *c, const char **error);
hb_cmd_result_t hb_command_check_monitor_logging(const hb_command_t *c, const char **error);

/* Aggregates the three results like handle_backend_message: success only if
 * at least one command was present and none failed; "unsupported command"
 * when nothing was present. *error is the last failure's message. */
void hb_command_aggregate(const hb_cmd_result_t results[3], const char *last_error,
                          bool *success, const char **error);

/* Ack = copy of the command with "success", "error" (only on failure) and
 * "miner_id" replaced (send_backend_command_ack). Caller frees with free(). */
char *hb_build_ack(const cJSON *message, bool success, const char *error, const char *miner_id);

/* ------------------------------------------------------------------------
 * Pool settings from the app (pool_config.c, unchanged validation rules).
 * Response: {"body":{"url":"stratum+tcp://h:p","worker":..,"password":..,
 *            "psu_power_limit":N}}
 * ------------------------------------------------------------------------ */
#define HB_POOL_HOST_MAX 128
#define HB_POOL_WORKER_MAX 128
#define HB_POOL_PASSWORD_MAX 64

typedef struct {
    bool has_pool;     /* host, port and tls are set */
    char host[HB_POOL_HOST_MAX];
    uint16_t port;
    uint16_t tls;      /* 0 = plain TCP, 1 = TLS with the bundled CA store */
    bool has_worker;
    char worker[HB_POOL_WORKER_MAX];
    bool has_password;
    char password[HB_POOL_PASSWORD_MAX];
    bool has_power_limit;
    uint16_t power_limit_w;
} hb_pool_config_t;

/* HB_OK, or HB_ERR_FORMAT if the JSON or "body" is malformed. Invalid fields
 * are left unset; the others are still returned. */
int hb_pool_config_parse(const char *response_json, hb_pool_config_t *out);

/* Backend error code in a JSON reply ({"code": 40502, ...}), or 0. */
int hb_response_code(const char *response_json);

/* ------------------------------------------------------------------------
 * Metrics (update-info) payload (metrics_service build_metrics_payload) and
 * the "security" block (security_info_add_to_json).
 * ------------------------------------------------------------------------ */
typedef struct {
    bool cert_enrolled;          /* device_cert: false on this unit (empty dev_cert) */
    bool secure_boot;
    bool flash_encryption;
    int key_purpose[6];
    bool sb_key_revoked[3];
    bool dis_pad_jtag;
    bool dis_usb_jtag;
    bool dis_download_mode;
    bool security_download;
    int app_secure_version;
    char running_partition[17];
    bool bootloader_desc_ok;
    int bootloader_version;
    char bootloader_idf[32];
    int bootloader_secure_version;
} hb_security_info_t;

void hb_security_add_to_json(cJSON *root, const hb_security_info_t *sec);

typedef struct {
    const char *miner_id;
    const char *ssid;
    uint32_t mhs_5s;
    const char *fan_mode;
    const char *work_mode;
    bool power_pin;
    const char *firmware_version;
    float voc;                   /* raw TVOC word, as stock (no /1000 here) */
    float gas;                   /* CH2O mg/m3 (TPM300A word 2 / 1000) */
    float co2;
    float miner_consumption;     /* W, sent as an integer like stock */
    bool temp_sensor_fault;
    const hb_security_info_t *security;  /* NULL = omit the block */
} hb_metrics_t;

/* Caller frees with free(). */
char *hb_build_metrics(const hb_metrics_t *m);

/* ------------------------------------------------------------------------
 * MQTT telemetry (mqtt_service build_state_payload, v0.0.38 field set).
 * ------------------------------------------------------------------------ */
typedef struct {
    uint64_t uptime_s;
    bool power_pin;
    const char *work_mode;
    const char *fan_mode;
    float pwm_in;
    float pwm_fan;
    int rssi;
    bool mining;
    uint64_t mining_uptime_s;
    uint32_t mhs_5s;
    float asic_efficiency;       /* J/TH */
    float asic_frequency;
    float vcore_mv;
    float iout_ma;
    float power_total_w;
    float temp_chip;
    float temp_vr;
    uint64_t shares_submitted;
    uint64_t shares_accepted;
    uint64_t shares_rejected;
    uint64_t last_share_submitted_s;
    uint64_t last_share_accepted_s;
    bool stratum_connected;
    double pool_difficulty;
    int64_t timestamp;           /* wall clock, 0 before SNTP */
    const char *app_version;
    bool websocket_connected;
    const char *wifi_ssid;
    const char *local_ip;
    float sensor_temp;
    float sensor_humidity;
    bool air_sensor_available;
    float air_sensor_tvoc;       /* raw TVOC word */
    float air_sensor_co2;
} hb_telemetry_t;

/* Caller frees with free(). */
char *hb_build_telemetry(const hb_telemetry_t *t);

/* "prefix/%s/suffix"-style template with one "%s" -> device id
 * (mqtt_service format_topic). false if no "%s" or it does not fit. */
bool hb_format_topic(char *out, size_t out_size, const char *tmpl, const char *device_id);

/* ------------------------------------------------------------------------
 * Network allowlist and OTA block.
 * The endpoints are runtime settings (NVS, PATCH /api/system), empty by
 * default. Only the exact configured URLs are allowed: api_url +
 * metrics_path and api_url + pool_config_path (https), ws_url (wss) and the
 * MQTT broker host. Anything that looks like a firmware download or version
 * check is refused even if configured, and so is any fw.* host.
 * ------------------------------------------------------------------------ */
typedef struct {
    const char *api_url;          /* "https://host[:port]", no path */
    const char *metrics_path;     /* "/path" */
    const char *pool_config_path; /* "/path" */
    const char *ws_url;           /* "wss://host[:port]/path" */
    const char *mqtt_host;        /* host name or IPv4 address */
    uint16_t mqtt_port;
    const char *telemetry_topic;  /* template with exactly one %s (device UUID) */
    const char *commands_topic;
} hb_endpoints_t;

typedef enum {
    HB_FIELD_API_URL = 0,
    HB_FIELD_METRICS_PATH,
    HB_FIELD_POOL_CONFIG_PATH,
    HB_FIELD_WS_URL,
    HB_FIELD_MQTT_HOST,
    HB_FIELD_TOPIC,
} hb_endpoint_field_t;

/* REST, WebSocket and the pool config are all set and valid. */
bool hb_endpoints_configured(const hb_endpoints_t *e);
/* MQTT host, port and both topic templates are set and valid. */
bool hb_mqtt_configured(const hb_endpoints_t *e);
/* Validates one setting value. Empty is valid (= unset). */
bool hb_endpoint_value_valid(hb_endpoint_field_t field, const char *value);
bool hb_url_allowed(const hb_endpoints_t *e, const char *url);
bool hb_mqtt_host_allowed(const hb_endpoints_t *e, const char *host);
/* True if a path or URL looks like a firmware update endpoint. */
bool hb_url_is_ota_like(const char *url);

/* Who may change the endpoint settings over the API. Any LAN client can
 * PATCH /api/system, and the endpoints receive the device identity, so a
 * change is only accepted in the first HB_ENDPOINT_EDIT_WINDOW_US after a
 * power-on reset (unplug the unit and plug it back in). A software restart or
 * a crash doesn't open the window. Clearing a value (empty) and resending the
 * current value are always fine. Values the firmware finds in the stock
 * Heatbit image on the unit (hb_stock_scan.h) don't come from the network, so
 * they're saved without this check. */
#define HB_ENDPOINT_EDIT_WINDOW_US (10LL * 60 * 1000 * 1000)
typedef enum {
    HB_EP_CHANGE_OK = 0,
    HB_EP_CHANGE_NEEDS_POWER_ON, /* outside the window after a power-on reset */
} hb_ep_change_t;
hb_ep_change_t hb_endpoint_change_allowed(bool power_on_boot, int64_t uptime_us, const char *current,
                                          const char *requested);
/* Seconds left in the edit window, 0 when closed. */
int hb_endpoint_edit_window_left_s(bool power_on_boot, int64_t uptime_us);

/* Splits "scheme://host[:port][/path]". Port defaults to 443. path gets "/"
 * when the URL has none. Returns false on anything malformed. */
bool hb_url_split(const char *url, const char *scheme, char *host, size_t host_size, uint16_t *port,
                  char *path, size_t path_size);

/* ------------------------------------------------------------------------
 * Reconnect backoff (backoff.c): doubles from min to max, +/-20 % jitter.
 * ------------------------------------------------------------------------ */
typedef struct {
    uint32_t min_ms;
    uint32_t max_ms;
    uint32_t current_ms;
} hb_backoff_t;

#define HB_BACKOFF_INIT(min, max) {.min_ms = (min), .max_ms = (max), .current_ms = (min)}

uint32_t hb_backoff_next_ms(hb_backoff_t *b, uint32_t random_value);
void hb_backoff_reset(hb_backoff_t *b);

/* ------------------------------------------------------------------------
 * Fan mode mapping between AxeOS (purifierFanMode) and the app.
 * ------------------------------------------------------------------------ */
/* AxeOS mode -> app fan_mode: off/silent/auto/turbo as is, manual/autotemp
 * -> "auto", anything else -> "auto". */
const char *hb_app_fan_mode(const char *axeos_mode);

/* ------------------------------------------------------------------------
 * App power flag and the mining pause (heatbit_cloud.c apply_power_state).
 * ------------------------------------------------------------------------ */
/* The app wants mining paused while it has the unit off or in air_purifier. */
bool hb_cloud_wants_pause(bool app_power_on, const char *work_mode);

typedef enum {
    HB_PAUSE_KEEP = 0,
    HB_PAUSE_SET,     /* set SYSTEM_MODULE.mining_paused */
    HB_PAUSE_CLEAR,   /* clear it */
} hb_pause_action_t;

/* *user_paused: the owner paused mining (POST /api/system/pause). Only an app
 * command that turns mining on (from_command) clears it here, and the link
 * never releases that pause. *we_paused: the link wants the pause too, whoever
 * set it. The purifier Off state lets go of its own pause then, so the link
 * must release it. Nothing is released during a pool switch (pool_idle false):
 * the caller evaluates again when the switch ends. */
hb_pause_action_t hb_power_pause_eval(bool want_pause, bool mining_paused, bool from_command, bool pool_idle,
                                      bool *user_paused, bool *we_paused);

/* The app's Off always sets the AxeOS fan mode to off too. When the local
 * fan mode is anything else (AxeOS, the purifier buttons, or a restart after
 * a change), the unit was turned back on locally: the app power flag must
 * return to on, or cloud_wants_pause() would keep mining paused. NULL means
 * the default mode (auto). */
bool hb_app_power_restore(bool app_power_on, const char *axeos_mode);

/* ------------------------------------------------------------------------
 * WebSocket frames that aren't errors.
 * ------------------------------------------------------------------------ */
/* The backend sends very short text frames (3 bytes seen) that aren't JSON
 * between messages: a heartbeat. They carry no command and are only logged at
 * debug level. Anything longer, or starting with '{', is a real message. */
#define HB_WS_HEARTBEAT_MAX_LEN 4
bool hb_ws_frame_is_heartbeat(const char *buf, size_t len);

/* Close code 1000 is a normal close (the server ends the session, the link
 * reconnects). Not an error to show. */
bool hb_ws_close_is_error(bool have_code, unsigned code);

#ifdef __cplusplus
}
#endif

#endif /* HB_PROTOCOL_H_ */
