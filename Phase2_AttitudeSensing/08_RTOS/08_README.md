# Phase 2-08：RTOS — Sensor／Display／Logger 三個 thread

## 📊 測試總覽

| 項目 | 內容 |
| --- | --- |
| 目的 | 2-07 在忙碌中碰到，要等這一圈做完、再等上一幀的 DMA，新頁最久 3.53 ms 才開始送。這次把主迴圈拆成三個 thread，讓觸控換頁可以插隊；換頁時再比較「等舊幀送完」和「直接中止舊幀」 |
| RTOS | mbed OS 6.13 內建的 Keil RTX5（5.5.2），CMSIS-RTOS2 API |
| 硬體 | 接線與 [Phase 2-07](../07_SPI_DMA/07_README.md) 相同；LA 的 CH1 從 SDA 移到 **PA10（D2）= DISP**，PA8（D7）從 BUSY 改成 **SENSOR** |
| 程式 | 兩頁 UI、USER 歸零、畫布和 DMA 送法都和 2-07 相同；`lsm6ds3` 沒有修改，`oled_ssd1306` 只留 DMA 送法，加上 `oled_flush_abort()` |
| 兩種模式 | `08_main.cpp` 的 `ABORT_OLD_FRAME`：`false` 等舊幀送完；**`true` 中止舊幀（repo 裡的版本）** |
| 資料更新遇到 DMA 還在送 | `SKIP_SAMPLE_WHEN_BUSY`：`false` 等它送完；**`true` 跳過這一筆（repo 裡的版本）** |
| 輸出 | `printf` 走 ST-LINK 虛擬 COM port，115200 baud；換頁時印 `[UI] page 1 (touch 16) latency 174 us, touched while sensor`，每 20 輪印一次 `[T]` 計時 |
| 量測 | Saleae Logic 2，24 MS/s，60 秒；CH0 = SCL，**CH1 = DISP（PA10）**，CH2 = SCLK，CH3 = CS，CH4 = MOSI，CH5 = DC，CH6 = TOUCH（PB5），**CH7 = SENSOR（PA8）** |

### 三個 thread

| Thread | 優先權 | 什麼時候醒來 | 做什麼 |
| --- | --- | --- | --- |
| Display | AboveNormal | 觸控中斷（`TOUCH_FLAG`），或 Sensor 有新資料（`DATA_FLAG`） | 畫整頁，交給 DMA 送 |
| Sensor | Normal | 每 50 ms（`sleep_until`） | 讀 IMU、算角度，資料給 Display 和 Logger |
| Logger | BelowNormal | 收到訊息 | 唯一用 `printf` 的 thread |

- **資料用 `Mail` 傳複本**：Sensor → Display 用 `Mail<View, 4>`，Sensor／Display → Logger 用 `Mail<LogMsg, 16>`，不會讀到寫一半的數值
- **等 DMA 時不占 CPU**：2-07 用迴圈等 `dma_busy`；這次 DMA 完成中斷設 `EventFlags`，等待的 thread 睡著，其他 thread 可以跑
- **SENSOR／DISP 腳位**：thread 處理一輪時 HIGH。被插隊的 thread 腳位仍是 HIGH，Display 睡著等 DMA 時 DISP 也是 HIGH，所以 HIGH 不等於正在用 CPU

### 為什麼用 RTX5，不是 FreeRTOS

mbed OS 的核心就是 RTX5，2-06、2-07 的 `flags_wait_any_for` 已經在用它；SPI、I²C、中斷的 driver 也都建立在 mbed 上，換 FreeRTOS 要連開發環境一起換。用到的功能兩邊都有：

| mbed | FreeRTOS | 它做什麼 | 這次用在哪 |
| --- | --- | --- | --- |
| `Thread` | Task | 一份獨立的工作，有自己的 stack 和優先權；RTOS 每次都讓「準備好、優先權最高」的那個執行 | Display、Sensor、Logger 三個 |
| Thread flags | Task notification | 直接叫醒**指定的某一個** thread，只傳「有事了」，不帶資料 | 觸控中斷 → 叫醒 Display；Sensor 讀完 → 叫醒 Display |
| `Mail` | Queue | 在 thread 之間**傳資料**，傳的是一份複本，收的一方沒資料時可以睡著等 | Sensor 把數值傳給 Display 和 Logger |
| `EventFlags` | Event group | 一組**獨立的旗標**，不屬於任何 thread，誰都可以設、誰都可以等 | DMA 送完的中斷設旗標，等 DMA 的 thread 被叫醒 |
| `sleep_until` | `vTaskDelayUntil` | 睡到**某個時間點**：下次醒來 ＝ 上次 ＋ 週期，週期不會被工作時間拉長 | Sensor 固定每 50 ms 一輪（2-07 是做完再等 50 ms，所以變 52 ms） |

### 怎麼中止舊幀

`oled_flush_abort()` 在換頁時停掉還在送的 DMA：

1. 先關 DMA 中斷，避免停到一半時 ISR 進來；如果剛好已經送完就直接返回
2. 清 `EN`，等它真的變 0；停止時 `TCIF3` 會被設起來，要清掉
3. 和正常結束相同的收尾：等 `TXE = 1`、`BSY = 0`，讀 DR 再讀 SR 清 `OVR`，拉高 CS
4. 下一幀先送視窗指令 `21 00 7F 22 00 07`，從左上角重新寫，所以不會錯位

## 🔍 結果

### 功能

| 測試 | 預期 | 實測 |
| --- | --- | --- |
| 畫面、觸控換頁、USER 歸零 | 同 2-07 | ✅ |
| 掉資料、掉 log、DMA 錯誤 | 0 | ✅ 0 |
| 中止舊幀後的畫面 | 沒有花屏 | ✅ |
| Sensor 週期 | 50 ms | ✅ 中止舊幀 49.998–50.008 ms；等舊幀 49.906–50.100 ms |

### 觸控延遲

用 [`tools/rtos_timing.py`](tools/rtos_timing.py) 分析兩份錄檔，依碰的那一刻分類：

**碰到 → 新頁開始送**

| 碰的時候 | 2-07（C 模式） | 等舊幀（255 下） | 中止舊幀（319 下） |
| --- | --- | --- | --- |
| 閒置 | 36 下：111–163 µs | 228 下：107–163 µs | 300 下：110–161 µs |
| 讀 IMU | 6 下：**1.95–3.53 ms** | 17 下：110–163 µs | 14 下：**112–153 µs** |
| 舊幀的 DMA 還在送 | 沒有分開統計 | 10 下：**126–1363 µs** | 4 下：**119–121 µs** |
| Display 工作中 | — | 0 下 | 1 下：258 µs |

**目的裡的兩段等待：改之前 → 改之後**（上表的粗體）

| 目的裡的等待 | 用什麼解決 | 改之前 | 改之後 |
| --- | --- | --- | --- |
| 等這一圈做完（讀 IMU 時碰到） | 優先權：Display 插隊 | 2-07：1.95–3.53 ms | 112–153 µs（降 94–96%） |
| 等上一幀的 DMA（DMA 還在送時碰到） | 中止舊幀 | 等舊幀：最久 1363 µs | 最久 121 µs（降 91%） |

**碰到 → 新頁整頁送完**

| 碰的時候 | 2-07（C 模式） | 等舊幀 | 中止舊幀 |
| --- | --- | --- | --- |
| 閒置 | 1.59–1.64 ms | 1.59–1.65 ms | 1.59–1.65 ms |
| 讀 IMU | 3.43–5.01 ms | 1.59–1.64 ms | 1.59–1.63 ms |
| 舊幀的 DMA 還在送 | 沒有分開統計 | 1.61–2.84 ms | 1.60–1.61 ms |
| Display 工作中 | — | — | 1.74 ms |

- **延遲的起點和終點**：碰到（TOUCH 拉高）→ 新頁開始送（CS 拉低）；中間是叫醒 Display 約 11 µs，再畫新頁、交給 DMA
- **中止舊幀**：碰到後約 17 µs 就停掉舊幀，接著畫新頁
- **Display 工作中碰到**：要先做完手上那一輪才處理觸控，所以是 258 µs
- **幀數對得上**（中止舊幀）：1521 幀 ＝ Sensor 1202 輪 ＋ 觸控 319 下；中止 5 幀（DMA 還在送 4 下＋Display 工作中 1 下），和 UART 的 `stopped 5` 一致。等舊幀的 1456 幀（1201 ＋ 255）全部完整
- UART 的 latency 量到新頁交給 DMA 為止，所以比 LA（量到開始送）多約 20 µs。程式的標記不包含 DMA，DMA 還在送時碰到會印成 `idle`，要看 LA 才分得出來

### 插隊對 Sensor 的影響

| | 等舊幀 | 中止舊幀 |
| --- | --- | --- |
| 被插隊的輪數 | 17 ÷ 1201 | 14 ÷ 1202 |
| Sensor 一輪：沒被插隊（中位數／最長） | 1.822／1.839 ms | 1.823／1.840 ms |
| Sensor 一輪：被插隊（最長） | 1.996 ms | **2.011 ms** |
| SCL 停頓最長：沒被插隊 | 27 µs | 27 µs |
| SCL 停頓最長：被插隊 | 196 µs | **200 µs** |

- mbed 的 I²C 用中斷傳（`i2c_api.c` 的 `HAL_I2C_Master_Seq_*_IT`），**傳到一半被插隊不會停**
- 剛好在**兩筆傳輸之間**被插隊才會停，因為下一筆要等 Sensor 拿回 CPU 才能開始；最多多約 0.19 ms，接近 Display 一輪的時間

### 新頁還在送時跳過新資料（問題 ③ 的修正）

中止舊幀的錄檔裡，換頁後馬上來新資料時，Display 要睡著等新頁送完，最久 1.45 ms。改成這時先跳過這筆資料（`SKIP_SAMPLE_WHEN_BUSY`），再錄 60 秒，碰了 298 下：

| 項目 | 改之前（中止舊幀） | 改之後（＋跳過） |
| --- | --- | --- |
| Display 一輪，最長 | 1.452 ms | **0.190 ms** |
| 觸控延遲 | 107–258 µs | 107–163 µs |

- 1487 幀 ＝ Sensor 1200 輪 ＋ 觸控 298 下 − 跳過 11 筆，和 UART 的 `skipped 11` 一致；DMA 錯誤 0，沒有花屏
- 代價：這 11 次，數值晚 50 ms 更新
- 觸控沒有變慢：改之前的 258 µs 是 Display 工作中碰到的那 1 下，這次沒遇到

### RAM 與 stack

| 項目 | 2-07 | 2-08 |
| --- | --- | --- |
| Flash | 58,912 B | 65,268 B |
| 靜態 RAM | 15,192 B | 17,648 B |
| thread stack（從 heap 配置） | — | 3 × 4,096 B |

- RAM 合計多約 14.4 KB（11%）；stack 最多用到 768 B（19%）

## 🐛 問題與根因

| # | 現象 | 根因 | 解法 |
| --- | --- | --- | --- |
| ① | 燒錄後系統停住，UART 印出 `Assertion failed: (flags == osFlagsErrorTimeout …`，`ThisThread.cpp+112`，`Current Thread: main` | `main()` 最後用 `flags_wait_any(1u << 31)` 一直睡；thread flag 只能用 bit 0–30，bit 31 回傳錯誤，mbed 的 assert 停住整個系統 | 改成 `sensor_thread.join()` |
| ② | 第一次燒錄 `[T] sensor: busy avg 2001 us` | 設 `DATA_FLAG` 的當下，優先權較高的 Display 立刻執行，SENSOR 腳位還沒拉 LOW，Display 的時間也算了進來 | 先拉 LOW，再設 flag；之後 SENSOR HIGH 時看到 DISP，就一定是觸控插隊 |
| ③ | Display 一輪通常 0.17 ms，但讀 IMU 時碰到之後，有 11 輪特別長，最長 1.452 ms | 新頁還在 DMA 送（約 1.48 ms），Sensor 讀完的新資料就到了，Display 只能睡著等新頁送完；這時再碰到，觸控叫不醒它 | 新頁還在送時，這筆新資料先不畫，數值先存著，50 ms 後的下一筆照常畫（`SKIP_SAMPLE_WHEN_BUSY`）；最長降到 0.190 ms |

## ✅ 結論

- RTOS 沒有讓工作變快，而是讓急的事可以先做：忙碌中碰到的延遲從最久 3.53 ms 降到 0.26 ms
- 優先權解決「等這一圈」：讀 IMU 時碰到，1.95–3.53 ms → 112–153 µs
- 中止舊幀解決「等 DMA」：最久 1363 → 121 µs；換頁時舊畫面已經不用了，所以採用這個模式
- 代價很小：Sensor 那一輪最多多約 0.19 ms，週期仍是 50 ms，沒有掉資料
- 換頁後的長一輪已消除（1.45 → 0.19 ms）

## 📁 檔案結構

```
Phase2_AttitudeSensing/08_RTOS/
├── 08_main.cpp                        # 三個 thread、Mail、ABORT_OLD_FRAME 切換、LA 標記腳位
├── Core/
│   ├── Inc/
│   │   ├── lsm6ds3.h                  # 與 2-07 相同
│   │   └── oled_ssd1306.h             # 畫布 API、flush／wait／abort
│   └── Src/
│       ├── lsm6ds3.cpp                # 與 2-07 相同
│       └── oled_ssd1306.cpp           # DMA 送法、EventFlags 等待、中止舊幀
├── tools/
│   └── rtos_timing.py                 # 從 LA 原始資料算各 thread 時間、插隊影響、觸控延遲
└── captures/
    ├── 20261210_wait2.sal             # 等舊幀，255 下（用 Logic 2 開啟）
    ├── 20261210_abort.sal             # 中止舊幀，319 下
    └── 20261214_skip.sal              # 中止舊幀＋跳過，298 下
```

- 原始資料 CSV 沒有放進 repo；用 Logic 2 開 `.sal` → File → Export Raw Data → CSV 即可重新產生

## 🔬 分析工具 `tools/rtos_timing.py`

讀 Logic 2 匯出的原始資料 CSV（欄位順序 Time, SCL, DISP, SCLK, CS, MOSI, DC, TOUCH, SENSOR），解碼和 2-07 的 `frame_timing.py` 相同。

```powershell
python Phase2_AttitudeSensing/08_RTOS/tools/rtos_timing.py <raw.csv>
```

| 輸出 | 意思 |
| --- | --- |
| frames (complete／cut short) | 送滿 1024 byte 的幀／被中止的幀 |
| sensor pass／i2c／period | SENSOR HIGH 的長度、其中 I²C 的時間、相鄰兩輪的間隔 |
| display pass | DISP HIGH 的長度（包含睡著等 DMA） |
| Sensor passes pre-empted | SENSOR HIGH 時 DISP 上升的輪數；比較被插隊和沒被插隊的長度、最長 SCL 停頓 |
| Frames stopped part-way | 每個被中止的幀：送了幾個 byte、碰到後多久 CS 拉高、多久後開始下一幀 |
| wake／latency／page sent | TOUCH 上升緣 → DISP 上升／新頁第一個 CS 下降／新頁送完 |
| state | 碰的那一刻：`sensor`、`display`、`dma`（DISP 已經 LOW，SPI 還在送）、`idle` |

## 🛠 編譯與燒錄

在專案根目錄 `STM32_F446RE_Learning/` 下用 **PowerShell** 執行 [`build-day-from-portfolio.ps1`](../../build-day-from-portfolio.ps1)，編譯完會自動燒錄到板子：

```powershell
powershell -ExecutionPolicy Bypass -File .\build-day-from-portfolio.ps1 -Day Phase2_AttitudeSensing/08_RTOS
```

- 要重現等舊幀的模式，把 `08_main.cpp` 的 `ABORT_OLD_FRAME` 改成 `false` 再編譯

**讀取執行結果**：用根目錄的 [`serial-monitor.ps1`](../../serial-monitor.ps1)（115200）；按板子 RESET 後第一行是 `[UI] config OK, 3 threads, page change: stop old frame, busy sample: skip`。錄 LA 前要先關掉（見 [2-06](../06_Touch_UI/06_README.md) 問題 ①）。

```powershell
powershell -ExecutionPolicy Bypass -File .\serial-monitor.ps1
```

## 💡 學到的關鍵概念

| 重點 | 做法與結果 |
| --- | --- |
| 優先權給「要快回應」的工作 | Display 工作短（約 0.17 ms）但要快，放最高；`printf` 最慢、最不急，放最低 |
| 設 flag 可能立刻換 thread | 叫醒優先權較高的 thread，下一行程式就不一定馬上執行；量測用的腳位要先處理完 |
| thread 之間傳複本 | 用 `Mail` 傳整筆資料，不用全域變數加鎖 |
| 等待要睡著 | 等 DMA 用 `EventFlags`，不是迴圈；CPU 才真的讓給其他 thread |
| 中止 DMA 也要收尾 | 停 stream 後一樣要等 `BSY = 0`、清 `OVR`、清旗標，下一幀才會正常 |
| 分類要看得到所有狀態 | 程式只知道 thread 在不在忙；DMA 還在送要靠 LA 才看得到 |

## 🔗 與其他 Day / 專案的連結

- **← Phase 2-06**：觸控中斷用 thread flag 叫醒主迴圈，這次改成叫醒 Display thread
- **← Phase 2-07**：畫布和 DMA 送法；忙碌中碰到要等 3.53 ms 的問題在這次解決
- **→ Phase 3-01**：ADC 電壓取樣可以加成新的 thread，電壓頁加進 Display
