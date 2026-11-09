#ifndef AI_BMC_SPI_STRESS_TEST_H
#define AI_BMC_SPI_STRESS_TEST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int (*set_clock_hz)(void *ctx, int clock_hz);
    int (*xfer)(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len, bool mid_frame_cs_abort);
    bool (*wait_done)(void *ctx, uint32_t timeout_ms);
} spi_stress_ops_t;

typedef struct {
    uint32_t iterations;
    uint32_t dram_bursts_passed;
    uint32_t infer_bursts_passed;
    uint32_t error_injections_passed;
    uint32_t failures;
} spi_stress_report_t;

/** Run constrained-random SPI stress and error-injection regression. Returns 0 if failures == 0. */
int spi_stress_run(
    const spi_stress_ops_t *ops,
    void *ctx,
    uint32_t iterations,
    uint32_t seed,
    spi_stress_report_t *out_report);

#ifdef __cplusplus
}
#endif

#endif /* AI_BMC_SPI_STRESS_TEST_H */
