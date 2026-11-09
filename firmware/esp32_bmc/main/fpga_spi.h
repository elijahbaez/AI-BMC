#ifndef AI_BMC_FPGA_SPI_H
#define AI_BMC_FPGA_SPI_H

#include "ai_mlp.h"
#include "esp_err.h"
#include "fpga_spi_proto.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool link_ok;
    bool ready_magic_ok;
    bool vga_magic_ok;
    fpga_spi_status_t status;
    uint32_t ready_magic;
    uint32_t vga_magic;
    uint32_t host_infers;
} fpga_probe_info_t;

typedef struct {
    bool success;
    bool used_irq;
    uint32_t simd_cycles;
    uint32_t scalar_cycles;
    uint32_t pred_class;
    uint32_t match_ok;
    int32_t scores[AI_MLP_N_OUT];
    uint32_t host_infers;
    uint32_t roundtrip_us;
} fpga_infer_result_t;

typedef struct {
    uint32_t iterations;
    uint32_t fpga_ok_count;
    uint32_t parity_matches;
    uint32_t avg_local_us;
    uint32_t avg_local_cycles;
    uint32_t avg_fpga_simd_us;
    uint32_t avg_fpga_simd_cycles;
    uint32_t avg_fpga_scalar_us;
    uint32_t avg_fpga_scalar_cycles;
} fpga_benchmark_report_t;

esp_err_t fpga_spi_init(void);
esp_err_t fpga_spi_set_clock_hz(int clock_hz);
esp_err_t fpga_spi_raw_txrx(const uint8_t *tx, uint8_t *rx, size_t len);
esp_err_t fpga_spi_write_dram(uint16_t addr, const uint8_t *data, size_t len);
esp_err_t fpga_spi_read_dram(uint16_t addr, uint8_t *out_data, size_t len);
esp_err_t fpga_spi_write_ctrl(uint8_t ctrl_byte);
esp_err_t fpga_spi_read_status(fpga_spi_status_t *out_status);

esp_err_t fpga_spi_probe(fpga_probe_info_t *out_info);
esp_err_t fpga_spi_infer(const int8_t input[AI_MLP_N_IN], bool simd_mode, fpga_infer_result_t *out_result);
bool fpga_spi_offload_hook(
    const int8_t features[AI_MLP_N_IN],
    int32_t out_scores[AI_MLP_N_OUT],
    uint32_t *out_cycles);
esp_err_t fpga_spi_benchmark(uint32_t iterations, fpga_benchmark_report_t *out_report);
esp_err_t fpga_spi_run_stress_suite(uint32_t iterations, void *out_stress_report);

#ifdef __cplusplus
}
#endif

#endif /* AI_BMC_FPGA_SPI_H */
