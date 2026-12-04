// GET /api/bitair/* for the Air page and Settings (Bitair boards only).
//   /api/bitair/history  24 h of CO2, TVOC, room temp/humidity and fan (2 min)
//   /api/bitair/presets  overclock preset table and step-down limits
//   /api/bitair/heatbit  Heatbit app link endpoint settings
#include <string.h>

#include "esp_http_server.h"
#include "esp_log.h"
#include "cJSON.h"

#include "http_server.h"
#include "bitair.h"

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
        ESP_LOGE(TAG, "Failed to register /api/bitair/*: %s", esp_err_to_name(err));
    }
    return err;
}
