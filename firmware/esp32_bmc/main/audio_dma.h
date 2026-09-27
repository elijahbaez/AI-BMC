#ifndef AI_BMC_AUDIO_DMA_H
#define AI_BMC_AUDIO_DMA_H

#include "ai_mlp.h"
#include "esp_err.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int8_t features[AI_MLP_N_IN];
    bool synthetic;
} aibmc_audio_frame_t;

esp_err_t audio_dma_start(void);
bool audio_dma_receive_frame(aibmc_audio_frame_t *out_frame, uint32_t timeout_ms);
esp_err_t audio_dma_submit_synthetic(const int8_t features[AI_MLP_N_IN]);

#ifdef __cplusplus
}
#endif

#endif /* AI_BMC_AUDIO_DMA_H */
