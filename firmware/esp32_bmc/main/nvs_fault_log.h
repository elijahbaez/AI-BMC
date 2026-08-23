#ifndef AI_BMC_NVS_FAULT_LOG_H
#define AI_BMC_NVS_FAULT_LOG_H

#include "esp_err.h"
#include "power_fsm.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AIBMC_FAULT_LOG_CAPACITY 16U

typedef struct {
    uint32_t sequence;
    uint64_t timestamp_ms;
    uint32_t fault_code;
    float delta_t_c;
    float exhaust_temp_c;
    float anomaly_score;
    uint32_t cutoff_latency_us;
} aibmc_fault_record_t;

esp_err_t nvs_fault_log_init(void);
esp_err_t nvs_fault_log_append(const aibmc_fault_record_t *record);
esp_err_t nvs_fault_log_read_all(
    aibmc_fault_record_t *out_records,
    uint32_t max_records,
    uint32_t *out_count,
    uint32_t *out_total_faults);
esp_err_t nvs_fault_log_clear(void);

#ifdef __cplusplus
}
#endif

#endif /* AI_BMC_NVS_FAULT_LOG_H */
