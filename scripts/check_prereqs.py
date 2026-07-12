#!/usr/bin/env python3
"""Phase 0 prerequisite and environment readiness checker for AI-BMC."""

from __future__ import annotations

import argparse
import importlib.util
import os
import shutil
import subprocess
import sys
from pathlib import Path


def check_cmd(name: str, args: list[str]) -> tuple[str, str]:
    """Return ('OK' | 'WARN' | 'MISSING', detail) for a CLI tool."""
    path = shutil.which(name)
    if not path:
        return "MISSING", "not found on PATH"
    try:
        proc = subprocess.run(
            [path, *args],
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )
        out = (proc.stdout or proc.stderr or "").strip().splitlines()
        first_line = out[0] if out else f"exit={proc.returncode}"
        if proc.returncode == 0:
            return "OK", first_line
        return "WARN", f"{first_line} (exit={proc.returncode})"
    except Exception as exc:  # noqa: BLE001
        return "WARN", f"{type(exc).__name__}: {exc}"


def check_py_pkg(module_name: str, pkg_label: str) -> tuple[str, str]:
    """Check whether a Python module is importable in the current interpreter."""
    spec = importlib.util.find_spec(module_name)
    if spec is None:
        return "MISSING", f"pip install {pkg_label}"
    return "OK", f"importable ({pkg_label})"


def check_espidf() -> tuple[str, str]:
    """Check ESP-IDF availability via idf.py, IDF_PATH, or common Windows paths."""
    idf_exe = shutil.which("idf.py")
    if idf_exe:
        return check_cmd("idf.py", ["--version"])
    idf_path = os.environ.get("IDF_PATH")
    if idf_path and Path(idf_path).exists():
        return "WARN", f"IDF_PATH={idf_path} (export script not sourced)"
    candidates = [
        Path("C:/Espressif/v5.5.7/esp-idf"),
        Path("C:/Espressif/frameworks"),
        Path.home() / "esp" / "esp-idf",
    ]
    espressif_root = Path("C:/Espressif")
    if espressif_root.exists():
        for idf_dir in sorted(espressif_root.glob("v*/esp-idf"), reverse=True):
            if idf_dir not in candidates:
                candidates.insert(0, idf_dir)
    for candidate in candidates:
        if candidate.exists():
            return "WARN", f"found {candidate} (activate via C:\\Espressif\\tools\\Microsoft.v5.5.7.PowerShell_profile.ps1)"
    return "MISSING", "ESP-IDF v5.x not detected (run eim install)"


def check_riscv_fpga() -> tuple[str, str]:
    """Check availability of the sibling RISCV-FPGA bitstream handoff."""
    bitstream = Path("C:/Users/Admin/RISCV-FPGA/sim/vivado_phase4/basys3_top.bit")
    try:
        if bitstream.exists():
            return "OK", str(bitstream)
        return "WARN", f"not found at {bitstream} (needed for Phase 3/4 FPGA hardware)"
    except OSError as exc:
        return "WARN", f"cannot access {bitstream} from current context ({exc})"


def main() -> int:
    parser = argparse.ArgumentParser(description="Check AI-BMC Phase 0 prerequisites.")
    parser.add_argument(
        "--strict",
        action="store_true",
        help="Exit with code 1 if any required item is MISSING.",
    )
    args = parser.parse_args()

    checks: list[tuple[str, bool, str, str]] = [
        ("git", True, *check_cmd("git", ["--version"])),
        ("gh", False, *check_cmd("gh", ["--version"])),
        ("python", True, "OK", sys.version.split()[0]),
        ("cmake", True, *check_cmd("cmake", ["--version"])),
        ("ninja", False, *check_cmd("ninja", ["--version"])),
        ("gcc", True, *check_cmd("gcc", ["--version"])),
        ("cargo", False, *check_cmd("cargo", ["--version"])),
        ("node", True, *check_cmd("node", ["--version"])),
        ("npm", True, *check_cmd("npm", ["--version"])),
        ("docker", False, *check_cmd("docker", ["--version"])),
        ("esp-idf", False, *check_espidf()),
        ("py:numpy", True, *check_py_pkg("numpy", "numpy")),
        ("py:pytest", False, *check_py_pkg("pytest", "pytest")),
        ("py:pyserial", False, *check_py_pkg("serial", "pyserial")),
        ("py:hypothesis", False, *check_py_pkg("hypothesis", "hypothesis")),
        ("riscv-fpga", False, *check_riscv_fpga()),
    ]

    print(f"{'Check':<16} {'Status':<8} {'Req':<4} Detail")
    print("-" * 78)
    missing_required = False
    for name, required, status, detail in checks:
        req_str = "yes" if required else "no"
        print(f"{name:<16} {status:<8} {req_str:<4} {detail}")
        if required and status == "MISSING":
            missing_required = True

    if args.strict and missing_required:
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
