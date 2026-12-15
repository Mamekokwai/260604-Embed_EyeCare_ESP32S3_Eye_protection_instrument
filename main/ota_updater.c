/**
 * @brief  TF 卡本地 OTA 升级与回滚确认实现
 */

#include "ota_updater.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_flash_encrypt.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "sd_card.h"

#define TAG "ota"
#define OTA_CHUNK_SIZE 4096
#define OTA_DEFAULT_FILE "firmware.bin"

static const char *ota_state_name(esp_ota_img_states_t state)
{
    switch (state)
    {
    case ESP_OTA_IMG_NEW:            return "new";
    case ESP_OTA_IMG_PENDING_VERIFY: return "pending";
    case ESP_OTA_IMG_VALID:          return "valid";
    case ESP_OTA_IMG_INVALID:        return "invalid";
    case ESP_OTA_IMG_ABORTED:        return "aborted";
    default:                         return "undefined";
    }
}

void ota_updater_confirm_boot(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_app_desc_t *desc = esp_app_get_description();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;

    if (running && esp_ota_get_state_partition(running, &state) == ESP_OK &&
        state == ESP_OTA_IMG_PENDING_VERIFY)
    {
        esp_err_t ret = esp_ota_mark_app_valid_cancel_rollback();
        if (ret == ESP_OK)
        {
            ESP_LOGI(TAG, "Confirmed OTA image on %s (ver=%s), rollback canceled",
                     running->label, desc ? desc->version : "unknown");
        }
        else
        {
            ESP_LOGE(TAG, "Failed to confirm OTA image on %s: %s",
                     running->label, esp_err_to_name(ret));
        }
    }
    else
    {
        ESP_LOGI(TAG, "Running slot=%s ver=%s flash_enc=%d",
                 running ? running->label : "unknown",
                 desc ? desc->version : "unknown",
                 esp_flash_encryption_enabled() ? 1 : 0);
    }
}

void ota_updater_format_info(char *buf, size_t buf_size)
{
    if (!buf || buf_size == 0)
        return;

    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    const esp_app_desc_t *desc = esp_app_get_description();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (running)
        esp_ota_get_state_partition(running, &state);

    snprintf(buf, buf_size,
             "OTAINFO slot=%s next=%s ver=%s enc=%d mode=%s state=%s",
             running ? running->label : "none",
             next ? next->label : "none",
             desc ? desc->version : "unknown",
             esp_flash_encryption_enabled() ? 1 : 0,
             esp_get_flash_encryption_mode() == ESP_FLASH_ENC_MODE_RELEASE
                 ? "release"
                 : (esp_get_flash_encryption_mode() == ESP_FLASH_ENC_MODE_DEVELOPMENT
                        ? "dev"
                        : "disabled"),
             ota_state_name(state));
}

esp_err_t ota_updater_from_sd(const char *rel_path,
                              char *target_label, size_t target_size,
                              size_t *bytes_written,
                              char *err_msg, size_t err_msg_size)
{
    if (bytes_written)
        *bytes_written = 0;
    if (err_msg && err_msg_size > 0)
        err_msg[0] = '\0';

    if (!sd_card_is_mounted() || sd_card_probe() != ESP_OK)
    {
        if (err_msg)
            snprintf(err_msg, err_msg_size, "sd_not_mounted");
        return ESP_ERR_INVALID_STATE;
    }

    const esp_partition_t *update_part = esp_ota_get_next_update_partition(NULL);
    if (!update_part)
    {
        if (err_msg)
            snprintf(err_msg, err_msg_size, "no_ota_slot");
        return ESP_ERR_NOT_FOUND;
    }

    const char *name = (rel_path && rel_path[0]) ? rel_path : OTA_DEFAULT_FILE;
    while (*name == '/')
        name++;

    char full_path[256];
    int path_len = snprintf(full_path, sizeof(full_path), "%s/%s",
                            SD_CARD_MOUNT_POINT, name);
    if (path_len < 0 || (size_t)path_len >= sizeof(full_path))
    {
        if (err_msg)
            snprintf(err_msg, err_msg_size, "path_too_long");
        return ESP_ERR_INVALID_ARG;
    }

    struct stat st;
    if (stat(full_path, &st) != 0 || st.st_size <= (off_t)sizeof(esp_image_header_t))
    {
        if (err_msg)
            snprintf(err_msg, err_msg_size, "file_not_found");
        return ESP_ERR_NOT_FOUND;
    }
    if ((size_t)st.st_size > update_part->size)
    {
        if (err_msg)
            snprintf(err_msg, err_msg_size, "image_too_large");
        return ESP_ERR_INVALID_SIZE;
    }

    FILE *fp = fopen(full_path, "rb");
    if (!fp)
    {
        if (err_msg)
            snprintf(err_msg, err_msg_size, "open_failed");
        return ESP_FAIL;
    }

    uint8_t *chunk = heap_caps_malloc(OTA_CHUNK_SIZE, MALLOC_CAP_DEFAULT);
    if (!chunk)
    {
        fclose(fp);
        if (err_msg)
            snprintf(err_msg, err_msg_size, "no_mem");
        return ESP_ERR_NO_MEM;
    }

    /* 先校验首字节魔数 0xE9，避免误把普通文件写入 OTA 分区。 */
    size_t first_read = fread(chunk, 1, OTA_CHUNK_SIZE, fp);
    if (first_read < sizeof(esp_image_header_t) || chunk[0] != ESP_IMAGE_HEADER_MAGIC)
    {
        free(chunk);
        fclose(fp);
        if (err_msg)
            snprintf(err_msg, err_msg_size, "invalid_image_magic");
        return ESP_ERR_INVALID_ARG;
    }

    ESP_LOGI(TAG, "Starting OTA from %s (%ld bytes) -> %s (0x%lx, %lu bytes)",
             full_path, (long)st.st_size, update_part->label,
             (unsigned long)update_part->address, (unsigned long)update_part->size);

    esp_ota_handle_t handle = 0;
    esp_err_t ret = esp_ota_begin(update_part, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    if (ret != ESP_OK)
    {
        free(chunk);
        fclose(fp);
        if (err_msg)
            snprintf(err_msg, err_msg_size, "ota_begin_%s", esp_err_to_name(ret));
        return ret;
    }

    size_t total = 0;
    size_t n = first_read;
    while (n > 0)
    {
        ret = esp_ota_write(handle, chunk, n);
        if (ret != ESP_OK)
        {
            esp_ota_abort(handle);
            free(chunk);
            fclose(fp);
            if (err_msg)
                snprintf(err_msg, err_msg_size, "ota_write_%s", esp_err_to_name(ret));
            return ret;
        }
        total += n;
        if ((total % (128 * 1024)) < OTA_CHUNK_SIZE)
        {
            ESP_LOGI(TAG, "OTA progress: %u / %ld bytes",
                     (unsigned)total, (long)st.st_size);
        }
        n = fread(chunk, 1, OTA_CHUNK_SIZE, fp);
    }

    bool read_err = ferror(fp) != 0;
    free(chunk);
    fclose(fp);
    if (read_err)
    {
        esp_ota_abort(handle);
        if (err_msg)
            snprintf(err_msg, err_msg_size, "read_failed");
        return ESP_FAIL;
    }

    ret = esp_ota_end(handle);
    if (ret != ESP_OK)
    {
        if (err_msg)
            snprintf(err_msg, err_msg_size, "ota_end_%s", esp_err_to_name(ret));
        return ret;
    }

    ret = esp_ota_set_boot_partition(update_part);
    if (ret != ESP_OK)
    {
        if (err_msg)
            snprintf(err_msg, err_msg_size, "set_boot_%s", esp_err_to_name(ret));
        return ret;
    }

    if (target_label && target_size > 0)
        snprintf(target_label, target_size, "%s", update_part->label);
    if (bytes_written)
        *bytes_written = total;

    ESP_LOGI(TAG, "OTA success: wrote %u bytes to %s",
             (unsigned)total, update_part->label);
    return ESP_OK;
}
