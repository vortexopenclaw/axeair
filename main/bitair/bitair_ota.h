#ifndef BITAIR_OTA_H_
#define BITAIR_OTA_H_

// Firmware updates on Bitair boards (docs/updates.md):
//  - POST /api/system/OTA: only images of this firmware, written to the
//    inactive OTA slot under the stock-copy policy of bitair_ota_logic.h;
//    Heatbit images only with ?returnToStock=1.
//  - software trial after an update (the Heatbit bootloader has no rollback)
//  - return to the Heatbit firmware

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "esp_http_server.h"
#include "cJSON.h"

typedef struct GlobalState GlobalState;

// First thing in app_main, before NVS: the RTC-memory early-boot guard of an
// update trial. May switch back to the previous slot and restart.
void bitair_ota_early_boot_guard(void);

// POST /api/system/boot on Bitair: only a verified Heatbit stock image, a
// verified build of this firmware, or the running slot. *msg explains a refusal.
#include "esp_partition.h"
bool bitair_ota_boot_allowed(const esp_partition_t *p, char *msg, size_t msg_len);

// Early in app_main, right after NVS init: trial bookkeeping for this boot.
// May switch back to the previous slot and restart (crash loop).
void bitair_ota_boot_check(void);

// Bitair task, once per second: commits or rolls back a running trial.
void bitair_ota_trial_poll(void);

// The web server is up (healthy criterion of the trial).
void bitair_ota_set_http_up(void);

// Inspects the app slots (image verification included, about 1-2 s) and
// refreshes the cached summary used by bitair_ota_add_json.
void bitair_ota_refresh_slots(void);

// /api/system/info fields (cached, cheap).
void bitair_ota_add_json(cJSON *root);

// GET /api/bitair/ota: fresh slot inspection, policy, trial.
cJSON *bitair_ota_status_json(void);

// POST /api/system/OTA on Bitair boards.
esp_err_t bitair_ota_upload(httpd_req_t *req, GlobalState *gs);

// Selects the stock slot to boot next. On success *label is the slot.
esp_err_t bitair_ota_return_to_stock(const char **label, char *msg, size_t msg_len);

// Project name and update repository fields, all boards.
void bitair_add_build_json(cJSON *root);

#endif /* BITAIR_OTA_H_ */
