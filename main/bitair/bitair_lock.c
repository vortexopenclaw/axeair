// Boot-time chip lock check. The decision logic is in bitair_lock_logic.c
// (host tested). This file only reads the eFuses and the raw NVS partition.
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_efuse.h"
#include "esp_partition.h"
#include "esp_secure_boot.h"

#include "bitair_lock.h"

static const char *TAG = "bitair_lock";

static bitair_lock_in_t s_in = {.nvs_key_block = -1};
static bitair_lock_t s_lock = {.state = BITAIR_LOCK_UNLOCKED, .reason = "none"};
static bitair_nvs_probe_t s_probe;
static bool s_checked;
static bool s_probe_ok;

static void probe_nvs(void)
{
    const esp_partition_t *p =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, "nvs");
    uint8_t *page = malloc(BITAIR_NVS_PAGE_SIZE);
    bitair_nvs_probe_begin(&s_probe);
    if (p == NULL || page == NULL) {
        ESP_LOGW(TAG, "NVS probe skipped (%s)", p == NULL ? "no nvs partition" : "out of memory");
        free(page);
        bitair_nvs_probe_end(&s_probe);
        return;
    }
    s_probe_ok = true;
    for (size_t off = 0; off + BITAIR_NVS_PAGE_SIZE <= p->size; off += BITAIR_NVS_PAGE_SIZE) {
        // Read only. The NVS partition is never flash-encrypted, so this is the raw data.
        if (esp_partition_read(p, off, page, BITAIR_NVS_PAGE_SIZE) != ESP_OK) {
            s_probe_ok = false;
            break;
        }
        bitair_nvs_probe_page(&s_probe, page);
    }
    free(page);
    bitair_nvs_probe_end(&s_probe);
}

void bitair_lock_check_early(void)
{
    if (s_checked) return;
    s_checked = true;
    s_in.secure_boot = esp_secure_boot_enabled();
    s_in.flash_encryption = esp_efuse_is_flash_encryption_enabled();
    esp_efuse_block_t blk = EFUSE_BLK_MAX;
    s_in.nvs_key = esp_efuse_find_purpose(ESP_EFUSE_KEY_PURPOSE_HMAC_UP, &blk);
    s_in.nvs_key_block = s_in.nvs_key ? (int)(blk - EFUSE_BLK_KEY0) : -1;
    probe_nvs();
    s_in.nvs = s_probe.verdict;
    bitair_lock_eval(&s_in, &s_lock);
#ifdef CONFIG_NVS_ENCRYPTION
    // A build with NVS encryption reads encrypted NVS itself (not an AxeAir
    // configuration, but never block it).
    s_lock.block_nvs = false;
    if (s_lock.state == BITAIR_LOCK_NVS_ENCRYPTED) s_lock.state = BITAIR_LOCK_LOCKED;
#endif

    ESP_LOGI(TAG, "Chip lock: secure boot %s, flash encryption %s, NVS key %s, NVS %s (%d/%d entries readable)",
             s_in.secure_boot ? "ON" : "off", s_in.flash_encryption ? "ON" : "off",
             s_in.nvs_key ? "burned" : "none", bitair_nvs_verdict_name(s_in.nvs), s_probe.entries_good,
             s_probe.entries_written);
    if (s_lock.state != BITAIR_LOCK_UNLOCKED) {
        ESP_LOGE(TAG, "Chip is locked (%s): %s", s_lock.reason, bitair_lock_message(&s_lock));
    }
}

bool bitair_lock_blocks_nvs(void)
{
    return s_lock.block_nvs;
}

bool bitair_lock_blocks_mining(void)
{
    return s_lock.block_mining;
}

bool bitair_lock_blocks_ota(void)
{
    return s_lock.block_ota;
}

const bitair_lock_t *bitair_lock_get(void)
{
    return &s_lock;
}

void bitair_lock_halt(void)
{
    // NVS is never opened, so nothing on the chip changes. Wi-Fi needs NVS,
    // so the reason can only be shown on the USB serial console.
    while (1) {
        ESP_LOGE(TAG, "%s", bitair_lock_message(&s_lock));
        ESP_LOGE(TAG, "Secure boot %s, flash encryption %s, NVS key block %d, NVS %d of %d entries readable. "
                      "Halted without touching NVS.",
                 s_in.secure_boot ? "ON" : "off", s_in.flash_encryption ? "ON" : "off", s_in.nvs_key_block,
                 s_probe.entries_good, s_probe.entries_written);
        vTaskDelay(pdMS_TO_TICKS(60 * 1000));
    }
}

void bitair_lock_add_json(cJSON *root)
{
    cJSON_AddStringToObject(root, "chipLockState", bitair_lock_state_name(s_lock.state));
    cJSON_AddStringToObject(root, "chipLockReason", s_lock.reason);
    cJSON_AddStringToObject(root, "chipLockMessage", bitair_lock_message(&s_lock));
    cJSON_AddNumberToObject(root, "chipLocked", s_lock.state != BITAIR_LOCK_UNLOCKED ? 1 : 0);
    cJSON_AddNumberToObject(root, "chipSecureBoot", s_in.secure_boot ? 1 : 0);
    cJSON_AddNumberToObject(root, "chipFlashEncryption", s_in.flash_encryption ? 1 : 0);
    cJSON_AddNumberToObject(root, "chipNvsKey", s_in.nvs_key ? 1 : 0);
    cJSON_AddNumberToObject(root, "chipNvsKeyBlock", s_in.nvs_key_block);
    cJSON_AddStringToObject(root, "chipNvsState", s_probe_ok ? bitair_nvs_verdict_name(s_in.nvs) : "unknown");
    cJSON_AddNumberToObject(root, "chipLockBlocksMining", s_lock.block_mining ? 1 : 0);
    cJSON_AddNumberToObject(root, "chipLockBlocksUpdates", s_lock.block_ota ? 1 : 0);
}
