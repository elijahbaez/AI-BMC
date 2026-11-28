# Out-of-Band Edge-AI Baseboard Management Controller (AI-BMC)

An OS-independent, out-of-band hardware supervisor built on a **Freenove ESP32-S3-WROOM CAM** (powered by `+5VSB`), with SPI hardware offload to a custom **Artix-7 RISC-V AI Co-Processor (`elijahbaez/RISCV-FPGA`)**, a **Docker / PostgreSQL / React** observability stack, a **Rust NVML workstation daemon**, and an automated **Python Hardware-in-the-Loop (HIL) fault-injection & golden-scoreboard verification harness**.

## Key Capabilities
- **Dual-Core FreeRTOS Firmware (`firmware/esp32_bmc/`):**
  - **Core 0:** Deterministic 4-state safety FSM (`PowerFSM`: `HOST_OFF` → `BENCH_IDLE` → `BURN_IN` → `EMERGENCY_CUTOFF`) with galvanically isolated `PWR_SW` optocoupler control (`300 ms` boot/sleep pulse, `5000 ms` hard emergency cutoff hold, `<50 ms` fault-to-cutoff budget), NVS critical fault ring log, 1 Hz DS18B20 OneWire thermal polling with CRC-8 validation (`OneWirePoller`), 128×64 I2C SSD1306 OLED status/alert UI (`OLED_Display`), and composite **TinyUSB CDC Serial + HID Keyboard** bridge (`TinyUSB_Bridge`).
  - **Core 1:** 16 kHz INMP441 I2S DMA audio capture with `esp-dsp` 512-point Hann FFT feature extraction (`I2S_AudioDMA`, featuring silent/disconnected-mic gating and DC-mean removal) and dual-backend INT8 `64 → 16 → 4` MLP inference (`InferenceRouter`: local fallback vs. Artix-7 RISC-V FPGA SPI offload).
- **Shared Portable C11 Components (`firmware/components/`):**
  - `power_fsm` — Zero-duplication safety FSM shared between ESP32-S3 firmware and host CTest/SIL harness.
  - `ai_mlp` — Bit-exact INT8 2-layer MLP forward pass (`relu_quant_s8(acc) = clamp(max(0, acc) >> 7, 0, 127)`) aligned with `RISCV-FPGA/fw/phase4_soc_fw.c`.
  - `fpga_spi_proto` — Frame builders/parsers for `CMD_WRITE_DRAM` (`0x01`), `CMD_READ_DRAM` (`0x02`), `CMD_WRITE_CTRL` (`0x03`), `CMD_READ_STATUS` (`0x04`), and the `BENCH_OUT[0..12]` dual-port DRAM mailbox.
- **Verification Suite (`verification/` & `firmware/host_sim/`):**
  - `hil_runner.py` + `golden_fsm.py` — Event-accurate Python golden reference model & scoreboard supporting both fast SIL regression (`aibmc_sil`, **1,000+ randomized fault seeds**) and live ESP32-S3 USB CDC HIL testing (`--port COMx`).
  - `spi_stress_test.c` — Portable C11 constrained-random SPI stress & error-injection suite (variable `100 kHz – 12 MHz` SCLK sweeps, DRAM read/write bursts in `0x0200..0x7F00`, back-to-back inference bursts, mid-frame `CS_n` aborts, malformed opcodes, and bus-recovery checks).
- **ML Pipeline (`ml/`):**
  - Pure-NumPy training & INT8 quantization (`train_audio_mlp.py`) exporting weights for both ESP32-S3 (`ai_mlp_trained_weights.h`) and `RISCV-FPGA` (`export_riscv_weights.py` → `ml/artifacts/riscv_phase4_weights.h`).
- **Host Observability & Automation Stack (`host/`):**
  - Docker Compose (`postgres:16-alpine` + FastAPI/WebSocket collector + React/Vite live dashboard) and a Rust workstation NVML/`nvidia-smi` telemetry daemon (`host/nvml_daemon/`).

## Repository Layout
```text
firmware/
  components/
    power_fsm/        # Portable C11 safety FSM
    ai_mlp/           # Portable C11 INT8 64->16->4 MLP + baseline/trained weights
    fpga_spi_proto/   # Portable C11 SPI wire protocol & mailbox codec
  esp32_bmc/          # ESP-IDF v5.5.7 dual-core FreeRTOS firmware (esp32s3)
  host_sim/           # CMake/CTest unit tests + aibmc_sil JSON-line simulator
verification/         # golden_fsm.py, hil_runner.py, spi_stress_test.{h,c}
ml/                   # INT8 audio/wake MLP training & RISC-V weight exporter
host/
  collector/          # USB CDC / --sim JSON ingester -> PostgreSQL + REST/WS
  dashboard/          # React + TypeScript + Vite live observability dashboard
  nvml_daemon/        # Rust NVML/nvidia-smi telemetry & stress-test daemon
  docker-compose.yml  # PostgreSQL + collector + dashboard stack
docs/PHASE_PLAN.md    # Sequential implementation roadmap
scripts/check_prereqs.py
```

## Hardware Wiring (Default Pinout)
All GPIOs are configurable via `idf.py -C firmware/esp32_bmc menuconfig` under **AI-BMC Hardware & Safety Configuration**.

> **Safety Note:** ESP32-S3 and Basys 3 Pmod pins are **3.3V LVCMOS only**. Never wire raw `+5V` directly to `GPIO 2` (`VBUS_SENSE`); tap a 3.3V `PWR_LED+` signal or use a resistor divider.

| Subsystem | ESP32-S3 GPIO | Target Pin / Connection | Notes |
|---|---|---|---|
| **Power Control (`PWR_SW`)** | `GPIO 1` | `220 Ω` → PC817 Pin 1 (Anode); Pin 2 → `GND` | PC817 Pins 3 & 4 across motherboard `F-PANEL PWR_SW` |
| **Host Power Sense (`VBUS`)** | `GPIO 2` | `PWR_LED+` (3.3V) or divided `VBUS` | Internal pull-down enabled |
| **HIL Loopback** | `GPIO 14` | Optional jumper to `GPIO 1` | Verifies `PWR_SW` pulses via `PULSE_TEST` |
| **DS18B20 OneWire** | `GPIO 4` | `DQ` + `4.7 kΩ` pull-up to `3.3V` | `VCC=3.3V`, `GND=GND` |
| **SSD1306 I2C OLED (`0x3C`)** | `GPIO 5` (`SDA`), `GPIO 6` (`SCL`) | OLED `SDA`, `SCL` | Internal pull-ups enabled |
| **INMP441 I2S Mic** | `GPIO 7` (`BCLK`), `GPIO 15` (`WS`), `GPIO 16` (`DOUT`) | `SCK`, `WS`, `SD` | `L/R=GND`; `GPIO 16` pull-down enabled |
| **Basys 3 Pmod `JA` SPI** | `GPIO 10` (`CS_n`), `GPIO 11` (`MOSI`), `GPIO 13` (`MISO`), `GPIO 12` (`SCLK`), `GPIO 21` (`DONE_IRQ`) | `JA1`, `JA2`, `JA3`, `JA4`, `JA7` + `GND` (`JA5`/`JA11`) | Mode 0, MSB-first, `8 MHz` default (`100 kHz–12 MHz` supported) |

## Quick Start

### 1. Prerequisite Check
```powershell
python scripts/check_prereqs.py --strict
```

### 2. Host C11 Unit Tests & 1,000-Seed HIL Regression
```powershell
cmake -S firmware/host_sim -B firmware/host_sim/build -G Ninja
cmake --build firmware/host_sim/build
ctest --test-dir firmware/host_sim/build --output-on-failure

python -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r verification/requirements.txt -r host/collector/requirements.txt
.\.venv\Scripts\python.exe verification/hil_runner.py --seeds 1000
.\.venv\Scripts\python.exe -m pytest verification/ ml/ host/collector/ -v
```

### 3. Build, Flash & Monitor ESP32-S3 Firmware (ESP-IDF v5.5.7)
The Freenove ESP32-S3-WROOM CAM has two USB-C ports: **`UART`** (flashing, boot logs, UART CLI) and **`USB` OTG** (composite TinyUSB CDC JSON telemetry + HID keyboard).

```powershell
. C:\Espressif\tools\Microsoft.v5.5.7.PowerShell_profile.ps1
idf.py -C firmware/esp32_bmc build
idf.py -C firmware/esp32_bmc -p COM5 flash monitor
```

### 4. Program Digilent Basys 3 Co-Processor (Optional Phase 3/4 Hardware)
Flash `sim/vivado_phase4/basys3_top.bit` from [`elijahbaez/RISCV-FPGA`](https://github.com/elijahbaez/RISCV-FPGA) via Vivado Hardware Manager.

### 5. Host Observability Stack & Rust NVML Daemon
```powershell
# Standalone dev mode (use --port COM6 for live ESP32-S3 TinyUSB CDC)
.\.venv\Scripts\python.exe host/collector/collector.py --sim
npm --prefix host/dashboard run dev

# Or Docker Compose (PostgreSQL + collector + dashboard)
docker compose -f host/docker-compose.yml up --build

# Rust NVML workstation daemon
cargo build --manifest-path host/nvml_daemon/Cargo.toml --release
```

## Serial CLI / HIL Command Reference
Available over both the `UART` console and the `TinyUSB` CDC port (`115200` baud):

| Command | Description |
|---|---|
| `PING` / `STATUS` | Health check (`phase: 4`) and full JSON state/sensor/inference snapshot |
| `BOOT` / `WAKE` / `SLEEP` | Trigger `300 ms` cold-boot or sleep optocoupler pulse |
| `START_BURN_IN` / `STOP_BURN_IN` | Enter/exit burn-in watchdog (dispatches USB HID macro on entry) |
| `ESTOP` / `CRC_FAULT` / `RESET` | Force emergency cutoff, inject CRC fault, or clear latched cutoff |
| `PULSE_TEST [ms]` | Drive `PWR_SW` (`GPIO 1`) HIGH and verify `HIL_LOOPBACK` (`GPIO 14`) |
| `INJECT VBUS=<0\|1> VALID=<0\|1> INTAKE=<f> EXHAUST=<f> ANOMALY=<f>` | Override sensor/rail inputs for HIL testing (`INJECT CLEAR` restores live sensors) |
| `AUDIO_INJECT <NORMAL\|WAKE\|BURN_IN\|ANOMALY>` | Push synthetic 64-byte MFCC feature frame into `InferenceRouter` |
| `AUDIO_WAKE <0\|1>` | Enable/disable live voice-triggered wake/burn-in events during bench testing |
| `BACKEND <LOCAL\|FPGA>` | Switch `InferenceRouter` between on-chip `ai_mlp` and Basys 3 SPI offload |
| `FPGA_PROBE` / `FPGA_INFER` / `FPGA_BENCH [N]` | Check `0xA1`/`0x600DA144`, run single offload, or benchmark local vs. FPGA |
| `SPI_STRESS [N]` | Execute constrained-random SPI stress & error-injection suite against FPGA |
| `FAULTS` / `CLEAR_FAULTS` | Dump or erase NVS critical fault ring log |
| `HID_TEST` | Dispatch the USB HID keyboard burn-in launch macro |

## Verification Status
- **CI (`.github/workflows/ci.yml`):** Builds and tests `firmware/host_sim`, runs the 1,000-seed HIL golden scoreboard, runs `pytest` (`verification/`, `ml/`, `host/collector/`), builds `host/dashboard`, and builds/smoke-tests `host/nvml_daemon`.
- **Host C11 Suite (`ctest`):** 4/4 passed (`power_fsm_unit_tests`, `ai_mlp_unit_tests`, `fpga_spi_proto_unit_tests`, `spi_stress_unit_tests`).
- **Python HIL Regression:** 1,000 seeds / 9,596 steps / 0 scoreboard mismatches / `max_cutoff_latency = 0 ms` (SIL mode).
- **ESP-IDF `v5.5.7` (`esp32s3`):** Clean build (`ai_bmc.bin` `0x66a50` bytes, 60% app partition free).

## Roadmap
See [docs/PHASE_PLAN.md](docs/PHASE_PLAN.md) for the complete phase-by-phase breakdown.
