#!/usr/bin/env python3
"""AI-BMC Host Observability Collector (USB CDC / Sim -> PostgreSQL + REST/WS)."""

from __future__ import annotations

import argparse
import asyncio
from collections import deque
from contextlib import asynccontextmanager
from dataclasses import asdict, dataclass
from datetime import datetime, timezone
import json
import math
import os
import threading
import time
from typing import Any

from fastapi import FastAPI, WebSocket, WebSocketDisconnect
from fastapi.middleware.cors import CORSMiddleware

try:
    import psycopg
except ImportError:  # pragma: no cover
    psycopg = None  # type: ignore[assignment]

try:
    import serial
except ImportError:  # pragma: no cover
    serial = None  # type: ignore[assignment]


@dataclass
class TelemetrySample:
    ts: str
    state: str
    intake_c: float
    exhaust_c: float
    delta_t: float
    anomaly: float
    pred_class: str = "NORMAL"
    backend: str = "LOCAL_ESP_NN"
    fpga_cycles: int = 0
    vbus: bool = False
    fault: str = "NONE"


@dataclass
class FaultEvent:
    ts: str
    fault: str
    delta_t: float
    exhaust_c: float
    anomaly: float
    cutoff_latency_us: int = 0


def parse_telemetry_line(line: str) -> TelemetrySample | None:
    """Parse a JSON telemetry line emitted by ESP32-S3 TinyUSB CDC."""
    line = line.strip()
    if not line or not line.startswith("{"):
        return None
    try:
        raw: dict[str, Any] = json.loads(line)
    except json.JSONDecodeError:
        return None

    if "state" not in raw or "delta_t" not in raw:
        return None

    intake = float(raw.get("intake_c", 26.0))
    exhaust = float(raw.get("exhaust_c", intake + float(raw["delta_t"])))
    return TelemetrySample(
        ts=datetime.now(timezone.utc).isoformat(),
        state=str(raw["state"]),
        intake_c=round(intake, 2),
        exhaust_c=round(exhaust, 2),
        delta_t=round(float(raw["delta_t"]), 2),
        anomaly=round(float(raw.get("anomaly", 0.0)), 4),
        pred_class=str(raw.get("pred_class", "NORMAL")),
        backend=str(raw.get("backend", "LOCAL_ESP_NN")),
        fpga_cycles=int(raw.get("fpga_cycles", 0)),
        vbus=bool(raw.get("vbus", False)),
        fault=str(raw.get("fault", "NONE")),
    )


class TelemetryStore:
    """In-memory ring buffer with optional PostgreSQL persistence."""

    def __init__(self, database_url: str | None = None, maxlen: int = 500) -> None:
        self.database_url = database_url
        self.samples: deque[TelemetrySample] = deque(maxlen=maxlen)
        self.faults: deque[FaultEvent] = deque(maxlen=100)
        self._lock = threading.Lock()
        self._last_fault_state: str = "NONE"
        self._ws_clients: set[WebSocket] = set()
        self._loop: asyncio.AbstractEventLoop | None = None

    def bind_loop(self, loop: asyncio.AbstractEventLoop) -> None:
        self._loop = loop

    def ingest(self, sample: TelemetrySample) -> None:
        fault_evt: FaultEvent | None = None
        with self._lock:
            self.samples.append(sample)
            if sample.state == "EMERGENCY_CUTOFF" and sample.fault != "NONE":
                if self._last_fault_state != sample.fault:
                    fault_evt = FaultEvent(
                        ts=sample.ts,
                        fault=sample.fault,
                        delta_t=sample.delta_t,
                        exhaust_c=sample.exhaust_c,
                        anomaly=sample.anomaly,
                        cutoff_latency_us=0,
                    )
                    self.faults.append(fault_evt)
            self._last_fault_state = sample.fault if sample.state == "EMERGENCY_CUTOFF" else "NONE"

        if self.database_url and psycopg is not None:
            self._persist_pg(sample, fault_evt)

        if self._loop and self._ws_clients:
            payload = json.dumps(asdict(sample))
            asyncio.run_coroutine_threadsafe(self._broadcast(payload), self._loop)

    def _persist_pg(self, sample: TelemetrySample, fault_evt: FaultEvent | None) -> None:
        try:
            with psycopg.connect(self.database_url, connect_timeout=2) as conn:
                with conn.cursor() as cur:
                    cur.execute(
                        """
                        INSERT INTO telemetry_samples
                        (state, intake_c, exhaust_c, delta_t, anomaly, pred_class, backend, fpga_cycles, vbus, fault)
                        VALUES (%s, %s, %s, %s, %s, %s, %s, %s, %s, %s)
                        """,
                        (
                            sample.state,
                            sample.intake_c,
                            sample.exhaust_c,
                            sample.delta_t,
                            sample.anomaly,
                            sample.pred_class,
                            sample.backend,
                            sample.fpga_cycles,
                            sample.vbus,
                            sample.fault,
                        ),
                    )
                    if fault_evt is not None:
                        cur.execute(
                            """
                            INSERT INTO fault_events (fault, delta_t, exhaust_c, anomaly, cutoff_latency_us)
                            VALUES (%s, %s, %s, %s, %s)
                            """,
                            (
                                fault_evt.fault,
                                fault_evt.delta_t,
                                fault_evt.exhaust_c,
                                fault_evt.anomaly,
                                fault_evt.cutoff_latency_us,
                            ),
                        )
                conn.commit()
        except Exception:
            # Keep collector resilient if DB is starting up or running standalone.
            pass

    async def _broadcast(self, payload: str) -> None:
        stale: list[WebSocket] = []
        for ws in list(self._ws_clients):
            try:
                await ws.send_text(payload)
            except Exception:
                stale.append(ws)
        for ws in stale:
            self._ws_clients.discard(ws)

    def register_ws(self, ws: WebSocket) -> None:
        self._ws_clients.add(ws)

    def unregister_ws(self, ws: WebSocket) -> None:
        self._ws_clients.discard(ws)

    def get_samples(self, limit: int = 120) -> list[dict[str, Any]]:
        with self._lock:
            items = list(self.samples)[-limit:]
        return [asdict(s) for s in items]

    def get_faults(self, limit: int = 50) -> list[dict[str, Any]]:
        with self._lock:
            items = list(self.faults)[-limit:]
        return [asdict(f) for f in items]


def _simulator_worker(store: TelemetryStore, stop_evt: threading.Event) -> None:
    tick = 0
    while not stop_evt.is_set():
        intake = 27.5 + 0.4 * math.sin(tick / 12.0)
        delta = 11.4 + 2.1 * math.sin(tick / 9.0)
        exhaust = intake + delta
        anomaly = max(0.01, min(0.25, 0.03 + 0.02 * math.sin(tick / 5.0)))
        sample = TelemetrySample(
            ts=datetime.now(timezone.utc).isoformat(),
            state="BURN_IN",
            intake_c=round(intake, 2),
            exhaust_c=round(exhaust, 2),
            delta_t=round(delta, 2),
            anomaly=round(anomaly, 3),
            pred_class="NORMAL",
            backend="LOCAL_ESP_NN",
            fpga_cycles=1945,
            vbus=True,
            fault="NONE",
        )
        store.ingest(sample)
        tick += 1
        stop_evt.wait(1.0)


ALLOWED_COMMANDS = {
    "PING",
    "STATUS",
    "BOOT",
    "WAKE",
    "SLEEP",
    "START_BURN_IN",
    "STOP_BURN_IN",
    "ESTOP",
    "CRC_FAULT",
    "RESET",
    "PULSE_TEST",
    "AUDIO_WAKE",
    "AUDIO_INJECT",
    "AUDIO_DUMP",
    "BACKEND",
    "FPGA_PROBE",
    "FPGA_INFER",
    "FPGA_BENCH",
    "SPI_STRESS",
    "FAULTS",
    "CLEAR_FAULTS",
    "INJECT",
    "HID_TEST",
}


def is_allowed_command(cmd: str) -> bool:
    parts = cmd.strip().split()
    return bool(parts) and parts[0].upper() in ALLOWED_COMMANDS


def _is_command_reply(obj: dict[str, Any]) -> bool:
    return any(k in obj for k in ("status", "pong", "features", "records"))


def _reply_matches_cmd(cmd: str, obj: dict[str, Any]) -> bool:
    verb = cmd.strip().split()[0].upper()
    if verb == "PING":
        return "pong" in obj
    if verb == "AUDIO_DUMP":
        return "features" in obj or "status" in obj
    if verb == "FAULTS":
        return "records" in obj or "status" in obj
    return "status" in obj


class SerialBridge:
    """Thread-safe serial reader + command sender (dtr/rts low so board never resets)."""

    def __init__(self, store: TelemetryStore, port: str, baud: int = 115200, assert_dtr: bool = False) -> None:
        self._store = store
        self._port = port
        self._baud = baud
        self._assert_dtr = assert_dtr
        self._ser: Any = None
        self._cmd_lock = threading.Lock()
        self._wait_lock = threading.Lock()
        self._pending_cmd = ""
        self._pending_evt: threading.Event | None = None
        self._pending_reply: dict[str, Any] | None = None

    def run(self, stop_evt: threading.Event) -> None:
        if serial is None:
            raise RuntimeError("pyserial is required for --port mode")
        while not stop_evt.is_set():
            try:
                ser = serial.Serial()
                ser.port = self._port
                ser.baudrate = self._baud
                ser.timeout = 0.25
                ser.dtr = self._assert_dtr
                ser.rts = False
                ser.open()
                self._ser = ser
                try:
                    while not stop_evt.is_set():
                        raw = ser.readline().decode("utf-8", errors="replace").strip()
                        if not raw or not raw.startswith("{"):
                            continue
                        try:
                            obj = json.loads(raw)
                        except json.JSONDecodeError:
                            continue
                        if _is_command_reply(obj):
                            with self._wait_lock:
                                if (
                                    self._pending_evt is not None
                                    and not self._pending_evt.is_set()
                                    and _reply_matches_cmd(self._pending_cmd, obj)
                                ):
                                    self._pending_reply = obj
                                    self._pending_evt.set()
                        else:
                            parsed = parse_telemetry_line(raw)
                            if parsed is not None:
                                self._store.ingest(parsed)
                finally:
                    self._ser = None
                    ser.close()
            except Exception:
                stop_evt.wait(1.5)

    def send_command(self, cmd: str, timeout: float = 4.0) -> dict[str, Any]:
        clean = cmd.strip()
        if not is_allowed_command(clean):
            return {"ok": False, "error": "command_not_allowed"}
        with self._cmd_lock:
            ser = self._ser
            if ser is None or not getattr(ser, "is_open", False):
                return {"ok": False, "error": "serial_not_connected"}
            evt = threading.Event()
            with self._wait_lock:
                self._pending_cmd = clean
                self._pending_evt = evt
                self._pending_reply = None
            try:
                ser.write((clean + "\n").encode("utf-8"))
                ser.flush()
            except Exception as exc:
                with self._wait_lock:
                    self._pending_evt = None
                return {"ok": False, "error": str(exc)}
            if not evt.wait(timeout):
                with self._wait_lock:
                    self._pending_evt = None
                return {"ok": False, "error": "timeout"}
            with self._wait_lock:
                reply = self._pending_reply
                self._pending_evt = None
            return {"ok": True, "reply": reply}


def _sim_command(cmd: str) -> dict[str, Any]:
    clean = cmd.strip()
    if not is_allowed_command(clean):
        return {"ok": False, "error": "command_not_allowed"}
    verb = clean.split()[0].upper()
    if verb == "PING":
        return {"ok": True, "reply": {"pong": True, "phase": 4, "sim": True}}
    if verb == "AUDIO_DUMP":
        t = time.monotonic()
        feats = [int(max(-64, min(64, 24 * math.sin(t + i * 0.28) - 4))) for i in range(64)]
        return {
            "ok": True,
            "reply": {"status": 0, "seq": int(t * 4), "pp": 4200, "active": True, "synthetic": True, "features": feats},
        }
    return {"ok": True, "reply": {"status": 0, "sim": True, "cmd": clean}}


def create_app(
    store: TelemetryStore | None = None,
    mode: str = "none",
    port: str = "",
    baud: int = 115200,
    cmd_port: str = "",
) -> FastAPI:
    active_store = store or TelemetryStore(database_url=os.environ.get("DATABASE_URL"))
    stop_evt = threading.Event()
    bridge: SerialBridge | None = None
    cmd_bridge: SerialBridge | None = None
    if mode == "serial" and port:
        # Native TinyUSB CDC needs DTR=True for tud_cdc_connected(); separate UART cmd port keeps DTR=False to avoid reset.
        bridge = SerialBridge(active_store, port, baud, assert_dtr=True)
        if cmd_port and cmd_port != port:
            cmd_bridge = SerialBridge(active_store, cmd_port, baud, assert_dtr=False)

    @asynccontextmanager
    async def lifespan(_: FastAPI):
        active_store.bind_loop(asyncio.get_running_loop())
        workers: list[threading.Thread] = []
        if mode == "sim":
            t = threading.Thread(target=_simulator_worker, args=(active_store, stop_evt), daemon=True)
            t.start()
            workers.append(t)
        elif mode == "serial" and bridge is not None:
            t1 = threading.Thread(target=bridge.run, args=(stop_evt,), daemon=True)
            t1.start()
            workers.append(t1)
            if cmd_bridge is not None:
                t2 = threading.Thread(target=cmd_bridge.run, args=(stop_evt,), daemon=True)
                t2.start()
                workers.append(t2)
        try:
            yield
        finally:
            stop_evt.set()
            for w in workers:
                w.join(timeout=2.0)

    app = FastAPI(title="AI-BMC Telemetry Collector", lifespan=lifespan)
    app.add_middleware(
        CORSMiddleware,
        allow_origins=["*"],
        allow_methods=["*"],
        allow_headers=["*"],
    )
    app.state.store = active_store
    app.state.bridge = cmd_bridge or bridge

    @app.get("/api/health")
    def health() -> dict[str, Any]:
        return {
            "ok": True,
            "mode": mode,
            "samples": len(active_store.samples),
            "faults": len(active_store.faults),
            "cmd_ready": (mode == "sim") or (app.state.bridge is not None),
        }

    @app.get("/api/telemetry")
    def telemetry(limit: int = 120) -> dict[str, Any]:
        return {"items": active_store.get_samples(limit=limit)}

    @app.get("/api/faults")
    def faults(limit: int = 50) -> dict[str, Any]:
        return {"items": active_store.get_faults(limit=limit)}

    @app.post("/api/ingest")
    def ingest_http(payload: dict[str, Any]) -> dict[str, Any]:
        parsed = parse_telemetry_line(json.dumps(payload))
        if parsed is None:
            return {"ok": False, "error": "invalid_payload"}
        active_store.ingest(parsed)
        return {"ok": True}

    @app.post("/api/cmd")
    def send_cmd_http(payload: dict[str, Any]) -> dict[str, Any]:
        cmd = str(payload.get("cmd", "")).strip()
        if not cmd:
            return {"ok": False, "error": "missing_cmd"}
        if mode == "sim":
            return _sim_command(cmd)
        active_bridge = app.state.bridge
        if active_bridge is None:
            return {"ok": False, "error": "no_serial_bridge"}
        timeout = 15.0 if cmd.upper().startswith("SPI_STRESS") else 5.0
        return active_bridge.send_command(cmd, timeout=timeout)

    @app.websocket("/ws/telemetry")
    async def ws_telemetry(ws: WebSocket) -> None:
        await ws.accept()
        active_store.register_ws(ws)
        try:
            while True:
                await ws.receive_text()
        except WebSocketDisconnect:
            active_store.unregister_ws(ws)

    return app


def main() -> int:
    import uvicorn

    parser = argparse.ArgumentParser(description="AI-BMC USB CDC Telemetry Collector")
    parser.add_argument("--port", default="", help="Serial COM port (e.g. COM5)")
    parser.add_argument("--cmd-port", default="", help="Optional separate CLI COM port (e.g. COM3)")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--sim", action="store_true", help="Run synthetic telemetry generator")
    parser.add_argument("--host", default="0.0.0.0")
    parser.add_argument("--http-port", type=int, default=8080)
    args = parser.parse_args()

    mode = "serial" if args.port else ("sim" if args.sim or os.environ.get("AIBMC_COLLECTOR_MODE") == "sim" else "none")
    app = create_app(mode=mode, port=args.port, baud=args.baud, cmd_port=args.cmd_port)
    uvicorn.run(app, host=args.host, port=args.http_port)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
