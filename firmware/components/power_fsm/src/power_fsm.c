#include "power_fsm.h"

#include <string.h>

static void init_outputs(const power_fsm_t *fsm, power_fsm_outputs_t *outputs)
{
    memset(outputs, 0, sizeof(*outputs));
    outputs->pwr_sw_level = fsm->pwr_sw_level;
    outputs->prev_state = fsm->state;
    outputs->next_state = fsm->state;
    outputs->fault_reason = fsm->last_fault;
}

static void start_pulse(power_fsm_t *fsm, uint32_t duration_ms, uint64_t now_ms)
{
    fsm->pulse_active = true;
    fsm->pwr_sw_level = true;
    fsm->pulse_start_ms = now_ms;
    fsm->pulse_duration_ms = duration_ms;
}

static void update_pulse(power_fsm_t *fsm, uint64_t now_ms)
{
    if (!fsm->pulse_active) {
        fsm->pwr_sw_level = false;
        return;
    }
    if ((now_ms - fsm->pulse_start_ms) >= (uint64_t)fsm->pulse_duration_ms) {
        fsm->pulse_active = false;
        fsm->pwr_sw_level = false;
        fsm->pulse_duration_ms = 0U;
    }
}

static void enter_state(
    power_fsm_t *fsm,
    power_fsm_state_t next_state,
    uint64_t now_ms,
    power_fsm_outputs_t *outputs)
{
    if (fsm->state != next_state) {
        outputs->prev_state = fsm->state;
        outputs->next_state = next_state;
        outputs->state_changed = true;
        fsm->state = next_state;
        fsm->state_entered_ms = now_ms;
        fsm->transition_count++;
    }
    if (next_state != POWER_STATE_BURN_IN_WATCHDOG) {
        fsm->anomaly_timer_active = false;
        fsm->anomaly_start_ms = 0U;
    }
    fsm->vbus_confirmed = false;
}

static void trigger_emergency_cutoff(
    power_fsm_t *fsm,
    power_fsm_fault_t fault,
    uint64_t fault_detected_ms,
    uint64_t now_ms,
    power_fsm_outputs_t *outputs)
{
    fsm->last_fault = fault;
    start_pulse(fsm, POWER_FSM_CUTOFF_PULSE_MS, now_ms);
    enter_state(fsm, POWER_STATE_EMERGENCY_CUTOFF, now_ms, outputs);

    fsm->last_fault_to_cutoff_ms = (uint32_t)(now_ms - fault_detected_ms);
    outputs->pwr_sw_level = fsm->pwr_sw_level;
    outputs->log_fault_to_nvs = true;
    outputs->fault_reason = fault;
    outputs->fault_to_cutoff_ms = fsm->last_fault_to_cutoff_ms;
}

power_fsm_config_t power_fsm_default_config(void)
{
    power_fsm_config_t cfg = {
        .delta_t_limit_c = 25.0f,
        .exhaust_limit_c = 75.0f,
        .anomaly_threshold = 0.80f,
        .anomaly_persist_ms = POWER_FSM_DEFAULT_ANOMALY_PERSIST_MS,
        .vbus_boot_grace_ms = POWER_FSM_DEFAULT_VBUS_GRACE_MS,
        .require_vbus_for_burn_in = true,
    };
    return cfg;
}

power_fsm_status_t power_fsm_init(power_fsm_t *fsm, const power_fsm_config_t *cfg, uint64_t now_ms)
{
    if (fsm == NULL) {
        return POWER_FSM_ERR_NULL_ARG;
    }
    memset(fsm, 0, sizeof(*fsm));
    fsm->cfg = (cfg != NULL) ? *cfg : power_fsm_default_config();
    fsm->state = POWER_STATE_HOST_OFF;
    fsm->last_fault = POWER_FAULT_NONE;
    fsm->state_entered_ms = now_ms;
    fsm->last_tick_ms = now_ms;
    return POWER_FSM_OK;
}

power_fsm_status_t power_fsm_tick(
    power_fsm_t *fsm,
    const power_fsm_inputs_t *inputs,
    uint64_t now_ms,
    power_fsm_outputs_t *outputs)
{
    if (fsm == NULL || inputs == NULL || outputs == NULL) {
        return POWER_FSM_ERR_NULL_ARG;
    }

    init_outputs(fsm, outputs);
    if (now_ms < fsm->last_tick_ms) {
        now_ms = fsm->last_tick_ms;
    }
    fsm->last_tick_ms = now_ms;

    update_pulse(fsm, now_ms);
    outputs->pwr_sw_level = fsm->pwr_sw_level;

    switch (fsm->state) {
    case POWER_STATE_HOST_OFF:
        break;

    case POWER_STATE_BENCH_IDLE:
        if (inputs->vbus_present) {
            fsm->vbus_confirmed = true;
        } else if (fsm->vbus_confirmed ||
                   (!fsm->pulse_active &&
                    (now_ms - fsm->state_entered_ms) >= (uint64_t)fsm->cfg.vbus_boot_grace_ms)) {
            enter_state(fsm, POWER_STATE_HOST_OFF, now_ms, outputs);
        }
        break;

    case POWER_STATE_BURN_IN_WATCHDOG: {
        if (fsm->cfg.require_vbus_for_burn_in && !inputs->vbus_present) {
            /* Host rail dropped unexpectedly during burn-in; log fault and return to standby. */
            fsm->last_fault = POWER_FAULT_VBUS_LOST;
            outputs->log_fault_to_nvs = true;
            outputs->fault_reason = POWER_FAULT_VBUS_LOST;
            enter_state(fsm, POWER_STATE_HOST_OFF, now_ms, outputs);
            break;
        }

        if (!inputs->thermal_valid) {
            trigger_emergency_cutoff(fsm, POWER_FAULT_SENSOR_CRC, now_ms, now_ms, outputs);
            break;
        }

        const float delta_t = inputs->exhaust_temp_c - inputs->intake_temp_c;
        if (delta_t >= fsm->cfg.delta_t_limit_c) {
            trigger_emergency_cutoff(fsm, POWER_FAULT_THERMAL_DELTA_T, now_ms, now_ms, outputs);
            break;
        }

        if (inputs->exhaust_temp_c >= fsm->cfg.exhaust_limit_c) {
            trigger_emergency_cutoff(fsm, POWER_FAULT_THERMAL_EXHAUST, now_ms, now_ms, outputs);
            break;
        }

        if (inputs->anomaly_score >= fsm->cfg.anomaly_threshold) {
            if (!fsm->anomaly_timer_active) {
                fsm->anomaly_timer_active = true;
                fsm->anomaly_start_ms = now_ms;
            } else if ((now_ms - fsm->anomaly_start_ms) > (uint64_t)fsm->cfg.anomaly_persist_ms) {
                trigger_emergency_cutoff(fsm, POWER_FAULT_ACOUSTIC_ANOMALY, now_ms, now_ms, outputs);
            }
        } else {
            fsm->anomaly_timer_active = false;
            fsm->anomaly_start_ms = 0U;
        }
        break;
    }

    case POWER_STATE_EMERGENCY_CUTOFF:
        break;
    }

    outputs->pwr_sw_level = fsm->pwr_sw_level;
    return POWER_FSM_OK;
}

power_fsm_status_t power_fsm_handle_event(
    power_fsm_t *fsm,
    power_fsm_event_t event,
    const power_fsm_inputs_t *inputs,
    uint64_t now_ms,
    power_fsm_outputs_t *outputs)
{
    if (fsm == NULL || inputs == NULL || outputs == NULL) {
        return POWER_FSM_ERR_NULL_ARG;
    }

    init_outputs(fsm, outputs);
    if (now_ms < fsm->last_tick_ms) {
        now_ms = fsm->last_tick_ms;
    }
    fsm->last_tick_ms = now_ms;
    update_pulse(fsm, now_ms);
    outputs->pwr_sw_level = fsm->pwr_sw_level;

    if (event == POWER_EVT_NONE) {
        return POWER_FSM_OK;
    }

    if (event == POWER_EVT_EMERGENCY_CMD) {
        if (fsm->state == POWER_STATE_EMERGENCY_CUTOFF) {
            fsm->illegal_event_count++;
            return POWER_FSM_ERR_ILLEGAL_TRANSITION;
        }
        trigger_emergency_cutoff(fsm, POWER_FAULT_MANUAL_ESTOP, now_ms, now_ms, outputs);
        return POWER_FSM_OK;
    }

    if (event == POWER_EVT_SENSOR_CRC_FAULT) {
        if (fsm->state == POWER_STATE_BURN_IN_WATCHDOG) {
            trigger_emergency_cutoff(fsm, POWER_FAULT_SENSOR_CRC, now_ms, now_ms, outputs);
            return POWER_FSM_OK;
        }
        fsm->illegal_event_count++;
        return POWER_FSM_ERR_ILLEGAL_TRANSITION;
    }

    switch (fsm->state) {
    case POWER_STATE_HOST_OFF:
        if (event == POWER_EVT_WAKE_WORD || event == POWER_EVT_BOOT_CMD) {
            if (fsm->pulse_active) {
                return POWER_FSM_ERR_PULSE_ACTIVE;
            }
            fsm->last_fault = POWER_FAULT_NONE;
            start_pulse(fsm, POWER_FSM_BOOT_PULSE_MS, now_ms);
            enter_state(fsm, POWER_STATE_BENCH_IDLE, now_ms, outputs);
            outputs->pwr_sw_level = fsm->pwr_sw_level;
            return POWER_FSM_OK;
        }
        break;

    case POWER_STATE_BENCH_IDLE:
        if (event == POWER_EVT_START_BURN_IN) {
            if (fsm->cfg.require_vbus_for_burn_in && !inputs->vbus_present) {
                fsm->illegal_event_count++;
                return POWER_FSM_ERR_ILLEGAL_TRANSITION;
            }
            outputs->launch_bench_macro = true;
            enter_state(fsm, POWER_STATE_BURN_IN_WATCHDOG, now_ms, outputs);
            return POWER_FSM_OK;
        }
        if (event == POWER_EVT_SLEEP_CMD) {
            if (fsm->pulse_active) {
                return POWER_FSM_ERR_PULSE_ACTIVE;
            }
            start_pulse(fsm, POWER_FSM_BOOT_PULSE_MS, now_ms);
            enter_state(fsm, POWER_STATE_HOST_OFF, now_ms, outputs);
            outputs->pwr_sw_level = fsm->pwr_sw_level;
            return POWER_FSM_OK;
        }
        break;

    case POWER_STATE_BURN_IN_WATCHDOG:
        if (event == POWER_EVT_STOP_BURN_IN) {
            enter_state(fsm, POWER_STATE_BENCH_IDLE, now_ms, outputs);
            return POWER_FSM_OK;
        }
        break;

    case POWER_STATE_EMERGENCY_CUTOFF:
        if (event == POWER_EVT_RESET_CUTOFF) {
            if (fsm->pulse_active || inputs->vbus_present) {
                fsm->illegal_event_count++;
                return POWER_FSM_ERR_ILLEGAL_TRANSITION;
            }
            fsm->last_fault = POWER_FAULT_NONE;
            enter_state(fsm, POWER_STATE_HOST_OFF, now_ms, outputs);
            return POWER_FSM_OK;
        }
        break;
    }

    fsm->illegal_event_count++;
    return POWER_FSM_ERR_ILLEGAL_TRANSITION;
}

const char *power_fsm_state_name(power_fsm_state_t state)
{
    switch (state) {
    case POWER_STATE_HOST_OFF:
        return "HOST_OFF";
    case POWER_STATE_BENCH_IDLE:
        return "BENCH_IDLE";
    case POWER_STATE_BURN_IN_WATCHDOG:
        return "BURN_IN";
    case POWER_STATE_EMERGENCY_CUTOFF:
        return "EMERGENCY_CUTOFF";
    default:
        return "UNKNOWN";
    }
}

const char *power_fsm_fault_name(power_fsm_fault_t fault)
{
    switch (fault) {
    case POWER_FAULT_NONE:
        return "NONE";
    case POWER_FAULT_THERMAL_DELTA_T:
        return "THERMAL_DELTA_T";
    case POWER_FAULT_THERMAL_EXHAUST:
        return "THERMAL_EXHAUST";
    case POWER_FAULT_ACOUSTIC_ANOMALY:
        return "ACOUSTIC_ANOMALY";
    case POWER_FAULT_SENSOR_CRC:
        return "SENSOR_CRC";
    case POWER_FAULT_VBUS_LOST:
        return "VBUS_LOST";
    case POWER_FAULT_MANUAL_ESTOP:
        return "MANUAL_ESTOP";
    default:
        return "UNKNOWN";
    }
}

const char *power_fsm_event_name(power_fsm_event_t event)
{
    switch (event) {
    case POWER_EVT_NONE:
        return "NONE";
    case POWER_EVT_WAKE_WORD:
        return "WAKE_WORD";
    case POWER_EVT_BOOT_CMD:
        return "BOOT_CMD";
    case POWER_EVT_START_BURN_IN:
        return "START_BURN_IN";
    case POWER_EVT_STOP_BURN_IN:
        return "STOP_BURN_IN";
    case POWER_EVT_SLEEP_CMD:
        return "SLEEP_CMD";
    case POWER_EVT_SENSOR_CRC_FAULT:
        return "SENSOR_CRC_FAULT";
    case POWER_EVT_EMERGENCY_CMD:
        return "EMERGENCY_CMD";
    case POWER_EVT_RESET_CUTOFF:
        return "RESET_CUTOFF";
    default:
        return "UNKNOWN";
    }
}
