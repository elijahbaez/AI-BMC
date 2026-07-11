# Out-of-Band Edge-AI Baseboard Management Controller (AI-BMC)

An OS-independent, out-of-band hardware supervisor built on an **ESP32-S3-WROOM CAM** (powered by `+5VSB`) with optional SPI hardware offload to a custom **Artix-7 RISC-V AI Co-Processor (`elijahbaez/RISCV-FPGA`)**, a **Docker / PostgreSQL / React** observability stack, and an automated **Python Hardware-in-the-Loop (HIL) fault-injection & golden-scoreboard verification suite**.

## Repository Layout
- `firmware/esp32_bmc/` — Dual-core FreeRTOS ESP-IDF firmware (Core 0: `PowerFSM`, `OneWirePoller`, `TinyUSB_Bridge`; Core 1: `I2S_AudioDMA`, `InferenceRouter`).
- `firmware/host_sim/` — Portable C11/CMake host simulation target & unit tests for `PowerFSM` and SPI protocol codecs.
- `verification/` — Python HIL fault-injection runner, golden FSM scoreboard (`hil_runner.py`), and SPI protocol stress suite (`spi_stress_test.c`).
- `host/` — Host observability & automation stack (`collector/`, `dashboard/`, `nvml_daemon/`).
- `ml/` — Quantized INT8 MFCC acoustic anomaly & wake-word training/export pipeline (`64 -> 16 -> 4` MLP).
- `docs/` — Architecture specs and sequential implementation plan ([PHASE_PLAN.md](docs/PHASE_PLAN.md)).
- `scripts/` — Setup and prerequisite verification utilities.

## Architecture & Specifications
- Sequential implementation roadmap: [docs/PHASE_PLAN.md](docs/PHASE_PLAN.md)
- RISC-V FPGA co-processor reference repository: `https://github.com/elijahbaez/RISCV-FPGA`

## Quick Start (Phase 0 Check)
```powershell
python scripts/check_prereqs.py
```
