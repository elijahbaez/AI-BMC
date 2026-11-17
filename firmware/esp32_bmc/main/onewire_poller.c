#include "onewire_poller.h"

#include "board_pins.h"
#include "ds18b20.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "onewire_bus.h"
#include "power_task.h"

static const char *TAG = "onewire_poller";

#define ONEWIRE_TASK_CORE        0
#define ONEWIRE_TASK_STACK_BYTES 5120
#define ONEWIRE_TASK_PRIORITY    5
#define ONEWIRE_MAX_PROBES       3
#define ONEWIRE_POLL_PERIOD_MS   1000U

static void onewire_poller_loop(void *arg)
{
    (void)arg;
    onewire_bus_handle_t bus = NULL;
    onewire_bus_config_t bus_cfg = {
        .bus_gpio_num = AIBMC_PIN_ONEWIRE,
    };
    onewire_bus_rmt_config_t rmt_cfg = {
        .max_rx_bytes = 10,
    };

    esp_err_t err = onewire_new_bus_rmt(&bus_cfg, &rmt_cfg, &bus);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "OneWire RMT init failed (%s); thermal polling inactive", esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }

    ds18b20_device_handle_t probes[ONEWIRE_MAX_PROBES] = {0};
    int probe_count = 0;

    onewire_device_iter_handle_t iter = NULL;
    if (onewire_new_device_iter(bus, &iter) == ESP_OK) {
        onewire_device_t dev;
        while (probe_count < ONEWIRE_MAX_PROBES && onewire_device_iter_get_next(iter, &dev) == ESP_OK) {
            ds18b20_config_t ds_cfg = {};
            if (ds18b20_new_device(&dev, &ds_cfg, &probes[probe_count]) == ESP_OK) {
                (void)ds18b20_set_resolution(probes[probe_count], DS18B20_RESOLUTION_12B);
                ESP_LOGI(TAG, "Discovered DS18B20[%d] addr=%016llX",
                         probe_count, (unsigned long long)dev.address);
                probe_count++;
            }
        }
        (void)onewire_del_device_iter(iter);
    }

    if (probe_count == 0) {
        ESP_LOGW(TAG, "No DS18B20 probes found on GPIO %d; awaiting HIL/live inputs", AIBMC_PIN_ONEWIRE);
    }

    while (1) {
        TickType_t start = xTaskGetTickCount();
        if (probe_count > 0 && !power_task_is_hil_override_active()) {
            bool all_ok = true;
            float temps[ONEWIRE_MAX_PROBES] = {0};

            for (int i = 0; i < probe_count; ++i) {
                if (ds18b20_trigger_temperature_conversion(probes[i]) != ESP_OK ||
                    ds18b20_get_temperature(probes[i], &temps[i]) != ESP_OK) {
                    all_ok = false;
                    ESP_LOGW(TAG, "DS18B20[%d] read/CRC error", i);
                }
            }

            float intake = temps[0];
            float exhaust = (probe_count >= 2) ? temps[1] : temps[0];
            power_task_update_live_thermal(all_ok, intake, exhaust);
        }

        TickType_t elapsed = xTaskGetTickCount() - start;
        TickType_t period = pdMS_TO_TICKS(ONEWIRE_POLL_PERIOD_MS);
        if (elapsed < period) {
            vTaskDelay(period - elapsed);
        }
    }
}

esp_err_t onewire_poller_start(void)
{
    BaseType_t ok = xTaskCreatePinnedToCore(
        onewire_poller_loop,
        "OneWirePoller",
        ONEWIRE_TASK_STACK_BYTES,
        NULL,
        ONEWIRE_TASK_PRIORITY,
        NULL,
        ONEWIRE_TASK_CORE);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}
