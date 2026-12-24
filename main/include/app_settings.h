#pragma once

#include <stdint.h>
#include <stdbool.h>

#include "esp_err.h"

/* 音量与背光边界独立定义，后续可分别调整。 */
#define APP_VOLUME_MIN 5
#define APP_VOLUME_MAX 100
#define APP_VOLUME_DEFAULT 60
#define APP_BACKLIGHT_MIN 5
#define APP_BACKLIGHT_MAX 100
#define APP_BACKLIGHT_DEFAULT 100

/* 用户可调参数的掉电保存：音量 5~100，背光 5~100。 */
typedef struct
{
    uint8_t volume;
    uint8_t backlight;
} app_settings_t;

/** 初始化 NVS；无效/版本不兼容时自动修复 NVS 分区。 */
esp_err_t app_settings_init(void);

/** 读取已保存参数；NVS 无记录或数值越界时返回默认值。 */
void app_settings_load(app_settings_t *settings);

esp_err_t app_settings_save_volume(uint8_t volume);
esp_err_t app_settings_save_backlight(uint8_t backlight);

/* 生产授权使用的设备身份和失败计数。序列号首次启动时随机生成并持久化。 */
#define APP_DEVICE_SERIAL_SIZE 16U
esp_err_t app_settings_get_device_serial(uint8_t serial[APP_DEVICE_SERIAL_SIZE]);
esp_err_t app_settings_get_unlock_failures(uint32_t *failures);
esp_err_t app_settings_set_unlock_failures(uint32_t failures);
