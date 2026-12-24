/**
 * @brief  SD 卡 PCM/MP3 音频播放器 (tick 化)
 *
 * PCM 直接分块输出；MP3 流式解码为 16-bit PCM 后输出到 ES8311。
 */
#include "audio_player.h"
#include "app_settings.h"
#include "audio.h"
#include "media_catalog.h"
#include "mp3_decoder_wrapper.h"
#include "ff.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <limits.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define TAG "audio_player"
#define CHUNK_SIZE  2048  /* 每次 tick 读取的字节数 */
#define MP3_INPUT_SIZE 4096
#define MP3_PCM_BYTES  4608
#define AUDIO_TASK_STACK_SIZE 6144
#define AUDIO_TASK_PRIORITY   5
#define AUDIO_TASK_CORE       1
#define AUDIO_GAP_WARN_US     40000
#define AUDIO_PROFILE_PERIOD_US 2000000
#define AUDIO_DRAIN_DELAY_US  150000

typedef enum {
    AUDIO_FMT_PCM,
    AUDIO_FMT_MP3,
} audio_format_t;

typedef struct {
    bool initialized;
    bool muted;
    int  volume;       /* 5-100 */

    FIL  file;
    char filename[MEDIA_CATALOG_PATH_MAX + 4];
    FSIZE_t file_size;
    FSIZE_t pos;

    uint32_t chunks_done;
    int64_t  start_time;
    bool     loop;       /* 循环播放 */
    audio_format_t format;
    mp3_decoder_wrapper_t *decoder;
    uint8_t *mp3_input;
    int16_t *mp3_pcm;
    size_t input_pos;
    size_t input_len;
    bool drain_pending;
    int64_t drain_deadline_us;
} ap_ctx_t;

static ap_ctx_t g_ap = { .volume = APP_VOLUME_DEFAULT, .loop = true };
static SemaphoreHandle_t g_audio_mutex;
static TaskHandle_t g_audio_task;
static int64_t s_last_audio_progress_us;
static int64_t s_max_audio_gap_us;
static uint32_t s_audio_gap_events;
static int64_t s_audio_profile_started_us;

/* APLAY 启动后按媒体目录的递归索引顺序自动轮播。索引只在命令启动时
 * 建立，播放过程中不保存整张目录，避免额外占用大量内存。 */
static bool s_playlist_enabled;
static int s_playlist_count;
static int s_playlist_index;

/* 默认锁定当前曲目循环；保留目录轮播代码，联调时可改为 1 恢复。 */
#define AUDIO_AUTO_PLAYLIST_ENABLE 0

static void audio_player_stop_locked(void);

static void audio_profile_reset(void)
{
    s_last_audio_progress_us = 0;
    s_max_audio_gap_us = 0;
    s_audio_gap_events = 0;
    s_audio_profile_started_us = 0;
}

static void audio_profile_note_progress(void)
{
    int64_t now = esp_timer_get_time();
    if (s_last_audio_progress_us != 0) {
        int64_t gap = now - s_last_audio_progress_us;
        if (gap > s_max_audio_gap_us)
            s_max_audio_gap_us = gap;
        if (gap > AUDIO_GAP_WARN_US)
            s_audio_gap_events++;
    }
    s_last_audio_progress_us = now;
    if (s_audio_profile_started_us == 0)
        s_audio_profile_started_us = now;
}

static void audio_profile_log_if_due(void)
{
    int64_t now = esp_timer_get_time();
    if (s_audio_profile_started_us == 0 ||
        now - s_audio_profile_started_us < AUDIO_PROFILE_PERIOD_US)
        return;

    ESP_LOGI(TAG, "supply: max_gap=%lld ms gaps>%dms=%lu",
             (long long)(s_max_audio_gap_us / 1000),
             AUDIO_GAP_WARN_US / 1000,
             (unsigned long)s_audio_gap_events);
    s_max_audio_gap_us = 0;
    s_audio_gap_events = 0;
    s_audio_profile_started_us = now;
}

#if AUDIO_AUTO_PLAYLIST_ENABLE
static bool parse_audio_index(const char *selection, int *index)
{
    if (!selection || !selection[0] || !index)
        return false;

    char *end = NULL;
    long value = strtol(selection, &end, 10);
    if (selection == end || *end != '\0' || value < 1 || value > INT_MAX)
        return false;

    *index = (int)value;
    return true;
}
#endif

static bool audio_path_is_vocal(const char *name)
{
    static const char vocal_prefix[] = "music/vocal/";
    return name && strncasecmp(name, vocal_prefix,
                                sizeof(vocal_prefix) - 1) == 0;
}

static void audio_lock(void)
{
    if (g_audio_mutex)
        xSemaphoreTakeRecursive(g_audio_mutex, portMAX_DELAY);
}

static void audio_unlock(void)
{
    if (g_audio_mutex)
        xSemaphoreGiveRecursive(g_audio_mutex);
}

/* ====== 公开 API ====== */

static esp_err_t audio_player_init_locked(const char *filename, bool loop)
{
    if (!audio_is_ready()) {
        ESP_LOGE(TAG, "ES8311 is not ready");
        return ESP_ERR_INVALID_STATE;
    }

    int volume = g_ap.volume ? g_ap.volume : APP_VOLUME_DEFAULT;
    bool muted = g_ap.muted;
    if (g_ap.initialized)
        audio_player_stop_locked();
    memset(&g_ap, 0, sizeof(g_ap));
    audio_profile_reset();
    g_ap.volume = volume;
    g_ap.muted   = muted;
    g_ap.loop    = loop;

    /* 构建 FatFS 路径 */
    char fatfs_path[MEDIA_CATALOG_PATH_MAX + 4];
    if (strncmp(filename, "/0:/", 4) == 0) {
        snprintf(fatfs_path, sizeof(fatfs_path), "0:%s", filename + 4);
    } else if (filename[0] == '/') {
        snprintf(fatfs_path, sizeof(fatfs_path), "0:%s", filename);
    } else {
        strncpy(fatfs_path, filename, sizeof(fatfs_path) - 1);
    }

    FRESULT fr = f_open(&g_ap.file, fatfs_path, FA_READ);
    if (fr != FR_OK) {
        ESP_LOGE(TAG, "Failed to open: %s (err=%d)", fatfs_path, fr);
        return ESP_ERR_NOT_FOUND;
    }

    g_ap.file_size = f_size(&g_ap.file);
    g_ap.pos       = 0;
    g_ap.start_time = esp_timer_get_time();
    g_ap.initialized = true;
    strncpy(g_ap.filename, filename, sizeof(g_ap.filename) - 1);

    size_t name_len = strlen(filename);
    g_ap.format = (name_len > 4 &&
                   strcasecmp(filename + name_len - 4, ".mp3") == 0)
                      ? AUDIO_FMT_MP3 : AUDIO_FMT_PCM;
    if (g_ap.format == AUDIO_FMT_MP3) {
        g_ap.decoder = mp3_decoder_create();
        g_ap.mp3_input = heap_caps_malloc(MP3_INPUT_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        g_ap.mp3_pcm = heap_caps_malloc(MP3_PCM_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!g_ap.decoder || !g_ap.mp3_input || !g_ap.mp3_pcm) {
            ESP_LOGE(TAG, "MP3 buffer allocation failed");
            audio_player_stop_locked();
            return ESP_ERR_NO_MEM;
        }
    }

    esp_err_t amp_ret = audio_amp_set_enabled(!g_ap.muted);
    if (amp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Cannot enable amplifier: %s",
                 esp_err_to_name(amp_ret));
        audio_player_stop_locked();
        return amp_ret;
    }

    ESP_LOGI(TAG, "Init %s: %s (%lu bytes)",
             g_ap.format == AUDIO_FMT_MP3 ? "MP3" : "PCM",
             g_ap.filename, (unsigned long)g_ap.file_size);
    return ESP_OK;
}

/* 在音频服务任务持有互斥锁时切换到下一首，避免调用公开 API 再次加锁。 */
static bool audio_player_open_next_locked(void)
{
    if (!s_playlist_enabled || s_playlist_count <= 0)
        return false;

    int next = s_playlist_index % s_playlist_count + 1;
    for (int attempt = 0; attempt < s_playlist_count; attempt++) {
        char name[MEDIA_CATALOG_PATH_MAX];
        char selection[12];
        snprintf(selection, sizeof(selection), "%d", next);
        if (media_catalog_resolve(MEDIA_AUDIO, selection, name,
                                   sizeof(name)) == ESP_OK) {
            char path[MEDIA_CATALOG_PATH_MAX + 4];
            int written = snprintf(path, sizeof(path), "0:/%s", name);
            if (written > 0 && written < (int)sizeof(path) &&
                audio_player_init_locked(path, true) == ESP_OK) {
                s_playlist_index = next;
                ESP_LOGI(TAG, "Playlist next: %s", name);
                return true;
            }
        }
        next = next % s_playlist_count + 1;
    }

    ESP_LOGW(TAG, "Playlist has no playable audio file");
    s_playlist_enabled = false;
    return false;
}

static player_ret_t audio_player_tick_locked(void)
{
    if (!g_ap.initialized) return PLAYER_ERROR;
    if (g_ap.muted) return PLAYER_BUSY;

    if (g_ap.format == AUDIO_FMT_MP3) {
        for (int attempt = 0; attempt < 12; attempt++) {
            if (g_ap.input_pos >= g_ap.input_len) {
                UINT br = 0;
                FRESULT fr = f_read(&g_ap.file, g_ap.mp3_input, MP3_INPUT_SIZE, &br);
                if (fr != FR_OK) {
                    ESP_LOGE(TAG, "MP3 read error: %d", fr);
                    return PLAYER_ERROR;
                }
                if (br == 0) {
                    if (audio_player_open_next_locked())
                        continue;
                    if (!g_ap.loop) {
                        int64_t elapsed = esp_timer_get_time() - g_ap.start_time;
                        if (g_ap.file.obj.fs) f_close(&g_ap.file);
                        mp3_decoder_destroy(g_ap.decoder);
                        free(g_ap.mp3_input);
                        free(g_ap.mp3_pcm);
                        g_ap.decoder = NULL;
                        g_ap.mp3_input = NULL;
                        g_ap.mp3_pcm = NULL;
                        g_ap.initialized = false;
                        g_ap.drain_pending = true;
                        g_ap.drain_deadline_us = esp_timer_get_time() +
                                                 AUDIO_DRAIN_DELAY_US;
                        ESP_LOGI(TAG, "Finished once: %lu chunks in %lld ms",
                                 g_ap.chunks_done, elapsed / 1000);
                        return PLAYER_OK;
                    }
                    f_lseek(&g_ap.file, 0);
                    g_ap.pos = 0;
                    g_ap.chunks_done = 0;
                    mp3_decoder_reset(g_ap.decoder);
                    ESP_LOGI(TAG, "MP3 loop restart");
                    continue;
                }
                g_ap.input_pos = 0;
                g_ap.input_len = br;
                g_ap.pos += br;
            }

            size_t consumed = 0;
            size_t samples = 0;
            int result = mp3_decoder_decode(g_ap.decoder,
                                            g_ap.mp3_input + g_ap.input_pos,
                                            g_ap.input_len - g_ap.input_pos,
                                            g_ap.mp3_pcm, MP3_PCM_BYTES,
                                            &consumed, &samples);
            g_ap.input_pos += consumed;

            if (result == 2 || result == -5) {
                uint32_t rate = mp3_decoder_sample_rate(g_ap.decoder);
                uint8_t channels = mp3_decoder_channels(g_ap.decoder);
                ESP_LOGI(TAG, "MP3 stream: %lu Hz, %u ch, %lu kbps",
                         (unsigned long)rate, channels,
                         (unsigned long)mp3_decoder_bitrate(g_ap.decoder));
                continue;
            }
            if (result == -4) {
                ESP_LOGW(TAG, "Skipping damaged MP3 frame");
                continue;
            }
            if (result < 0) {
                ESP_LOGE(TAG, "MP3 decode failed: %d", result);
                return PLAYER_ERROR;
            }
            if (samples > 0) {
                if (audio_write_pcm(g_ap.mp3_pcm, samples,
                                    (int)mp3_decoder_sample_rate(g_ap.decoder),
                                    mp3_decoder_channels(g_ap.decoder)) != ESP_OK) {
                    return PLAYER_ERROR;
                }
                audio_profile_note_progress();
                g_ap.chunks_done++;
                return PLAYER_OK;
            }
        }
        return PLAYER_BUSY;
    }

    /* PCM: 检查是否播放完毕 */
    if (g_ap.pos >= g_ap.file_size) {
        if (audio_player_open_next_locked())
            return PLAYER_OK;
        if (g_ap.loop) {
            /* 循环: 回到开头 */
            f_lseek(&g_ap.file, 0);
            g_ap.pos = 0;
            g_ap.chunks_done = 0;
            ESP_LOGI(TAG, "Loop restart");
        } else {
            int64_t elapsed = esp_timer_get_time() - g_ap.start_time;
            if (g_ap.file.obj.fs) f_close(&g_ap.file);
            g_ap.initialized = false;
            g_ap.drain_pending = true;
            g_ap.drain_deadline_us = esp_timer_get_time() +
                                     AUDIO_DRAIN_DELAY_US;
            ESP_LOGI(TAG, "Finished once: %lu chunks in %lld ms",
                     g_ap.chunks_done, elapsed / 1000);
            return PLAYER_OK;
        }
    }

    /* 读一块数据 */
    int16_t buf[CHUNK_SIZE / sizeof(int16_t)];
    FSIZE_t remain = g_ap.file_size - g_ap.pos;
    size_t to_read = (remain < CHUNK_SIZE) ? (size_t)remain : CHUNK_SIZE;
    UINT br;
    FRESULT fr = f_read(&g_ap.file, buf, to_read, &br);
    if (fr != FR_OK || br == 0) {
        ESP_LOGE(TAG, "Read err: fr=%d, br=%u", fr, br);
        return PLAYER_ERROR;
    }

    /* 写入 I2S — 直接调用 audio_play 的内部机制 */
    /* audio_play 是阻塞的, 但小块数据写入很快 (~2KB / 32KBps = ~64ms 的音频) */
    /* 实际上 2KB PCM = 1024 samples @16bit = 64ms @16kHz — 写入 I2S DMA 很快 */
    if (audio_write_pcm(buf, br / sizeof(int16_t),
                        16000, 1) != ESP_OK)
        return PLAYER_ERROR;

    audio_profile_note_progress();
    g_ap.pos += br;
    g_ap.chunks_done++;

    return PLAYER_OK;
}

static void audio_player_stop_locked(void)
{
    g_ap.drain_pending = false;
    esp_err_t amp_ret = audio_amp_set_enabled(false);
    if (amp_ret != ESP_OK && amp_ret != ESP_ERR_INVALID_STATE)
        ESP_LOGE(TAG, "Cannot mute amplifier: %s",
                 esp_err_to_name(amp_ret));
    if (!g_ap.initialized)
        return;

    int64_t elapsed = esp_timer_get_time() - g_ap.start_time;
    ESP_LOGI(TAG, "Stopped: %lu chunks in %lld ms",
             g_ap.chunks_done, elapsed / 1000);

    if (g_ap.file.obj.fs) f_close(&g_ap.file);
    mp3_decoder_destroy(g_ap.decoder);
    free(g_ap.mp3_input);
    free(g_ap.mp3_pcm);
    g_ap.decoder = NULL;
    g_ap.mp3_input = NULL;
    g_ap.mp3_pcm = NULL;
    g_ap.initialized = false;
}

static void audio_service_task(void *arg)
{
    (void)arg;
    while (1)
    {
        bool active = false;
        player_ret_t result = PLAYER_BUSY;
        audio_lock();
        active = g_ap.initialized;
        if (active) {
            result = audio_player_tick_locked();
            audio_profile_log_if_due();
        }
        if (active && result == PLAYER_ERROR)
        {
            ESP_LOGE(TAG, "Audio service playback error");
            audio_player_stop_locked();
        }
        if (g_ap.drain_pending && esp_timer_get_time() >= g_ap.drain_deadline_us) {
            g_ap.drain_pending = false;
            audio_amp_set_enabled(false);
        }
        audio_unlock();
        /* 固定 1ms 节拍：taskYIELD 会让音频任务(优先级5)在 I2S 缓冲有空位时
         * 紧循环独占 CPU1，饿死同核优先级4的视频JPEG解码任务，造成周期性掉帧。 */
        if (!active)
            vTaskDelay(pdMS_TO_TICKS(50));
        else
            vTaskDelay(pdMS_TO_TICKS(1));
    }
}

esp_err_t audio_player_start_service(void)
{
    if (g_audio_task)
        return ESP_OK;

    if (!g_audio_mutex)
    {
        g_audio_mutex = xSemaphoreCreateRecursiveMutex();
        if (!g_audio_mutex)
            return ESP_ERR_NO_MEM;
    }

    BaseType_t created = xTaskCreatePinnedToCore(
        audio_service_task, "audio_player", AUDIO_TASK_STACK_SIZE,
        NULL, AUDIO_TASK_PRIORITY, &g_audio_task, AUDIO_TASK_CORE);
    if (created != pdPASS)
    {
        vSemaphoreDelete(g_audio_mutex);
        g_audio_mutex = NULL;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "Audio service started on CPU%d", AUDIO_TASK_CORE);
    return ESP_OK;
}

esp_err_t audio_player_init(const char *filename)
{
    audio_lock();
    s_playlist_enabled = false;
    s_playlist_count = 0;
    s_playlist_index = 0;
    esp_err_t ret = audio_player_init_locked(filename, true);
    audio_unlock();
    return ret;
}

esp_err_t audio_player_start_once(const char *selection)
{
    char name[MEDIA_CATALOG_PATH_MAX];
    esp_err_t ret = media_catalog_resolve(
        MEDIA_AUDIO, selection, name, sizeof(name));
    if (ret != ESP_OK)
        return ret;

    char path[MEDIA_CATALOG_PATH_MAX + 4];
    int written = snprintf(path, sizeof(path), "0:/%s", name);
    if (written <= 0 || written >= (int)sizeof(path))
        return ESP_ERR_INVALID_SIZE;

    audio_lock();
    s_playlist_enabled = false;
    s_playlist_count = 0;
    s_playlist_index = 0;
    ret = audio_player_init_locked(path, false);
    audio_unlock();
    return ret;
}

esp_err_t audio_player_start(const char *selection)
{
    char name[MEDIA_CATALOG_PATH_MAX];
    esp_err_t ret = media_catalog_resolve(
        MEDIA_AUDIO, selection, name, sizeof(name));
    if (ret != ESP_OK)
        return ret;

    /* 旧版 CA51 用 APLAY 播放 vocal；按目录约定兼容为单次播放，
     * 避免未更新 CA51 时欢迎语或训练提示音无限循环。 */
    bool vocal_once = audio_path_is_vocal(name);
    int playlist_count = 0;
    int playlist_index = 0;
#if AUDIO_AUTO_PLAYLIST_ENABLE
    char list_probe[1];
    if (!vocal_once)
        playlist_count = media_catalog_list(MEDIA_AUDIO, list_probe,
                                            sizeof(list_probe));
    if (playlist_count > 0) {
        if (parse_audio_index(selection, &playlist_index)) {
            if (playlist_index > playlist_count)
                playlist_index = 0;
        } else {
            /* 路径形式也加入轮播：将其映射回递归目录索引。 */
            for (int candidate = 1; candidate <= playlist_count; candidate++) {
                char candidate_selection[12];
                char candidate_name[MEDIA_CATALOG_PATH_MAX];
                snprintf(candidate_selection, sizeof(candidate_selection),
                         "%d", candidate);
                if (media_catalog_resolve(MEDIA_AUDIO, candidate_selection,
                                           candidate_name,
                                           sizeof(candidate_name)) == ESP_OK &&
                    strcmp(candidate_name, name) == 0) {
                    playlist_index = candidate;
                    break;
                }
            }
        }
    }
#endif

    char path[MEDIA_CATALOG_PATH_MAX + 4];
    int written = snprintf(path, sizeof(path), "0:/%s", name);
    if (written <= 0 || written >= (int)sizeof(path))
        return ESP_ERR_INVALID_SIZE;
    audio_lock();
    s_playlist_enabled = false;
    s_playlist_count = 0;
    s_playlist_index = 0;
    ret = audio_player_init_locked(path, !vocal_once);
    if (AUDIO_AUTO_PLAYLIST_ENABLE && !vocal_once && ret == ESP_OK &&
        playlist_count > 0 && playlist_index > 0) {
        s_playlist_enabled = true;
        s_playlist_count = playlist_count;
        s_playlist_index = playlist_index;
    }
    audio_unlock();
    return ret;
}

player_ret_t audio_player_tick(void)
{
    audio_lock();
    player_ret_t ret = g_ap.initialized
                           ? audio_player_tick_locked()
                           : PLAYER_BUSY;
    audio_unlock();
    return ret;
}

void audio_player_stop(void)
{
    audio_lock();
    audio_player_stop_locked();
    s_playlist_enabled = false;
    s_playlist_count = 0;
    s_playlist_index = 0;
    audio_unlock();
}

bool audio_player_is_active(void)
{
    audio_lock();
    bool active = g_ap.initialized;
    audio_unlock();
    return active;
}

esp_err_t audio_player_set_volume(int vol)
{
    audio_lock();
    if (vol < APP_VOLUME_MIN) vol = APP_VOLUME_MIN;
    if (vol > APP_VOLUME_MAX) vol = APP_VOLUME_MAX;
    esp_err_t ret = audio_set_volume(vol);
    if (ret == ESP_OK)
        g_ap.volume = vol;
    audio_unlock();
    return ret;
}

bool audio_player_toggle_mute(void)
{
    audio_lock();
    g_ap.muted = !g_ap.muted;
    if (g_ap.muted) {
        audio_amp_set_enabled(false);
    } else {
        if (g_ap.initialized)
            audio_amp_set_enabled(true);
    }
    bool muted = g_ap.muted;
    audio_unlock();
    return muted;
}

const char *audio_player_current_file(void)
{
    audio_lock();
    const char *filename = g_ap.initialized ? g_ap.filename : NULL;
    audio_unlock();
    return filename;
}

int audio_player_list_files(char *out_buf, size_t out_len)
{
    return media_catalog_list(MEDIA_AUDIO, out_buf, out_len);
}
