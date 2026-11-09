#include "ai_mlp.h"
#include "fpga_spi_proto.h"
#include "spi_stress_test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t dram[65536];
    bool done_q;
    bool start_req_q;
    bool mode_simd_q;
    uint8_t rx_count_q;
    uint32_t host_infers;
    int last_clock_hz;
} sim_fpga_t;

static void write_le32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)((v >> 8) & 0xFFU);
    dst[2] = (uint8_t)((v >> 16) & 0xFFU);
    dst[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static int sim_set_clock_hz(void *ctx, int clock_hz)
{
    sim_fpga_t *s = (sim_fpga_t *)ctx;
    if (clock_hz < 100000 || clock_hz > 12000000) {
        return -1;
    }
    s->last_clock_hz = clock_hz;
    return 0;
}

static void sim_run_infer(sim_fpga_t *s)
{
    ai_mlp_model_t m = ai_mlp_get_model(AI_MLP_WEIGHTS_FPGA_BASELINE);
    int32_t scores[4] = {0};
    ai_mlp_infer(&m, (const int8_t *)&s->dram[FPGA_ADDR_SPI_IN_BUF], scores);
    s->host_infers++;
    write_le32(&s->dram[0x0000], 13275U);
    write_le32(&s->dram[0x0004], 1945U);
    write_le32(&s->dram[0x0010], ai_mlp_argmax(scores));
    write_le32(&s->dram[0x0014], 1U);
    for (int i = 0; i < 4; ++i) {
        write_le32(&s->dram[0x0018 + i * 4], (uint32_t)scores[i]);
    }
    write_le32(&s->dram[0x0028], FPGA_READY_MAGIC);
    write_le32(&s->dram[0x002C], s->host_infers);
    write_le32(&s->dram[0x0030], FPGA_VGA_MAGIC);
    s->start_req_q = false;
    s->done_q = true;
}

static int sim_xfer(
    void *ctx,
    const uint8_t *tx,
    uint8_t *rx,
    size_t len,
    bool mid_frame_cs_abort)
{
    sim_fpga_t *s = (sim_fpga_t *)ctx;
    if (rx != NULL) {
        memset(rx, 0, len);
    }
    if (len == 0U || mid_frame_cs_abort) {
        return 0;
    }

    uint8_t op = tx[0];
    if (op == FPGA_CMD_WRITE_DRAM && len >= FPGA_WRITE_HEADER_BYTES) {
        uint16_t addr = (uint16_t)(((uint16_t)tx[1] << 8) | tx[2]);
        for (size_t i = FPGA_WRITE_HEADER_BYTES; i < len; ++i) {
            s->dram[(uint16_t)(addr + (i - FPGA_WRITE_HEADER_BYTES))] = tx[i];
            s->rx_count_q++;
        }
    } else if (op == FPGA_CMD_READ_DRAM && len >= FPGA_READ_HEADER_BYTES && rx != NULL) {
        uint16_t addr = (uint16_t)(((uint16_t)tx[1] << 8) | tx[2]);
        for (size_t i = FPGA_READ_HEADER_BYTES; i < len; ++i) {
            rx[i] = s->dram[(uint16_t)(addr + (i - FPGA_READ_HEADER_BYTES))];
        }
    } else if (op == FPGA_CMD_WRITE_CTRL && len >= 2U) {
        uint8_t ctrl = tx[1];
        s->mode_simd_q = (ctrl & FPGA_CTRL_MODE_SIMD) != 0U;
        if (ctrl & FPGA_CTRL_START_REQ) {
            s->start_req_q = true;
            s->done_q = false;
            sim_run_infer(s);
        } else if (ctrl & FPGA_CTRL_CLEAR_DONE) {
            s->done_q = false;
        }
    } else if (op == FPGA_CMD_READ_STATUS && rx != NULL && len >= 5U) {
        rx[2] = (uint8_t)((s->done_q ? 1U : 0U) | (s->start_req_q ? 2U : 0U) | (s->mode_simd_q ? 4U : 0U));
        rx[3] = s->rx_count_q;
        rx[4] = FPGA_HW_ID_EXPECTED;
    }
    return 0;
}

static bool sim_wait_done(void *ctx, uint32_t timeout_ms)
{
    (void)timeout_ms;
    sim_fpga_t *s = (sim_fpga_t *)ctx;
    return s->done_q;
}

int main(void)
{
    sim_fpga_t sim;
    memset(&sim, 0, sizeof(sim));
    write_le32(&sim.dram[0x0028], FPGA_READY_MAGIC);
    write_le32(&sim.dram[0x0030], FPGA_VGA_MAGIC);

    spi_stress_ops_t ops = {
        .set_clock_hz = sim_set_clock_hz,
        .xfer = sim_xfer,
        .wait_done = sim_wait_done,
    };

    spi_stress_report_t report;
    int rc = spi_stress_run(&ops, &sim, 200U, 0x20261215U, &report);
    if (rc != 0 || report.failures != 0U ||
        report.dram_bursts_passed != 200U ||
        report.infer_bursts_passed != 50U ||
        report.error_injections_passed != 40U) {
        fprintf(stderr, "SPI stress test failed: rc=%d failures=%u dram=%u infer=%u err=%u\n",
                rc, report.failures, report.dram_bursts_passed,
                report.infer_bursts_passed, report.error_injections_passed);
        return 1;
    }

    printf("SPI stress test passed: iterations=%u dram=%u infer=%u err_inj=%u failures=%u\n",
           report.iterations, report.dram_bursts_passed,
           report.infer_bursts_passed, report.error_injections_passed, report.failures);
    return 0;
}
