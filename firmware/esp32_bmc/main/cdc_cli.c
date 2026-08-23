#include "cdc_cli.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_fault_log.h"
#include "power_task.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "cdc_cli";

#define CLI_TASK_CORE         0
#define CLI_TASK_STACK_BYTES  4096
#define CLI_TASK_PRIORITY     4
#define CLI_LINE_MAX          256

static void print_snapshot_json(const aibmc_power_snapshot_t *s, int cmd_status)
{
    printf(
        "{\"status\":%d,\"state\":\"%s\",\"fault\":\"%s\",\"vbus\":%s,\"pwr_sw\":%s,"
        "\"loopback\":%s,\"pulse_active\":%s,\"pulse_duration_ms\":%lu,"
        "\"thermal_valid\":%s,\"intake_c\":%.2f,\"exhaust_c\":%.2f,\"delta_t\":%.2f,"
        "\"anomaly\":%.3f,\"cutoff_latency_us\":%lu,\"transitions\":%lu,"
        "\"illegal_events\":%lu,\"uptime_ms\":%llu}\n",
        cmd_status,
        power_fsm_state_name(s->state),
        power_fsm_fault_name(s->last_fault),
        s->vbus_present ? "true" : "false",
        s->pwr_sw_level ? "true" : "false",
        s->loopback_level ? "true" : "false",
        s->pulse_active ? "true" : "false",
        (unsigned long)s->pulse_duration_ms,
        s->thermal_valid ? "true" : "false",
        s->intake_temp_c,
        s->exhaust_temp_c,
        s->delta_t_c,
        s->anomaly_score,
        (unsigned long)s->last_cutoff_latency_us,
        (unsigned long)s->transition_count,
        (unsigned long)s->illegal_event_count,
        (unsigned long long)s->uptime_ms);
    fflush(stdout);
}

static void handle_inject(char *args)
{
    if (args != NULL && strstr(args, "CLEAR") != NULL) {
        power_task_clear_override();
        aibmc_power_snapshot_t snap;
        power_task_get_snapshot(&snap);
        print_snapshot_json(&snap, 0);
        return;
    }

    aibmc_sensor_override_t ov = {
        .vbus_override_enabled = true,
        .vbus_override_val = true,
        .thermal_valid = true,
        .intake_temp_c = 25.0f,
        .exhaust_temp_c = 35.0f,
        .anomaly_score = 0.02f,
    };

    aibmc_power_snapshot_t cur;
    power_task_get_snapshot(&cur);
    ov.vbus_override_val = cur.vbus_present;
    ov.thermal_valid = cur.thermal_valid;
    ov.intake_temp_c = cur.intake_temp_c;
    ov.exhaust_temp_c = cur.exhaust_temp_c;
    ov.anomaly_score = cur.anomaly_score;

    char *saveptr = NULL;
    for (char *tok = strtok_r(args, " \t", &saveptr); tok != NULL; tok = strtok_r(NULL, " \t", &saveptr)) {
        if (strncmp(tok, "VBUS=", 5) == 0) {
            ov.vbus_override_enabled = true;
            ov.vbus_override_val = (atoi(tok + 5) != 0);
        } else if (strncmp(tok, "VALID=", 6) == 0) {
            ov.thermal_valid = (atoi(tok + 6) != 0);
        } else if (strncmp(tok, "INTAKE=", 7) == 0) {
            ov.intake_temp_c = strtof(tok + 7, NULL);
        } else if (strncmp(tok, "EXHAUST=", 8) == 0) {
            ov.exhaust_temp_c = strtof(tok + 8, NULL);
        } else if (strncmp(tok, "ANOMALY=", 8) == 0) {
            ov.anomaly_score = strtof(tok + 8, NULL);
        }
    }

    power_task_set_override(&ov);
    vTaskDelay(pdMS_TO_TICKS(25));
    aibmc_power_snapshot_t snap;
    power_task_get_snapshot(&snap);
    print_snapshot_json(&snap, 0);
}

static void handle_faults_dump(void)
{
    aibmc_fault_record_t records[AIBMC_FAULT_LOG_CAPACITY];
    uint32_t count = 0;
    uint32_t total = 0;
    esp_err_t err = nvs_fault_log_read_all(records, AIBMC_FAULT_LOG_CAPACITY, &count, &total);
    if (err != ESP_OK) {
        printf("{\"status\":-1,\"error\":\"%s\"}\n", esp_err_to_name(err));
        fflush(stdout);
        return;
    }

    printf("{\"status\":0,\"total_faults\":%lu,\"records\":[", (unsigned long)total);
    for (uint32_t i = 0; i < count; ++i) {
        const aibmc_fault_record_t *r = &records[i];
        printf("%s{\"seq\":%lu,\"ts_ms\":%llu,\"fault\":\"%s\",\"delta_t\":%.2f,"
               "\"exhaust_c\":%.2f,\"anomaly\":%.3f,\"latency_us\":%lu}",
               (i > 0) ? "," : "",
               (unsigned long)r->sequence,
               (unsigned long long)r->timestamp_ms,
               power_fsm_fault_name((power_fsm_fault_t)r->fault_code),
               r->delta_t_c,
               r->exhaust_temp_c,
               r->anomaly_score,
               (unsigned long)r->cutoff_latency_us);
    }
    printf("]}\n");
    fflush(stdout);
}

static void process_line(char *line)
{
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n' || isspace((unsigned char)line[len - 1]))) {
        line[--len] = '\0';
    }
    if (len == 0) {
        return;
    }

    char *space = strchr(line, ' ');
    char *args = NULL;
    if (space != NULL) {
        *space = '\0';
        args = space + 1;
    }

    if (strcmp(line, "PING") == 0) {
        printf("{\"pong\":true,\"phase\":1}\n");
        fflush(stdout);
        return;
    }
    if (strcmp(line, "STATUS") == 0) {
        aibmc_power_snapshot_t snap;
        power_task_get_snapshot(&snap);
        print_snapshot_json(&snap, 0);
        return;
    }
    if (strcmp(line, "INJECT") == 0) {
        handle_inject(args);
        return;
    }
    if (strcmp(line, "FAULTS") == 0) {
        handle_faults_dump();
        return;
    }
    if (strcmp(line, "CLEAR_FAULTS") == 0) {
        esp_err_t err = nvs_fault_log_clear();
        printf("{\"status\":%d,\"cleared\":true}\n", (err == ESP_OK) ? 0 : -1);
        fflush(stdout);
        return;
    }
    if (strcmp(line, "PULSE_TEST") == 0) {
        uint32_t width_ms = (args != NULL) ? (uint32_t)atoi(args) : 50U;
        if (width_ms == 0U) {
            width_ms = 50U;
        }
        bool seen_high = false;
        esp_err_t err = power_task_run_pulse_test(width_ms, &seen_high);
        printf("{\"status\":%d,\"width_ms\":%lu,\"loopback_high\":%s}\n",
               (err == ESP_OK) ? 0 : -1,
               (unsigned long)width_ms,
               seen_high ? "true" : "false");
        fflush(stdout);
        return;
    }

    power_fsm_event_t evt = POWER_EVT_NONE;
    if (strcmp(line, "WAKE") == 0) {
        evt = POWER_EVT_WAKE_WORD;
    } else if (strcmp(line, "BOOT") == 0) {
        evt = POWER_EVT_BOOT_CMD;
    } else if (strcmp(line, "START_BURN_IN") == 0) {
        evt = POWER_EVT_START_BURN_IN;
    } else if (strcmp(line, "STOP_BURN_IN") == 0) {
        evt = POWER_EVT_STOP_BURN_IN;
    } else if (strcmp(line, "SLEEP") == 0) {
        evt = POWER_EVT_SLEEP_CMD;
    } else if (strcmp(line, "CRC_FAULT") == 0) {
        evt = POWER_EVT_SENSOR_CRC_FAULT;
    } else if (strcmp(line, "ESTOP") == 0) {
        evt = POWER_EVT_EMERGENCY_CMD;
    } else if (strcmp(line, "RESET") == 0) {
        evt = POWER_EVT_RESET_CUTOFF;
    } else {
        printf("{\"status\":-99,\"error\":\"unknown_command\",\"cmd\":\"%s\"}\n", line);
        fflush(stdout);
        return;
    }

    power_fsm_status_t st = power_task_send_event(evt, 200U);
    aibmc_power_snapshot_t snap;
    power_task_get_snapshot(&snap);
    print_snapshot_json(&snap, (int)st);
}

static void cdc_cli_loop(void *arg)
{
    (void)arg;
    char line[CLI_LINE_MAX];
    size_t idx = 0;
    ESP_LOGI(TAG, "CDC CLI ready on Core %d", xPortGetCoreID());

    while (1) {
        int ch = fgetc(stdin);
        if (ch == EOF) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (ch == '\n' || ch == '\r') {
            if (idx > 0) {
                line[idx] = '\0';
                process_line(line);
                idx = 0;
            }
        } else if (idx < (sizeof(line) - 1)) {
            line[idx++] = (char)ch;
        } else {
            idx = 0;
        }
    }
}

esp_err_t cdc_cli_start(void)
{
    BaseType_t ok = xTaskCreatePinnedToCore(
        cdc_cli_loop,
        "CDC_CLI",
        CLI_TASK_STACK_BYTES,
        NULL,
        CLI_TASK_PRIORITY,
        NULL,
        CLI_TASK_CORE);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}
