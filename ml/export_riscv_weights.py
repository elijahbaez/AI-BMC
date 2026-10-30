#!/usr/bin/env python3
"""Export trained AI-BMC INT8 weights into a RISC-V SoC firmware header snippet."""

from __future__ import annotations

import argparse
import json
from pathlib import Path


def export_header(json_path: Path, out_path: Path) -> None:
    data = json.loads(json_path.read_text(encoding="utf-8"))
    n_in = int(data["n_in"])
    n_hid = int(data["n_hid"])
    n_out = int(data["n_out"])

    def fmt_mat(mat: list[list[int]]) -> str:
        return ",\n".join("    { " + ", ".join(f"{int(v):4d}" for v in row) + " }" for row in mat)

    def fmt_vec(vec: list[int]) -> str:
        return "    " + ", ".join(f"{int(v):4d}" for v in vec)

    content = f"""/* Drop-in INT8 weights for RISCV-FPGA/fw/phase4_soc_fw.c (mac4.s8 aligned). */
static const int8_t __attribute__((aligned(4))) g_w1[{n_hid}][{n_in}] = {{
{fmt_mat(data["w1"])}
}};

static const int32_t g_b1[{n_hid}] = {{
{fmt_vec(data["b1"])}
}};

static const int8_t __attribute__((aligned(4))) g_w2[{n_out}][{n_hid}] = {{
{fmt_mat(data["w2"])}
}};

static const int32_t g_b2[{n_out}] = {{
{fmt_vec(data["b2"])}
}};
"""
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(content, encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description="Export trained INT8 MLP weights for RISCV-FPGA.")
    parser.add_argument("--input", type=Path, default=Path("ml/artifacts/trained_weights.json"))
    parser.add_argument("--output", type=Path, default=Path("ml/artifacts/riscv_phase4_weights.h"))
    args = parser.parse_args()
    export_header(args.input, args.output)
    print(f"Exported RISC-V weights to {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
