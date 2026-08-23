#include "nvs_fault_log.h"

#include "esp_log.h"
#include "nvs.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "nvs_fault_log";
static const char *NVS_NAMESPACE = "aibmc_faults";
static const char *KEY_TOTAL = "total_cnt";

static void slot_key(uint32_t slot, char *buf, size_t buf_len)
{
    snprintf(buf, buf_len, "f_%02u", (unsigned)(slot % AIBMC_FAULT_LOG_CAPACITY));
}

esp_err_t nvs_fault_log_init(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed: %s", esp_err_to_name(err));
        return err;
    }

    uint32_t total = 0;
    err = nvs_get_u32(handle, KEY_TOTAL, &total);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = nvs_set_u32(handle, KEY_TOTAL, 0);
        if (err == ESP_OK) {
            err = nvs_commit(handle);
        }
    }
    nvs_close(handle);
    return err;
}

esp_err_t nvs_fault_log_append(const aibmc_fault_record_t *record)
{
    if (record == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }

    uint32_t total = 0;
    (void)nvs_get_u32(handle, KEY_TOTAL, &total);

    aibmc_fault_record_t stored = *record;
    stored.sequence = total + 1U;

    char key[16];
    slot_key(total, key, sizeof(key));
    err = nvs_set_blob(handle, key, &stored, sizeof(stored));
    if (err == ESP_OK) {
        err = nvs_set_u32(handle, KEY_TOTAL, total + 1U);
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);

    if (err == ESP_OK) {
        ESP_LOGW(TAG, "Fault #%lu logged (%s, latency=%lu us)",
                 (unsigned long)stored.sequence,
                 power_fsm_fault_name((power_fsm_fault_t)stored.fault_code),
                 (unsigned long)stored.cutoff_latency_us);
    }
    return err;
}

esp_err_t nvs_fault_log_read_all(
    aibmc_fault_record_t *out_records,
    uint32_t max_records,
    uint32_t *out_count,
    uint32_t *out_total_faults)
{
    if (out_count == NULL || out_total_faults == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err;
    }

    uint32_t total = 0;
    (void)nvs_get_u32(handle, KEY_TOTAL, &total);
    *out_total_faults = total;

    uint32_t available = (total < AIBMC_FAULT_LOG_CAPACITY) ? total : AIBMC_FAULT_LOG_CAPACITY;
    uint32_t to_read = (available < max_records) ? available : max_records;
    uint32_t start_seq = total - to_read;
    uint32_t read_count = 0;

    for (uint32_t i = 0; i < to_read; ++i) {
        char key[16];
        slot_key(start_seq + i, key, sizeof(key));
        size_t len = sizeof(aibmc_fault_record_t);
        if (nvs_get_blob(handle, key, &out_records[read_count], &len) == ESP_OK &&
            len == sizeof(aibmc_fault_record_t)) {
            read_count++;
        }
    }

    nvs_close(handle);
    *out_count = read_count;
    return ESP_OK;
}

esp_err_t nvs_fault_log_clear(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }

    err = nvs_erase_all(handle);
    if (err == ESP_OK) {
        err = nvs_set_u32(handle, KEY_TOTAL, 0);
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}
