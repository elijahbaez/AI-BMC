#include "power_fsm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static power_fsm_event_t parse_event(const char *name)
{
    if (strcmp(name, "NONE") == 0) return POWER_EVT_NONE;
    if (strcmp(name, "WAKE_WORD") == 0) return POWER_EVT_WAKE_WORD;
    if (strcmp(name, "BOOT_CMD") == 0) return POWER_EVT_BOOT_CMD;
    if (strcmp(name, "START_BURN_IN") == 0) return POWER_EVT_START_BURN_IN;
    if (strcmp(name, "STOP_BURN_IN") == 0) return POWER_EVT_STOP_BURN_IN;
    if (strcmp(name, "SLEEP_CMD") == 0) return POWER_EVT_SLEEP_CMD;
    if (strcmp(name, "SENSOR_CRC_FAULT") == 0) return POWER_EVT_SENSOR_CRC_FAULT;
    if (strcmp(name, "EMERGENCY_CMD") == 0) return POWER_EVT_EMERGENCY_CMD;
    if (strcmp(name, "RESET_CUTOFF") == 0) return POWER_EVT_RESET_CUTOFF;
    return POWER_EVT_NONE;
}

static void print_json(
    power_fsm_status_t status,
    const power_fsm_t *fsm,
    const power_fsm_outputs_t *out)
{
    printf(
        "{\"status\":%d,\"state\":\"%s\",\"prev_state\":\"%s\",\"state_changed\":%s,"
        "\"pwr_sw\":%s,\"pulse_active\":%s,\"pulse_duration_ms\":%u,"
        "\"launch_bench_macro\":%s,\"log_fault\":%s,\"fault\":\"%s\","
        "\"fault_to_cutoff_ms\":%u,\"illegal_count\":%u}\n",
        (int)status,
        power_fsm_state_name(fsm->state),
        power_fsm_state_name(out->prev_state),
        out->state_changed ? "true" : "false",
        fsm->pwr_sw_level ? "true" : "false",
        fsm->pulse_active ? "true" : "false",
        (unsigned)fsm->pulse_duration_ms,
        out->launch_bench_macro ? "true" : "false",
        out->log_fault_to_nvs ? "true" : "false",
        power_fsm_fault_name(fsm->last_fault),
        (unsigned)out->fault_to_cutoff_ms,
        (unsigned)fsm->illegal_event_count);
    fflush(stdout);
}

int main(void)
{
    power_fsm_t fsm;
    power_fsm_outputs_t out;
    power_fsm_init(&fsm, NULL, 0ULL);
    memset(&out, 0, sizeof(out));

    char line[512];
    while (fgets(line, sizeof(line), stdin) != NULL) {
        char cmd[32] = {0};
        if (sscanf(line, "%31s", cmd) != 1) {
            continue;
        }
        if (strcmp(cmd, "QUIT") == 0) {
            break;
        }
        if (strcmp(cmd, "INIT") == 0) {
            unsigned long long now_ms = 0ULL;
            (void)sscanf(line, "INIT %llu", &now_ms);
            power_fsm_status_t st = power_fsm_init(&fsm, NULL, (uint64_t)now_ms);
            memset(&out, 0, sizeof(out));
            print_json(st, &fsm, &out);
            continue;
        }
        if (strcmp(cmd, "TICK") == 0) {
            unsigned long long now_ms = 0ULL;
            int vbus = 0, valid = 1;
            float intake = 25.0f, exhaust = 35.0f, anomaly = 0.0f;
            if (sscanf(line, "TICK %llu %d %d %f %f %f",
                       &now_ms, &vbus, &valid, &intake, &exhaust, &anomaly) == 6) {
                power_fsm_inputs_t in = {
                    .vbus_present = (vbus != 0),
                    .thermal_valid = (valid != 0),
                    .intake_temp_c = intake,
                    .exhaust_temp_c = exhaust,
                    .anomaly_score = anomaly,
                };
                power_fsm_status_t st = power_fsm_tick(&fsm, &in, (uint64_t)now_ms, &out);
                print_json(st, &fsm, &out);
                continue;
            }
        }
        if (strcmp(cmd, "EVT") == 0) {
            unsigned long long now_ms = 0ULL;
            char evt_name[32] = {0};
            int vbus = 0, valid = 1;
            float intake = 25.0f, exhaust = 35.0f, anomaly = 0.0f;
            if (sscanf(line, "EVT %llu %31s %d %d %f %f %f",
                       &now_ms, evt_name, &vbus, &valid, &intake, &exhaust, &anomaly) == 7) {
                power_fsm_inputs_t in = {
                    .vbus_present = (vbus != 0),
                    .thermal_valid = (valid != 0),
                    .intake_temp_c = intake,
                    .exhaust_temp_c = exhaust,
                    .anomaly_score = anomaly,
                };
                power_fsm_status_t st = power_fsm_handle_event(
                    &fsm, parse_event(evt_name), &in, (uint64_t)now_ms, &out);
                print_json(st, &fsm, &out);
                continue;
            }
        }
        printf("{\"status\":-99,\"error\":\"invalid_command\"}\n");
        fflush(stdout);
    }
    return 0;
}
