#ifndef AI_BMC_AI_MLP_H
#define AI_BMC_AI_MLP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AI_MLP_N_IN  64U
#define AI_MLP_N_HID 16U
#define AI_MLP_N_OUT 4U

typedef enum {
    AI_CLASS_NORMAL = 0,
    AI_CLASS_WAKE_BOOT = 1,
    AI_CLASS_VOICE_BURN_IN = 2,
    AI_CLASS_ANOMALY_RATTLE = 3,
} ai_mlp_class_t;

typedef enum {
    AI_MLP_WEIGHTS_TRAINED = 0,
    AI_MLP_WEIGHTS_FPGA_BASELINE = 1,
} ai_mlp_weight_set_t;

typedef struct {
    const int8_t (*w1)[AI_MLP_N_IN];
    const int32_t *b1;
    const int8_t (*w2)[AI_MLP_N_HID];
    const int32_t *b2;
} ai_mlp_model_t;

/** Get pointer to built-in trained or FPGA-baseline INT8 weight set. */
ai_mlp_model_t ai_mlp_get_model(ai_mlp_weight_set_t which);

/** Bit-exact INT8 2-layer MLP forward pass matching RISCV-FPGA phase4_soc_fw.c. */
void ai_mlp_infer(
    const ai_mlp_model_t *model,
    const int8_t input[AI_MLP_N_IN],
    int32_t out_scores[AI_MLP_N_OUT]);

/** Return argmax class index in 0..3. */
uint32_t ai_mlp_argmax(const int32_t scores[AI_MLP_N_OUT]);

/** Convert raw int32 logits into normalized anomaly probability [0.0, 1.0]. */
float ai_mlp_anomaly_score(const int32_t scores[AI_MLP_N_OUT]);

/** Return human-readable class label. */
const char *ai_mlp_class_name(uint32_t class_id);

#ifdef __cplusplus
}
#endif

#endif /* AI_BMC_AI_MLP_H */
