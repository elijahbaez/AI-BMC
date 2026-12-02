#include "audio_dma.h"

#include "board_pins.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "dsps_fft2r.h"
#include "dsps_wind_hann.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include <math.h>
#include <string.h>

static const char *TAG = "audio_dma";

#define AUDIO_TASK_CORE        1
#define AUDIO_TASK_STACK       6144
#define AUDIO_TASK_PRIO        6
#define AUDIO_SAMPLE_RATE_HZ   16000
#define AUDIO_FFT_N            512
#define AUDIO_FRAME_QUEUE_LEN  4
#define AUDIO_MIN_PP_24BIT     256

static QueueHandle_t s_frame_queue = NULL;
static portMUX_TYPE s_latest_lock = portMUX_INITIALIZER_UNLOCKED;
static int8_t s_latest_features[AI_MLP_N_IN];
static int32_t s_latest_pp = 0;
static uint32_t s_latest_seq = 0;
static bool s_latest_active = false;
static bool s_latest_synthetic = false;
static float s_hann[AUDIO_FFT_N];
static float s_fft_buf[AUDIO_FFT_N * 2];
static int32_t s_pcm_raw[AUDIO_FFT_N];

static bool is_active_audio_frame(const int32_t *pcm, int32_t *out_mean, int32_t *out_pp)
{
    int32_t min_s = INT32_MAX;
    int32_t max_s = INT32_MIN;
    int64_t sum = 0;

    for (int i = 0; i < AUDIO_FFT_N; ++i) {
        int32_t s = pcm[i] >> 8;
        if (s < min_s) min_s = s;
        if (s > max_s) max_s = s;
        sum += s;
    }

    if (out_mean != NULL) {
        *out_mean = (int32_t)(sum / AUDIO_FFT_N);
    }
    int64_t pp = (int64_t)max_s - (int64_t)min_s;
    if (out_pp != NULL) {
        *out_pp = (pp > INT32_MAX) ? INT32_MAX : (int32_t)pp;
    }
    /* Reject silent/tied/floating-rail frames (zero variance or sub-floor peak-to-peak). */
    return pp >= AUDIO_MIN_PP_24BIT;
}

static void extract_mfcc_int8(const int32_t *pcm, int32_t dc_mean, int8_t out_feat[AI_MLP_N_IN])
{
    for (int i = 0; i < AUDIO_FFT_N; ++i) {
        /* INMP441 places 24-bit signed sample MSB-aligned in 32-bit I2S slot. */
        float sample = (float)((pcm[i] >> 8) - dc_mean) / 8388608.0f;
        s_fft_buf[2 * i] = sample * s_hann[i];
        s_fft_buf[2 * i + 1] = 0.0f;
    }

    (void)dsps_fft2r_fc32(s_fft_buf, AUDIO_FFT_N);
    (void)dsps_bit_rev_fc32(s_fft_buf, AUDIO_FFT_N);

    /* Collapse 256 positive-frequency bins into 64 log-energy features in [-64, 64]. */
    const int bins_per_band = (AUDIO_FFT_N / 2) / (int)AI_MLP_N_IN;
    for (uint32_t b = 0; b < AI_MLP_N_IN; ++b) {
        float energy = 0.0f;
        for (int k = 0; k < bins_per_band; ++k) {
            int idx = (int)b * bins_per_band + k;
            float re = s_fft_buf[2 * idx];
            float im = s_fft_buf[2 * idx + 1];
            energy += sqrtf(re * re + im * im);
        }
        float log_e = log1pf(energy * 25.0f) * 14.0f - 18.0f;
        if (log_e > 64.0f) log_e = 64.0f;
        if (log_e < -64.0f) log_e = -64.0f;
        out_feat[b] = (int8_t)lroundf(log_e);
    }
}

static void audio_dma_loop(void *arg)
{
    (void)arg;
    if (dsps_fft2r_init_fc32(NULL, AUDIO_FFT_N) != ESP_OK) {
        ESP_LOGE(TAG, "esp-dsp FFT init failed");
        vTaskDelete(NULL);
        return;
    }
    dsps_wind_hann_f32(s_hann, AUDIO_FFT_N);

    i2s_chan_handle_t rx_chan = NULL;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 4;
    chan_cfg.dma_frame_num = 256;

    if (i2s_new_channel(&chan_cfg, NULL, &rx_chan) != ESP_OK) {
        ESP_LOGW(TAG, "I2S channel alloc failed; synthetic audio mode only");
        vTaskDelete(NULL);
        return;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = AIBMC_PIN_I2S_BCLK,
            .ws = AIBMC_PIN_I2S_WS,
            .dout = I2S_GPIO_UNUSED,
            .din = AIBMC_PIN_I2S_DOUT,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;

    if (i2s_channel_init_std_mode(rx_chan, &std_cfg) != ESP_OK) {
        ESP_LOGW(TAG, "I2S std mode init failed; synthetic audio mode only");
        (void)i2s_del_channel(rx_chan);
        vTaskDelete(NULL);
        return;
    }
    (void)gpio_set_pull_mode(AIBMC_PIN_I2S_DOUT, GPIO_PULLDOWN_ONLY);
    if (i2s_channel_enable(rx_chan) != ESP_OK) {
        ESP_LOGW(TAG, "I2S channel enable failed; synthetic audio mode only");
        (void)i2s_del_channel(rx_chan);
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "I2S AudioDMA active on Core %d (16kHz, BCLK=%d, WS=%d, DOUT=%d)",
             xPortGetCoreID(), AIBMC_PIN_I2S_BCLK, AIBMC_PIN_I2S_WS, AIBMC_PIN_I2S_DOUT);

    while (1) {
        size_t bytes_read = 0;
        esp_err_t err = i2s_channel_read(rx_chan, s_pcm_raw, sizeof(s_pcm_raw), &bytes_read, 100);
        if (err == ESP_OK && bytes_read == sizeof(s_pcm_raw)) {
            int32_t dc_mean = 0;
            int32_t pp = 0;
            bool active = is_active_audio_frame(s_pcm_raw, &dc_mean, &pp);
            if (active) {
                aibmc_audio_frame_t frame = {.synthetic = false};
                extract_mfcc_int8(s_pcm_raw, dc_mean, frame.features);
                portENTER_CRITICAL(&s_latest_lock);
                memcpy(s_latest_features, frame.features, AI_MLP_N_IN);
                s_latest_pp = pp;
                s_latest_active = true;
                s_latest_synthetic = false;
                s_latest_seq++;
                portEXIT_CRITICAL(&s_latest_lock);
                (void)xQueueSend(s_frame_queue, &frame, 0);
            } else {
                portENTER_CRITICAL(&s_latest_lock);
                s_latest_pp = pp;
                s_latest_active = false;
                portEXIT_CRITICAL(&s_latest_lock);
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}

esp_err_t audio_dma_start(void)
{
    s_frame_queue = xQueueCreate(AUDIO_FRAME_QUEUE_LEN, sizeof(aibmc_audio_frame_t));
    if (s_frame_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }

    BaseType_t ok = xTaskCreatePinnedToCore(
        audio_dma_loop,
        "I2S_AudioDMA",
        AUDIO_TASK_STACK,
        NULL,
        AUDIO_TASK_PRIO,
        NULL,
        AUDIO_TASK_CORE);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}

bool audio_dma_receive_frame(aibmc_audio_frame_t *out_frame, uint32_t timeout_ms)
{
    if (s_frame_queue == NULL || out_frame == NULL) {
        return false;
    }
    return xQueueReceive(s_frame_queue, out_frame, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

esp_err_t audio_dma_submit_synthetic(const int8_t features[AI_MLP_N_IN])
{
    if (s_frame_queue == NULL || features == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    aibmc_audio_frame_t frame = {.synthetic = true};
    memcpy(frame.features, features, AI_MLP_N_IN);
    portENTER_CRITICAL(&s_latest_lock);
    memcpy(s_latest_features, features, AI_MLP_N_IN);
    s_latest_active = true;
    s_latest_synthetic = true;
    s_latest_seq++;
    portEXIT_CRITICAL(&s_latest_lock);
    return (xQueueSend(s_frame_queue, &frame, pdMS_TO_TICKS(50)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

void audio_dma_get_latest(
    int8_t out_features[AI_MLP_N_IN],
    int32_t *out_pp,
    uint32_t *out_seq,
    bool *out_active,
    bool *out_synthetic)
{
    portENTER_CRITICAL(&s_latest_lock);
    if (out_features != NULL) {
        memcpy(out_features, s_latest_features, AI_MLP_N_IN);
    }
    if (out_pp != NULL) {
        *out_pp = s_latest_pp;
    }
    if (out_seq != NULL) {
        *out_seq = s_latest_seq;
    }
    if (out_active != NULL) {
        *out_active = s_latest_active;
    }
    if (out_synthetic != NULL) {
        *out_synthetic = s_latest_synthetic;
    }
    portEXIT_CRITICAL(&s_latest_lock);
}
