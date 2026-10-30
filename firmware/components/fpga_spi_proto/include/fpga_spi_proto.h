#ifndef AI_BMC_FPGA_SPI_PROTO_H
#define AI_BMC_FPGA_SPI_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Exact SPI Opcodes from RISCV-FPGA rtl/spi_slave.sv */
#define FPGA_CMD_WRITE_DRAM  0x01U
#define FPGA_CMD_READ_DRAM   0x02U
#define FPGA_CMD_WRITE_CTRL  0x03U
#define FPGA_CMD_READ_STATUS 0x04U

#define FPGA_CTRL_START_REQ  (1U << 0)
#define FPGA_CTRL_MODE_SIMD  (1U << 1)
#define FPGA_CTRL_CLEAR_DONE (1U << 2)

#define FPGA_STATUS_DONE_MASK      (1U << 0)
#define FPGA_STATUS_START_REQ_MASK (1U << 1)
#define FPGA_STATUS_MODE_SIMD_MASK (1U << 2)
#define FPGA_STATUS_CS_BUSY_MASK   (1U << 3)

#define FPGA_HW_ID_EXPECTED    0xA1U
#define FPGA_READY_MAGIC       0x600DA144U
#define FPGA_VGA_MAGIC         0x56474131U

#define FPGA_ADDR_BENCH_OUT    0x0000U
#define FPGA_ADDR_SPI_IN_BUF   0x0100U
#define FPGA_BENCH_OUT_BYTES   52U /* 13 x 32-bit words (BENCH_OUT[0..12]) */
#define FPGA_BENCH_READ_BYTES  48U /* BENCH_OUT[0..11] */
#define FPGA_INPUT_BYTES       64U

#define FPGA_WRITE_HEADER_BYTES 3U
#define FPGA_READ_HEADER_BYTES  4U /* opcode + addr_hi + addr_lo + 1 dummy turnaround byte */
#define FPGA_STATUS_FRAME_BYTES 5U

typedef struct {
    bool done;
    bool start_req;
    bool mode_simd;
    bool cs_busy;
    uint8_t raw_status;
    uint8_t rx_count;
    uint8_t hw_id;
} fpga_spi_status_t;

typedef struct {
    uint32_t scalar_cycles;
    uint32_t simd_cycles;
    uint32_t scalar_instret;
    uint32_t simd_instret;
    uint32_t pred_class;
    uint32_t match_ok;
    int32_t scores[4];
    uint32_t ready_magic;
    uint32_t host_infers;
    uint32_t vga_magic;
} fpga_bench_out_t;

/** Build a 0x01 CMD_WRITE_DRAM TX frame. Returns total byte length (3 + data_len), or 0 on error. */
size_t fpga_spi_build_write_dram(
    uint16_t addr,
    const uint8_t *data,
    size_t data_len,
    uint8_t *out_tx,
    size_t out_cap);

/** Build a 0x02 CMD_READ_DRAM TX frame. Returns total byte length (4 + read_len), or 0 on error. */
size_t fpga_spi_build_read_dram(
    uint16_t addr,
    size_t read_len,
    uint8_t *out_tx,
    size_t out_cap);

/** Build a 0x03 CMD_WRITE_CTRL TX frame (2 bytes). */
size_t fpga_spi_build_write_ctrl(uint8_t ctrl_byte, uint8_t out_tx[2]);

/** Build a 0x04 CMD_READ_STATUS TX frame (5 bytes). */
size_t fpga_spi_build_read_status(uint8_t out_tx[FPGA_STATUS_FRAME_BYTES]);

/** Decode 5-byte MISO response from CMD_READ_STATUS. */
bool fpga_spi_parse_status(const uint8_t rx[FPGA_STATUS_FRAME_BYTES], fpga_spi_status_t *out);

/** Decode little-endian 32-bit word from a 4-byte buffer. */
uint32_t fpga_spi_read_le32(const uint8_t b[4]);

/** Decode BENCH_OUT[0..11] (48 bytes) or BENCH_OUT[0..12] (52 bytes) into struct. */
bool fpga_spi_parse_bench_out(const uint8_t *data, size_t len, fpga_bench_out_t *out);

#ifdef __cplusplus
}
#endif

#endif /* AI_BMC_FPGA_SPI_PROTO_H */
