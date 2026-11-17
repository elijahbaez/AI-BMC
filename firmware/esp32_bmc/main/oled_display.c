#include "oled_display.h"

#include "board_pins.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "power_task.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "oled_display";

#define OLED_I2C_ADDR       0x3C
#define OLED_I2C_FREQ_HZ    400000
#define OLED_WIDTH          128
#define OLED_HEIGHT         64
#define OLED_PAGES          (OLED_HEIGHT / 8)
#define OLED_TASK_CORE      0
#define OLED_TASK_STACK     6144
#define OLED_TASK_PRIO      3
#define OLED_REFRESH_MS     500U

static uint8_t s_fb[OLED_PAGES][OLED_WIDTH];

/* Compact 5x7 uppercase/ASCII glyphs for OLED status lines (columns MSB-bottom). */
static void glyph_5x7(char ch, uint8_t out[5])
{
    static const uint8_t space[5] = {0x00, 0x00, 0x00, 0x00, 0x00};
    static const uint8_t colon[5] = {0x00, 0x36, 0x36, 0x00, 0x00};
    static const uint8_t dot[5]   = {0x00, 0x60, 0x60, 0x00, 0x00};
    static const uint8_t dash[5]  = {0x08, 0x08, 0x08, 0x08, 0x08};
    static const uint8_t slash[5] = {0x20, 0x10, 0x08, 0x04, 0x02};
    static const uint8_t bang[5]  = {0x00, 0x00, 0x5F, 0x00, 0x00};
    static const uint8_t digits[10][5] = {
        {0x3E, 0x51, 0x49, 0x45, 0x3E}, /* 0 */
        {0x00, 0x42, 0x7F, 0x40, 0x00}, /* 1 */
        {0x42, 0x61, 0x51, 0x49, 0x46}, /* 2 */
        {0x21, 0x41, 0x45, 0x4B, 0x31}, /* 3 */
        {0x18, 0x14, 0x12, 0x7F, 0x10}, /* 4 */
        {0x27, 0x45, 0x45, 0x45, 0x39}, /* 5 */
        {0x3C, 0x4A, 0x49, 0x49, 0x30}, /* 6 */
        {0x01, 0x71, 0x09, 0x05, 0x03}, /* 7 */
        {0x36, 0x49, 0x49, 0x49, 0x36}, /* 8 */
        {0x06, 0x49, 0x49, 0x29, 0x1E}, /* 9 */
    };
    static const uint8_t alpha[26][5] = {
        {0x7E, 0x11, 0x11, 0x11, 0x7E}, /* A */
        {0x7F, 0x49, 0x49, 0x49, 0x36}, /* B */
        {0x3E, 0x41, 0x41, 0x41, 0x22}, /* C */
        {0x7F, 0x41, 0x41, 0x22, 0x1C}, /* D */
        {0x7F, 0x49, 0x49, 0x49, 0x41}, /* E */
        {0x7F, 0x09, 0x09, 0x09, 0x01}, /* F */
        {0x3E, 0x41, 0x49, 0x49, 0x7A}, /* G */
        {0x7F, 0x08, 0x08, 0x08, 0x7F}, /* H */
        {0x00, 0x41, 0x7F, 0x41, 0x00}, /* I */
        {0x20, 0x40, 0x41, 0x3F, 0x01}, /* J */
        {0x7F, 0x08, 0x14, 0x22, 0x41}, /* K */
        {0x7F, 0x40, 0x40, 0x40, 0x40}, /* L */
        {0x7F, 0x02, 0x0C, 0x02, 0x7F}, /* M */
        {0x7F, 0x04, 0x08, 0x10, 0x7F}, /* N */
        {0x3E, 0x41, 0x41, 0x41, 0x3E}, /* O */
        {0x7F, 0x09, 0x09, 0x09, 0x06}, /* P */
        {0x3E, 0x41, 0x51, 0x21, 0x5E}, /* Q */
        {0x7F, 0x09, 0x19, 0x29, 0x46}, /* R */
        {0x46, 0x49, 0x49, 0x49, 0x31}, /* S */
        {0x01, 0x01, 0x7F, 0x01, 0x01}, /* T */
        {0x3F, 0x40, 0x40, 0x40, 0x3F}, /* U */
        {0x1F, 0x20, 0x40, 0x20, 0x1F}, /* V */
        {0x3F, 0x40, 0x38, 0x40, 0x3F}, /* W */
        {0x63, 0x14, 0x08, 0x14, 0x63}, /* X */
        {0x07, 0x08, 0x70, 0x08, 0x07}, /* Y */
        {0x61, 0x51, 0x49, 0x45, 0x43}, /* Z */
    };

    if (ch >= 'a' && ch <= 'z') {
        ch = (char)(ch - 'a' + 'A');
    }
    if (ch >= '0' && ch <= '9') {
        memcpy(out, digits[ch - '0'], 5);
    } else if (ch >= 'A' && ch <= 'Z') {
        memcpy(out, alpha[ch - 'A'], 5);
    } else if (ch == ':') {
        memcpy(out, colon, 5);
    } else if (ch == '.') {
        memcpy(out, dot, 5);
    } else if (ch == '-' || ch == '_') {
        memcpy(out, dash, 5);
    } else if (ch == '/') {
        memcpy(out, slash, 5);
    } else if (ch == '!') {
        memcpy(out, bang, 5);
    } else {
        memcpy(out, space, 5);
    }
}

static esp_err_t ssd1306_cmd(i2c_master_dev_handle_t dev, uint8_t cmd)
{
    uint8_t buf[2] = {0x00, cmd};
    return i2c_master_transmit(dev, buf, sizeof(buf), 50);
}

static esp_err_t ssd1306_init(i2c_master_dev_handle_t dev)
{
    static const uint8_t init_seq[] = {
        0xAE, 0xD5, 0x80, 0xA8, 0x3F, 0xD3, 0x00, 0x40,
        0x8D, 0x14, 0x20, 0x00, 0xA1, 0xC8, 0xDA, 0x12,
        0x81, 0xCF, 0xD9, 0xF1, 0xDB, 0x40, 0xA4, 0xA6, 0xAF
    };
    for (size_t i = 0; i < sizeof(init_seq); ++i) {
        esp_err_t err = ssd1306_cmd(dev, init_seq[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

static void draw_line(uint8_t fb[OLED_PAGES][OLED_WIDTH], uint8_t page, const char *text)
{
    if (page >= OLED_PAGES) {
        return;
    }
    memset(fb[page], 0, OLED_WIDTH);
    for (size_t i = 0; text[i] != '\0' && (i * 6U + 5U) < OLED_WIDTH; ++i) {
        uint8_t g[5];
        glyph_5x7(text[i], g);
        memcpy(&fb[page][i * 6U], g, 5);
    }
}

static esp_err_t ssd1306_flush(i2c_master_dev_handle_t dev, const uint8_t fb[OLED_PAGES][OLED_WIDTH])
{
    static uint8_t pkt[OLED_WIDTH + 1];
    pkt[0] = 0x40;
    for (uint8_t p = 0; p < OLED_PAGES; ++p) {
        esp_err_t err = ssd1306_cmd(dev, (uint8_t)(0xB0U + p));
        if (err != ESP_OK) return err;
        err = ssd1306_cmd(dev, 0x00);
        if (err != ESP_OK) return err;
        err = ssd1306_cmd(dev, 0x10);
        if (err != ESP_OK) return err;
        memcpy(&pkt[1], fb[p], OLED_WIDTH);
        err = i2c_master_transmit(dev, pkt, sizeof(pkt), 50);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}

static void oled_task_loop(void *arg)
{
    (void)arg;
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = AIBMC_PIN_I2C_SDA,
        .scl_io_num = AIBMC_PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus = NULL;
    if (i2c_new_master_bus(&bus_cfg, &bus) != ESP_OK) {
        ESP_LOGW(TAG, "I2C master init failed; OLED disabled");
        vTaskDelete(NULL);
        return;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = OLED_I2C_ADDR,
        .scl_speed_hz = OLED_I2C_FREQ_HZ,
    };
    i2c_master_dev_handle_t dev = NULL;
    if (i2c_master_bus_add_device(bus, &dev_cfg, &dev) != ESP_OK || ssd1306_init(dev) != ESP_OK) {
        ESP_LOGW(TAG, "SSD1306 not detected at 0x%02X; OLED disabled", OLED_I2C_ADDR);
        if (dev != NULL) {
            (void)i2c_master_bus_rm_device(dev);
        }
        (void)i2c_del_master_bus(bus);
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "SSD1306 OLED active on SDA=%d SCL=%d", AIBMC_PIN_I2C_SDA, AIBMC_PIN_I2C_SCL);

    bool flash_inv = false;
    while (1) {
        aibmc_power_snapshot_t snap;
        power_task_get_snapshot(&snap);

        memset(s_fb, 0, sizeof(s_fb));
        char buf[24];
        snprintf(buf, sizeof(buf), "AI-BMC %s", power_fsm_state_name(snap.state));
        draw_line(s_fb, 0, buf);
        snprintf(buf, sizeof(buf), "IN:%.1fC EX:%.1fC", snap.intake_temp_c, snap.exhaust_temp_c);
        draw_line(s_fb, 2, buf);
        snprintf(buf, sizeof(buf), "DT:%.1fC ANOM:%.2f", snap.delta_t_c, snap.anomaly_score);
        draw_line(s_fb, 3, buf);
        snprintf(buf, sizeof(buf), "AI:%s", snap.inference_backend);
        draw_line(s_fb, 5, buf);
        snprintf(buf, sizeof(buf), "CYC:%lu VBUS:%d",
                 (unsigned long)snap.last_infer_cycles, snap.vbus_present ? 1 : 0);
        draw_line(s_fb, 6, buf);
        if (snap.state == POWER_STATE_EMERGENCY_CUTOFF) {
            snprintf(buf, sizeof(buf), "!! %s !!", power_fsm_fault_name(snap.last_fault));
            draw_line(s_fb, 7, buf);
            flash_inv = !flash_inv;
            (void)ssd1306_cmd(dev, flash_inv ? 0xA7 : 0xA6);
        } else if (flash_inv) {
            flash_inv = false;
            (void)ssd1306_cmd(dev, 0xA6);
        }

        (void)ssd1306_flush(dev, s_fb);
        vTaskDelay(pdMS_TO_TICKS(OLED_REFRESH_MS));
    }
}

esp_err_t oled_display_start(void)
{
    BaseType_t ok = xTaskCreatePinnedToCore(
        oled_task_loop,
        "OLED_Display",
        OLED_TASK_STACK,
        NULL,
        OLED_TASK_PRIO,
        NULL,
        OLED_TASK_CORE);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}
