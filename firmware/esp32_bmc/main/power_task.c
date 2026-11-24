#include "power_task.h"

#include "board_pins.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_fault_log.h"
#include "sdkconfig.h"
#include "tinyusb_bridge.h"

#include <string.h>

static const char *TAG = "power_task";

#define POWER_TASK_CORE         0
#define POWER_TASK_STACK_BYTES  6144
#define POWER_TASK_PRIORITY     (configMAX_PRIORITIES - 2)
#define POWER_TASK_PERIOD_MS    10U
#define POWER_EVT_QUEUE_LEN     8

typedef struct {
    power_fsm_event_t event;
    uint64_t queued_us;
} power_evt_msg_t;

static power_fsm_t s_fsm;
static QueueHandle_t s_evt_queue = NULL;
static SemaphoreHandle_t s_rpc_mutex = NULL;
static SemaphoreHandle_t s_rpc_done_sem = NULL;
static power_fsm_status_t s_rpc_result = POWER_FSM_OK;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static aibmc_sensor_override_t s_override = {
    .vbus_override_enabled = false,
    .vbus_override_val = false,
    .thermal_override_enabled = false,
    .thermal_valid = true,
    .intake_temp_c = 25.0f,
    .exhaust_temp_c = 34.0f,
    .anomaly_override_enabled = false,
    .anomaly_score = 0.02f,
};

static bool s_live_thermal_valid = true;
static float s_live_intake_c = 25.0f;
static float s_live_exhaust_c = 34.0f;
static float s_live_anomaly = 0.02f;
static uint32_t s_live_pred_class = 0;
static char s_live_backend[16] = "LOCAL_ESP_NN";
static uint32_t s_live_cycles = 0;

static aibmc_power_snapshot_t s_snapshot;
static uint32_t s_last_cutoff_latency_us = 0;
static bool s_pulse_test_active = false;

static uint64_t now_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000LL);
}

static void configure_gpios(void)
{
    gpio_config_t out_cfg = {
        .pin_bit_mask = (1ULL << AIBMC_PIN_PWR_SW),
        .mode = GPIO_MODE_INPUT_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&out_cfg));
    ESP_ERROR_CHECK(gpio_set_level(AIBMC_PIN_PWR_SW, 0));

    gpio_config_t in_cfg = {
        .pin_bit_mask = (1ULL << AIBMC_PIN_VBUS_SENSE) | (1ULL << AIBMC_PIN_HIL_LOOPBACK),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&in_cfg));
}

static power_fsm_inputs_t sample_inputs(void)
{
    aibmc_sensor_override_t ov;
    bool live_valid;
    float live_in, live_ex, live_anom;

    portENTER_CRITICAL(&s_lock);
    ov = s_override;
    live_valid = s_live_thermal_valid;
    live_in = s_live_intake_c;
    live_ex = s_live_exhaust_c;
    live_anom = s_live_anomaly;
    portEXIT_CRITICAL(&s_lock);

    bool hw_vbus = (gpio_get_level(AIBMC_PIN_VBUS_SENSE) != 0);
    power_fsm_inputs_t inputs = {
        .vbus_present = ov.vbus_override_enabled ? ov.vbus_override_val : hw_vbus,
        .thermal_valid = ov.thermal_override_enabled ? ov.thermal_valid : live_valid,
        .intake_temp_c = ov.thermal_override_enabled ? ov.intake_temp_c : live_in,
        .exhaust_temp_c = ov.thermal_override_enabled ? ov.exhaust_temp_c : live_ex,
        .anomaly_score = ov.anomaly_override_enabled ? ov.anomaly_score : live_anom,
    };
    return inputs;
}

static void apply_outputs_and_snapshot(
    const power_fsm_inputs_t *inputs,
    const power_fsm_outputs_t *outputs,
    uint64_t step_start_us,
    uint64_t step_ms)
{
    bool pulse_test_busy = false;
    portENTER_CRITICAL(&s_lock);
    pulse_test_busy = s_pulse_test_active;
    portEXIT_CRITICAL(&s_lock);

    if (!pulse_test_busy) {
        gpio_set_level(AIBMC_PIN_PWR_SW, outputs->pwr_sw_level ? 1 : 0);
    }
    uint64_t gpio_written_us = (uint64_t)esp_timer_get_time();

    if (outputs->log_fault_to_nvs) {
        uint32_t latency_us = (uint32_t)(gpio_written_us - step_start_us);
        s_last_cutoff_latency_us = latency_us;

        aibmc_fault_record_t rec = {
            .sequence = 0,
            .timestamp_ms = step_ms,
            .fault_code = (uint32_t)outputs->fault_reason,
            .delta_t_c = inputs->exhaust_temp_c - inputs->intake_temp_c,
            .exhaust_temp_c = inputs->exhaust_temp_c,
            .anomaly_score = inputs->anomaly_score,
            .cutoff_latency_us = latency_us,
        };
        (void)nvs_fault_log_append(&rec);
    }

    if (outputs->state_changed) {
        ESP_LOGI(TAG, "FSM: %s -> %s (fault=%s, pwr_sw=%d)",
                 power_fsm_state_name(outputs->prev_state),
                 power_fsm_state_name(outputs->next_state),
                 power_fsm_fault_name(outputs->fault_reason),
                 outputs->pwr_sw_level ? 1 : 0);
    }

    if (outputs->launch_bench_macro) {
        (void)tinyusb_bridge_send_bench_macro();
    }

    bool loopback = (gpio_get_level(AIBMC_PIN_HIL_LOOPBACK) != 0);
    bool effective_pwr_sw = pulse_test_busy ? (gpio_get_level(AIBMC_PIN_PWR_SW) != 0) : outputs->pwr_sw_level;

    portENTER_CRITICAL(&s_lock);
    s_snapshot.state = s_fsm.state;
    s_snapshot.last_fault = s_fsm.last_fault;
    s_snapshot.vbus_present = inputs->vbus_present;
    s_snapshot.pwr_sw_level = effective_pwr_sw;
    s_snapshot.loopback_level = loopback;
    s_snapshot.pulse_active = s_fsm.pulse_active;
    s_snapshot.pulse_duration_ms = s_fsm.pulse_duration_ms;
    s_snapshot.thermal_valid = inputs->thermal_valid;
    s_snapshot.intake_temp_c = inputs->intake_temp_c;
    s_snapshot.exhaust_temp_c = inputs->exhaust_temp_c;
    s_snapshot.delta_t_c = inputs->exhaust_temp_c - inputs->intake_temp_c;
    s_snapshot.anomaly_score = inputs->anomaly_score;
    s_snapshot.pred_class = s_live_pred_class;
    snprintf(s_snapshot.inference_backend, sizeof(s_snapshot.inference_backend), "%s", s_live_backend);
    s_snapshot.last_infer_cycles = s_live_cycles;
    s_snapshot.last_cutoff_latency_us = s_last_cutoff_latency_us;
    s_snapshot.transition_count = s_fsm.transition_count;
    s_snapshot.illegal_event_count = s_fsm.illegal_event_count;
    s_snapshot.uptime_ms = step_ms;
    portEXIT_CRITICAL(&s_lock);
}

static void power_task_loop(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "PowerFSM task started on Core %d (PWR_SW=%d, VBUS=%d, LOOPBACK=%d)",
             xPortGetCoreID(), AIBMC_PIN_PWR_SW, AIBMC_PIN_VBUS_SENSE, AIBMC_PIN_HIL_LOOPBACK);

    while (1) {
        power_evt_msg_t msg;
        if (xQueueReceive(s_evt_queue, &msg, pdMS_TO_TICKS(POWER_TASK_PERIOD_MS)) == pdTRUE) {
            uint64_t step_ms = now_ms();
            power_fsm_inputs_t inputs = sample_inputs();
            power_fsm_outputs_t outputs;
            power_fsm_status_t st = power_fsm_handle_event(&s_fsm, msg.event, &inputs, step_ms, &outputs);
            apply_outputs_and_snapshot(&inputs, &outputs, msg.queued_us, step_ms);
            s_rpc_result = st;
            xSemaphoreGive(s_rpc_done_sem);
        } else {
            uint64_t step_start_us = (uint64_t)esp_timer_get_time();
            uint64_t step_ms = step_start_us / 1000ULL;
            power_fsm_inputs_t inputs = sample_inputs();
            power_fsm_outputs_t outputs;
            (void)power_fsm_tick(&s_fsm, &inputs, step_ms, &outputs);
            apply_outputs_and_snapshot(&inputs, &outputs, step_start_us, step_ms);
        }
    }
}

esp_err_t power_task_start(void)
{
    configure_gpios();

    power_fsm_config_t cfg = power_fsm_default_config();
    cfg.delta_t_limit_c = (float)CONFIG_AIBMC_DELTA_T_LIMIT_TENTHS_C / 10.0f;
    cfg.exhaust_limit_c = (float)CONFIG_AIBMC_EXHAUST_LIMIT_TENTHS_C / 10.0f;
    cfg.anomaly_threshold = (float)CONFIG_AIBMC_ANOMALY_THRESH_PCT / 100.0f;
    (void)power_fsm_init(&s_fsm, &cfg, now_ms());

    s_evt_queue = xQueueCreate(POWER_EVT_QUEUE_LEN, sizeof(power_evt_msg_t));
    s_rpc_mutex = xSemaphoreCreateMutex();
    s_rpc_done_sem = xSemaphoreCreateBinary();
    if (s_evt_queue == NULL || s_rpc_mutex == NULL || s_rpc_done_sem == NULL) {
        return ESP_ERR_NO_MEM;
    }

    BaseType_t ok = xTaskCreatePinnedToCore(
        power_task_loop,
        "PowerFSM",
        POWER_TASK_STACK_BYTES,
        NULL,
        POWER_TASK_PRIORITY,
        NULL,
        POWER_TASK_CORE);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}

power_fsm_status_t power_task_send_event(power_fsm_event_t evt, uint32_t timeout_ms)
{
    if (s_evt_queue == NULL || s_rpc_mutex == NULL || s_rpc_done_sem == NULL) {
        return POWER_FSM_ERR_NULL_ARG;
    }
    if (xSemaphoreTake(s_rpc_mutex, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return POWER_FSM_ERR_NULL_ARG;
    }

    (void)xSemaphoreTake(s_rpc_done_sem, 0);

    power_evt_msg_t msg = {
        .event = evt,
        .queued_us = (uint64_t)esp_timer_get_time(),
    };
    if (xQueueSend(s_evt_queue, &msg, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        xSemaphoreGive(s_rpc_mutex);
        return POWER_FSM_ERR_NULL_ARG;
    }

    power_fsm_status_t res = POWER_FSM_ERR_NULL_ARG;
    if (xSemaphoreTake(s_rpc_done_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) {
        res = s_rpc_result;
    }
    xSemaphoreGive(s_rpc_mutex);
    return res;
}

void power_task_set_override(const aibmc_sensor_override_t *override_cfg)
{
    if (override_cfg == NULL) {
        return;
    }
    portENTER_CRITICAL(&s_lock);
    s_override = *override_cfg;
    portEXIT_CRITICAL(&s_lock);
}

void power_task_clear_override(void)
{
    portENTER_CRITICAL(&s_lock);
    s_override.vbus_override_enabled = false;
    s_override.thermal_override_enabled = false;
    s_override.anomaly_override_enabled = false;
    portEXIT_CRITICAL(&s_lock);
}

bool power_task_is_hil_override_active(void)
{
    bool active;
    portENTER_CRITICAL(&s_lock);
    active = s_override.vbus_override_enabled ||
             s_override.thermal_override_enabled ||
             s_override.anomaly_override_enabled;
    portEXIT_CRITICAL(&s_lock);
    return active;
}

void power_task_update_live_thermal(bool valid, float intake_c, float exhaust_c)
{
    portENTER_CRITICAL(&s_lock);
    s_live_thermal_valid = valid;
    s_live_intake_c = intake_c;
    s_live_exhaust_c = exhaust_c;
    portEXIT_CRITICAL(&s_lock);
}

void power_task_update_live_inference(
    uint32_t pred_class,
    float anomaly_score,
    const char *backend,
    uint32_t cycles)
{
    portENTER_CRITICAL(&s_lock);
    s_live_pred_class = pred_class;
    s_live_anomaly = anomaly_score;
    if (backend != NULL) {
        snprintf(s_live_backend, sizeof(s_live_backend), "%s", backend);
    }
    s_live_cycles = cycles;
    portEXIT_CRITICAL(&s_lock);
}

void power_task_get_snapshot(aibmc_power_snapshot_t *out_snapshot)
{
    if (out_snapshot == NULL) {
        return;
    }
    portENTER_CRITICAL(&s_lock);
    *out_snapshot = s_snapshot;
    portEXIT_CRITICAL(&s_lock);
}

esp_err_t power_task_run_pulse_test(uint32_t width_ms, bool *out_loopback_seen_high)
{
    if (out_loopback_seen_high == NULL || width_ms == 0U || width_ms > 500U) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(s_rpc_mutex, pdMS_TO_TICKS(200)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    (void)gpio_set_direction(AIBMC_PIN_HIL_LOOPBACK, GPIO_MODE_INPUT);
    (void)gpio_set_pull_mode(AIBMC_PIN_HIL_LOOPBACK, GPIO_PULLDOWN_ONLY);

    portENTER_CRITICAL(&s_lock);
    s_pulse_test_active = true;
    portEXIT_CRITICAL(&s_lock);

    gpio_set_level(AIBMC_PIN_PWR_SW, 1);
    vTaskDelay(pdMS_TO_TICKS(width_ms));
    bool seen_high = (gpio_get_level(AIBMC_PIN_HIL_LOOPBACK) != 0);
    gpio_set_level(AIBMC_PIN_PWR_SW, 0);

    portENTER_CRITICAL(&s_lock);
    s_pulse_test_active = false;
    portEXIT_CRITICAL(&s_lock);

    *out_loopback_seen_high = seen_high;
    xSemaphoreGive(s_rpc_mutex);
    return ESP_OK;
}
