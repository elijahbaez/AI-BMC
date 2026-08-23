#include "power_fsm.h"

#include <stdio.h>
#include <stdlib.h>

#define ASSERT_TRUE(cond)                                                               \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            fprintf(stderr, "ASSERT_TRUE failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            exit(1);                                                                    \
        }                                                                               \
    } while (0)

#define ASSERT_EQ_INT(a, b)                                                             \
    do {                                                                                \
        long long _va = (long long)(a);                                                 \
        long long _vb = (long long)(b);                                                 \
        if (_va != _vb) {                                                               \
            fprintf(stderr, "ASSERT_EQ_INT failed at %s:%d: %lld != %lld\n",            \
                    __FILE__, __LINE__, _va, _vb);                                      \
            exit(1);                                                                    \
        }                                                                               \
    } while (0)

static power_fsm_inputs_t healthy_inputs(bool vbus)
{
    power_fsm_inputs_t in = {
        .vbus_present = vbus,
        .thermal_valid = true,
        .intake_temp_c = 28.0f,
        .exhaust_temp_c = 39.4f,
        .anomaly_score = 0.03f,
    };
    return in;
}

static void test_cold_boot_pulse_exact_300ms(void)
{
    power_fsm_t fsm;
    power_fsm_outputs_t out;
    power_fsm_inputs_t in = healthy_inputs(false);

    ASSERT_EQ_INT(power_fsm_init(&fsm, NULL, 1000ULL), POWER_FSM_OK);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_HOST_OFF);

    ASSERT_EQ_INT(power_fsm_handle_event(&fsm, POWER_EVT_WAKE_WORD, &in, 1000ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_BENCH_IDLE);
    ASSERT_TRUE(out.state_changed);
    ASSERT_TRUE(out.pwr_sw_level);

    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 1299ULL, &out), POWER_FSM_OK);
    ASSERT_TRUE(out.pwr_sw_level);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_BENCH_IDLE);

    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 1300ULL, &out), POWER_FSM_OK);
    ASSERT_TRUE(!out.pwr_sw_level);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_BENCH_IDLE);

    /* VBUS rises within grace period and stays healthy. */
    in.vbus_present = true;
    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 2000ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_BENCH_IDLE);

    /* Host shuts down -> VBUS drops -> clean return to HOST_OFF. */
    in.vbus_present = false;
    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 2500ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_HOST_OFF);
}

static void test_failed_boot_vbus_grace_timeout(void)
{
    power_fsm_t fsm;
    power_fsm_outputs_t out;
    power_fsm_inputs_t in = healthy_inputs(false);

    ASSERT_EQ_INT(power_fsm_init(&fsm, NULL, 0ULL), POWER_FSM_OK);
    ASSERT_EQ_INT(power_fsm_handle_event(&fsm, POWER_EVT_BOOT_CMD, &in, 0ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_BENCH_IDLE);

    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 2999ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_BENCH_IDLE);

    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 3000ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_HOST_OFF);
}

static void test_thermal_delta_t_cutoff_5000ms(void)
{
    power_fsm_t fsm;
    power_fsm_outputs_t out;
    power_fsm_inputs_t in = healthy_inputs(true);

    ASSERT_EQ_INT(power_fsm_init(&fsm, NULL, 0ULL), POWER_FSM_OK);
    ASSERT_EQ_INT(power_fsm_handle_event(&fsm, POWER_EVT_BOOT_CMD, &in, 100ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 450ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(power_fsm_handle_event(&fsm, POWER_EVT_START_BURN_IN, &in, 500ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_BURN_IN_WATCHDOG);
    ASSERT_TRUE(out.launch_bench_macro);

    /* Delta T = 56.0 - 30.0 = 26.0 C >= 25.0 C limit. */
    in.intake_temp_c = 30.0f;
    in.exhaust_temp_c = 56.0f;
    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 1000ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_EMERGENCY_CUTOFF);
    ASSERT_EQ_INT(out.fault_reason, POWER_FAULT_THERMAL_DELTA_T);
    ASSERT_TRUE(out.log_fault_to_nvs);
    ASSERT_TRUE(out.pwr_sw_level);
    ASSERT_TRUE(out.fault_to_cutoff_ms <= POWER_FSM_CUTOFF_LATENCY_BUDGET_MS);

    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 5999ULL, &out), POWER_FSM_OK);
    ASSERT_TRUE(out.pwr_sw_level);

    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 6000ULL, &out), POWER_FSM_OK);
    ASSERT_TRUE(!out.pwr_sw_level);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_EMERGENCY_CUTOFF);
}

static void test_thermal_exhaust_limit_cutoff(void)
{
    power_fsm_t fsm;
    power_fsm_outputs_t out;
    power_fsm_inputs_t in = healthy_inputs(true);

    ASSERT_EQ_INT(power_fsm_init(&fsm, NULL, 0ULL), POWER_FSM_OK);
    ASSERT_EQ_INT(power_fsm_handle_event(&fsm, POWER_EVT_BOOT_CMD, &in, 0ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(power_fsm_handle_event(&fsm, POWER_EVT_START_BURN_IN, &in, 500ULL, &out), POWER_FSM_OK);

    /* Delta T = 15 C (< 25 C), but exhaust = 75.5 C >= 75 C limit. */
    in.intake_temp_c = 60.5f;
    in.exhaust_temp_c = 75.5f;
    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 600ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_EMERGENCY_CUTOFF);
    ASSERT_EQ_INT(out.fault_reason, POWER_FAULT_THERMAL_EXHAUST);
    ASSERT_TRUE(out.pwr_sw_level);
}

static void test_acoustic_persistence_gt_5s_vs_transient(void)
{
    power_fsm_t fsm;
    power_fsm_outputs_t out;
    power_fsm_inputs_t in = healthy_inputs(true);

    ASSERT_EQ_INT(power_fsm_init(&fsm, NULL, 0ULL), POWER_FSM_OK);
    ASSERT_EQ_INT(power_fsm_handle_event(&fsm, POWER_EVT_BOOT_CMD, &in, 0ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(power_fsm_handle_event(&fsm, POWER_EVT_START_BURN_IN, &in, 500ULL, &out), POWER_FSM_OK);

    /* Transient 4900 ms spike should NOT trip emergency cutoff. */
    in.anomaly_score = 0.92f;
    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 1000ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 5900ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_BURN_IN_WATCHDOG);

    /* Drops back to normal -> timer resets. */
    in.anomaly_score = 0.10f;
    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 6000ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_BURN_IN_WATCHDOG);

    /* Sustained spike: exactly 5000 ms does not exceed >5s, 5001 ms triggers cutoff. */
    in.anomaly_score = 0.85f;
    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 7000ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 12000ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_BURN_IN_WATCHDOG);

    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 12001ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_EMERGENCY_CUTOFF);
    ASSERT_EQ_INT(out.fault_reason, POWER_FAULT_ACOUSTIC_ANOMALY);
    ASSERT_TRUE(out.pwr_sw_level);
}

static void test_sensor_crc_and_vbus_loss_in_burn_in(void)
{
    power_fsm_t fsm;
    power_fsm_outputs_t out;
    power_fsm_inputs_t in = healthy_inputs(true);

    /* CRC fault via thermal_valid == false. */
    ASSERT_EQ_INT(power_fsm_init(&fsm, NULL, 0ULL), POWER_FSM_OK);
    ASSERT_EQ_INT(power_fsm_handle_event(&fsm, POWER_EVT_BOOT_CMD, &in, 0ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(power_fsm_handle_event(&fsm, POWER_EVT_START_BURN_IN, &in, 400ULL, &out), POWER_FSM_OK);
    in.thermal_valid = false;
    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 500ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_EMERGENCY_CUTOFF);
    ASSERT_EQ_INT(out.fault_reason, POWER_FAULT_SENSOR_CRC);

    /* VBUS loss during BURN_IN logs fault and transitions to HOST_OFF. */
    in = healthy_inputs(true);
    ASSERT_EQ_INT(power_fsm_init(&fsm, NULL, 0ULL), POWER_FSM_OK);
    ASSERT_EQ_INT(power_fsm_handle_event(&fsm, POWER_EVT_BOOT_CMD, &in, 0ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(power_fsm_handle_event(&fsm, POWER_EVT_START_BURN_IN, &in, 400ULL, &out), POWER_FSM_OK);
    in.vbus_present = false;
    ASSERT_EQ_INT(power_fsm_tick(&fsm, &in, 500ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_HOST_OFF);
    ASSERT_EQ_INT(out.fault_reason, POWER_FAULT_VBUS_LOST);
    ASSERT_TRUE(out.log_fault_to_nvs);
}

static void test_illegal_transitions_and_cutoff_latch(void)
{
    power_fsm_t fsm;
    power_fsm_outputs_t out;
    power_fsm_inputs_t in = healthy_inputs(false);

    ASSERT_EQ_INT(power_fsm_init(&fsm, NULL, 0ULL), POWER_FSM_OK);
    ASSERT_EQ_INT(
        power_fsm_handle_event(&fsm, POWER_EVT_START_BURN_IN, &in, 10ULL, &out),
        POWER_FSM_ERR_ILLEGAL_TRANSITION);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_HOST_OFF);

    /* Boot then try START_BURN_IN without VBUS. */
    ASSERT_EQ_INT(power_fsm_handle_event(&fsm, POWER_EVT_BOOT_CMD, &in, 20ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(
        power_fsm_handle_event(&fsm, POWER_EVT_START_BURN_IN, &in, 400ULL, &out),
        POWER_FSM_ERR_ILLEGAL_TRANSITION);

    /* Manual E-STOP latches EMERGENCY_CUTOFF. */
    in.vbus_present = true;
    ASSERT_EQ_INT(power_fsm_handle_event(&fsm, POWER_EVT_EMERGENCY_CMD, &in, 500ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_EMERGENCY_CUTOFF);
    ASSERT_EQ_INT(out.fault_reason, POWER_FAULT_MANUAL_ESTOP);

    /* Cannot boot or reset while pulse active or VBUS still high. */
    ASSERT_EQ_INT(
        power_fsm_handle_event(&fsm, POWER_EVT_BOOT_CMD, &in, 1000ULL, &out),
        POWER_FSM_ERR_ILLEGAL_TRANSITION);
    ASSERT_EQ_INT(
        power_fsm_handle_event(&fsm, POWER_EVT_RESET_CUTOFF, &in, 6000ULL, &out),
        POWER_FSM_ERR_ILLEGAL_TRANSITION);

    /* Once 5000 ms pulse expires and VBUS drops, reset succeeds. */
    in.vbus_present = false;
    ASSERT_EQ_INT(power_fsm_handle_event(&fsm, POWER_EVT_RESET_CUTOFF, &in, 6000ULL, &out), POWER_FSM_OK);
    ASSERT_EQ_INT(fsm.state, POWER_STATE_HOST_OFF);
}

int main(void)
{
    test_cold_boot_pulse_exact_300ms();
    test_failed_boot_vbus_grace_timeout();
    test_thermal_delta_t_cutoff_5000ms();
    test_thermal_exhaust_limit_cutoff();
    test_acoustic_persistence_gt_5s_vs_transient();
    test_sensor_crc_and_vbus_loss_in_burn_in();
    test_illegal_transitions_and_cutoff_latch();
    printf("All power_fsm unit tests passed.\n");
    return 0;
}
