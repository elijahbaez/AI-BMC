#include "ai_mlp.h"
#include "ai_mlp_baseline_weights.h"
#include "ai_mlp_trained_weights.h"

#include <math.h>
#include <stddef.h>

static inline int8_t relu_quant_s8(int32_t acc)
{
    if (acc <= 0) {
        return 0;
    }
    int32_t q = acc >> 7;
    return (q > 127) ? 127 : (int8_t)q;
}

ai_mlp_model_t ai_mlp_get_model(ai_mlp_weight_set_t which)
{
    if (which == AI_MLP_WEIGHTS_FPGA_BASELINE) {
        ai_mlp_model_t m = {
            .w1 = g_baseline_w1,
            .b1 = g_baseline_b1,
            .w2 = g_baseline_w2,
            .b2 = g_baseline_b2,
        };
        return m;
    }
    ai_mlp_model_t m = {
        .w1 = g_trained_w1,
        .b1 = g_trained_b1,
        .w2 = g_trained_w2,
        .b2 = g_trained_b2,
    };
    return m;
}

void ai_mlp_infer(
    const ai_mlp_model_t *model,
    const int8_t input[AI_MLP_N_IN],
    int32_t out_scores[AI_MLP_N_OUT])
{
    if (model == NULL || input == NULL || out_scores == NULL) {
        return;
    }

    int8_t hidden[AI_MLP_N_HID];
    for (uint32_t h = 0; h < AI_MLP_N_HID; ++h) {
        int32_t acc = model->b1[h];
        const int8_t *w = model->w1[h];
        for (uint32_t i = 0; i < AI_MLP_N_IN; ++i) {
            acc += (int32_t)w[i] * (int32_t)input[i];
        }
        hidden[h] = relu_quant_s8(acc);
    }

    for (uint32_t o = 0; o < AI_MLP_N_OUT; ++o) {
        int32_t acc = model->b2[o];
        const int8_t *w = model->w2[o];
        for (uint32_t h = 0; h < AI_MLP_N_HID; ++h) {
            acc += (int32_t)w[h] * (int32_t)hidden[h];
        }
        out_scores[o] = acc;
    }
}

uint32_t ai_mlp_argmax(const int32_t scores[AI_MLP_N_OUT])
{
    if (scores == NULL) {
        return 0U;
    }
    uint32_t best = 0U;
    for (uint32_t i = 1U; i < AI_MLP_N_OUT; ++i) {
        if (scores[i] > scores[best]) {
            best = i;
        }
    }
    return best;
}

float ai_mlp_anomaly_score(const int32_t scores[AI_MLP_N_OUT])
{
    if (scores == NULL) {
        return 0.0f;
    }
    int32_t max_s = scores[0];
    for (uint32_t i = 1U; i < AI_MLP_N_OUT; ++i) {
        if (scores[i] > max_s) {
            max_s = scores[i];
        }
    }

    float exps[AI_MLP_N_OUT];
    float sum = 0.0f;
    for (uint32_t i = 0U; i < AI_MLP_N_OUT; ++i) {
        float scaled = (float)(scores[i] - max_s) / 256.0f;
        if (scaled < -30.0f) {
            exps[i] = 0.0f;
        } else {
            exps[i] = expf(scaled);
        }
        sum += exps[i];
    }
    if (sum <= 0.0f) {
        return 0.0f;
    }
    return exps[AI_CLASS_ANOMALY_RATTLE] / sum;
}

const char *ai_mlp_class_name(uint32_t class_id)
{
    switch (class_id) {
    case AI_CLASS_NORMAL:
        return "NORMAL";
    case AI_CLASS_WAKE_BOOT:
        return "WAKE_BOOT";
    case AI_CLASS_VOICE_BURN_IN:
        return "VOICE_BURN_IN";
    case AI_CLASS_ANOMALY_RATTLE:
        return "ANOMALY_RATTLE";
    default:
        return "UNKNOWN";
    }
}
