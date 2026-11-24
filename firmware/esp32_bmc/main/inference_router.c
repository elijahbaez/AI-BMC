#include "inference_router.h"

#include "audio_dma.h"
#include "esp_cpu.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "power_task.h"
#include "sdkconfig.h"

static const char *TAG = "inference_router";

#define INFER_TASK_CORE       1
#define INFER_TASK_STACK      6144
#define INFER_TASK_PRIO       5
#define VOICE_DEBOUNCE_FRAMES 2U

static volatile aibmc_infer_backend_t s_backend = AIBMC_BACKEND_LOCAL;
static volatile aibmc_fpga_offload_fn_t s_fpga_hook = NULL;
static volatile bool s_voice_wake_enabled = true;

static void inference_router_loop(void *arg)
{
    (void)arg;
#ifdef CONFIG_AIBMC_USE_BASELINE_FPGA_WEIGHTS
    const ai_mlp_model_t model = ai_mlp_get_model(AI_MLP_WEIGHTS_FPGA_BASELINE);
#else
    const ai_mlp_model_t model = ai_mlp_get_model(AI_MLP_WEIGHTS_TRAINED);
#endif

    uint32_t wake_streak = 0;
    uint32_t burn_streak = 0;

    ESP_LOGI(TAG, "InferenceRouter started on Core %d (backend=LOCAL_ESP_NN)", xPortGetCoreID());

    while (1) {
        aibmc_audio_frame_t frame;
        if (!audio_dma_receive_frame(&frame, 500U)) {
            wake_streak = 0;
            burn_streak = 0;
            continue;
        }

        int32_t scores[AI_MLP_N_OUT] = {0};
        uint32_t cycles = 0;
        const char *backend_label = "LOCAL_ESP_NN";

        aibmc_fpga_offload_fn_t fpga_fn = s_fpga_hook;
        if (s_backend == AIBMC_BACKEND_FPGA_SPI && fpga_fn != NULL &&
            fpga_fn(frame.features, scores, &cycles)) {
            backend_label = "FPGA_RISCV";
        } else {
            uint32_t c0 = esp_cpu_get_cycle_count();
            ai_mlp_infer(&model, frame.features, scores);
            uint32_t c1 = esp_cpu_get_cycle_count();
            cycles = c1 - c0;
        }

        uint32_t pred = ai_mlp_argmax(scores);
        float anom = ai_mlp_anomaly_score(scores);

        power_task_update_live_inference(pred, anom, backend_label, cycles);

        if (!s_voice_wake_enabled && !frame.synthetic) {
            wake_streak = 0;
            burn_streak = 0;
            continue;
        }

        if (pred == AI_CLASS_WAKE_BOOT) {
            wake_streak++;
            burn_streak = 0;
            if (wake_streak >= VOICE_DEBOUNCE_FRAMES || frame.synthetic) {
                aibmc_power_snapshot_t snap;
                power_task_get_snapshot(&snap);
                if (snap.state == POWER_STATE_HOST_OFF) {
                    (void)power_task_send_event(POWER_EVT_WAKE_WORD, 100U);
                }
                wake_streak = 0;
            }
        } else if (pred == AI_CLASS_VOICE_BURN_IN) {
            burn_streak++;
            wake_streak = 0;
            if (burn_streak >= VOICE_DEBOUNCE_FRAMES || frame.synthetic) {
                aibmc_power_snapshot_t snap;
                power_task_get_snapshot(&snap);
                if (snap.state == POWER_STATE_BENCH_IDLE) {
                    (void)power_task_send_event(POWER_EVT_START_BURN_IN, 100U);
                }
                burn_streak = 0;
            }
        } else {
            wake_streak = 0;
            burn_streak = 0;
        }
    }
}

esp_err_t inference_router_start(void)
{
    BaseType_t ok = xTaskCreatePinnedToCore(
        inference_router_loop,
        "InferenceRouter",
        INFER_TASK_STACK,
        NULL,
        INFER_TASK_PRIO,
        NULL,
        INFER_TASK_CORE);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}

void inference_router_set_backend(aibmc_infer_backend_t backend)
{
    s_backend = backend;
}

aibmc_infer_backend_t inference_router_get_backend(void)
{
    return s_backend;
}

void inference_router_set_voice_wake_enabled(bool enabled)
{
    s_voice_wake_enabled = enabled;
}

bool inference_router_get_voice_wake_enabled(void)
{
    return s_voice_wake_enabled;
}

void inference_router_register_fpga_hook(aibmc_fpga_offload_fn_t fn)
{
    s_fpga_hook = fn;
}
