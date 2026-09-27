#include "tinyusb_bridge.h"

#include "ai_mlp.h"
#include "class/hid/hid.h"
#include "class/hid/hid_device.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "power_task.h"
#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"
#include "tinyusb_default_config.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "tinyusb_bridge";

#define TUSB_BRIDGE_CORE        0
#define TUSB_BRIDGE_STACK       4096
#define TUSB_BRIDGE_PRIO        4
#define TELEMETRY_PERIOD_MS     1000U

enum {
    ITF_NUM_CDC = 0,
    ITF_NUM_CDC_DATA,
    ITF_NUM_HID,
    ITF_NUM_TOTAL
};

#define EPNUM_CDC_NOTIF 0x81
#define EPNUM_CDC_OUT   0x02
#define EPNUM_CDC_IN    0x82
#define EPNUM_HID       0x83

#define TUSB_COMPOSITE_DESC_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_HID_DESC_LEN)

static const uint8_t s_hid_report_desc[] = {
    TUD_HID_REPORT_DESC_KEYBOARD()
};

static const char *s_string_desc[] = {
    (const char[]){0x09, 0x04},
    "E-Spec PCs / AI-BMC",
    "AI-BMC Composite HID+CDC",
    "AIBMC-ESP32S3-001",
    "AI-BMC Telemetry CDC",
    "AI-BMC Bench HID",
};

static const uint8_t s_fs_cfg_desc[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, TUSB_COMPOSITE_DESC_LEN, TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
    TUD_CDC_DESCRIPTOR(ITF_NUM_CDC, 4, EPNUM_CDC_NOTIF, 8, EPNUM_CDC_OUT, EPNUM_CDC_IN, 64),
    TUD_HID_DESCRIPTOR(ITF_NUM_HID, 5, HID_ITF_PROTOCOL_KEYBOARD, sizeof(s_hid_report_desc), EPNUM_HID, CFG_TUD_HID_EP_BUFSIZE, 10),
};

static tinyusb_line_handler_t s_line_handler = NULL;
static SemaphoreHandle_t s_tx_mutex = NULL;
static char s_rx_line[256];
static size_t s_rx_idx = 0;

uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance)
{
    (void)instance;
    return s_hid_report_desc;
}

uint16_t tud_hid_get_report_cb(
    uint8_t instance,
    uint8_t report_id,
    hid_report_type_t report_type,
    uint8_t *buffer,
    uint16_t reqlen)
{
    (void)instance;
    (void)report_id;
    (void)report_type;
    (void)buffer;
    (void)reqlen;
    return 0;
}

void tud_hid_set_report_cb(
    uint8_t instance,
    uint8_t report_id,
    hid_report_type_t report_type,
    uint8_t const *buffer,
    uint16_t bufsize)
{
    (void)instance;
    (void)report_id;
    (void)report_type;
    (void)buffer;
    (void)bufsize;
}

static void cdc_rx_callback(int itf, cdcacm_event_t *event)
{
    (void)event;
    uint8_t buf[64];
    size_t rx_size = 0;
    if (tinyusb_cdcacm_read((tinyusb_cdcacm_itf_t)itf, buf, sizeof(buf), &rx_size) != ESP_OK) {
        return;
    }

    for (size_t i = 0; i < rx_size; ++i) {
        char ch = (char)buf[i];
        if (ch == '\r' || ch == '\n') {
            if (s_rx_idx > 0) {
                s_rx_line[s_rx_idx] = '\0';
                if (s_line_handler != NULL) {
                    s_line_handler(s_rx_line);
                }
                s_rx_idx = 0;
            }
        } else if (s_rx_idx < (sizeof(s_rx_line) - 1)) {
            s_rx_line[s_rx_idx++] = ch;
        } else {
            s_rx_idx = 0;
        }
    }
}

bool tinyusb_bridge_is_mounted(void)
{
    return tud_mounted();
}

void tinyusb_bridge_send_line(const char *line)
{
    if (line == NULL || !tinyusb_cdcacm_initialized(TINYUSB_CDC_ACM_0) || !tud_cdc_connected()) {
        return;
    }
    if (s_tx_mutex != NULL && xSemaphoreTake(s_tx_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        (void)tinyusb_cdcacm_write_queue(TINYUSB_CDC_ACM_0, (const uint8_t *)line, strlen(line));
        (void)tinyusb_cdcacm_write_queue_char(TINYUSB_CDC_ACM_0, '\n');
        (void)tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, pdMS_TO_TICKS(20));
        xSemaphoreGive(s_tx_mutex);
    }
}

static uint8_t ascii_to_hid_keycode(char ch, uint8_t *out_mod)
{
    *out_mod = 0;
    if (ch >= 'a' && ch <= 'z') {
        return (uint8_t)(HID_KEY_A + (ch - 'a'));
    }
    if (ch >= 'A' && ch <= 'Z') {
        *out_mod = KEYBOARD_MODIFIER_LEFTSHIFT;
        return (uint8_t)(HID_KEY_A + (ch - 'A'));
    }
    if (ch >= '1' && ch <= '9') {
        return (uint8_t)(HID_KEY_1 + (ch - '1'));
    }
    if (ch == '0') return HID_KEY_0;
    if (ch == ' ') return HID_KEY_SPACE;
    if (ch == '-') return HID_KEY_MINUS;
    if (ch == '_') {
        *out_mod = KEYBOARD_MODIFIER_LEFTSHIFT;
        return HID_KEY_MINUS;
    }
    if (ch == '\n') return HID_KEY_ENTER;
    return 0;
}

static void hid_send_key(uint8_t modifier, uint8_t keycode)
{
    uint8_t report[6] = {keycode, 0, 0, 0, 0, 0};
    if (tud_hid_ready()) {
        (void)tud_hid_keyboard_report(0, modifier, report);
        vTaskDelay(pdMS_TO_TICKS(18));
        (void)tud_hid_keyboard_report(0, 0, NULL);
        vTaskDelay(pdMS_TO_TICKS(18));
    }
}

esp_err_t tinyusb_bridge_send_bench_macro(void)
{
    if (!tud_mounted()) {
        ESP_LOGW(TAG, "USB host not mounted; skipping HID bench macro");
        return ESP_ERR_INVALID_STATE;
    }
    /* Open Run/terminal shortcut (Win+R) and launch the host NVML burn-in daemon. */
    hid_send_key(KEYBOARD_MODIFIER_LEFTGUI, HID_KEY_R);
    vTaskDelay(pdMS_TO_TICKS(250));

    const char *cmd = "aibmc_nvml_daemon --stress-cmd furmark\n";
    for (size_t i = 0; cmd[i] != '\0'; ++i) {
        uint8_t mod = 0;
        uint8_t code = ascii_to_hid_keycode(cmd[i], &mod);
        if (code != 0) {
            hid_send_key(mod, code);
        }
    }
    ESP_LOGI(TAG, "Dispatched USB HID burn-in launch macro");
    return ESP_OK;
}

static void telemetry_stream_loop(void *arg)
{
    (void)arg;
    char json_buf[280];
    while (1) {
        aibmc_power_snapshot_t snap;
        power_task_get_snapshot(&snap);

        snprintf(
            json_buf,
            sizeof(json_buf),
            "{\"state\":\"%s\",\"delta_t\":%.2f,\"intake_c\":%.2f,\"exhaust_c\":%.2f,"
            "\"anomaly\":%.3f,\"pred_class\":\"%s\",\"backend\":\"%s\","
            "\"fpga_cycles\":%lu,\"vbus\":%s,\"fault\":\"%s\"}",
            power_fsm_state_name(snap.state),
            snap.delta_t_c,
            snap.intake_temp_c,
            snap.exhaust_temp_c,
            snap.anomaly_score,
            ai_mlp_class_name(snap.pred_class),
            snap.inference_backend,
            (unsigned long)snap.last_infer_cycles,
            snap.vbus_present ? "true" : "false",
            power_fsm_fault_name(snap.last_fault));
        tinyusb_bridge_send_line(json_buf);
        vTaskDelay(pdMS_TO_TICKS(TELEMETRY_PERIOD_MS));
    }
}

esp_err_t tinyusb_bridge_start(tinyusb_line_handler_t line_handler)
{
    s_line_handler = line_handler;
    s_tx_mutex = xSemaphoreCreateMutex();
    if (s_tx_mutex == NULL) {
        return ESP_ERR_NO_MEM;
    }

    tinyusb_config_t tusb_cfg = TINYUSB_DEFAULT_CONFIG();
    tusb_cfg.descriptor.string = s_string_desc;
    tusb_cfg.descriptor.string_count = (int)(sizeof(s_string_desc) / sizeof(s_string_desc[0]));
    tusb_cfg.descriptor.full_speed_config = s_fs_cfg_desc;

    esp_err_t err = tinyusb_driver_install(&tusb_cfg);
    if (err != ESP_OK) {
        return err;
    }

    tinyusb_config_cdcacm_t acm_cfg = {
        .cdc_port = TINYUSB_CDC_ACM_0,
        .callback_rx = &cdc_rx_callback,
        .callback_rx_wanted_char = NULL,
        .callback_line_state_changed = NULL,
        .callback_line_coding_changed = NULL,
    };
    err = tinyusb_cdcacm_init(&acm_cfg);
    if (err != ESP_OK) {
        return err;
    }

    BaseType_t ok = xTaskCreatePinnedToCore(
        telemetry_stream_loop,
        "TinyUSB_Telemetry",
        TUSB_BRIDGE_STACK,
        NULL,
        TUSB_BRIDGE_PRIO,
        NULL,
        TUSB_BRIDGE_CORE);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}
