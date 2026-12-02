#include "cdc_cli.h"

#include "ai_mlp.h"
#include "ai_mlp_baseline_weights.h"
#include "audio_dma.h"
#include "esp_log.h"
#include "fpga_spi.h"
#include "spi_stress_test.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "inference_router.h"
#include "nvs_fault_log.h"
#include "power_task.h"
#include "tinyusb_bridge.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "cdc_cli";

#define CLI_TASK_CORE          0
#define CLI_TASK_STACK_BYTES   8192
#define UART_STDIN_STACK_BYTES 4096
#define CLI_TASK_PRIORITY      4
#define CLI_LINE_MAX          256
#define CLI_QUEUE_LEN         16

static QueueHandle_t s_cmd_queue = NULL;

static void emit_line(const char *line)
{
    printf("%s\n", line);
    fflush(stdout);
    tinyusb_bridge_send_line(line);
}

static void print_snapshot_json(const aibmc_power_snapshot_t *s, int cmd_status)
{
    char buf[384];
    snprintf(
        buf,
        sizeof(buf),
        "{\"status\":%d,\"state\":\"%s\",\"fault\":\"%s\",\"vbus\":%s,\"pwr_sw\":%s,"
        "\"loopback\":%s,\"pulse_active\":%s,\"pulse_duration_ms\":%lu,"
        "\"thermal_valid\":%s,\"intake_c\":%.2f,\"exhaust_c\":%.2f,\"delta_t\":%.2f,"
        "\"anomaly\":%.3f,\"pred_class\":\"%s\",\"backend\":\"%s\",\"fpga_cycles\":%lu,"
        "\"cutoff_latency_us\":%lu,\"transitions\":%lu,\"illegal_events\":%lu,\"uptime_ms\":%llu}",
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
        ai_mlp_class_name(s->pred_class),
        s->inference_backend,
        (unsigned long)s->last_infer_cycles,
        (unsigned long)s->last_cutoff_latency_us,
        (unsigned long)s->transition_count,
        (unsigned long)s->illegal_event_count,
        (unsigned long long)s->uptime_ms);
    emit_line(buf);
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

    aibmc_power_snapshot_t cur;
    power_task_get_snapshot(&cur);
    aibmc_sensor_override_t ov = {
        .vbus_override_enabled = false,
        .vbus_override_val = cur.vbus_present,
        .thermal_override_enabled = false,
        .thermal_valid = cur.thermal_valid,
        .intake_temp_c = cur.intake_temp_c,
        .exhaust_temp_c = cur.exhaust_temp_c,
        .anomaly_override_enabled = false,
        .anomaly_score = cur.anomaly_score,
    };

    char *saveptr = NULL;
    for (char *tok = strtok_r(args, " \t", &saveptr); tok != NULL; tok = strtok_r(NULL, " \t", &saveptr)) {
        if (strncmp(tok, "VBUS=", 5) == 0) {
            ov.vbus_override_enabled = true;
            ov.vbus_override_val = (atoi(tok + 5) != 0);
        } else if (strncmp(tok, "VALID=", 6) == 0) {
            ov.thermal_override_enabled = true;
            ov.thermal_valid = (atoi(tok + 6) != 0);
        } else if (strncmp(tok, "INTAKE=", 7) == 0) {
            ov.thermal_override_enabled = true;
            ov.intake_temp_c = strtof(tok + 7, NULL);
        } else if (strncmp(tok, "EXHAUST=", 8) == 0) {
            ov.thermal_override_enabled = true;
            ov.exhaust_temp_c = strtof(tok + 8, NULL);
        } else if (strncmp(tok, "ANOMALY=", 8) == 0) {
            ov.anomaly_override_enabled = true;
            ov.anomaly_score = strtof(tok + 8, NULL);
        }
    }

    power_task_set_override(&ov);
    vTaskDelay(pdMS_TO_TICKS(25));
    aibmc_power_snapshot_t snap;
    power_task_get_snapshot(&snap);
    print_snapshot_json(&snap, 0);
}

static void handle_audio_inject(const char *arg)
{
    int8_t vec[AI_MLP_N_IN] = {0};
    if (arg != NULL && strcmp(arg, "WAKE") == 0) {
        for (uint32_t i = 0; i < AI_MLP_N_IN; ++i) {
            float v = 36.0f * (i >= 10 && i <= 18 ? 1.0f : 0.0f) + 24.0f * (i >= 38 && i <= 46 ? 1.0f : 0.0f) - 10.0f;
            vec[i] = (int8_t)v;
        }
    } else if (arg != NULL && strcmp(arg, "BURN_IN") == 0) {
        for (uint32_t i = 0; i < AI_MLP_N_IN; ++i) {
            float v = (i >= 20 && i <= 32) ? 34.0f : ((i <= 12) ? -18.0f : 0.0f);
            vec[i] = (int8_t)v;
        }
    } else if (arg != NULL && strcmp(arg, "ANOMALY") == 0) {
        for (uint32_t i = 0; i < AI_MLP_N_IN; ++i) {
            vec[i] = (i % 4 == 0) ? 30 : ((i % 4 == 2) ? -30 : 12);
        }
    } else {
        for (uint32_t i = 0; i < AI_MLP_N_IN; ++i) {
            vec[i] = (i < 16) ? (int8_t)(20 - (int8_t)i) : -6;
        }
    }

    esp_err_t err = audio_dma_submit_synthetic(vec);
    vTaskDelay(pdMS_TO_TICKS(30));
    aibmc_power_snapshot_t snap;
    power_task_get_snapshot(&snap);
    print_snapshot_json(&snap, (err == ESP_OK) ? 0 : -1);
}

static void handle_faults_dump(void)
{
    aibmc_fault_record_t records[AIBMC_FAULT_LOG_CAPACITY];
    uint32_t count = 0;
    uint32_t total = 0;
    esp_err_t err = nvs_fault_log_read_all(records, AIBMC_FAULT_LOG_CAPACITY, &count, &total);
    if (err != ESP_OK) {
        char err_buf[96];
        snprintf(err_buf, sizeof(err_buf), "{\"status\":-1,\"error\":\"%s\"}", esp_err_to_name(err));
        emit_line(err_buf);
        return;
    }

    static char out_buf[1536];
    int pos = snprintf(out_buf, sizeof(out_buf), "{\"status\":0,\"total_faults\":%lu,\"records\":[", (unsigned long)total);
    for (uint32_t i = 0; i < count && pos > 0 && (size_t)pos < sizeof(out_buf) - 160; ++i) {
        const aibmc_fault_record_t *r = &records[i];
        pos += snprintf(
            out_buf + pos,
            sizeof(out_buf) - (size_t)pos,
            "%s{\"seq\":%lu,\"ts_ms\":%llu,\"fault\":\"%s\",\"delta_t\":%.2f,"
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
    snprintf(out_buf + pos, sizeof(out_buf) - (size_t)pos, "]}");
    emit_line(out_buf);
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
        emit_line("{\"pong\":true,\"phase\":4}");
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
    if (strcmp(line, "AUDIO_INJECT") == 0) {
        handle_audio_inject(args);
        return;
    }
    if (strcmp(line, "AUDIO_WAKE") == 0) {
        if (args != NULL && (*args == '0' || *args == '1')) {
            inference_router_set_voice_wake_enabled(*args == '1');
        }
        char buf[64];
        snprintf(buf, sizeof(buf), "{\"status\":0,\"audio_wake\":%s}",
                 inference_router_get_voice_wake_enabled() ? "true" : "false");
        emit_line(buf);
        return;
    }
    if (strcmp(line, "AUDIO_DUMP") == 0) {
        int8_t feat[AI_MLP_N_IN];
        int32_t pp = 0;
        uint32_t seq = 0;
        bool active = false;
        bool synthetic = false;
        audio_dma_get_latest(feat, &pp, &seq, &active, &synthetic);

        static char dump_buf[512];
        int pos = snprintf(
            dump_buf,
            sizeof(dump_buf),
            "{\"status\":0,\"seq\":%lu,\"pp\":%ld,\"active\":%s,\"synthetic\":%s,\"features\":[",
            (unsigned long)seq,
            (long)pp,
            active ? "true" : "false",
            synthetic ? "true" : "false");
        for (uint32_t i = 0; i < AI_MLP_N_IN && pos > 0 && (size_t)pos < sizeof(dump_buf) - 16; ++i) {
            pos += snprintf(dump_buf + pos, sizeof(dump_buf) - (size_t)pos, "%s%d", (i > 0) ? "," : "", (int)feat[i]);
        }
        snprintf(dump_buf + pos, sizeof(dump_buf) - (size_t)pos, "]}");
        emit_line(dump_buf);
        return;
    }
    if (strcmp(line, "BACKEND") == 0) {
        if (args != NULL && strcmp(args, "FPGA") == 0) {
            inference_router_set_backend(AIBMC_BACKEND_FPGA_SPI);
        } else {
            inference_router_set_backend(AIBMC_BACKEND_LOCAL);
        }
        char buf[96];
        snprintf(buf, sizeof(buf), "{\"status\":0,\"backend\":\"%s\"}",
                 (inference_router_get_backend() == AIBMC_BACKEND_FPGA_SPI) ? "FPGA_SPI" : "LOCAL_ESP_NN");
        emit_line(buf);
        return;
    }
    if (strcmp(line, "HID_TEST") == 0) {
        esp_err_t err = tinyusb_bridge_send_bench_macro();
        char buf[96];
        snprintf(buf, sizeof(buf), "{\"status\":%d,\"hid_mounted\":%s}",
                 (err == ESP_OK) ? 0 : -1,
                 tinyusb_bridge_is_mounted() ? "true" : "false");
        emit_line(buf);
        return;
    }
    if (strcmp(line, "FPGA_PROBE") == 0) {
        fpga_probe_info_t info;
        esp_err_t err = fpga_spi_probe(&info);
        char buf[220];
        snprintf(buf, sizeof(buf),
                 "{\"status\":%d,\"link_ok\":%s,\"hw_id\":\"0x%02X\",\"ready_magic\":\"0x%08lX\","
                 "\"ready_ok\":%s,\"vga_ok\":%s,\"host_infers\":%lu,\"rx_count\":%u}",
                 (err == ESP_OK) ? 0 : -1,
                 info.link_ok ? "true" : "false",
                 (unsigned)info.status.hw_id,
                 (unsigned long)info.ready_magic,
                 info.ready_magic_ok ? "true" : "false",
                 info.vga_magic_ok ? "true" : "false",
                 (unsigned long)info.host_infers,
                 (unsigned)info.status.rx_count);
        emit_line(buf);
        return;
    }
    if (strcmp(line, "FPGA_INFER") == 0) {
        fpga_infer_result_t res;
        esp_err_t err = fpga_spi_infer(g_baseline_default_input, true, &res);
        char buf[240];
        snprintf(buf, sizeof(buf),
                 "{\"status\":%d,\"success\":%s,\"used_irq\":%s,\"pred_class\":%lu,\"match_ok\":%lu,"
                 "\"simd_cycles\":%lu,\"scalar_cycles\":%lu,\"roundtrip_us\":%lu,"
                 "\"scores\":[%ld,%ld,%ld,%ld]}",
                 (err == ESP_OK) ? 0 : -1,
                 res.success ? "true" : "false",
                 res.used_irq ? "true" : "false",
                 (unsigned long)res.pred_class,
                 (unsigned long)res.match_ok,
                 (unsigned long)res.simd_cycles,
                 (unsigned long)res.scalar_cycles,
                 (unsigned long)res.roundtrip_us,
                 (long)res.scores[0], (long)res.scores[1],
                 (long)res.scores[2], (long)res.scores[3]);
        emit_line(buf);
        return;
    }
    if (strcmp(line, "FPGA_BENCH") == 0) {
        uint32_t iters = (args != NULL && atoi(args) > 0) ? (uint32_t)atoi(args) : 10U;
        if (iters > 200U) {
            iters = 200U;
        }
        fpga_benchmark_report_t rep;
        esp_err_t err = fpga_spi_benchmark(iters, &rep);
        char buf[260];
        snprintf(buf, sizeof(buf),
                 "{\"status\":%d,\"iterations\":%lu,\"fpga_ok\":%lu,\"parity_matches\":%lu,"
                 "\"local_us\":%lu,\"local_cycles\":%lu,\"fpga_simd_us\":%lu,\"fpga_simd_cycles\":%lu,"
                 "\"fpga_scalar_us\":%lu,\"fpga_scalar_cycles\":%lu}",
                 (err == ESP_OK) ? 0 : -1,
                 (unsigned long)rep.iterations,
                 (unsigned long)rep.fpga_ok_count,
                 (unsigned long)rep.parity_matches,
                 (unsigned long)rep.avg_local_us,
                 (unsigned long)rep.avg_local_cycles,
                 (unsigned long)rep.avg_fpga_simd_us,
                 (unsigned long)rep.avg_fpga_simd_cycles,
                 (unsigned long)rep.avg_fpga_scalar_us,
                 (unsigned long)rep.avg_fpga_scalar_cycles);
        emit_line(buf);
        return;
    }
    if (strcmp(line, "SPI_STRESS") == 0) {
        uint32_t iters = (args != NULL && atoi(args) > 0) ? (uint32_t)atoi(args) : 100U;
        if (iters > 2000U) {
            iters = 2000U;
        }
        spi_stress_report_t rep;
        esp_err_t err = fpga_spi_run_stress_suite(iters, &rep);
        char buf[220];
        snprintf(buf, sizeof(buf),
                 "{\"status\":%d,\"iterations\":%lu,\"dram_bursts\":%lu,\"infer_bursts\":%lu,"
                 "\"err_injections\":%lu,\"failures\":%lu}",
                 (err == ESP_OK) ? 0 : -1,
                 (unsigned long)rep.iterations,
                 (unsigned long)rep.dram_bursts_passed,
                 (unsigned long)rep.infer_bursts_passed,
                 (unsigned long)rep.error_injections_passed,
                 (unsigned long)rep.failures);
        emit_line(buf);
        return;
    }
    if (strcmp(line, "FAULTS") == 0) {
        handle_faults_dump();
        return;
    }
    if (strcmp(line, "CLEAR_FAULTS") == 0) {
        esp_err_t err = nvs_fault_log_clear();
        char buf[64];
        snprintf(buf, sizeof(buf), "{\"status\":%d,\"cleared\":true}", (err == ESP_OK) ? 0 : -1);
        emit_line(buf);
        return;
    }
    if (strcmp(line, "PULSE_TEST") == 0) {
        uint32_t width_ms = (args != NULL) ? (uint32_t)atoi(args) : 50U;
        if (width_ms == 0U) {
            width_ms = 50U;
        }
        bool seen_high = false;
        esp_err_t err = power_task_run_pulse_test(width_ms, &seen_high);
        char buf[96];
        snprintf(buf, sizeof(buf), "{\"status\":%d,\"width_ms\":%lu,\"loopback_high\":%s}",
                 (err == ESP_OK) ? 0 : -1,
                 (unsigned long)width_ms,
                 seen_high ? "true" : "false");
        emit_line(buf);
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
        char buf[160];
        snprintf(buf, sizeof(buf), "{\"status\":-99,\"error\":\"unknown_command\",\"cmd\":\"%s\"}", line);
        emit_line(buf);
        return;
    }

    power_fsm_status_t st = power_task_send_event(evt, 200U);
    aibmc_power_snapshot_t snap;
    power_task_get_snapshot(&snap);
    print_snapshot_json(&snap, (int)st);
}

static void uart_stdin_loop(void *arg)
{
    (void)arg;
    char line[CLI_LINE_MAX];
    size_t idx = 0;

    while (1) {
        int ch = fgetc(stdin);
        if (ch == EOF) {
            vTaskDelay(pdMS_TO_TICKS(15));
            continue;
        }
        if (ch == '\n' || ch == '\r') {
            if (idx > 0) {
                line[idx] = '\0';
                cdc_cli_enqueue_line(line);
                idx = 0;
            }
        } else if (idx < (sizeof(line) - 1)) {
            line[idx++] = (char)ch;
        } else {
            idx = 0;
        }
    }
}

static void cdc_cli_worker(void *arg)
{
    (void)arg;
    char line[CLI_LINE_MAX];
    ESP_LOGI(TAG, "CDC/Console CLI ready on Core %d", xPortGetCoreID());

    while (1) {
        if (xQueueReceive(s_cmd_queue, line, portMAX_DELAY) == pdTRUE) {
            process_line(line);
        }
    }
}

void cdc_cli_enqueue_line(const char *line)
{
    if (s_cmd_queue == NULL || line == NULL) {
        return;
    }
    char buf[CLI_LINE_MAX];
    snprintf(buf, sizeof(buf), "%s", line);
    (void)xQueueSend(s_cmd_queue, buf, 0);
}

esp_err_t cdc_cli_start(void)
{
    s_cmd_queue = xQueueCreate(CLI_QUEUE_LEN, CLI_LINE_MAX);
    if (s_cmd_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }
    BaseType_t ok1 = xTaskCreatePinnedToCore(
        cdc_cli_worker,
        "CDC_CLI",
        CLI_TASK_STACK_BYTES,
        NULL,
        CLI_TASK_PRIORITY,
        NULL,
        CLI_TASK_CORE);
    BaseType_t ok2 = xTaskCreatePinnedToCore(
        uart_stdin_loop,
        "UART_Stdin",
        UART_STDIN_STACK_BYTES,
        NULL,
        CLI_TASK_PRIORITY - 1,
        NULL,
        CLI_TASK_CORE);
    return (ok1 == pdPASS && ok2 == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}
