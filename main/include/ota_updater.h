/**
 * @brief  TF 卡本地 OTA 升级与回滚确认模块
 *
 * 支持在 Flash Encryption (Development / Release) 开启后，通过 TF 卡明文固件包
 * （默认 /0:/firmware.bin）写入空闲 OTA 槽位（硬件自动加密落盘）并切换启动分区。
 */

#ifndef OTA_UPDATER_H
#define OTA_UPDATER_H

#include <stddef.h>
#include "esp_err.h"

/**
 * @brief  确认当前 OTA 固件健康启动，取消待验证回滚标记。
 *         应在主要外设初始化完成、即将进入主循环时调用。
 */
void ota_updater_confirm_boot(void);

/**
 * @brief  格式化当前运行槽位、版本号与 Flash 加密状态。
 */
void ota_updater_format_info(char *buf, size_t buf_size);

/**
 * @brief  从 TF 卡读取明文固件并写入下一 OTA 槽位，成功后切换启动分区。
 *
 * @param  rel_path        TF 卡相对路径（为空时默认 "firmware.bin"）
 * @param  target_label    输出写入的目标分区名（如 "ota_1"），可为 NULL
 * @param  target_size     target_label 缓冲区大小
 * @param  bytes_written   输出实际写入字节数，可为 NULL
 * @param  err_msg         输出简短错误原因，可为 NULL
 * @param  err_msg_size    err_msg 缓冲区大小
 * @return ESP_OK 表示写入校验完成且已切换启动分区（调用方随后重启即可生效）
 */
esp_err_t ota_updater_from_sd(const char *rel_path,
                              char *target_label, size_t target_size,
                              size_t *bytes_written,
                              char *err_msg, size_t err_msg_size);

#endif /* OTA_UPDATER_H */
