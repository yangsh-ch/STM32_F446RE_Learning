# STM32 F446RE Firmware Learning Journey

> Hands-on embedded firmware development using STM32F446RE (NUCLEO-F446RE) with Mbed OS.
> Focused on low-level peripheral control, interrupt-driven design, and digital power control — targeting server PSU firmware applications.

## 🎯 Project Goal

Bridge from communication-layer firmware (UART/PCIe/I2C) to **digital power control firmware** relevant to server infrastructure (PSU, data center).

## 🛠 Hardware Setup

| Component | Model | Role |
| --- | --- | --- |
| MCU Board | NUCLEO-F446RE (Cortex-M4 @ 180MHz) | Main controller |
| IMU Module | GY-LSM6DS3 (6-axis accel + gyro, I²C) | Attitude sensing (Phase 2) |
| OLED Display | SSD1306 128×64 (SPI) | Text / graphics display (Day 6, Phase 2) |
| Logic Analyzer | 8-channel, 24 MS/s | Signal verification & timing measurement |

## 📁 Repository Structure

```
STM32_F446RE_Learning/
├── Day01_02_Blinky_UART/    # GPIO output + Serial debug
├── Day03_GPIO/              # Digital input/output & debounce
├── Day04_UART_Decode/       # UART capture with logic analyzer
├── Day05_Interrupt/         # ISR design, latency measurement (170ms → <50µs)
├── Day06_OLED_SPI/          # SPI protocol + SSD1306 OLED text display driver
├── Phase2_AttitudeSensing/  # IMU/attitude track — SPI signal integrity, I2C+LSM6DS3, tilt meter, touch UI, SPI DMA, RTOS
├── Phase3_PowerCtrl/        # [Planned] ADC + PWM + PID + PMBus digital power control
└── docs/waveforms/          # Logic analyzer screenshots
```

## 📈 Progress Log

### ✅ Phase 1 — Core Peripherals (Complete)

| Day | Topic | Key Result |
| --- | --- | --- |
| Day 1-2 | Blinky + UART | GPIO output + `printf` debug via USB Serial |
| Day 3 | GPIO I/O | Button polling + LED toggle with software debounce |
| Day 4 | UART + Logic Analyzer | Captured TX waveform, decoded Start/Stop bits (9600 baud) |
| Day 5 | Interrupt (EXTI) | **Reduced latency from 170ms (mechanical bounce) to <50µs (digital loopback)** — verified via logic analyzer |
| Day 6 | SPI + OLED (SSD1306) | Wrote SSD1306 driver from datasheet — init sequence, framebuffer paging, 5×7 bitmap font rendering over SPI |

### ✅ Phase 2 — Attitude Sensing System (Complete)

| Module | Topic | Status |
| --- | --- | --- |
| 01 | SPI signal integrity (1/4/8/16MHz) | ✅ Done — see [Phase2_AttitudeSensing/01_SPI_Optimization](Phase2_AttitudeSensing/01_SPI_Optimization/01_README.md) |
| 02 | I2C + LSM6DS3 (6-axis IMU) | ✅ Done — see [Phase2_AttitudeSensing/02_I2C_LSM6DS3](Phase2_AttitudeSensing/02_I2C_LSM6DS3/02_README.md) |
| 03 | Sensor data processing (raw → mg/mdps) | ✅ Done — see [Phase2_AttitudeSensing/03_Sensor_Processing](Phase2_AttitudeSensing/03_Sensor_Processing/03_README.md) |
| 04 | Sensor + OLED integration | ✅ Done — see [Phase2_AttitudeSensing/04_Sensor_OLED](Phase2_AttitudeSensing/04_Sensor_OLED/04_README.md) |
| 05 | Tilt meter + OLED bubble level | ✅ Done — see [Phase2_AttitudeSensing/05_Tilt_Meter](Phase2_AttitudeSensing/05_Tilt_Meter/05_README.md) |
| 06 | TTP223 touch UI (page switching) | ✅ Done — see [Phase2_AttitudeSensing/06_Touch_UI](Phase2_AttitudeSensing/06_Touch_UI/06_README.md) |
| 07 | SPI DMA optimization | ✅ Done — see [Phase2_AttitudeSensing/07_SPI_DMA](Phase2_AttitudeSensing/07_SPI_DMA/07_README.md) |
| 08 | RTOS threads (mbed RTX5 / CMSIS-RTOS2) | ✅ Done — see [Phase2_AttitudeSensing/08_RTOS](Phase2_AttitudeSensing/08_RTOS/08_README.md) |

### ⏳ Phase 3 — Digital Power Control (Planned)

| Module | Topic | Status |
| --- | --- | --- |
| 01 | ADC voltage sampling + OVP protection | ⏳ Planned |
| 02 | TIM + PWM output (100kHz) | ⏳ Planned |
| 03 | PID closed-loop voltage control | ⏳ Planned |
| 04 | PMBus (I2C) — READ_VOUT, STATUS_BYTE | ⏳ Planned |

## 🔬 Key Technical Findings

| Module | Finding | How it was verified |
| --- | --- | --- |
| Day 5 | Button latency of 140–200ms came from mechanical bounce + Mbed OS debounce, not the ISR; a digital loopback responds in **10–50µs** | Logic analyzer |
| Phase 2-01 | All 7,759 SPI bytes reached the OLED correctly; the 16MHz setting actually runs at 11.25MHz, below the SSD1306 t_cycle minimum | Byte-by-byte compare tool (`spi_compare.py`) |
| Phase 2-02 | `WHO_AM_I` read 0x00 because the NACKed last scan probe left the I2C AF flag set; clearing it fixed the next transfer | Before/after captures + mbed/HAL source |
| Phase 2-03 | Accel/gyro conversion validated against gravity: sensitivity error < 0.5%, offsets ≤ 14 mg | Six-orientation test + manual decode of a 12-byte burst |
| Phase 2-04 | The OLED failed only without the logic analyzer (since Day 6): with MISO = NC, mbed uses 1-line SPI and adds a narrow SCLK pulse that shifts every byte by one bit; an unused MISO pin fixed it. One OLED refresh takes **6.97 ms** of a 108 ms loop | Received commands predicted from the bit shift + I²C/SPI timing capture (`timing.py`) |
| Phase 2-05 | Accelerometer-only tilt matched an iPad inclinometer within **1°** on both axes (noise ±0.1°); Roll jitters 2–3° when X is near vertical. The bubble level is drawn in a 64×64 RAM framebuffer and sent as one windowed 512-byte block: **6.33 ms** per OLED refresh, 58 ms loop | Six-orientation test + phyphox comparison + I²C/SPI timing capture (`timing.py`) |
| Phase 2-06 | Touch-to-redraw latency was set by how the loop waited, not by the ISR: with `sleep_for(50ms)` the median was 30.6 ms (max 56.6 ms); waking the main thread with a thread flag cut it to **14 µs**. A touch during the 8 ms frame still waits for the frame to finish (max 6.0 ms) | Touch pin + SPI capture (`touch_latency.py`), cross-checked with an on-chip `Timer` |
| Phase 2-07 | Full-frame (1,024-byte) OLED refresh, three ways: per-byte CS **8.57 ms** of CPU time, one CS window with CPU polling **2.05 ms**, register-level DMA (mbed 6.13 has no SPI DMA on STM32) **28 µs**. DMA also removes the gaps between bytes: 1.44 µs/byte, close to the 1.42 µs wire time at 5.63 MHz. Touch to new page fully sent: 8.4 → 2.1 → 1.6 ms | BUSY pin + I²C/SPI/touch capture (`frame_timing.py`), cross-checked with an on-chip `Timer` |
| Phase 2-08 | Splitting the loop into three RTX5 threads (Display > Sensor > Logger) lets a touch pre-empt the IMU read: touch to new page starting fell from 1.95–3.53 ms to **0.11–0.15 ms**. Stopping the old frame's DMA on a page change removed the remaining wait (up to 1.36 ms → **0.12 ms**). A pre-empted sensor pass takes at most 0.19 ms longer and the 50 ms period holds. Skipping a sample while the page-change frame is still being sent cut the longest Display pass from 1.45 to 0.19 ms | Two marker pins + I²C/SPI/touch capture (`rtos_timing.py`); stopped-frame count matches the on-chip counter |

## 🔗 Detailed Learning Notes

Full experiment logs with waveform screenshots: [Notion Page](https://www.notion.so/Learn-MCU-Schedule-Share-35a47542eba38050b252e5241dd0e5c1)

## ⚙️ Build Environment

- **Toolchain**: mbed-tools CLI + CMake + Ninja + GNU Arm Embedded Toolchain（目前使用 14.2 版）
- **OS**: Mbed OS 6
- **Language**: C / C++
- **Host**: Windows，本地編譯（Keil Studio Cloud 已於 2026/07 關閉服務，改用本地 CLI 工具鏈）
- **Build Script**: [`build-day-from-portfolio.ps1`](./build-day-from-portfolio.ps1) — 自動把指定 Day 的原始碼複製進純 ASCII 路徑的獨立編譯 workspace（Arm GCC 連結器在含中文字路徑下會出錯），編譯完自動偵測並燒錄到板子。需在 **PowerShell** 下執行：
    ```powershell
    powershell -ExecutionPolicy Bypass -File .\build-day-from-portfolio.ps1 -Day Day06_OLED_SPI
    ```