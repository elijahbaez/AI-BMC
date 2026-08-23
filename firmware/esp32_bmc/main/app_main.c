#include "cdc_cli.h"
#include "esp_err.h"
#include "esp_log.h"
#include "nvs_fault_log.h"
#include "nvs_flash.h"
#include "power_task.h"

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

    ESP_LOGI(TAG, "AI-BMC Phase 1 Core 0 bring-up complete");
    printf("{\"boot\":true,\"phase\":1,\"target\":\"esp32s3\"}\n");
    fflush(stdout);
}
