#include "fpga_spi.h"

#include "ai_mlp_baseline_weights.h"
#include "board_pins.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_cpu.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "spi_stress_test.h"

#include <string.h>

static const char *TAG = "fpga_spi";

#define FPGA_SPI_HOST          SPI2_HOST
#define FPGA_SPI_MAX_XFER      4096
#define FPGA_DONE_TIMEOUT_MS   25U

static spi_device_handle_t s_spi_dev = NULL;
static SemaphoreHandle_t s_spi_mutex = NULL;
static SemaphoreHandle_t s_done_sem = NULL;
static bool s_initialized = false;
static int s_current_clk_hz = CONFIG_AIBMC_FPGA_SPI_CLK_HZ;

static void IRAM_ATTR fpga_done_isr(void *arg)
{
    (void)arg;
    BaseType_t woken = pdFALSE;
    if (s_done_sem != NULL) {
        xSemaphoreGiveFromISR(s_done_sem, &woken);
        if (woken == pdTRUE) {
            portYIELD_FROM_ISR();
        }
    }
}

static esp_err_t add_spi_device_locked(int clock_hz)
{
    if (s_spi_dev != NULL) {
        (void)spi_bus_remove_device(s_spi_dev);
        s_spi_dev = NULL;
    }
    spi_device_interface_config_t devcfg = {
        .clock_speed_hz = clock_hz,
        .mode = 0,
        .spics_io_num = AIBMC_PIN_FPGA_CS_N,
        .queue_size = 4,
    };
    esp_err_t err = spi_bus_add_device(FPGA_SPI_HOST, &devcfg, &s_spi_dev);
    if (err == ESP_OK) {
        s_current_clk_hz = clock_hz;
    }
    return err;
}

esp_err_t fpga_spi_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    s_spi_mutex = xSemaphoreCreateMutex();
    s_done_sem = xSemaphoreCreateBinary();
    if (s_spi_mutex == NULL || s_done_sem == NULL) {
        return ESP_ERR_NO_MEM;
    }

    gpio_config_t irq_cfg = {
        .pin_bit_mask = (1ULL << AIBMC_PIN_FPGA_DONE_IRQ),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_POSEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&irq_cfg));

    esp_err_t isr_err = gpio_install_isr_service(0);
    if (isr_err != ESP_OK && isr_err != ESP_ERR_INVALID_STATE) {
        return isr_err;
    }
    ESP_ERROR_CHECK(gpio_isr_handler_add(AIBMC_PIN_FPGA_DONE_IRQ, fpga_done_isr, NULL));

    spi_bus_config_t buscfg = {
        .mosi_io_num = AIBMC_PIN_FPGA_MOSI,
        .miso_io_num = AIBMC_PIN_FPGA_MISO,
        .sclk_io_num = AIBMC_PIN_FPGA_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = FPGA_SPI_MAX_XFER,
    };
    esp_err_t err = spi_bus_initialize(FPGA_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        return err;
    }

    err = add_spi_device_locked(CONFIG_AIBMC_FPGA_SPI_CLK_HZ);
    if (err != ESP_OK) {
        return err;
    }

    s_initialized = true;
    ESP_LOGI(TAG, "FPGA SPI Master ready (CS=%d MOSI=%d MISO=%d SCLK=%d IRQ=%d @ %d Hz)",
             AIBMC_PIN_FPGA_CS_N, AIBMC_PIN_FPGA_MOSI, AIBMC_PIN_FPGA_MISO,
             AIBMC_PIN_FPGA_SCLK, AIBMC_PIN_FPGA_DONE_IRQ, s_current_clk_hz);
    return ESP_OK;
}

esp_err_t fpga_spi_set_clock_hz(int clock_hz)
{
    if (!s_initialized || clock_hz < 100000 || clock_hz > 14000000) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(s_spi_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = add_spi_device_locked(clock_hz);
    xSemaphoreGive(s_spi_mutex);
    return err;
}

static esp_err_t txrx_locked(const uint8_t *tx, uint8_t *rx, size_t len)
{
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length = len * 8U;
    t.tx_buffer = tx;
    t.rx_buffer = rx;
    return spi_device_transmit(s_spi_dev, &t);
}

esp_err_t fpga_spi_raw_txrx(const uint8_t *tx, uint8_t *rx, size_t len)
{
    if (!s_initialized || tx == NULL || len == 0U || len > FPGA_SPI_MAX_XFER) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(s_spi_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = txrx_locked(tx, rx, len);
    xSemaphoreGive(s_spi_mutex);
    return err;
}

esp_err_t fpga_spi_write_dram(uint16_t addr, const uint8_t *data, size_t len)
{
    if (!s_initialized || data == NULL || len == 0U || (len + FPGA_WRITE_HEADER_BYTES) > FPGA_SPI_MAX_XFER) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t stack_tx[128];
    uint8_t *tx = stack_tx;
    bool heap_alloc = false;
    if ((len + FPGA_WRITE_HEADER_BYTES) > sizeof(stack_tx)) {
        tx = (uint8_t *)malloc(len + FPGA_WRITE_HEADER_BYTES);
        if (tx == NULL) {
            return ESP_ERR_NO_MEM;
        }
        heap_alloc = true;
    }

    size_t frame_len = fpga_spi_build_write_dram(addr, data, len, tx, len + FPGA_WRITE_HEADER_BYTES);
    esp_err_t err = fpga_spi_raw_txrx(tx, NULL, frame_len);
    if (heap_alloc) {
        free(tx);
    }
    return err;
}

esp_err_t fpga_spi_read_dram(uint16_t addr, uint8_t *out_data, size_t len)
{
    if (!s_initialized || out_data == NULL || len == 0U || (len + FPGA_READ_HEADER_BYTES) > FPGA_SPI_MAX_XFER) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t frame_len = len + FPGA_READ_HEADER_BYTES;
    uint8_t stack_tx[128];
    uint8_t stack_rx[128];
    uint8_t *tx = stack_tx;
    uint8_t *rx = stack_rx;
    bool heap_alloc = false;

    if (frame_len > sizeof(stack_tx)) {
        tx = (uint8_t *)malloc(frame_len);
        rx = (uint8_t *)malloc(frame_len);
        if (tx == NULL || rx == NULL) {
            free(tx);
            free(rx);
            return ESP_ERR_NO_MEM;
        }
        heap_alloc = true;
    }

    (void)fpga_spi_build_read_dram(addr, len, tx, frame_len);
    esp_err_t err = fpga_spi_raw_txrx(tx, rx, frame_len);
    if (err == ESP_OK) {
        memcpy(out_data, &rx[FPGA_READ_HEADER_BYTES], len);
    }
    if (heap_alloc) {
        free(tx);
        free(rx);
    }
    return err;
}

esp_err_t fpga_spi_write_ctrl(uint8_t ctrl_byte)
{
    uint8_t tx[2];
    (void)fpga_spi_build_write_ctrl(ctrl_byte, tx);
    return fpga_spi_raw_txrx(tx, NULL, sizeof(tx));
}

esp_err_t fpga_spi_read_status(fpga_spi_status_t *out_status)
{
    if (!s_initialized || out_status == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t tx[FPGA_STATUS_FRAME_BYTES];
    uint8_t rx[FPGA_STATUS_FRAME_BYTES] = {0};
    (void)fpga_spi_build_read_status(tx);

    esp_err_t err = fpga_spi_raw_txrx(tx, rx, sizeof(tx));
    if (err == ESP_OK) {
        (void)fpga_spi_parse_status(rx, out_status);
    }
    return err;
}

esp_err_t fpga_spi_probe(fpga_probe_info_t *out_info)
{
    if (!s_initialized || out_info == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_info, 0, sizeof(*out_info));

    esp_err_t err = fpga_spi_read_status(&out_info->status);
    if (err != ESP_OK) {
        return err;
    }
    out_info->link_ok = (out_info->status.hw_id == FPGA_HW_ID_EXPECTED);

    uint8_t bench_raw[FPGA_BENCH_OUT_BYTES] = {0};
    err = fpga_spi_read_dram(FPGA_ADDR_BENCH_OUT, bench_raw, sizeof(bench_raw));
    if (err != ESP_OK) {
        return err;
    }

    fpga_bench_out_t bench;
    if (fpga_spi_parse_bench_out(bench_raw, sizeof(bench_raw), &bench)) {
        out_info->ready_magic = bench.ready_magic;
        out_info->vga_magic = bench.vga_magic;
        out_info->host_infers = bench.host_infers;
        out_info->ready_magic_ok = (bench.ready_magic == FPGA_READY_MAGIC);
        out_info->vga_magic_ok = (bench.vga_magic == FPGA_VGA_MAGIC);
    }
    return ESP_OK;
}

esp_err_t fpga_spi_infer(const int8_t input[AI_MLP_N_IN], bool simd_mode, fpga_infer_result_t *out_result)
{
    if (!s_initialized || input == NULL || out_result == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_result, 0, sizeof(*out_result));

    uint64_t t0 = (uint64_t)esp_timer_get_time();

    esp_err_t err = fpga_spi_write_dram(FPGA_ADDR_SPI_IN_BUF, (const uint8_t *)input, AI_MLP_N_IN);
    if (err != ESP_OK) {
        return err;
    }

    (void)xSemaphoreTake(s_done_sem, 0);
    uint8_t ctrl = (uint8_t)(FPGA_CTRL_START_REQ | (simd_mode ? FPGA_CTRL_MODE_SIMD : 0U));
    err = fpga_spi_write_ctrl(ctrl);
    if (err != ESP_OK) {
        return err;
    }

    bool done = false;
    if (xSemaphoreTake(s_done_sem, pdMS_TO_TICKS(FPGA_DONE_TIMEOUT_MS)) == pdTRUE) {
        done = true;
        out_result->used_irq = true;
    } else {
        /* Fallback poll in case DONE_IRQ line isn't wired or level was already high. */
        for (int attempt = 0; attempt < 25; ++attempt) {
            fpga_spi_status_t st;
            if (fpga_spi_read_status(&st) == ESP_OK && st.hw_id == FPGA_HW_ID_EXPECTED && st.done) {
                done = true;
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(1));
        }
    }

    if (!done) {
        return ESP_ERR_TIMEOUT;
    }

    uint8_t bench_raw[FPGA_BENCH_READ_BYTES] = {0};
    err = fpga_spi_read_dram(FPGA_ADDR_BENCH_OUT, bench_raw, sizeof(bench_raw));
    if (err != ESP_OK) {
        return err;
    }

    fpga_bench_out_t bench;
    if (!fpga_spi_parse_bench_out(bench_raw, sizeof(bench_raw), &bench) ||
        bench.ready_magic != FPGA_READY_MAGIC) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    uint64_t t1 = (uint64_t)esp_timer_get_time();
    out_result->success = true;
    out_result->simd_cycles = bench.simd_cycles;
    out_result->scalar_cycles = bench.scalar_cycles;
    out_result->pred_class = bench.pred_class;
    out_result->match_ok = bench.match_ok;
    memcpy(out_result->scores, bench.scores, sizeof(out_result->scores));
    out_result->host_infers = bench.host_infers;
    out_result->roundtrip_us = (uint32_t)(t1 - t0);
    return ESP_OK;
}

bool fpga_spi_offload_hook(
    const int8_t features[AI_MLP_N_IN],
    int32_t out_scores[AI_MLP_N_OUT],
    uint32_t *out_cycles)
{
    fpga_infer_result_t res;
    if (fpga_spi_infer(features, true, &res) != ESP_OK || !res.success) {
        return false;
    }
    memcpy(out_scores, res.scores, sizeof(int32_t) * AI_MLP_N_OUT);
    if (out_cycles != NULL) {
        *out_cycles = res.simd_cycles;
    }
    return true;
}

esp_err_t fpga_spi_benchmark(uint32_t iterations, fpga_benchmark_report_t *out_report)
{
    if (!s_initialized || iterations == 0U || out_report == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_report, 0, sizeof(*out_report));
    out_report->iterations = iterations;

    ai_mlp_model_t local_model = ai_mlp_get_model(AI_MLP_WEIGHTS_FPGA_BASELINE);
    uint64_t sum_local_us = 0, sum_local_cyc = 0;
    uint64_t sum_simd_us = 0, sum_simd_cyc = 0;
    uint64_t sum_scalar_us = 0, sum_scalar_cyc = 0;

    for (uint32_t i = 0; i < iterations; ++i) {
        int32_t local_scores[AI_MLP_N_OUT] = {0};
        uint64_t l_t0 = (uint64_t)esp_timer_get_time();
        uint32_t c0 = esp_cpu_get_cycle_count();
        ai_mlp_infer(&local_model, g_baseline_default_input, local_scores);
        uint32_t c1 = esp_cpu_get_cycle_count();
        uint64_t l_t1 = (uint64_t)esp_timer_get_time();
        sum_local_us += (l_t1 - l_t0);
        sum_local_cyc += (c1 - c0);

        fpga_infer_result_t simd_res;
        if (fpga_spi_infer(g_baseline_default_input, true, &simd_res) == ESP_OK && simd_res.success) {
            out_report->fpga_ok_count++;
            sum_simd_us += simd_res.roundtrip_us;
            sum_simd_cyc += simd_res.simd_cycles;

            bool scores_equal = true;
            for (int k = 0; k < 4; ++k) {
                if (simd_res.scores[k] != local_scores[k]) {
                    scores_equal = false;
                }
            }
            if (scores_equal && simd_res.pred_class == ai_mlp_argmax(local_scores)) {
                out_report->parity_matches++;
            }
        }

        fpga_infer_result_t scalar_res;
        if (fpga_spi_infer(g_baseline_default_input, false, &scalar_res) == ESP_OK && scalar_res.success) {
            sum_scalar_us += scalar_res.roundtrip_us;
            sum_scalar_cyc += scalar_res.scalar_cycles;
        }
    }

    out_report->avg_local_us = (uint32_t)(sum_local_us / iterations);
    out_report->avg_local_cycles = (uint32_t)(sum_local_cyc / iterations);
    if (out_report->fpga_ok_count > 0U) {
        out_report->avg_fpga_simd_us = (uint32_t)(sum_simd_us / out_report->fpga_ok_count);
        out_report->avg_fpga_simd_cycles = (uint32_t)(sum_simd_cyc / out_report->fpga_ok_count);
        out_report->avg_fpga_scalar_us = (uint32_t)(sum_scalar_us / out_report->fpga_ok_count);
        out_report->avg_fpga_scalar_cycles = (uint32_t)(sum_scalar_cyc / out_report->fpga_ok_count);
    }
    return ESP_OK;
}

static int esp_stress_set_clk(void *ctx, int clock_hz)
{
    (void)ctx;
    return (fpga_spi_set_clock_hz(clock_hz) == ESP_OK) ? 0 : -1;
}

static int esp_stress_xfer(
    void *ctx,
    const uint8_t *tx,
    uint8_t *rx,
    size_t len,
    bool mid_frame_cs_abort)
{
    (void)ctx;
    /* Truncate to 2 bytes so CS_n deasserts mid-header before payload bytes arrive. */
    size_t xfer_len = (mid_frame_cs_abort && len > 2U) ? 2U : len;
    return (fpga_spi_raw_txrx(tx, rx, xfer_len) == ESP_OK) ? 0 : -1;
}

static bool esp_stress_wait_done(void *ctx, uint32_t timeout_ms)
{
    (void)ctx;
    if (xSemaphoreTake(s_done_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) {
        return true;
    }
    for (uint32_t i = 0; i < timeout_ms; ++i) {
        fpga_spi_status_t st;
        if (fpga_spi_read_status(&st) == ESP_OK && st.hw_id == FPGA_HW_ID_EXPECTED && st.done) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    return false;
}

esp_err_t fpga_spi_run_stress_suite(uint32_t iterations, void *out_stress_report)
{
    if (!s_initialized || out_stress_report == NULL || iterations == 0U) {
        return ESP_ERR_INVALID_ARG;
    }
    spi_stress_ops_t ops = {
        .set_clock_hz = esp_stress_set_clk,
        .xfer = esp_stress_xfer,
        .wait_done = esp_stress_wait_done,
    };
    int rc = spi_stress_run(&ops, NULL, iterations, 0x20261215U, (spi_stress_report_t *)out_stress_report);
    return (rc == 0) ? ESP_OK : ESP_FAIL;
}
