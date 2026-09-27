#ifndef AI_BMC_AI_MLP_BASELINE_WEIGHTS_H
#define AI_BMC_AI_MLP_BASELINE_WEIGHTS_H

#include <stdint.h>

/* Exact baseline weights from RISCV-FPGA/fw/phase4_soc_fw.c for bit-exact parity testing. */
static const int8_t g_baseline_default_input[64] = {
     18, -22,  35,  12, -14,  29,  41,  -8,  15,  33, -19,   7,  24, -31,  11,  45,
    -12,  27, -38,  19,   6, -25,  31,  14, -40,  21,  16,  -9,  37, -17,  28,  -5,
     22,  11, -29,  36, -13,  18, -24,  42,   9, -34,  26,  17, -21,  30,  -7,  25,
    -16,  39, -11,  20,  32, -27,  13,  -6,  44, -18,  23,  10, -35,  29,  -4,  19
};

static const int8_t g_baseline_w1[16][64] = {
#define AIBMC_ROW_PATTERN(r) { \
    (int8_t)((((r)*7 +  3) & 0x3F) - 32), (int8_t)((((r)*11 +  5) & 0x3F) - 32), \
    (int8_t)((((r)*13 +  7) & 0x3F) - 32), (int8_t)((((r)*17 + 11) & 0x3F) - 32), \
    (int8_t)((((r)*19 + 13) & 0x3F) - 32), (int8_t)((((r)*23 + 17) & 0x3F) - 32), \
    (int8_t)((((r)*29 + 19) & 0x3F) - 32), (int8_t)((((r)*31 + 23) & 0x3F) - 32), \
    (int8_t)((((r)*37 + 29) & 0x3F) - 32), (int8_t)((((r)*41 + 31) & 0x3F) - 32), \
    (int8_t)((((r)*43 + 37) & 0x3F) - 32), (int8_t)((((r)*47 + 41) & 0x3F) - 32), \
    (int8_t)((((r)*53 + 43) & 0x3F) - 32), (int8_t)((((r)*59 + 47) & 0x3F) - 32), \
    (int8_t)((((r)*61 + 53) & 0x3F) - 32), (int8_t)((((r)* 5 + 59) & 0x3F) - 32), \
    (int8_t)((((r)* 9 +  1) & 0x3F) - 32), (int8_t)((((r)*15 +  9) & 0x3F) - 32), \
    (int8_t)((((r)*21 + 15) & 0x3F) - 32), (int8_t)((((r)*25 + 21) & 0x3F) - 32), \
    (int8_t)((((r)*27 + 25) & 0x3F) - 32), (int8_t)((((r)*33 + 27) & 0x3F) - 32), \
    (int8_t)((((r)*35 + 33) & 0x3F) - 32), (int8_t)((((r)*39 + 35) & 0x3F) - 32), \
    (int8_t)((((r)*45 + 39) & 0x3F) - 32), (int8_t)((((r)*49 + 45) & 0x3F) - 32), \
    (int8_t)((((r)*51 + 49) & 0x3F) - 32), (int8_t)((((r)*55 + 51) & 0x3F) - 32), \
    (int8_t)((((r)*57 + 55) & 0x3F) - 32), (int8_t)((((r)*63 + 57) & 0x3F) - 32), \
    (int8_t)((((r)* 3 + 61) & 0x3F) - 32), (int8_t)((((r)* 7 + 13) & 0x3F) - 32), \
    (int8_t)((((r)*11 + 19) & 0x3F) - 32), (int8_t)((((r)*13 + 23) & 0x3F) - 32), \
    (int8_t)((((r)*17 + 29) & 0x3F) - 32), (int8_t)((((r)*19 + 31) & 0x3F) - 32), \
    (int8_t)((((r)*23 + 37) & 0x3F) - 32), (int8_t)((((r)*29 + 41) & 0x3F) - 32), \
    (int8_t)((((r)*31 + 43) & 0x3F) - 32), (int8_t)((((r)*37 + 47) & 0x3F) - 32), \
    (int8_t)((((r)*41 + 53) & 0x3F) - 32), (int8_t)((((r)*43 + 59) & 0x3F) - 32), \
    (int8_t)((((r)*47 +  3) & 0x3F) - 32), (int8_t)((((r)*53 +  7) & 0x3F) - 32), \
    (int8_t)((((r)*59 + 11) & 0x3F) - 32), (int8_t)((((r)*61 + 17) & 0x3F) - 32), \
    (int8_t)((((r)* 5 + 23) & 0x3F) - 32), (int8_t)((((r)* 9 + 29) & 0x3F) - 32), \
    (int8_t)((((r)*15 + 31) & 0x3F) - 32), (int8_t)((((r)*21 + 37) & 0x3F) - 32), \
    (int8_t)((((r)*25 + 41) & 0x3F) - 32), (int8_t)((((r)*27 + 43) & 0x3F) - 32), \
    (int8_t)((((r)*33 + 47) & 0x3F) - 32), (int8_t)((((r)*35 + 53) & 0x3F) - 32), \
    (int8_t)((((r)*39 + 59) & 0x3F) - 32), (int8_t)((((r)*45 +  5) & 0x3F) - 32), \
    (int8_t)((((r)*49 + 11) & 0x3F) - 32), (int8_t)((((r)*51 + 17) & 0x3F) - 32), \
    (int8_t)((((r)*55 + 23) & 0x3F) - 32), (int8_t)((((r)*57 + 29) & 0x3F) - 32), \
    (int8_t)((((r)*63 + 31) & 0x3F) - 32), (int8_t)((((r)* 3 + 37) & 0x3F) - 32), \
    (int8_t)((((r)* 7 + 41) & 0x3F) - 32), (int8_t)((((r)*11 + 43) & 0x3F) - 32)  \
}
    AIBMC_ROW_PATTERN(0),  AIBMC_ROW_PATTERN(1),  AIBMC_ROW_PATTERN(2),  AIBMC_ROW_PATTERN(3),
    AIBMC_ROW_PATTERN(4),  AIBMC_ROW_PATTERN(5),  AIBMC_ROW_PATTERN(6),  AIBMC_ROW_PATTERN(7),
    AIBMC_ROW_PATTERN(8),  AIBMC_ROW_PATTERN(9),  AIBMC_ROW_PATTERN(10), AIBMC_ROW_PATTERN(11),
    AIBMC_ROW_PATTERN(12), AIBMC_ROW_PATTERN(13), AIBMC_ROW_PATTERN(14), AIBMC_ROW_PATTERN(15)
#undef AIBMC_ROW_PATTERN
};

static const int32_t g_baseline_b1[16] = {
    120, -80, 45, 200, -150, 60, 10, -40, 95, -110, 30, 175, -25, 85, -60, 140
};

static const int8_t g_baseline_w2[4][16] = {
    {  14, -21,  32,  -9,  18,  27, -15,  11, -28,  19,  24, -12,  35,  -7,  16, -22 },
    { -18,  25, -11,  30, -24,  13,  29, -17,  20, -31,  15,  22, -14,  26, -19,  12 },
    {  27,  16, -23,  19,  31, -14, -20,  28,  12, -25,  17,  33, -10,  15,  24, -29 },
    { -12, -19,  21,  26, -15, -22,  34,  14, -18,  29, -27,  11,  23, -30,  18,  20 }
};

static const int32_t g_baseline_b2[4] = { 10, -25, 50, -15 };

#endif /* AI_BMC_AI_MLP_BASELINE_WEIGHTS_H */
