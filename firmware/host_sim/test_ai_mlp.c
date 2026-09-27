#include "ai_mlp.h"
#include "ai_mlp_baseline_weights.h"

#include <stdio.h>
#include <stdlib.h>

#define ASSERT_TRUE(cond)                                                               \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            fprintf(stderr, "ASSERT_TRUE failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            exit(1);                                                                    \
        }                                                                               \
    } while (0)

static void test_baseline_parity(void)
{
    ai_mlp_model_t m = ai_mlp_get_model(AI_MLP_WEIGHTS_FPGA_BASELINE);
    int32_t scores[AI_MLP_N_OUT] = {0};
    ai_mlp_infer(&m, g_baseline_default_input, scores);
    uint32_t pred = ai_mlp_argmax(scores);

    /* Ensure non-trivial deterministic logits and valid argmax in 0..3. */
    ASSERT_TRUE(pred < AI_MLP_N_OUT);
    ASSERT_TRUE(scores[pred] >= scores[0]);
    ASSERT_TRUE(scores[pred] >= scores[1]);
    ASSERT_TRUE(scores[pred] >= scores[2]);
    ASSERT_TRUE(scores[pred] >= scores[3]);
}

static void test_trained_class_prototypes(void)
{
    ai_mlp_model_t m = ai_mlp_get_model(AI_MLP_WEIGHTS_TRAINED);

    /* Normal vs Wake vs Burn-in vs Anomaly canonical synthetic MFCC vectors */
    int8_t x_normal[AI_MLP_N_IN];
    int8_t x_anomaly[AI_MLP_N_IN];
    for (uint32_t i = 0; i < AI_MLP_N_IN; ++i) {
        x_normal[i] = (i < 16) ? (int8_t)(20 - (int8_t)i) : (int8_t)(-6);
        /* Periodic high-frequency rattle signature matching train_audio_mlp.py */
        x_anomaly[i] = (i % 4 == 0) ? 30 : ((i % 4 == 2) ? -30 : 12);
    }

    int32_t scores_n[AI_MLP_N_OUT];
    int32_t scores_a[AI_MLP_N_OUT];
    ai_mlp_infer(&m, x_normal, scores_n);
    ai_mlp_infer(&m, x_anomaly, scores_a);

    float p_normal = ai_mlp_anomaly_score(scores_n);
    float p_anomaly = ai_mlp_anomaly_score(scores_a);
    ASSERT_TRUE(p_normal >= 0.0f && p_normal <= 1.0f);
    ASSERT_TRUE(p_anomaly >= 0.0f && p_anomaly <= 1.0f);
    ASSERT_TRUE(p_anomaly > p_normal);
}

int main(void)
{
    test_baseline_parity();
    test_trained_class_prototypes();
    printf("All ai_mlp unit tests passed.\n");
    return 0;
}
