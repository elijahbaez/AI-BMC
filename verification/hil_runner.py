#!/usr/bin/env python3
"""Automated Python HIL Fault-Injection & Golden FSM Scoreboard Runner."""

from __future__ import annotations

import argparse
from dataclasses import asdict, dataclass
import json
from pathlib import Path
import random
import subprocess
import sys
import time
from typing import Any

try:
    import serial
except ImportError:  # pragma: no cover
    serial = None  # type: ignore[assignment]

from golden_fsm import (
    BOOT_PULSE_MS,
    CUTOFF_LATENCY_BUDGET_MS,
    CUTOFF_PULSE_MS,
    GoldenInputs,
    GoldenPowerFSM,
    GoldenStepResult,
)


@dataclass
class StimulusStep:
    kind: str  # "TICK" | "EVT"
    now_ms: int
    inputs: GoldenInputs
    event: str = "NONE"


@dataclass
class HilSummary:
    target: str
    seeds_run: int
    total_steps: int
    mismatches: int
    max_cutoff_latency_ms: int
    scenarios_covered: dict[str, int]
    elapsed_sec: float


class SilTarget:
    """Fast persistent subprocess target wrapping firmware/host_sim/build/aibmc_sil."""

    def __init__(self, binary_path: Path) -> None:
        if not binary_path.exists():
            raise FileNotFoundError(f"SIL binary not found: {binary_path}")
        self._proc = subprocess.Popen(
            [str(binary_path)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
        )

    def _send(self, cmd: str) -> dict[str, Any]:
        assert self._proc.stdin is not None
        assert self._proc.stdout is not None
        self._proc.stdin.write(cmd + "\n")
        self._proc.stdin.flush()
        line = self._proc.stdout.readline()
        if not line:
            stderr = self._proc.stderr.read() if self._proc.stderr else ""
            raise RuntimeError(f"SIL process terminated unexpectedly: {stderr}")
        return json.loads(line)

    def init(self, now_ms: int = 0) -> dict[str, Any]:
        return self._send(f"INIT {now_ms}")

    def step(self, s: StimulusStep) -> dict[str, Any]:
        v = 1 if s.inputs.vbus_present else 0
        ok = 1 if s.inputs.thermal_valid else 0
        if s.kind == "TICK":
            cmd = (
                f"TICK {s.now_ms} {v} {ok} "
                f"{s.inputs.intake_temp_c:.2f} {s.inputs.exhaust_temp_c:.2f} {s.inputs.anomaly_score:.3f}"
            )
        else:
            cmd = (
                f"EVT {s.now_ms} {s.event} {v} {ok} "
                f"{s.inputs.intake_temp_c:.2f} {s.inputs.exhaust_temp_c:.2f} {s.inputs.anomaly_score:.3f}"
            )
        return self._send(cmd)

    def close(self) -> None:
        if self._proc.poll() is None and self._proc.stdin is not None:
            try:
                self._proc.stdin.write("QUIT\n")
                self._proc.stdin.flush()
            except OSError:
                pass
            self._proc.wait(timeout=3)


class SerialHilTarget:
    """Live ESP32-S3 USB CDC HIL fault-injection driver."""

    _EVT_MAP = {
        "WAKE_WORD": "WAKE",
        "BOOT_CMD": "BOOT",
        "START_BURN_IN": "START_BURN_IN",
        "STOP_BURN_IN": "STOP_BURN_IN",
        "SLEEP_CMD": "SLEEP",
        "SENSOR_CRC_FAULT": "CRC_FAULT",
        "EMERGENCY_CMD": "ESTOP",
        "RESET_CUTOFF": "RESET",
    }

    def __init__(self, port: str, baud: int = 115200) -> None:
        if serial is None:
            raise RuntimeError("pyserial is required for hardware HIL mode")
        self._ser = serial.Serial(port, baudrate=baud, timeout=2.0)
        time.sleep(0.2)
        self._ser.reset_input_buffer()

    def cmd(self, line: str) -> dict[str, Any]:
        self._ser.write((line + "\n").encode("utf-8"))
        self._ser.flush()
        deadline = time.monotonic() + 2.0
        while time.monotonic() < deadline:
            raw = self._ser.readline().decode("utf-8", errors="replace").strip()
            if raw.startswith("{"):
                data = json.loads(raw)
                # Skip periodic 1 Hz telemetry frames without "status" if waiting for a command reply.
                if "status" in data or "pong" in data:
                    return data
        raise TimeoutError(f"Timed out waiting for JSON reply to {line!r}")

    def run_hardware_smoke(self) -> dict[str, Any]:
        """Execute end-to-end live HIL fault-injection & loopback check on ESP32-S3."""
        pong = self.cmd("PING")
        assert pong.get("pong") is True

        # Ensure clean HOST_OFF starting state
        self.cmd("INJECT VBUS=0 VALID=1 INTAKE=25.0 EXHAUST=34.0 ANOMALY=0.02")
        st = self.cmd("STATUS")
        if st["state"] == "EMERGENCY_CUTOFF":
            time.sleep(5.1)
            st = self.cmd("RESET")
        assert st["state"] == "HOST_OFF"

        # 1. Cold boot 300 ms pulse & loopback test
        pulse = self.cmd("PULSE_TEST 50")
        assert pulse["status"] == 0
        boot = self.cmd("BOOT")
        assert boot["state"] == "BENCH_IDLE"
        assert boot["pulse_duration_ms"] == BOOT_PULSE_MS
        time.sleep(0.35)

        # 2. Bring VBUS high and enter BURN_IN
        self.cmd("INJECT VBUS=1 VALID=1 INTAKE=26.0 EXHAUST=36.0 ANOMALY=0.02")
        burn = self.cmd("START_BURN_IN")
        assert burn["state"] == "BURN_IN"

        # 3. Inject thermal Delta-T fault -> assert EMERGENCY_CUTOFF & <50 ms cutoff latency
        self.cmd("INJECT VBUS=1 VALID=1 INTAKE=26.0 EXHAUST=54.0 ANOMALY=0.02")
        time.sleep(0.05)
        cutoff = self.cmd("STATUS")
        assert cutoff["state"] == "EMERGENCY_CUTOFF"
        assert cutoff["fault"] == "THERMAL_DELTA_T"
        assert cutoff["pulse_duration_ms"] == CUTOFF_PULSE_MS
        assert cutoff["cutoff_latency_us"] < CUTOFF_LATENCY_BUDGET_MS * 1000

        # 4. Wait out 5000 ms hold, drop VBUS, reset back to HOST_OFF
        self.cmd("INJECT VBUS=0 VALID=1 INTAKE=25.0 EXHAUST=34.0 ANOMALY=0.02")
        time.sleep(5.1)
        rst = self.cmd("RESET")
        assert rst["state"] == "HOST_OFF"
        self.cmd("INJECT CLEAR")
        return {"ok": True, "cutoff_latency_us": cutoff["cutoff_latency_us"]}

    def close(self) -> None:
        self._ser.close()


def generate_fault_sequence(seed: int) -> tuple[str, list[StimulusStep]]:
    """Build a constrained-random stimulus sequence for a given integer seed."""
    rng = random.Random(seed)
    scenarios = [
        "thermal_delta_t_ramp",
        "thermal_exhaust_limit",
        "onewire_crc_fault",
        "acoustic_transient_and_sustained",
        "vbus_power_loss",
        "illegal_commands_and_estop",
    ]
    scenario = scenarios[seed % len(scenarios)]
    steps: list[StimulusStep] = []

    t = 0
    intake = round(rng.uniform(22.0, 32.0), 2)
    exhaust = round(intake + rng.uniform(6.0, 14.0), 2)

    def healthy(vbus: bool) -> GoldenInputs:
        return GoldenInputs(
            vbus_present=vbus,
            thermal_valid=True,
            intake_temp_c=intake,
            exhaust_temp_c=exhaust,
            anomaly_score=round(rng.uniform(0.01, 0.15), 3),
        )

    boot_evt = rng.choice(["WAKE_WORD", "BOOT_CMD"])
    steps.append(StimulusStep("EVT", t, healthy(False), boot_evt))
    # Sample mid-pulse (PWR_SW must be HIGH) and exact 300 ms edge (PWR_SW drops LOW)
    steps.append(StimulusStep("TICK", t + rng.randint(50, 299), healthy(False)))
    t += BOOT_PULSE_MS
    steps.append(StimulusStep("TICK", t, healthy(True)))
    t += rng.randint(50, 200)

    if scenario == "illegal_commands_and_estop":
        # Illegal BURN_IN without VBUS from BENCH_IDLE
        steps.append(StimulusStep("EVT", t, healthy(False), "START_BURN_IN"))
        t += 10
        steps.append(StimulusStep("EVT", t, healthy(True), "START_BURN_IN"))
        t += 50
        # Trigger manual ESTOP
        steps.append(StimulusStep("EVT", t, healthy(True), "EMERGENCY_CMD"))
        # Illegal BOOT & premature RESET while 5000 ms pulse active
        steps.append(StimulusStep("TICK", t + rng.randint(100, 4900), healthy(True)))
        steps.append(StimulusStep("EVT", t + 4950, healthy(False), "BOOT_CMD"))
        steps.append(StimulusStep("EVT", t + 4960, healthy(False), "RESET_CUTOFF"))
        t += CUTOFF_PULSE_MS
        # Illegal RESET with VBUS still true, then valid RESET
        steps.append(StimulusStep("EVT", t, healthy(True), "RESET_CUTOFF"))
        steps.append(StimulusStep("EVT", t + 10, healthy(False), "RESET_CUTOFF"))
        # Also verify illegal START_BURN_IN from HOST_OFF
        steps.append(StimulusStep("EVT", t + 20, healthy(False), "START_BURN_IN"))
        return scenario, steps

    # Transition to BURN_IN
    steps.append(StimulusStep("EVT", t, healthy(True), "START_BURN_IN"))
    t += rng.randint(50, 200)

    if scenario == "thermal_delta_t_ramp":
        for _ in range(rng.randint(2, 5)):
            exhaust = round(exhaust + rng.uniform(1.0, 2.5), 2)
            if exhaust - intake >= 24.5:
                exhaust = round(intake + 24.0, 2)
            steps.append(StimulusStep("TICK", t, GoldenInputs(True, True, intake, exhaust, 0.05)))
            t += rng.randint(50, 250)
        # Cross >= 25.0 C delta_t limit
        exhaust = round(intake + rng.uniform(25.2, 34.0), 2)
        steps.append(StimulusStep("TICK", t, GoldenInputs(True, True, intake, exhaust, 0.05)))
        cutoff_t = t
        steps.append(StimulusStep("TICK", cutoff_t + CUTOFF_PULSE_MS - 1, GoldenInputs(False, True, intake, exhaust, 0.05)))
        steps.append(StimulusStep("TICK", cutoff_t + CUTOFF_PULSE_MS, GoldenInputs(False, True, intake, exhaust, 0.05)))
        steps.append(StimulusStep("EVT", cutoff_t + CUTOFF_PULSE_MS + 10, GoldenInputs(False, True, intake, exhaust, 0.05), "RESET_CUTOFF"))

    elif scenario == "thermal_exhaust_limit":
        high_in = round(rng.uniform(56.0, 63.0), 2)
        high_ex = round(high_in + rng.uniform(10.0, 14.0), 2)
        if high_ex >= 74.5:
            high_ex = 74.0
        steps.append(StimulusStep("TICK", t, GoldenInputs(True, True, high_in, high_ex, 0.04)))
        t += 100
        high_ex = round(rng.uniform(75.2, 84.0), 2)
        if high_ex - high_in >= 24.8:
            high_in = round(high_ex - 20.0, 2)
        steps.append(StimulusStep("TICK", t, GoldenInputs(True, True, high_in, high_ex, 0.04)))
        steps.append(StimulusStep("TICK", t + CUTOFF_PULSE_MS, GoldenInputs(False, True, high_in, high_ex, 0.04)))
        steps.append(StimulusStep("EVT", t + CUTOFF_PULSE_MS + 5, GoldenInputs(False, True, high_in, high_ex, 0.04), "RESET_CUTOFF"))

    elif scenario == "onewire_crc_fault":
        steps.append(StimulusStep("TICK", t, healthy(True)))
        t += rng.randint(50, 300)
        if rng.random() < 0.5:
            steps.append(StimulusStep("TICK", t, GoldenInputs(True, False, intake, exhaust, 0.03)))
        else:
            steps.append(StimulusStep("EVT", t, healthy(True), "SENSOR_CRC_FAULT"))
        steps.append(StimulusStep("TICK", t + CUTOFF_PULSE_MS, GoldenInputs(False, False, intake, exhaust, 0.03)))
        steps.append(StimulusStep("EVT", t + CUTOFF_PULSE_MS + 10, GoldenInputs(False, True, intake, exhaust, 0.03), "RESET_CUTOFF"))

    elif scenario == "acoustic_transient_and_sustained":
        # Transient spike < 5000 ms must NOT trip cutoff
        anom = round(rng.uniform(0.82, 0.98), 3)
        steps.append(StimulusStep("TICK", t, GoldenInputs(True, True, intake, exhaust, anom)))
        t += rng.randint(500, 4700)
        steps.append(StimulusStep("TICK", t, GoldenInputs(True, True, intake, exhaust, anom)))
        t += 100
        steps.append(StimulusStep("TICK", t, GoldenInputs(True, True, intake, exhaust, 0.12)))
        t += 100
        # Sustained spike > 5000 ms MUST trip cutoff
        steps.append(StimulusStep("TICK", t, GoldenInputs(True, True, intake, exhaust, anom)))
        t += 5000
        steps.append(StimulusStep("TICK", t, GoldenInputs(True, True, intake, exhaust, anom)))
        t += 1
        steps.append(StimulusStep("TICK", t, GoldenInputs(True, True, intake, exhaust, anom)))
        steps.append(StimulusStep("TICK", t + CUTOFF_PULSE_MS, GoldenInputs(False, True, intake, exhaust, 0.05)))
        steps.append(StimulusStep("EVT", t + CUTOFF_PULSE_MS + 5, GoldenInputs(False, True, intake, exhaust, 0.05), "RESET_CUTOFF"))

    elif scenario == "vbus_power_loss":
        steps.append(StimulusStep("TICK", t, healthy(True)))
        t += rng.randint(50, 500)
        steps.append(StimulusStep("TICK", t, healthy(False)))

    return scenario, steps


def compare_step(seed: int, step_idx: int, golden: GoldenStepResult, dut: dict[str, Any]) -> str | None:
    """Compare golden model output vs DUT JSON output; return error string or None."""
    checks = [
        ("status", golden.status, dut.get("status")),
        ("state", golden.state, dut.get("state")),
        ("pwr_sw", golden.pwr_sw, dut.get("pwr_sw")),
        ("pulse_active", golden.pulse_active, dut.get("pulse_active")),
        ("pulse_duration_ms", golden.pulse_duration_ms, dut.get("pulse_duration_ms")),
        ("launch_bench_macro", golden.launch_bench_macro, dut.get("launch_bench_macro")),
        ("log_fault", golden.log_fault, dut.get("log_fault")),
        ("fault", golden.fault, dut.get("fault")),
        ("illegal_count", golden.illegal_count, dut.get("illegal_count")),
    ]
    for field, exp, got in checks:
        if exp != got:
            return f"seed={seed} step={step_idx} field={field}: expected {exp!r}, got {got!r}"
    if int(dut.get("fault_to_cutoff_ms", 0)) > CUTOFF_LATENCY_BUDGET_MS:
        return (
            f"seed={seed} step={step_idx}: fault_to_cutoff_ms={dut.get('fault_to_cutoff_ms')} "
            f"exceeded budget {CUTOFF_LATENCY_BUDGET_MS}"
        )
    return None


def run_sil_regression(
    sil_binary: Path,
    seeds: int = 1000,
    base_seed: int = 2026,
    report_path: Path | None = None,
) -> HilSummary:
    t0 = time.perf_counter()
    target = SilTarget(sil_binary)
    mismatches = 0
    total_steps = 0
    max_latency = 0
    scenarios_covered: dict[str, int] = {}

    try:
        for offset in range(seeds):
            seed = base_seed + offset
            scenario, seq = generate_fault_sequence(seed)
            scenarios_covered[scenario] = scenarios_covered.get(scenario, 0) + 1

            golden = GoldenPowerFSM(now_ms=0)
            target.init(0)

            for idx, step in enumerate(seq):
                if step.kind == "TICK":
                    g_res = golden.tick(step.inputs, step.now_ms)
                else:
                    g_res = golden.handle_event(step.event, step.inputs, step.now_ms)
                dut_res = target.step(step)
                total_steps += 1
                max_latency = max(max_latency, int(dut_res.get("fault_to_cutoff_ms", 0)))

                err = compare_step(seed, idx, g_res, dut_res)
                if err is not None:
                    mismatches += 1
                    raise AssertionError(err)
    finally:
        target.close()

    summary = HilSummary(
        target=str(sil_binary),
        seeds_run=seeds,
        total_steps=total_steps,
        mismatches=mismatches,
        max_cutoff_latency_ms=max_latency,
        scenarios_covered=scenarios_covered,
        elapsed_sec=round(time.perf_counter() - t0, 3),
    )
    if report_path is not None:
        report_path.parent.mkdir(parents=True, exist_ok=True)
        report_path.write_text(json.dumps(asdict(summary), indent=2), encoding="utf-8")
    return summary


def main() -> int:
    parser = argparse.ArgumentParser(description="AI-BMC HIL Fault-Injection & Golden Scoreboard Runner")
    parser.add_argument(
        "--sil-bin",
        type=Path,
        default=Path("firmware/host_sim/build/aibmc_sil.exe"),
        help="Path to host_sim aibmc_sil executable",
    )
    parser.add_argument("--port", default="", help="Optional live ESP32-S3 COM port for hardware HIL smoke test")
    parser.add_argument("--seeds", type=int, default=1000)
    parser.add_argument("--base-seed", type=int, default=2026)
    parser.add_argument(
        "--report",
        type=Path,
        default=Path("verification/reports/hil_summary.json"),
    )
    args = parser.parse_args()

    if args.port:
        hw = SerialHilTarget(args.port)
        try:
            res = hw.run_hardware_smoke()
            print(f"Hardware HIL smoke PASSED: {json.dumps(res)}")
        finally:
            hw.close()
        return 0

    summary = run_sil_regression(
        sil_binary=args.sil_bin,
        seeds=args.seeds,
        base_seed=args.base_seed,
        report_path=args.report,
    )
    print(
        f"HIL Golden Scoreboard PASSED: {summary.seeds_run} seeds, "
        f"{summary.total_steps} steps, {summary.mismatches} mismatches, "
        f"max_cutoff_latency={summary.max_cutoff_latency_ms} ms ({summary.elapsed_sec}s)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
