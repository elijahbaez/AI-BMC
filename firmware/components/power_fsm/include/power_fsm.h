#ifndef AI_BMC_POWER_FSM_H
#define AI_BMC_POWER_FSM_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define POWER_FSM_BOOT_PULSE_MS 300U
#define POWER_FSM_CUTOFF_PULSE_MS 5000U
#define POWER_FSM_CUTOFF_LATENCY_BUDGET_MS 50U
#define POWER_FSM_DEFAULT_ANOMALY_PERSIST_MS 5000U
#define POWER_FSM_DEFAULT_VBUS_GRACE_MS 3000U

typedef enum {
    POWER_STATE_HOST_OFF = 0,
    POWER_STATE_BENCH_IDLE = 1,
    POWER_STATE_BURN_IN_WATCHDOG = 2,
    POWER_STATE_EMERGENCY_CUTOFF = 3,
} power_fsm_state_t;

typedef enum {
    POWER_EVT_NONE = 0,
    POWER_EVT_WAKE_WORD,
    POWER_EVT_BOOT_CMD,
    POWER_EVT_START_BURN_IN,
    POWER_EVT_STOP_BURN_IN,
    POWER_EVT_SLEEP_CMD,
    POWER_EVT_SENSOR_CRC_FAULT,
    POWER_EVT_EMERGENCY_CMD,
    POWER_EVT_RESET_CUTOFF,
} power_fsm_event_t;

typedef enum {
    POWER_FAULT_NONE = 0,
    POWER_FAULT_THERMAL_DELTA_T,
    POWER_FAULT_THERMAL_EXHAUST,
    POWER_FAULT_ACOUSTIC_ANOMALY,
    POWER_FAULT_SENSOR_CRC,
    POWER_FAULT_VBUS_LOST,
    POWER_FAULT_MANUAL_ESTOP,
} power_fsm_fault_t;

typedef enum {
    POWER_FSM_OK = 0,
    POWER_FSM_ERR_NULL_ARG = -1,
    POWER_FSM_ERR_ILLEGAL_TRANSITION = -2,
    POWER_FSM_ERR_PULSE_ACTIVE = -3,
} power_fsm_status_t;

typedef struct {
    float delta_t_limit_c;
    float exhaust_limit_c;
    float anomaly_threshold;
    uint32_t anomaly_persist_ms;
    uint32_t vbus_boot_grace_ms;
    bool require_vbus_for_burn_in;
} power_fsm_config_t;

typedef struct {
    bool vbus_present;
    bool thermal_valid;
    float intake_temp_c;
    float exhaust_temp_c;
    float anomaly_score;
} power_fsm_inputs_t;

typedef struct {
    bool pwr_sw_level;
    bool launch_bench_macro;
    bool log_fault_to_nvs;
    bool state_changed;
    power_fsm_state_t prev_state;
    power_fsm_state_t next_state;
    power_fsm_fault_t fault_reason;
    uint32_t fault_to_cutoff_ms;
} power_fsm_outputs_t;

typedef struct {
    power_fsm_config_t cfg;
    power_fsm_state_t state;
    power_fsm_fault_t last_fault;

    bool pulse_active;
    bool pwr_sw_level;
    uint64_t pulse_start_ms;
    uint32_t pulse_duration_ms;

    bool anomaly_timer_active;
    uint64_t anomaly_start_ms;
    bool vbus_confirmed;

    uint64_t state_entered_ms;
    uint64_t last_tick_ms;
    uint32_t last_fault_to_cutoff_ms;
    uint32_t transition_count;
    uint32_t illegal_event_count;
} power_fsm_t;

/** Return default safety configuration matching the AI-BMC specification. */
power_fsm_config_t power_fsm_default_config(void);

/** Initialize FSM in POWER_STATE_HOST_OFF at timestamp now_ms. */
power_fsm_status_t power_fsm_init(power_fsm_t *fsm, const power_fsm_config_t *cfg, uint64_t now_ms);

/** Advance timers/pulses and evaluate thermal, acoustic, and VBUS watchdogs. */
power_fsm_status_t power_fsm_tick(
    power_fsm_t *fsm,
    const power_fsm_inputs_t *inputs,
    uint64_t now_ms,
    power_fsm_outputs_t *outputs);

/** Process an explicit command, wake-word, or fault event. */
power_fsm_status_t power_fsm_handle_event(
    power_fsm_t *fsm,
    power_fsm_event_t event,
    const power_fsm_inputs_t *inputs,
    uint64_t now_ms,
    power_fsm_outputs_t *outputs);

/** Return human-readable uppercase state name. */
const char *power_fsm_state_name(power_fsm_state_t state);

/** Return human-readable fault name. */
const char *power_fsm_fault_name(power_fsm_fault_t fault);

/** Return human-readable event name. */
const char *power_fsm_event_name(power_fsm_event_t event);

#ifdef __cplusplus
}
#endif

#endif /* AI_BMC_POWER_FSM_H */
