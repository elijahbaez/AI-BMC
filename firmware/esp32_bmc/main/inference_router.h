#ifndef AI_BMC_INFERENCE_ROUTER_H
#define AI_BMC_INFERENCE_ROUTER_H

#include "ai_mlp.h"
#include "esp_err.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    AIBMC_BACKEND_LOCAL = 0,
    AIBMC_BACKEND_FPGA_SPI = 1,
} aibmc_infer_backend_t;

typedef bool (*aibmc_fpga_offload_fn_t)(
    const int8_t features[AI_MLP_N_IN],
    int32_t out_scores[AI_MLP_N_OUT],
    uint32_t *out_cycles);

esp_err_t inference_router_start(void);
void inference_router_set_backend(aibmc_infer_backend_t backend);
aibmc_infer_backend_t inference_router_get_backend(void);
void inference_router_set_voice_wake_enabled(bool enabled);
bool inference_router_get_voice_wake_enabled(void);
void inference_router_register_fpga_hook(aibmc_fpga_offload_fn_t fn);

#ifdef __cplusplus
}
#endif

#endif /* AI_BMC_INFERENCE_ROUTER_H */
