#ifndef AI_BMC_POWER_TASK_H
#define AI_BMC_POWER_TASK_H

#include "esp_err.h"
#include "power_fsm.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool vbus_override_enabled;
    bool vbus_override_val;
    bool thermal_override_enabled;
    bool thermal_valid;
    float intake_temp_c;
    float exhaust_temp_c;
    bool anomaly_override_enabled;
    float anomaly_score;
} aibmc_sensor_override_t;

typedef struct {
    power_fsm_state_t state;
    power_fsm_fault_t last_fault;
    bool vbus_present;
    bool pwr_sw_level;
    bool loopback_level;
    bool pulse_active;
    uint32_t pulse_duration_ms;
    bool thermal_valid;
    float intake_temp_c;
    float exhaust_temp_c;
    float delta_t_c;
    float anomaly_score;
    uint32_t pred_class;
    char inference_backend[16];
    uint32_t last_infer_cycles;
    uint32_t last_cutoff_latency_us;
    uint32_t transition_count;
    uint32_t illegal_event_count;
    uint64_t uptime_ms;
} aibmc_power_snapshot_t;

esp_err_t power_task_start(void);
power_fsm_status_t power_task_send_event(power_fsm_event_t evt, uint32_t timeout_ms);
void power_task_set_override(const aibmc_sensor_override_t *override_cfg);
void power_task_clear_override(void);
bool power_task_is_hil_override_active(void);
void power_task_update_live_thermal(bool valid, float intake_c, float exhaust_c);
void power_task_update_live_inference(
    uint32_t pred_class,
    float anomaly_score,
    const char *backend,
    uint32_t cycles);
void power_task_get_snapshot(aibmc_power_snapshot_t *out_snapshot);
esp_err_t power_task_run_pulse_test(uint32_t width_ms, bool *out_loopback_seen_high);

#ifdef __cplusplus
}
#endif

#endif /* AI_BMC_POWER_TASK_H */
