# AI-BMC

Out-of-band baseboard management controller built on an ESP32-S3 powered from `+5VSB`. It sits outside the host OS to handle `PWR_SW` sequencing through an optocoupler, monitor intake/exhaust temperatures and microphone audio during PC burn-in testing, stream telemetry over USB, and optionally offload INT8 inference over SPI to a custom RISC-V core on a Digilent Basys 3 (`elijahbaez/RISCV-FPGA`).

## Photos & Telemetry

Drop images into the folders below and uncomment the Markdown lines when ready:

- Hardware photos: `docs/images/hardware/`
- Telemetry / dashboard / test screenshots: `docs/images/telemetry/`

<!--
### Hardware
![Bench setup](docs/images/hardware/bench-setup.jpg)
![Wiring closeup](docs/images/hardware/wiring.jpg)

### Telemetry & Verification
![Dashboard](docs/images/telemetry/dashboard.png)
![OLED readout](docs/images/telemetry/oled.jpg)
![HIL output](docs/images/telemetry/hil-output.png)
-->

## Hardware

- Freenove ESP32-S3-WROOM CAM
- PC817 optocoupler + 220 Ω resistor (across motherboard `F-PANEL PWR_SW` via 2-pin splitter)
- DS18B20 OneWire temperature probes + 4.7 kΩ pull-up
- SSD1306 128x64 I2C OLED (`0x3C`)
- INMP441 I2S MEMS microphone
- Digilent Basys 3 FPGA (optional SPI offload, uses `sim/vivado_phase4/basys3_top.bit` from [`elijahbaez/RISCV-FPGA`](https://github.com/elijahbaez/RISCV-FPGA))

### Default Pinout

Pins can be changed in `idf.py -C firmware/esp32_bmc menuconfig` under `AI-BMC Hardware & Safety Configuration`.

All ESP32-S3 and Basys 3 Pmod pins are 3.3V only. Do not connect raw 5V to `GPIO 2` (`VBUS_SENSE`); use a 3.3V `PWR_LED+` line or a resistor divider.

| Function | ESP32-S3 GPIO | Connection |
|---|---|---|
| `PWR_SW` | GPIO 1 | 220 Ω -> PC817 pin 1 (pin 2 to GND; pins 3/4 to motherboard `PWR_SW`) |
| `VBUS_SENSE` | GPIO 2 | 3.3V `PWR_LED+` or divided `VBUS` (internal pull-down enabled) |
| `HIL_LOOPBACK` | GPIO 14 | Optional jumper to GPIO 1 for `PULSE_TEST` |
| DS18B20 OneWire | GPIO 4 | Data pin + 4.7 kΩ pull-up to 3.3V |
| OLED I2C | GPIO 5 (SDA), GPIO 6 (SCL) | SSD1306 `0x3C` |
| INMP441 I2S | GPIO 7 (BCLK), GPIO 15 (WS), GPIO 16 (DOUT) | `L/R` to GND; internal pull-down on GPIO 16 |
| Basys 3 SPI (`JA`) | GPIO 10 (CS_n), GPIO 11 (MOSI), GPIO 13 (MISO), GPIO 12 (SCLK), GPIO 21 (DONE_IRQ) | `JA1`, `JA2`, `JA3`, `JA4`, `JA7` + GND (`JA5`/`JA11`), Mode 0, 8 MHz default |

## Layout

```text
firmware/
  components/
    power_fsm/        # 4-state power FSM (HOST_OFF, BENCH_IDLE, BURN_IN, EMERGENCY_CUTOFF)
    ai_mlp/           # 64->16->4 INT8 MLP matching RISCV-FPGA/fw/phase4_soc_fw.c
    fpga_spi_proto/   # SPI command builders and BENCH_OUT mailbox parser
  esp32_bmc/          # ESP-IDF v5.5.7 firmware (Core 0: FSM/OneWire/OLED/USB, Core 1: I2S/inference)
  host_sim/           # CMake/CTest unit tests + aibmc_sil CLI simulator
verification/         # golden_fsm.py, hil_runner.py, spi_stress_test.{h,c}
ml/                   # INT8 MLP training script and RISC-V weight header exporter
host/
  collector/          # Serial / sim JSON collector (FastAPI, WebSocket, optional Postgres)
  dashboard/          # React + Vite frontend
  nvml_daemon/        # Rust daemon that polls nvidia-smi (or --mock) and launches a stress command
  docker-compose.yml  # Postgres + collector + dashboard
docs/images/          # hardware/ photos and telemetry/ screenshots
scripts/check_prereqs.py
```

## Build & Run

### Host Tests & Verification

```powershell
cmake -S firmware/host_sim -B firmware/host_sim/build -G Ninja
cmake --build firmware/host_sim/build
ctest --test-dir firmware/host_sim/build --output-on-failure

python -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r verification/requirements.txt -r host/collector/requirements.txt
.\.venv\Scripts\python.exe verification/hil_runner.py --seeds 1000
.\.venv\Scripts\python.exe -m pytest verification/ ml/ host/collector/ -v
```

To run the hardware smoke test against a connected ESP32-S3:

```powershell
.\.venv\Scripts\python.exe verification/hil_runner.py --port COM6
```

### ESP32-S3 Firmware (ESP-IDF v5.5.7)

The Freenove ESP32-S3-WROOM CAM has two USB-C ports: `UART` (flashing, logs, console CLI) and `USB` (TinyUSB composite CDC serial + HID keyboard).

```powershell
. C:\Espressif\tools\Microsoft.v5.5.7.PowerShell_profile.ps1
idf.py -C firmware/esp32_bmc build
idf.py -C firmware/esp32_bmc -p COM5 flash monitor
```

### Host Stack

```powershell
# Local dev (swap --sim for --port COM6 with hardware attached)
.\.venv\Scripts\python.exe host/collector/collector.py --sim
npm --prefix host/dashboard run dev

# Or via Docker Compose
docker compose -f host/docker-compose.yml up --build

# Rust GPU telemetry daemon
cargo build --manifest-path host/nvml_daemon/Cargo.toml --release
```

## Serial Commands

Works over both the `UART` port and the TinyUSB CDC port at 115200 baud:

| Command | Action |
|---|---|
| `PING` / `STATUS` | Health check and current JSON state snapshot |
| `BOOT` / `WAKE` / `SLEEP` | Pulse `PWR_SW` for 300 ms |
| `START_BURN_IN` / `STOP_BURN_IN` | Enter or exit burn-in monitoring (triggers HID macro on entry) |
| `ESTOP` / `CRC_FAULT` / `RESET` | Force 5 s cutoff hold, inject CRC fault, or clear latched cutoff |
| `PULSE_TEST [ms]` | Drive GPIO 1 high and read GPIO 14 loopback |
| `INJECT VBUS=<0\|1> VALID=<0\|1> INTAKE=<f> EXHAUST=<f> ANOMALY=<f>` | Override sensor inputs (`INJECT CLEAR` goes back to live reads) |
| `AUDIO_INJECT <NORMAL\|WAKE\|BURN_IN\|ANOMALY>` | Push a synthetic 64-byte feature frame |
| `AUDIO_WAKE <0\|1>` | Toggle live voice wake triggers during bench testing |
| `BACKEND <LOCAL\|FPGA>` | Select on-chip MLP or Basys 3 SPI offload |
| `FPGA_PROBE` / `FPGA_INFER` / `FPGA_BENCH [N]` | Check `0xA1`/`0x600DA144`, run one offload, or benchmark local vs. FPGA |
| `SPI_STRESS [N]` | Run randomized DRAM bursts, SCLK sweeps, mid-frame CS aborts, and bad opcodes |
| `FAULTS` / `CLEAR_FAULTS` | Print or erase the NVS fault log |
| `HID_TEST` | Send the USB HID launch macro |

## Notes

- CI (`.github/workflows/ci.yml`) runs `ctest`, `hil_runner.py --seeds 1000` (against `aibmc_sil`), `pytest`, the Vite dashboard build, and the Rust daemon build.
- Missing peripherals (OLED, DS18B20, INMP441, Basys 3) degrade cleanly at boot so the board can be bench-tested piece by piece.
- `audio_dma.c` drops silent or stuck-rail I2S frames (peak-to-peak `< 256` on 24-bit samples) and `GPIO 16` uses an internal pull-down to avoid false triggers when no mic is attached.
