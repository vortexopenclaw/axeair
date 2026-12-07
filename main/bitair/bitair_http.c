// /api/bitair/* for the Air page, Settings and Update (Bitair boards only).
//   GET  /api/bitair/history          24 h of CO2, TVOC, room temp/humidity and fan (2 min)
//   GET  /api/bitair/presets          overclock preset table and limits
//   GET  /api/bitair/power            input power estimate, limiter state and events
//   GET  /api/bitair/ota              app slots, update policy, trial state
//   GET  /api/bitair/heatbit          Heatbit app link endpoint settings and detection state
//   POST /api/bitair/heatbit/detect   find the endpoints in the stock Heatbit image on the unit again
//   POST /api/bitair/return-to-stock  {"confirm":"return-to-stock"}: boot the Heatbit firmware
//   POST /api/bitair/power-clear      clear a latched input power trip
//   POST /api/bitair/ota/github       {"tag":"v2.15.4-air.3","replaceStock":false}: install that release,
//                                     downloaded by the device (docs/updates.md)
//   GET  /api/bitair/ota/github       progress of that install
#include <string.h>
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"

#include "esp_http_server.h"
#include "esp_log.h"
#include "cJSON.h"

#include "http_server.h"
#include "bitair.h"
#include "bitair_ota.h"
#ifdef CONFIG_HEATBIT_CLOUD
#include "heatbit_cloud.h"
#endif

static const char *TAG = "bitair_http";
static int s_prebuffer_len = 1024;

static esp_err_t GET_bitair(httpd_req_t *req)
{
    if (is_network_allowed(req) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_401_UNAUTHORIZED, "Unauthorized");
    }
    if (set_cors_headers(req) != ESP_OK) {
        httpd_resp_send_500(req);
        return ESP_OK;
    }
    const char *prefix = "/api/bitair/";
    const char *what = req->uri + strlen(prefix);
    char name[16];
    size_t n = strcspn(what, "?");
    if (n == 0 || n >= sizeof(name)) {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
    }
    memcpy(name, what, n);
    name[n] = '\0';

    cJSON *root = bitair_api_get(name);
    if (root == NULL) {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t res = HTTP_send_json(req, root, &s_prebuffer_len);
    cJSON_Delete(root);
    return res;
}

static esp_err_t send_msg(httpd_req_t *req, const char *status, const char *msg)
{
    if (status != NULL) return HTTP_send_json_error(req, status, msg);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "message", msg);
    httpd_resp_set_type(req, "application/json");
    esp_err_t res = HTTP_send_json(req, o, &s_prebuffer_len);
    cJSON_Delete(o);
    return res;
}

static esp_err_t POST_bitair(httpd_req_t *req)
{
    if (is_network_allowed(req) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_401_UNAUTHORIZED, "Unauthorized");
    }
    if (set_cors_headers(req) != ESP_OK) {
        httpd_resp_send_500(req);
        return ESP_OK;
    }
    const char *what = req->uri + strlen("/api/bitair/");
    char body[128] = {0};
    if (req->content_len >= sizeof(body)) {
        return send_msg(req, "400 Bad Request", "Body too large");
    }
    // A stalled client must not hold the single httpd task: give up after
    // 20 receive timeouts in a row (like the OTA upload).
    int got = 0;
    int timeouts = 0;
    while (got < (int)req->content_len) {
        int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts >= 20) return ESP_FAIL;
            continue;
        }
        if (n <= 0) return ESP_FAIL;
        timeouts = 0;
        got += n;
    }
    cJSON *root = got > 0 ? cJSON_Parse(body) : NULL;

    esp_err_t res;
    if (strncmp(what, "return-to-stock", 15) == 0 && (what[15] == '\0' || what[15] == '?')) {
        const cJSON *c = root ? cJSON_GetObjectItem(root, "confirm") : NULL;
        if (!cJSON_IsString(c) || strcmp(c->valuestring, "return-to-stock") != 0) {
            res = send_msg(req, "400 Bad Request", "Confirmation missing: send {\"confirm\":\"return-to-stock\"}");
        } else {
            char msg[160];
            const char *label = NULL;
            if (bitair_ota_return_to_stock(&label, msg, sizeof(msg)) == ESP_OK) {
                res = send_msg(req, NULL, msg);
                cJSON_Delete(root);
                vTaskDelay(pdMS_TO_TICKS(1000));
                esp_restart();
                return res;
            }
            res = send_msg(req, "409 Conflict", msg);
        }
    } else if (strncmp(what, "ota/github", 10) == 0 && (what[10] == '\0' || what[10] == '?')) {
        const cJSON *tag = root ? cJSON_GetObjectItem(root, "tag") : NULL;
        const cJSON *ack = root ? cJSON_GetObjectItem(root, "replaceStock") : NULL;
        bool replace_stock = cJSON_IsTrue(ack) || (cJSON_IsNumber(ack) && ack->valuedouble == 1);
        if (!cJSON_IsString(tag)) {
            res = send_msg(req, "400 Bad Request", "Release tag missing: send {\"tag\":\"v<major>.<minor>.<patch>-air.<n>\"}");
        } else {
            char msg[200];
            const char *status = NULL;
            if (bitair_ota_github_start(tag->valuestring, replace_stock, &status, msg, sizeof(msg)) == ESP_OK) {
                res = send_msg(req, NULL, msg);
            } else {
                res = send_msg(req, status, msg);
            }
        }
#ifdef CONFIG_HEATBIT_CLOUD
    } else if (strncmp(what, "heatbit/detect", 14) == 0 && (what[14] == '\0' || what[14] == '?')) {
        if (heatbit_cloud_detect_request() == ESP_OK) {
            res = send_msg(req, NULL, "Looking for the Heatbit endpoints in the stock firmware on the unit");
        } else {
            res = send_msg(req, "409 Conflict", "The Heatbit app link isn't running on this unit");
        }
#endif
    } else if (strncmp(what, "power-clear", 11) == 0 && (what[11] == '\0' || what[11] == '?')) {
        res = send_msg(req, NULL, bitair_power_clear() ? "Power trip cleared" : "Nothing to clear");
    } else {
        res = httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
    }
    cJSON_Delete(root);
    return res;
}

esp_err_t bitair_register_http(httpd_handle_t server)
{
    httpd_uri_t uri = {
        .uri = "/api/bitair/*",
        .method = HTTP_GET,
        .handler = GET_bitair,
        .user_ctx = NULL,
    };
    esp_err_t err = httpd_register_uri_handler(server, &uri);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register GET /api/bitair/*: %s", esp_err_to_name(err));
        return err;
    }
    httpd_uri_t post = {
        .uri = "/api/bitair/*",
        .method = HTTP_POST,
        .handler = POST_bitair,
        .user_ctx = NULL,
    };
    err = httpd_register_uri_handler(server, &post);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register POST /api/bitair/*: %s", esp_err_to_name(err));
        return err;
    }
    bitair_ota_set_http_up();
    return ESP_OK;
}
