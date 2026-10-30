#include "audio_dma.h"
#include "cdc_cli.h"
#include "esp_err.h"
#include "esp_log.h"
#include "fpga_spi.h"
#include "inference_router.h"
#include "nvs_fault_log.h"
#include "nvs_flash.h"
#include "oled_display.h"
#include "onewire_poller.h"
#include "power_task.h"
#include "tinyusb_bridge.h"

#include <stdio.h>

static const char *TAG = "ai_bmc_main";

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    ESP_ERROR_CHECK(nvs_fault_log_init());
    ESP_ERROR_CHECK(power_task_start());
    ESP_ERROR_CHECK(cdc_cli_start());
    ESP_ERROR_CHECK(tinyusb_bridge_start(&cdc_cli_enqueue_line));
    ESP_ERROR_CHECK(onewire_poller_start());
    ESP_ERROR_CHECK(oled_display_start());
    ESP_ERROR_CHECK(fpga_spi_init());
    inference_router_register_fpga_hook(&fpga_spi_offload_hook);
    ESP_ERROR_CHECK(audio_dma_start());
    ESP_ERROR_CHECK(inference_router_start());

    ESP_LOGI(TAG, "AI-BMC Phase 3 Dual-Core + FPGA SPI Bring-Up complete");
    printf("{\"boot\":true,\"phase\":3,\"target\":\"esp32s3\"}\n");
    fflush(stdout);
}
