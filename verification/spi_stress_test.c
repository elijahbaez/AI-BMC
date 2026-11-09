#include "spi_stress_test.h"
#include "fpga_spi_proto.h"

#include <string.h>

#define STRESS_SAFE_ADDR_MIN 0x0200U
#define STRESS_SAFE_ADDR_MAX 0x7F00U
#define STRESS_CANARY_ADDR   0x0300U

static uint32_t xorshift32(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static int check_link_alive(const spi_stress_ops_t *ops, void *ctx)
{
    uint8_t tx[FPGA_STATUS_FRAME_BYTES];
    uint8_t rx[FPGA_STATUS_FRAME_BYTES] = {0};
    fpga_spi_build_read_status(tx);
    if (ops->xfer(ctx, tx, rx, sizeof(tx), false) != 0) {
        return -1;
    }
    fpga_spi_status_t st;
    if (!fpga_spi_parse_status(rx, &st) || st.hw_id != FPGA_HW_ID_EXPECTED) {
        return -1;
    }

    uint8_t rtx[FPGA_READ_HEADER_BYTES + 4U];
    uint8_t rrx[FPGA_READ_HEADER_BYTES + 4U] = {0};
    fpga_spi_build_read_dram(0x0028U, 4U, rtx, sizeof(rtx));
    if (ops->xfer(ctx, rtx, rrx, sizeof(rtx), false) != 0) {
        return -1;
    }
    if (fpga_spi_read_le32(&rrx[FPGA_READ_HEADER_BYTES]) != FPGA_READY_MAGIC) {
        return -1;
    }
    return 0;
}

int spi_stress_run(
    const spi_stress_ops_t *ops,
    void *ctx,
    uint32_t iterations,
    uint32_t seed,
    spi_stress_report_t *out_report)
{
    if (ops == NULL || ops->set_clock_hz == NULL || ops->xfer == NULL ||
        ops->wait_done == NULL || out_report == NULL || iterations == 0U) {
        return -1;
    }

    memset(out_report, 0, sizeof(*out_report));
    out_report->iterations = iterations;

    static const int sclk_table[] = {
        100000, 1000000, 4000000, 8000000, 10000000, 12000000
    };
    const size_t sclk_count = sizeof(sclk_table) / sizeof(sclk_table[0]);

    uint32_t rng = (seed == 0U) ? 0xA1B3C5D7U : seed;

    if (check_link_alive(ops, ctx) != 0) {
        out_report->failures++;
        return -1;
    }

    uint8_t tx[128];
    uint8_t rx[128];
    uint8_t payload[64];

    for (uint32_t i = 0; i < iterations; ++i) {
        int clk_hz = sclk_table[i % sclk_count];
        if (ops->set_clock_hz(ctx, clk_hz) != 0) {
            out_report->failures++;
            continue;
        }

        /* 1. Constrained-random DRAM write + readback in safe window [0x0200..0x7F00]. */
        uint16_t addr = (uint16_t)(STRESS_SAFE_ADDR_MIN +
                                   (xorshift32(&rng) % (STRESS_SAFE_ADDR_MAX - STRESS_SAFE_ADDR_MIN)));
        size_t len = (size_t)(1U + (xorshift32(&rng) % 64U));
        for (size_t k = 0; k < len; ++k) {
            payload[k] = (uint8_t)(xorshift32(&rng) & 0xFFU);
        }

        size_t wlen = fpga_spi_build_write_dram(addr, payload, len, tx, sizeof(tx));
        size_t rlen = fpga_spi_build_read_dram(addr, len, tx, sizeof(tx));
        (void)rlen;

        wlen = fpga_spi_build_write_dram(addr, payload, len, tx, sizeof(tx));
        if (ops->xfer(ctx, tx, rx, wlen, false) != 0) {
            out_report->failures++;
            continue;
        }

        rlen = fpga_spi_build_read_dram(addr, len, tx, sizeof(tx));
        if (ops->xfer(ctx, tx, rx, rlen, false) != 0 ||
            memcmp(&rx[FPGA_READ_HEADER_BYTES], payload, len) != 0) {
            out_report->failures++;
        } else {
            out_report->dram_bursts_passed++;
        }

        /* 2. Back-to-back inference burst every 4th iteration. */
        if ((i % 4U) == 0U) {
            for (size_t k = 0; k < FPGA_INPUT_BYTES; ++k) {
                payload[k] = (uint8_t)(int8_t)((int32_t)(xorshift32(&rng) % 96U) - 48);
            }
            wlen = fpga_spi_build_write_dram(FPGA_ADDR_SPI_IN_BUF, payload, FPGA_INPUT_BYTES, tx, sizeof(tx));
            if (ops->xfer(ctx, tx, rx, wlen, false) != 0) {
                out_report->failures++;
                continue;
            }
            fpga_spi_build_write_ctrl((uint8_t)(FPGA_CTRL_START_REQ | FPGA_CTRL_MODE_SIMD), tx);
            if (ops->xfer(ctx, tx, rx, 2U, false) != 0 || !ops->wait_done(ctx, 25U)) {
                out_report->failures++;
                continue;
            }
            rlen = fpga_spi_build_read_dram(FPGA_ADDR_BENCH_OUT, FPGA_BENCH_READ_BYTES, tx, sizeof(tx));
            fpga_bench_out_t bench;
            if (ops->xfer(ctx, tx, rx, rlen, false) != 0 ||
                !fpga_spi_parse_bench_out(&rx[FPGA_READ_HEADER_BYTES], FPGA_BENCH_READ_BYTES, &bench) ||
                bench.ready_magic != FPGA_READY_MAGIC ||
                bench.match_ok != 1U) {
                out_report->failures++;
            } else {
                out_report->infer_bursts_passed++;
            }
        }

        /* 3. Protocol error-injection: mid-frame CS_n abort + malformed opcodes + recovery. */
        if ((i % 5U) == 0U) {
            static const uint8_t canary[4] = {0xA5, 0x5A, 0x3C, 0xC3};
            static const uint8_t poison[4] = {0xDE, 0xAD, 0xBE, 0xEF};
            static const uint8_t bad_ops[4] = {0x00, 0x05, 0x7E, 0xFF};

            wlen = fpga_spi_build_write_dram(STRESS_CANARY_ADDR, canary, sizeof(canary), tx, sizeof(tx));
            (void)ops->xfer(ctx, tx, rx, wlen, false);

            /* Aborted mid-frame write must NOT overwrite canary. */
            wlen = fpga_spi_build_write_dram(STRESS_CANARY_ADDR, poison, sizeof(poison), tx, sizeof(tx));
            (void)ops->xfer(ctx, tx, rx, wlen, true);

            /* Malformed opcode must NOT corrupt DRAM or lock bus. */
            tx[0] = bad_ops[(i / 5U) % 4U];
            tx[1] = 0x12;
            tx[2] = 0x34;
            tx[3] = 0x56;
            (void)ops->xfer(ctx, tx, rx, 4U, false);

            rlen = fpga_spi_build_read_dram(STRESS_CANARY_ADDR, sizeof(canary), tx, sizeof(tx));
            if (ops->xfer(ctx, tx, rx, rlen, false) != 0 ||
                memcmp(&rx[FPGA_READ_HEADER_BYTES], canary, sizeof(canary)) != 0 ||
                check_link_alive(ops, ctx) != 0) {
                out_report->failures++;
            } else {
                out_report->error_injections_passed++;
            }
        }
    }

    (void)ops->set_clock_hz(ctx, 8000000);
    return (out_report->failures == 0U) ? 0 : -1;
}
