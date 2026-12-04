#ifndef BITAIR_LOCK_H_
#define BITAIR_LOCK_H_

// Boot-time chip lock check (Secure Boot, Flash Encryption, NVS encryption):
// esp_secure_boot_enabled(), esp_efuse_is_flash_encryption_enabled() (same
// check as esp_flash_encryption_enabled(), which IDF 6 deprecates) and the
// eFuse key purposes.
// See bitair_lock_logic.h and docs/chip-lock.md.

#include <stdbool.h>
#include "cJSON.h"
#include "bitair_lock_logic.h"

// Reads the eFuse lock state and probes the raw NVS partition without
// writing anything. Call before nvs_config_init(), on every board.
void bitair_lock_check_early(void);
// True when NVS must not be opened (it holds encrypted data that the plain
// NVS code would erase).
bool bitair_lock_blocks_nvs(void);
// Logs the reason every minute and never returns. The ASIC stays in reset.
void bitair_lock_halt(void);
// True on a locked unit: the ASIC and the Heatbit app link stay off.
bool bitair_lock_blocks_mining(void);
// True when AxeAir web updates must be refused (Secure Boot is on).
bool bitair_lock_blocks_ota(void);
const bitair_lock_t *bitair_lock_get(void);
// Adds chipLock* fields to /api/system/info.
void bitair_lock_add_json(cJSON *root);

#endif /* BITAIR_LOCK_H_ */
