#include "ai_mlp.h"
#include "ai_mlp_baseline_weights.h"
#include "fpga_spi_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ASSERT_TRUE(cond)                                                               \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            fprintf(stderr, "ASSERT_TRUE failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            exit(1);                                                                    \
        }                                                                               \
    } while (0)

#define ASSERT_EQ_U32(a, b)                                                             \
    do {                                                                                \
        uint32_t _va = (uint32_t)(a);                                                   \
        uint32_t _vb = (uint32_t)(b);                                                   \
        if (_va != _vb) {                                                               \
            fprintf(stderr, "ASSERT_EQ_U32 failed at %s:%d: 0x%08X != 0x%08X\n",        \
                    __FILE__, __LINE__, _va, _vb);                                      \
            exit(1);                                                                    \
        }                                                                               \
    } while (0)

typedef struct {
    uint8_t dram[65536];
    bool done_q;
    bool start_req_q;
    bool mode_simd_q;
    uint8_t rx_count_q;
    uint32_t host_infers;
} mock_fpga_slave_t;

static void write_le32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)((v >> 8) & 0xFFU);
    dst[2] = (uint8_t)((v >> 16) & 0xFFU);
    dst[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void mock_fpga_init(mock_fpga_slave_t *s)
{
    memset(s, 0, sizeof(*s));
    write_le32(&s->dram[0x0028], FPGA_READY_MAGIC);
    write_le32(&s->dram[0x0030], FPGA_VGA_MAGIC);
}

static void mock_fpga_run_soc_fw(mock_fpga_slave_t *s)
{
    if (!s->start_req_q) {
        return;
    }
    ai_mlp_model_t model = ai_mlp_get_model(AI_MLP_WEIGHTS_FPGA_BASELINE);
    const int8_t *x = (const int8_t *)&s->dram[FPGA_ADDR_SPI_IN_BUF];
    int32_t scores[4] = {0};
    ai_mlp_infer(&model, x, scores);
    uint32_t pred = ai_mlp_argmax(scores);

    s->host_infers++;
    write_le32(&s->dram[0x0000], 13275U);
    write_le32(&s->dram[0x0004], 1945U);
    write_le32(&s->dram[0x0008], 11200U);
    write_le32(&s->dram[0x000C], 1640U);
    write_le32(&s->dram[0x0010], pred);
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

static void mock_fpga_spi_xfer(
    mock_fpga_slave_t *s,
    const uint8_t *tx,
    uint8_t *rx,
    size_t len,
    bool abort_mid_frame)
{
    memset(rx, 0, len);
    if (len == 0U || abort_mid_frame) {
        /* Simulates CS_n rising early before full frame/command completes. */
        return;
    }

    uint8_t op = tx[0];
    if (op == FPGA_CMD_WRITE_DRAM) {
        if (len < FPGA_WRITE_HEADER_BYTES) return;
        uint16_t addr = (uint16_t)(((uint16_t)tx[1] << 8) | tx[2]);
        for (size_t i = FPGA_WRITE_HEADER_BYTES; i < len; ++i) {
            s->dram[(uint16_t)(addr + (i - FPGA_WRITE_HEADER_BYTES))] = tx[i];
            s->rx_count_q++;
        }
    } else if (op == FPGA_CMD_READ_DRAM) {
        if (len < FPGA_READ_HEADER_BYTES) return;
        uint16_t addr = (uint16_t)(((uint16_t)tx[1] << 8) | tx[2]);
        rx[3] = 0x00; /* 1 dummy turnaround byte */
        for (size_t i = FPGA_READ_HEADER_BYTES; i < len; ++i) {
            rx[i] = s->dram[(uint16_t)(addr + (i - FPGA_READ_HEADER_BYTES))];
        }
    } else if (op == FPGA_CMD_WRITE_CTRL) {
        if (len < 2U) return;
        uint8_t ctrl = tx[1];
        s->mode_simd_q = (ctrl & FPGA_CTRL_MODE_SIMD) != 0U;
        if (ctrl & FPGA_CTRL_START_REQ) {
            s->start_req_q = true;
            s->done_q = false;
            mock_fpga_run_soc_fw(s);
        } else if (ctrl & FPGA_CTRL_CLEAR_DONE) {
            s->done_q = false;
        }
    } else if (op == FPGA_CMD_READ_STATUS) {
        if (len >= 3U) {
            rx[2] = (uint8_t)((s->done_q ? 1U : 0U) |
                              (s->start_req_q ? 2U : 0U) |
                              (s->mode_simd_q ? 4U : 0U));
        }
        if (len >= 4U) {
            rx[3] = s->rx_count_q;
        }
        if (len >= 5U) {
            rx[4] = FPGA_HW_ID_EXPECTED;
        }
    }
}

static void test_status_and_full_offload_sequence(void)
{
    mock_fpga_slave_t fpga;
    mock_fpga_init(&fpga);

    uint8_t tx[80];
    uint8_t rx[80];

    /* 1. Startup handshake: CMD_READ_STATUS -> HW ID 0xA1 */
    ASSERT_EQ_U32(fpga_spi_build_read_status(tx), FPGA_STATUS_FRAME_BYTES);
    mock_fpga_spi_xfer(&fpga, tx, rx, FPGA_STATUS_FRAME_BYTES, false);
    fpga_spi_status_t st;
    ASSERT_TRUE(fpga_spi_parse_status(rx, &st));
    ASSERT_EQ_U32(st.hw_id, FPGA_HW_ID_EXPECTED);
    ASSERT_TRUE(!st.done);

    /* 2. Stream 64-byte INT8 input vector to 0x0100 */
    size_t wlen = fpga_spi_build_write_dram(
        FPGA_ADDR_SPI_IN_BUF,
        (const uint8_t *)g_baseline_default_input,
        FPGA_INPUT_BYTES,
        tx,
        sizeof(tx));
    ASSERT_EQ_U32(wlen, 67U);
    mock_fpga_spi_xfer(&fpga, tx, rx, wlen, false);

    /* 3. Trigger SIMD inference [0x03, 0x03] */
    ASSERT_EQ_U32(fpga_spi_build_write_ctrl(FPGA_CTRL_START_REQ | FPGA_CTRL_MODE_SIMD, tx), 2U);
    mock_fpga_spi_xfer(&fpga, tx, rx, 2U, false);

    /* 4. Poll status -> done == 1, rx_count == 64 */
    fpga_spi_build_read_status(tx);
    mock_fpga_spi_xfer(&fpga, tx, rx, FPGA_STATUS_FRAME_BYTES, false);
    ASSERT_TRUE(fpga_spi_parse_status(rx, &st));
    ASSERT_TRUE(st.done);
    ASSERT_TRUE(st.mode_simd);
    ASSERT_EQ_U32(st.rx_count, 64U);

    /* 5. Burst read 48 bytes BENCH_OUT[0..11] from 0x0000 */
    size_t rlen = fpga_spi_build_read_dram(FPGA_ADDR_BENCH_OUT, FPGA_BENCH_OUT_BYTES, tx, sizeof(tx));
    ASSERT_EQ_U32(rlen, 56U);
    mock_fpga_spi_xfer(&fpga, tx, rx, rlen, false);

    fpga_bench_out_t bench;
    ASSERT_TRUE(fpga_spi_parse_bench_out(&rx[FPGA_READ_HEADER_BYTES], FPGA_BENCH_OUT_BYTES, &bench));
    ASSERT_EQ_U32(bench.ready_magic, FPGA_READY_MAGIC);
    ASSERT_EQ_U32(bench.vga_magic, FPGA_VGA_MAGIC);
    ASSERT_EQ_U32(bench.simd_cycles, 1945U);
    ASSERT_EQ_U32(bench.scalar_cycles, 13275U);
    ASSERT_EQ_U32(bench.match_ok, 1U);
    ASSERT_EQ_U32(bench.host_infers, 1U);

    /* Verify bit-exact parity with local ESP32-S3 ai_mlp_infer */
    ai_mlp_model_t local = ai_mlp_get_model(AI_MLP_WEIGHTS_FPGA_BASELINE);
    int32_t local_scores[4] = {0};
    ai_mlp_infer(&local, g_baseline_default_input, local_scores);
    ASSERT_EQ_U32(bench.pred_class, ai_mlp_argmax(local_scores));
    for (int i = 0; i < 4; ++i) {
        ASSERT_EQ_U32((uint32_t)bench.scores[i], (uint32_t)local_scores[i]);
    }
}

static void test_malformed_and_abort_recovery(void)
{
    mock_fpga_slave_t fpga;
    mock_fpga_init(&fpga);

    uint8_t tx[32] = {0xFF, 0xAA, 0x55, 0x11};
    uint8_t rx[32] = {0};

    /* Malformed opcode 0xFF must not modify DRAM or trigger start_req */
    mock_fpga_spi_xfer(&fpga, tx, rx, 4U, false);
    /* Mid-frame CS_n abort on WRITE_DRAM must not modify DRAM */
    uint8_t payload[4] = {0xDE, 0xAD, 0xBE, 0xEF};
    size_t wlen = fpga_spi_build_write_dram(0x0200, payload, 4U, tx, sizeof(tx));
    mock_fpga_spi_xfer(&fpga, tx, rx, wlen, true);
    ASSERT_EQ_U32(fpga.dram[0x0200], 0U);

    /* Clean status query afterwards still succeeds */
    fpga_spi_build_read_status(tx);
    mock_fpga_spi_xfer(&fpga, tx, rx, FPGA_STATUS_FRAME_BYTES, false);
    fpga_spi_status_t st;
    ASSERT_TRUE(fpga_spi_parse_status(rx, &st));
    ASSERT_EQ_U32(st.hw_id, FPGA_HW_ID_EXPECTED);
}

int main(void)
{
    test_status_and_full_offload_sequence();
    test_malformed_and_abort_recovery();
    printf("All fpga_spi_proto unit tests passed.\n");
    return 0;
}
