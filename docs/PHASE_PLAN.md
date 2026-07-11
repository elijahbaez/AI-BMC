# AI-BMC Sequential Implementation Plan

This document breaks down the **Out-of-Band Edge-AI Baseboard Management Controller (`AI-BMC`)** into sequential, verifiable phases ending with a complete repository published to `https://github.com/elijahbaez/AI-BMC`.

---

## Phase 0 — Prerequisites, Tooling & Repository Scaffold
**Goal:** Establish a reproducible development, firmware, host-observability, and verification environment before writing production code.

### Deliverables
- Git repository initialized on `main` with `.gitignore` and standardized directory layout (`firmware/`, `verification/`, `host/`, `ml/`, `docs/`, `scripts/`).
- Project documentation (`README.md`, `docs/PHASE_PLAN.md`).
- Python verification dependencies manifest (`verification/requirements.txt`) and environment audit script (`scripts/check_prereqs.py`).
- Toolchain verification:
  - **Firmware:** ESP-IDF v5.x (ESP32-S3 target, FreeRTOS SMP, TinyUSB, `esp-dsp`, `esp-nn` / TFLite Micro).
  - **Host Sim & Daemon:** GCC / CMake / Ninja (for portable C `PowerFSM` & SPI protocol unit tests) and Rust/Cargo or C++ (for NVML telemetry daemon).
  - **Verification:** Python 3 + `.venv` (`pytest`, `pyserial`, `numpy`, `hypothesis`).
  - **Observability:** Docker Engine / Docker Compose (PostgreSQL), Node.js + npm (React dashboard).
  - **FPGA Co-Processor & GitHub:** Access to `elijahbaez/RISCV-FPGA` (`basys3_top.bit`), Vivado (optional if re-flashing Basys 3), and authenticated `gh` CLI for `elijahbaez`.

### Exit Criteria
- Repo scaffold committed cleanly.
- Prerequisite check script identifies installed vs. missing tools and confirms hardware/simulation targets.

---

## Phase 1 — Core Power Control & `PowerFSM` Bring-Up (Core 0)
**Goal:** Implement and deterministically verify the 4-state safety finite state machine and isolated motherboard power control.

### Deliverables
- Portable C11 `PowerFSM` core (`STATE_HOST_OFF`, `STATE_BENCH_IDLE`, `STATE_BURN_IN_WATCHDOG`, `STATE_EMERGENCY_CUTOFF`) shared between ESP32-S3 firmware and `firmware/host_sim/` CTest suite.
- ESP-IDF Core 0 `PowerFSM` high-priority FreeRTOS task:
  - PC817 optocoupler GPIO driver (`300 ms` cold-boot/sleep pulse, `5000 ms` hard emergency cutoff hold within `<50 ms` of fault confirmation).
  - Host power-state sensing (`VBUS` / `PWR_LED+`).
  - Critical fault persistence to NVS flash.
  - Initial USB CDC command/telemetry hook + GPIO loopback test mode.

### Exit Criteria
- `firmware/host_sim/` C unit tests pass 100% of legal/illegal transitions and timing invariants.
- ESP32-S3 firmware builds cleanly for `esp32s3` and verifies `300 ms` / `5000 ms` pulse widths and `<50 ms` fault-to-cutoff latency.

---

## Phase 2 — Thermal Bus, I2S DMA Audio, Local Inference & Host Stack
**Goal:** Complete standalone out-of-band sensing, local INT8 inference, USB HID/CDC automation, OLED display, and the Docker/PostgreSQL/React observability stack.

### Deliverables
- **Core 0 Tasks (`firmware/esp32_bmc/`):**
  - `OneWirePoller`: 1 Hz DS18B20 sampling (intake/exhaust/VRM) with CRC-8 validation, real-time $\Delta T$, and disconnect/CRC fault reporting.
  - `TinyUSB_Bridge`: Composite USB HID Keyboard + CDC Serial (HID bench automation macros, structured JSON telemetry stream, dedicated CDC HIL fault-injection interface).
  - 128x64 I2C OLED status & emergency warning display.
- **Core 1 Tasks (`firmware/esp32_bmc/`):**
  - `I2S_AudioDMA`: 16 kHz INMP441 capture via I2S + DMA into lock-free ring buffers; `esp-dsp` MFCC extraction into quantized 64-byte `int8_t x[64]` vectors.
  - `InferenceRouter` (Local Fallback Mode): TFLite Micro / `esp-nn` SIMD quantized `64 -> 16 -> 4` MLP for wake-word / bench voice triggers and acoustic anomaly scoring.
- **ML Pipeline (`ml/`):**
  - Reproducible Python training & INT8 quantization script exporting weights (`g_w1[16][64]`, `g_b1[16]`, `g_w2[4][16]`, `g_b2[4]`) aligned with both ESP-NN and `RISCV-FPGA`.
- **Host Stack (`host/`):**
  - `host/collector/`: USB CDC JSON-to-PostgreSQL + WebSocket ingester.
  - `host/dashboard/`: React live observability UI + `docker-compose.yml` (PostgreSQL + collector + UI).
  - `host/nvml_daemon/`: Host C++/Rust NVML telemetry & burn-in workload launcher invoked by USB HID macros.

### Exit Criteria
- Live or simulated JSON telemetry flows through USB CDC → collector → PostgreSQL → React dashboard.
- Local INT8 wake-word/anomaly pipeline and DS18B20 $\Delta T$ fault triggers drive `PowerFSM` end-to-end.

---

## Phase 3 — SPI Hardware Offload to RISC-V AI Co-Processor (Artix-7 Basys 3)
**Goal:** Offload 64-byte INT8 MFCC frames from the ESP32-S3 over 4-wire SPI + `DONE_IRQ` to the custom RV32IM + `mac4.s8` Artix-7 co-processor.

### Deliverables
- ESP-IDF SPI Master driver (`Mode 0`, MSB-first, `4–10 MHz` SCLK) implementing the `rtl/spi_slave.sv` protocol:
  - `0x01 CMD_WRITE_DRAM`, `0x02 CMD_READ_DRAM` (1 dummy turnaround byte), `0x03 CMD_WRITE_CTRL`, `0x04 CMD_READ_STATUS` (`0xA1` HW ID check).
  - Startup verification of `BENCH_OUT[10] == 0x600DA144` and `DONE_IRQ` rising-edge GPIO interrupt handling.
  - Streaming `int8_t x[64]` to `0x0100..0x013F`, triggering `[0x03, 0x03]` (`start_req=1 | mode_simd=1`), and burst-reading `BENCH_OUT[0..11]` (`0x0000..0x002F`).
- Synchronized weights between ESP32-S3 local fallback and `RISCV-FPGA/fw/phase4_soc_fw.c` for bit-for-bit parity.
- Latency & cycle-count benchmarking (`fpga_cycles` vs. local ESP-NN SIMD).

### Exit Criteria
- Bit-for-bit parity (`match_ok == 1`) between local fallback and FPGA offload across test vectors.
- Round-trip SPI offload latency verified well within the `<50 ms` system safety budget.

---

## Phase 4 — Automated Python HIL Regression & SPI Stress Verification
**Goal:** Validate safety determinism and SPI/CDC robustness to ASIC/SoC verification standards.

### Deliverables
- `verification/hil_runner.py` & Golden FSM Reference Model / Scoreboard:
  - USB CDC fault-injection drivers for DS18B20 temperature ramps, corrupted OneWire CRC packets, acoustic anomaly spikes, illegal state commands, and `VBUS` loss.
  - Supports both **Hardware-in-the-Loop (ESP32-S3 over USB CDC)** and **Software-in-the-Loop (against `host_sim`)**.
  - Asserts `<50 ms` fault-to-cutoff latency and exact `300 ms` / `5000 ms` `PWR_SW` pulse widths across **1,000+ randomized fault sequences**.
- `verification/spi_stress_test.c`:
  - Constrained-random payload lengths (`0x0100..0x7FFF`), variable SCLK dividers (`100 kHz – 12 MHz`), back-to-back bursts.
  - Intentional mid-frame `CS_n` deassertions, malformed opcodes, and timeout recovery tests against Basys 3 2-FF CDC synchronizers.

### Exit Criteria
- 1,000+ randomized HIL fault-injection seeds pass with 0 scoreboard errors.
- SPI protocol stress & error-injection suite passes without bus deadlock or DRAM corruption.

---

## Phase 5 — Final Integration, CI/Documentation & GitHub Release (`elijahbaez/AI-BMC`)
**Goal:** Harden CI, documentation, and verification artifacts, and publish the completed project to GitHub.

### Deliverables
- GitHub Actions CI workflow running host C unit tests, Python SIL golden-scoreboard regression, and dashboard/collector builds.
- Polished root `README.md` with wiring diagrams, architecture docs, build/flash/run guides, and verification summaries.
- Repository pushed to `https://github.com/elijahbaez/AI-BMC`.
