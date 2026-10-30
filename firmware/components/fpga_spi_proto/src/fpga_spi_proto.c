#include "fpga_spi_proto.h"

#include <string.h>

size_t fpga_spi_build_write_dram(
    uint16_t addr,
    const uint8_t *data,
    size_t data_len,
    uint8_t *out_tx,
    size_t out_cap)
{
    if (out_tx == NULL || (data_len > 0U && data == NULL)) {
        return 0U;
    }
    size_t total = FPGA_WRITE_HEADER_BYTES + data_len;
    if (out_cap < total) {
        return 0U;
    }
    out_tx[0] = FPGA_CMD_WRITE_DRAM;
    out_tx[1] = (uint8_t)((addr >> 8) & 0xFFU);
    out_tx[2] = (uint8_t)(addr & 0xFFU);
    if (data_len > 0U) {
        memcpy(&out_tx[FPGA_WRITE_HEADER_BYTES], data, data_len);
    }
    return total;
}

size_t fpga_spi_build_read_dram(
    uint16_t addr,
    size_t read_len,
    uint8_t *out_tx,
    size_t out_cap)
{
    if (out_tx == NULL) {
        return 0U;
    }
    size_t total = FPGA_READ_HEADER_BYTES + read_len;
    if (out_cap < total) {
        return 0U;
    }
    out_tx[0] = FPGA_CMD_READ_DRAM;
    out_tx[1] = (uint8_t)((addr >> 8) & 0xFFU);
    out_tx[2] = (uint8_t)(addr & 0xFFU);
    memset(&out_tx[3], 0x00, 1U + read_len);
    return total;
}

size_t fpga_spi_build_write_ctrl(uint8_t ctrl_byte, uint8_t out_tx[2])
{
    if (out_tx == NULL) {
        return 0U;
    }
    out_tx[0] = FPGA_CMD_WRITE_CTRL;
    out_tx[1] = ctrl_byte;
    return 2U;
}

size_t fpga_spi_build_read_status(uint8_t out_tx[FPGA_STATUS_FRAME_BYTES])
{
    if (out_tx == NULL) {
        return 0U;
    }
    memset(out_tx, 0x00, FPGA_STATUS_FRAME_BYTES);
    out_tx[0] = FPGA_CMD_READ_STATUS;
    return FPGA_STATUS_FRAME_BYTES;
}

bool fpga_spi_parse_status(const uint8_t rx[FPGA_STATUS_FRAME_BYTES], fpga_spi_status_t *out)
{
    if (rx == NULL || out == NULL) {
        return false;
    }
    uint8_t st = rx[2];
    out->raw_status = st;
    out->done = (st & FPGA_STATUS_DONE_MASK) != 0U;
    out->start_req = (st & FPGA_STATUS_START_REQ_MASK) != 0U;
    out->mode_simd = (st & FPGA_STATUS_MODE_SIMD_MASK) != 0U;
    out->cs_busy = (st & FPGA_STATUS_CS_BUSY_MASK) != 0U;
    out->rx_count = rx[3];
    out->hw_id = rx[4];
    return true;
}

uint32_t fpga_spi_read_le32(const uint8_t b[4])
{
    return (uint32_t)b[0] |
           ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) |
           ((uint32_t)b[3] << 24);
}

bool fpga_spi_parse_bench_out(const uint8_t *data, size_t len, fpga_bench_out_t *out)
{
    if (data == NULL || out == NULL || len < FPGA_BENCH_READ_BYTES) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->scalar_cycles = fpga_spi_read_le32(&data[0x00]);
    out->simd_cycles = fpga_spi_read_le32(&data[0x04]);
    out->scalar_instret = fpga_spi_read_le32(&data[0x08]);
    out->simd_instret = fpga_spi_read_le32(&data[0x0C]);
    out->pred_class = fpga_spi_read_le32(&data[0x10]);
    out->match_ok = fpga_spi_read_le32(&data[0x14]);
    out->scores[0] = (int32_t)fpga_spi_read_le32(&data[0x18]);
    out->scores[1] = (int32_t)fpga_spi_read_le32(&data[0x1C]);
    out->scores[2] = (int32_t)fpga_spi_read_le32(&data[0x20]);
    out->scores[3] = (int32_t)fpga_spi_read_le32(&data[0x24]);
    out->ready_magic = fpga_spi_read_le32(&data[0x28]);
    out->host_infers = fpga_spi_read_le32(&data[0x2C]);
    if (len >= FPGA_BENCH_OUT_BYTES) {
        out->vga_magic = fpga_spi_read_le32(&data[0x30]);
    }
    return true;
}
