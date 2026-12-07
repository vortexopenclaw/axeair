#include <string.h>
#include "esp_log.h"
#include "esp_http_server.h"
#include "cJSON.h"
#include "global_state.h"
#include "asic.h"
#include "http_server.h"
#include "bitair_logic.h"

static int system_asic_prebuffer_len = 256;

// static const char *TAG = "asic_settings";
static GlobalState *GLOBAL_STATE = NULL;

// Function declarations from http_server.c
extern esp_err_t is_network_allowed(httpd_req_t *req);
extern esp_err_t set_cors_headers(httpd_req_t *req);

// Initialize the ASIC API with the global state
void asic_api_init(GlobalState *global_state) {
    GLOBAL_STATE = global_state;
}

/* Handler for system asic endpoint */
esp_err_t GET_system_asic(httpd_req_t *req)
{
    if (is_network_allowed(req) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_401_UNAUTHORIZED, "Unauthorized");
    }

    httpd_resp_set_type(req, "application/json");

    // Set CORS headers
    if (set_cors_headers(req) != ESP_OK) {
        httpd_resp_send_500(req);
        return ESP_OK;
    }

    cJSON *root = cJSON_CreateObject();

    // Add ASIC model to the JSON object
    cJSON_AddStringToObject(root, "ASICModel", GLOBAL_STATE->DEVICE_CONFIG.family.asic.name);
    // Bitair: its own model name and Swarm colour. The family stays Gamma
    // inside the firmware (same chip, regulator and power path).
    bool is_bitair = GLOBAL_STATE->DEVICE_CONFIG.bitair;
    cJSON_AddStringToObject(root, "deviceModel", is_bitair ? "Bitair" : GLOBAL_STATE->DEVICE_CONFIG.family.name);
    cJSON_AddStringToObject(root, "swarmColor", is_bitair ? "teal" : GLOBAL_STATE->DEVICE_CONFIG.family.swarm_color);
    cJSON_AddNumberToObject(root, "asicCount", GLOBAL_STATE->DEVICE_CONFIG.family.asic_count);
    cJSON_AddNumberToObject(root, "hashDomains", GLOBAL_STATE->DEVICE_CONFIG.family.asic.hash_domains);

    // Bitair: own defaults and lists (bitair_logic.h). Other boards unchanged.
    const AsicConfig *asic = &GLOBAL_STATE->DEVICE_CONFIG.family.asic;
    bool bitair = GLOBAL_STATE->DEVICE_CONFIG.bitair;
    const uint16_t *freq_list = bitair ? BITAIR_FREQUENCY_OPTIONS : asic->frequency_options;
    const uint16_t *volt_list = bitair ? BITAIR_VOLTAGE_OPTIONS : asic->voltage_options;

    cJSON_AddNumberToObject(root, "defaultFrequency", bitair ? BITAIR_DEFAULT_FREQUENCY_MHZ : asic->default_frequency_mhz);

    // Create arrays for frequency and voltage options based on ASIC model
    cJSON *freqOptions = cJSON_CreateArray();
    size_t count = 0;
    while (freq_list[count] != 0) {
        cJSON_AddItemToArray(freqOptions, cJSON_CreateNumber(freq_list[count]));
        count++;
    }
    cJSON_AddItemToObject(root, "frequencyOptions", freqOptions);

    cJSON_AddNumberToObject(root, "defaultVoltage", bitair ? BITAIR_DEFAULT_VOLTAGE_MV : asic->default_voltage_mv);

    cJSON *voltageOptions = cJSON_CreateArray();
    count = 0;
    while (volt_list[count] != 0) {
        cJSON_AddItemToArray(voltageOptions, cJSON_CreateNumber(volt_list[count]));
        count++;
    }
    cJSON_AddItemToObject(root, "voltageOptions", voltageOptions);

    esp_err_t res = HTTP_send_json(req, root, &system_asic_prebuffer_len);

    cJSON_Delete(root);

    return res;
}
