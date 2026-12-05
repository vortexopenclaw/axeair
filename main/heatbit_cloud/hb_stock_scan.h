/*
 * Finds the Heatbit app link endpoints in a stock Heatbit firmware image.
 *
 * A static string search, ported from tools/extract_heatbit_endpoints.py so
 * the firmware can set up the app link from the stock copy every unit keeps
 * in flash (factory, sometimes a newer copy in an OTA slot). Pure logic, no
 * ESP-IDF: the caller streams the image in chunks (heatbit_cloud.c reads it
 * from flash) and the host tests feed synthetic images.
 *
 * Semantics follow the Python tool: printable runs of 4 or more bytes are
 * the candidate strings, and where several match, the smallest in byte order
 * wins (the tool walks sorted() strings). Firmware update addresses are
 * skipped, and every value is checked with hb_endpoint_value_valid(), which
 * also refuses firmware-update hosts and paths. Values are never logged.
 */
#ifndef HB_STOCK_SCAN_H_
#define HB_STOCK_SCAN_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HB_SCAN_RUN_MAX  255   /* longer printable runs can't be a setting and are dropped */
#define HB_SCAN_STR_MAX  160   /* longest candidate kept, NUL included */
#define HB_SCAN_WSS_MAX  8     /* wss:// candidates kept (smallest first) */
#define HB_SCAN_NPORTS   6

/* Same sizes as the settings (nvs_config.c max lengths + 1). */
typedef struct {
    char api_url[128];
    char metrics_path[96];
    char pool_config_path[96];
    char ws_url[160];
    char mqtt_host[96];
    uint16_t mqtt_port;
    char telemetry_topic[96];
    char commands_topic[96];
} hb_scan_result_t;

typedef struct {
    /* tokenizer */
    char run[HB_SCAN_RUN_MAX + 1];
    size_t run_len;
    bool run_overflow;
    uint8_t tail[3];
    size_t tail_len;
    uint32_t port_count[HB_SCAN_NPORTS];
    uint32_t ota_skipped;
    /* smallest candidate per category */
    char upd_url[HB_SCAN_STR_MAX];   /* https URL, path has update-info */
    char cfg_url[HB_SCAN_STR_MAX];   /* https URL, path has config-info */
    char wss[HB_SCAN_WSS_MAX][HB_SCAN_STR_MAX];
    int n_wss;
    char dom_api[HB_SCAN_STR_MAX];   /* api.* domain */
    char dom_any[HB_SCAN_STR_MAX];   /* any non-generic domain */
    char path_upd[HB_SCAN_STR_MAX];
    char path_cfg[HB_SCAN_STR_MAX];
    char ws_port_path[HB_SCAN_STR_MAX];   /* ":port/path" */
    char ip[HB_SCAN_STR_MAX];        /* public IPv4 */
    char mq_dom[HB_SCAN_STR_MAX];    /* mqtt.* or broker.* domain */
    char topic_cmd[HB_SCAN_STR_MAX];
    char topic_tel[HB_SCAN_STR_MAX];
} hb_scan_t;

void hb_scan_init(hb_scan_t *s);
/* Feeds the next chunk of the image. Chunks may split strings anywhere. */
void hb_scan_feed(hb_scan_t *s, const uint8_t *buf, size_t len);
/* Ends the input and fills *r with the values found. Each value is checked
 * with hb_endpoint_value_valid() and cleared when it fails. Returns the
 * number of fields set (0-8, the port counts as one). */
int hb_scan_finish(hb_scan_t *s, hb_scan_result_t *r);

/* Fields set in *r (0-8). */
int hb_scan_count(const hb_scan_result_t *r);
/* The four REST/WebSocket fields are set and valid. */
bool hb_scan_rest_complete(const hb_scan_result_t *r);
/* MQTT host, port and both topics are set and valid. */
bool hb_scan_mqtt_complete(const hb_scan_result_t *r);

/* Compares dotted numeric versions ("0.0.38" > "0.0.30", "0.0.100" >
 * "0.0.99"). Non-digit parts count as 0, like the Python tool. */
int hb_scan_version_cmp(const char *a, const char *b);

/* Picks the best of several scanned stock images: the most fields, then
 * the newest version. -1 when n is 0 or no image has any field. */
typedef struct {
    int fields;
    const char *version;
} hb_scan_rank_t;
int hb_scan_pick(const hb_scan_rank_t *c, int n);

/* States of the endpoint search, reported as heatbitDetectState in
 * GET /api/bitair/heatbit. The Settings page matches on these words, and
 * heatbit_cloud.c keeps the current one in a buffer of HB_DETECT_STATE_MAX
 * bytes (NUL included), so every name must fit. */
#define HB_DETECT_STATE_MAX 32
typedef enum {
    HB_DETECT_NOT_RUN = 0,
    HB_DETECT_RUNNING,
    HB_DETECT_SAVED,
    HB_DETECT_KEPT,
    HB_DETECT_NOT_FOUND,
    HB_DETECT_NO_STOCK,
    HB_DETECT_SCANNED_BEFORE,
    HB_DETECT_NOT_NEEDED,
    HB_DETECT_UPDATE_RUNNING,
    HB_DETECT_FAILED_MEMORY,
    HB_DETECT_FAILED_READ,
    HB_DETECT_STATE_COUNT
} hb_detect_state_t;
const char *hb_detect_state_name(hb_detect_state_t s);

#ifdef __cplusplus
}
#endif

#endif /* HB_STOCK_SCAN_H_ */
