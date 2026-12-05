/*
 * Heatbit app link for this firmware on Bitair hardware. GPL-3.0, see LICENSE and
 * README.md in this directory (includes code derived from the Bitair firmware,
 * Copyright (C) 2025-2026 Heatbit Inc.).
 *
 * Compiled with CONFIG_HEATBIT_CLOUD, started on Bitair boards only, and idle
 * (no network traffic) until the owner turns on heatbitLink. The backend
 * endpoints are runtime settings that the firmware finds in the stock Heatbit
 * image on the unit (hb_stock_scan.h), or that the owner enters. There is no
 * Heatbit OTA client.
 */
#ifndef HEATBIT_CLOUD_H_
#define HEATBIT_CLOUD_H_

#include <stdbool.h>

#include "esp_err.h"
#include "cJSON.h"

typedef struct GlobalState GlobalState;

esp_err_t heatbit_cloud_start(GlobalState *GLOBAL_STATE);

/* True while the app link is on and the app wants mining paused (unit off
 * in the app, or the air_purifier work mode). The purifier Off logic keeps
 * its pause in place then instead of resuming. */
bool heatbit_cloud_holds_pause(void);

/* Adds the heatbit* settings and link status to /api/system/info. */
void heatbit_cloud_add_json(cJSON *root);

/* Validation for the heatbitReportedVersion setting: empty, or up to 31 of
 * [0-9A-Za-z._+-]. */
bool heatbit_cloud_reported_version_valid(const char *version);

/* PATCH /api/system validation for the heatbit* settings: endpoint formats,
 * the OTA block, and heatbitLink only once the endpoints are complete. */
bool heatbit_cloud_validate_patch(const cJSON *root);

/* Endpoint settings for GET /api/bitair/heatbit (not in /api/system/info). */
void heatbit_cloud_add_endpoints_json(cJSON *root);

/* POST /api/bitair/heatbit/detect: finds the endpoints in the stock Heatbit
 * image on the unit again and saves them, replacing the current values. Runs
 * in the app link task. ESP_ERR_INVALID_STATE when the link task isn't
 * running (not a Bitair, or the chip is locked). */
esp_err_t heatbit_cloud_detect_request(void);

#endif /* HEATBIT_CLOUD_H_ */
