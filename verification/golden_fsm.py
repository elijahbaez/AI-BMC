"""Cycle/event-accurate Golden Reference Model for AI-BMC PowerFSM."""

from __future__ import annotations

from dataclasses import dataclass

BOOT_PULSE_MS = 300
CUTOFF_PULSE_MS = 5000
CUTOFF_LATENCY_BUDGET_MS = 50
DEFAULT_ANOMALY_PERSIST_MS = 5000
DEFAULT_VBUS_GRACE_MS = 3000

FSM_OK = 0
FSM_ERR_NULL_ARG = -1
FSM_ERR_ILLEGAL_TRANSITION = -2
FSM_ERR_PULSE_ACTIVE = -3


@dataclass
class GoldenConfig:
    delta_t_limit_c: float = 25.0
    exhaust_limit_c: float = 75.0
    anomaly_threshold: float = 0.80
    anomaly_persist_ms: int = DEFAULT_ANOMALY_PERSIST_MS
    vbus_boot_grace_ms: int = DEFAULT_VBUS_GRACE_MS
    require_vbus_for_burn_in: bool = True


@dataclass
class GoldenInputs:
    vbus_present: bool = False
    thermal_valid: bool = True
    intake_temp_c: float = 25.0
    exhaust_temp_c: float = 35.0
    anomaly_score: float = 0.0


@dataclass
class GoldenStepResult:
    status: int
    state: str
    prev_state: str
    state_changed: bool
    pwr_sw: bool
    pulse_active: bool
    pulse_duration_ms: int
    launch_bench_macro: bool
    log_fault: bool
    fault: str
    fault_to_cutoff_ms: int
    illegal_count: int


class GoldenPowerFSM:
    """Exact Python mirror of firmware/components/power_fsm/src/power_fsm.c."""

    def __init__(self, cfg: GoldenConfig | None = None, now_ms: int = 0) -> None:
        self.cfg = cfg or GoldenConfig()
        self.state = "HOST_OFF"
        self.last_fault = "NONE"
        self.pulse_active = False
        self.pwr_sw_level = False
        self.pulse_start_ms = 0
        self.pulse_duration_ms = 0
        self.anomaly_timer_active = False
        self.anomaly_start_ms = 0
        self.vbus_confirmed = False
        self.state_entered_ms = now_ms
        self.last_tick_ms = now_ms
        self.illegal_event_count = 0

    def _start_pulse(self, duration_ms: int, now_ms: int) -> None:
        self.pulse_active = True
        self.pwr_sw_level = True
        self.pulse_start_ms = now_ms
        self.pulse_duration_ms = duration_ms

    def _update_pulse(self, now_ms: int) -> None:
        if not self.pulse_active:
            self.pwr_sw_level = False
            return
        if (now_ms - self.pulse_start_ms) >= self.pulse_duration_ms:
            self.pulse_active = False
            self.pwr_sw_level = False
            self.pulse_duration_ms = 0

    def _enter_state(self, next_state: str, now_ms: int, res: dict) -> None:
        if self.state != next_state:
            res["prev_state"] = self.state
            res["state_changed"] = True
            self.state = next_state
            self.state_entered_ms = now_ms
        if next_state != "BURN_IN":
            self.anomaly_timer_active = False
            self.anomaly_start_ms = 0
        self.vbus_confirmed = False

    def _trigger_cutoff(self, fault: str, now_ms: int, res: dict) -> None:
        self.last_fault = fault
        self._start_pulse(CUTOFF_PULSE_MS, now_ms)
        self._enter_state("EMERGENCY_CUTOFF", now_ms, res)
        res["pwr_sw"] = self.pwr_sw_level
        res["log_fault"] = True
        res["fault"] = fault
        res["fault_to_cutoff_ms"] = 0

    def _base_res(self) -> dict:
        return {
            "prev_state": self.state,
            "state_changed": False,
            "pwr_sw": self.pwr_sw_level,
            "launch_bench_macro": False,
            "log_fault": False,
            "fault": self.last_fault,
            "fault_to_cutoff_ms": 0,
        }

    def _finalize(self, status: int, res: dict) -> GoldenStepResult:
        return GoldenStepResult(
            status=status,
            state=self.state,
            prev_state=res["prev_state"],
            state_changed=res["state_changed"],
            pwr_sw=self.pwr_sw_level,
            pulse_active=self.pulse_active,
            pulse_duration_ms=self.pulse_duration_ms,
            launch_bench_macro=res["launch_bench_macro"],
            log_fault=res["log_fault"],
            fault=self.last_fault,
            fault_to_cutoff_ms=res["fault_to_cutoff_ms"],
            illegal_count=self.illegal_event_count,
        )

    def tick(self, inputs: GoldenInputs, now_ms: int) -> GoldenStepResult:
        res = self._base_res()
        if now_ms < self.last_tick_ms:
            now_ms = self.last_tick_ms
        self.last_tick_ms = now_ms

        self._update_pulse(now_ms)
        res["pwr_sw"] = self.pwr_sw_level

        if self.state == "BENCH_IDLE":
            if inputs.vbus_present:
                self.vbus_confirmed = True
            elif self.vbus_confirmed or (
                not self.pulse_active and (now_ms - self.state_entered_ms) >= self.cfg.vbus_boot_grace_ms
            ):
                self._enter_state("HOST_OFF", now_ms, res)
        elif self.state == "BURN_IN":
            if self.cfg.require_vbus_for_burn_in and not inputs.vbus_present:
                self.last_fault = "VBUS_LOST"
                res["log_fault"] = True
                res["fault"] = "VBUS_LOST"
                self._enter_state("HOST_OFF", now_ms, res)
            elif not inputs.thermal_valid:
                self._trigger_cutoff("SENSOR_CRC", now_ms, res)
            elif (inputs.exhaust_temp_c - inputs.intake_temp_c) >= self.cfg.delta_t_limit_c:
                self._trigger_cutoff("THERMAL_DELTA_T", now_ms, res)
            elif inputs.exhaust_temp_c >= self.cfg.exhaust_limit_c:
                self._trigger_cutoff("THERMAL_EXHAUST", now_ms, res)
            elif inputs.anomaly_score >= self.cfg.anomaly_threshold:
                if not self.anomaly_timer_active:
                    self.anomaly_timer_active = True
                    self.anomaly_start_ms = now_ms
                elif (now_ms - self.anomaly_start_ms) > self.cfg.anomaly_persist_ms:
                    self._trigger_cutoff("ACOUSTIC_ANOMALY", now_ms, res)
            else:
                self.anomaly_timer_active = False
                self.anomaly_start_ms = 0

        return self._finalize(FSM_OK, res)

    def handle_event(self, event: str, inputs: GoldenInputs, now_ms: int) -> GoldenStepResult:
        res = self._base_res()
        if now_ms < self.last_tick_ms:
            now_ms = self.last_tick_ms
        self.last_tick_ms = now_ms

        self._update_pulse(now_ms)
        res["pwr_sw"] = self.pwr_sw_level

        if event == "NONE":
            return self._finalize(FSM_OK, res)

        if event == "EMERGENCY_CMD":
            if self.state == "EMERGENCY_CUTOFF":
                self.illegal_event_count += 1
                return self._finalize(FSM_ERR_ILLEGAL_TRANSITION, res)
            self._trigger_cutoff("MANUAL_ESTOP", now_ms, res)
            return self._finalize(FSM_OK, res)

        if event == "SENSOR_CRC_FAULT":
            if self.state == "BURN_IN":
                self._trigger_cutoff("SENSOR_CRC", now_ms, res)
                return self._finalize(FSM_OK, res)
            self.illegal_event_count += 1
            return self._finalize(FSM_ERR_ILLEGAL_TRANSITION, res)

        if self.state == "HOST_OFF":
            if event in ("WAKE_WORD", "BOOT_CMD"):
                if self.pulse_active:
                    return self._finalize(FSM_ERR_PULSE_ACTIVE, res)
                self.last_fault = "NONE"
                self._start_pulse(BOOT_PULSE_MS, now_ms)
                self._enter_state("BENCH_IDLE", now_ms, res)
                return self._finalize(FSM_OK, res)
        elif self.state == "BENCH_IDLE":
            if event == "START_BURN_IN":
                if self.cfg.require_vbus_for_burn_in and not inputs.vbus_present:
                    self.illegal_event_count += 1
                    return self._finalize(FSM_ERR_ILLEGAL_TRANSITION, res)
                res["launch_bench_macro"] = True
                self._enter_state("BURN_IN", now_ms, res)
                return self._finalize(FSM_OK, res)
            if event == "SLEEP_CMD":
                if self.pulse_active:
                    return self._finalize(FSM_ERR_PULSE_ACTIVE, res)
                self._start_pulse(BOOT_PULSE_MS, now_ms)
                self._enter_state("HOST_OFF", now_ms, res)
                return self._finalize(FSM_OK, res)
        elif self.state == "BURN_IN":
            if event == "STOP_BURN_IN":
                self._enter_state("BENCH_IDLE", now_ms, res)
                return self._finalize(FSM_OK, res)
        elif self.state == "EMERGENCY_CUTOFF":
            if event == "RESET_CUTOFF":
                if self.pulse_active or inputs.vbus_present:
                    self.illegal_event_count += 1
                    return self._finalize(FSM_ERR_ILLEGAL_TRANSITION, res)
                self.last_fault = "NONE"
                self._enter_state("HOST_OFF", now_ms, res)
                return self._finalize(FSM_OK, res)

        self.illegal_event_count += 1
        return self._finalize(FSM_ERR_ILLEGAL_TRANSITION, res)
