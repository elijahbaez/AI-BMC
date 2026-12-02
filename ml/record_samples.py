#!/usr/bin/env python3
"""Record real 64-bin INT8 MFCC frames from the INMP441 via AUDIO_DUMP."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import time
import urllib.request

try:
    import serial
except ImportError:  # pragma: no cover
    serial = None  # type: ignore[assignment]

CLASS_MAP = {
    "NORMAL": 0,
    "WAKE_BOOT": 1,
    "VOICE_BURN_IN": 2,
    "ANOMALY_RATTLE": 3,
}


def fetch_dump_serial(ser: "serial.Serial") -> dict | None:
    ser.write(b"AUDIO_DUMP\n")
    ser.flush()
    deadline = time.monotonic() + 1.0
    while time.monotonic() < deadline:
        raw = ser.readline().decode("utf-8", errors="replace").strip()
        if raw.startswith("{") and '"features"' in raw:
            try:
                return json.loads(raw)
            except json.JSONDecodeError:
                return None
    return None


def fetch_dump_api(api_base: str) -> dict | None:
    req = urllib.request.Request(
        f"{api_base.rstrip('/')}/api/cmd",
        data=json.dumps({"cmd": "AUDIO_DUMP"}).encode("utf-8"),
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(req, timeout=2.0) as resp:
        data = json.loads(resp.read().decode("utf-8"))
        if data.get("ok") and isinstance(data.get("reply"), dict):
            return data["reply"]
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description="Capture labeled INMP441 MFCC frames for retraining.")
    parser.add_argument("--label", required=True, choices=list(CLASS_MAP.keys()))
    parser.add_argument("--count", type=int, default=40, help="Number of active frames to capture")
    parser.add_argument("--port", default="", help="Serial COM port (e.g. COM3)")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--api", default="", help="Collector API URL (e.g. http://localhost:8080)")
    parser.add_argument("--out", type=Path, default=Path("ml/data/recorded_samples.jsonl"))
    parser.add_argument("--include-synthetic", action="store_true")
    parser.add_argument("--poll-ms", type=int, default=60)
    args = parser.parse_args()

    if not args.port and not args.api:
        raise SystemExit("Provide either --port COMx or --api http://localhost:8080")

    ser = None
    if args.port:
        if serial is None:
            raise RuntimeError("pyserial is required for --port mode")
        ser = serial.Serial()
        ser.port = args.port
        ser.baudrate = args.baud
        ser.timeout = 0.5
        ser.dtr = False
        ser.rts = False
        ser.open()
        time.sleep(0.1)
        ser.reset_input_buffer()

    args.out.parent.mkdir(parents=True, exist_ok=True)
    captured = 0
    last_seq = -1

    try:
        with args.out.open("a", encoding="utf-8") as fp:
            print(f"Capturing {args.count} {args.label} frames -> {args.out}")
            while captured < args.count:
                dump = fetch_dump_serial(ser) if ser is not None else fetch_dump_api(args.api)
                if dump and dump.get("status") == 0:
                    seq = int(dump.get("seq", -1))
                    active = bool(dump.get("active", False))
                    synthetic = bool(dump.get("synthetic", False))
                    feats = dump.get("features")
                    if (
                        seq != last_seq
                        and active
                        and (args.include_synthetic or not synthetic)
                        and isinstance(feats, list)
                        and len(feats) == 64
                    ):
                        last_seq = seq
                        rec = {
                            "label": args.label,
                            "class_id": CLASS_MAP[args.label],
                            "seq": seq,
                            "pp": int(dump.get("pp", 0)),
                            "features": [int(v) for v in feats],
                        }
                        fp.write(json.dumps(rec) + "\n")
                        fp.flush()
                        captured += 1
                        print(f"[{captured:3d}/{args.count}] seq={seq} pp={rec['pp']}")
                time.sleep(max(0.01, args.poll_ms / 1000.0))
    finally:
        if ser is not None:
            ser.close()

    print(f"Done. Saved {captured} {args.label} samples to {args.out}.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
