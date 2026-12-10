# Phase 2-07：SPI DMA — OLED 整頁更新的三種送法

## 📊 測試總覽

| 項目 | 內容 |
| --- | --- |
| 目的 | 2-06 的 OLED 更新會擋住主迴圈（每個 byte 一次 CS ＋ 兩次 `wait_us(1)`）。這次把畫面改成先畫進 RAM 畫布、再整頁送出，比較三種送法，分開看「批次傳送」和「DMA」各自省下多少 |
| 硬體 | 接線與 [Phase 2-06](../06_Touch_UI/06_README.md) 相同；新增 **PA8（D7）= BUSY**，只接 LA |
| 程式 | 從 2-06 複製：兩頁 UI、觸控喚醒（`flags_wait_any_for`）、USER 歸零都相同；改成每幀把整頁畫進 128 × 64 的畫布（1024 byte），再用 `oled_flush()` 送出。換頁時用上一筆數值立刻重畫，不等新的 IMU 資料 |
| 三種送法 | `07_main.cpp` 的 `FLUSH_MODE` 切換：<br>**A** `OLED_FLUSH_PER_BYTE`：每個 byte 一次 CS，加 `wait_us(1)`，和 2-06 的 driver 相同（基準）<br>**B** `OLED_FLUSH_BLOCK`：一次 CS，CPU 用 `spi.write(buf, len, NULL, 0)` 送完整頁才往下<br>**C** `OLED_FLUSH_DMA`：一次 CS，DMA2 在背景送，CPU 立刻回到迴圈；DMA 送完的中斷裡拉高 CS（repo 裡的版本） |
| BUSY | PA8：CPU 處理這一圈時 HIGH，開始等下一圈時 LOW。C 模式可以看到 BUSY 已經 LOW、SPI 還在送 |
| 輸出 | `printf` 走 ST-LINK 虛擬 COM port，115200 baud；每圈一行 `P1 Roll … Pitch …`（同 2-06）；每 20 幀多印一行 `[T] C block DMA: flush avg 28 max 31 us, busy avg 2174 max 2177 us, DMA errors 0`（程式內部計時） |
| 量測 | Saleae Logic 2，24 MS/s；CH0／CH1 = SCL／SDA，CH2 = SCLK，CH3 = CS，CH4 = MOSI，CH5 = DC，CH6 = TOUCH（PB5），**CH7 = BUSY（PA8）** |

### 為什麼要自己設 DMA

mbed OS 6.13 的 STM32 SPI 沒有用 DMA：

- `mbed-os/targets/TARGET_STM/stm_spi_api.c` 的非同步傳輸（`SPI::transfer()`）用 `HAL_SPI_Transmit_IT`，每個 byte 進一次中斷；原始碼註解寫 DMA support for SPI is currently not supported、DMA usage is currently ignored
- 整塊的 `spi.write(buf, len, NULL, 0)` 在 2-line 模式下是迴圈呼叫 `spi_master_write()`：每個 byte 寫入 DR、等 RXNE、讀回來，才送下一個（這就是 B 模式）

所以 C 模式直接設 DMA2 的暫存器：

| 項目 | 設定 |
| --- | --- |
| 請求來源 | SPI1_TX ＝ DMA2 Stream 3、Channel 3（ST STM32CubeF4 的 SPI1 DMA 範例用同一組；實機 C 模式錄檔的 1220 幀都完整送出 1024 byte） |
| 方向／寬度 | 記憶體 → 周邊，記憶體位址遞增，8-bit，direct mode |
| 開始 | 先送 6 個視窗指令（mbed `spi.write`），DC 拉高、CS 拉低，啟動 stream，再設 `SPI1->CR2.TXDMAEN` |
| 結束（中斷） | 傳輸完成只代表最後一個 byte 寫進 DR；等 `TXE = 1`、`BSY = 0` 才拉高 CS。RX 沒有讀，`OVR` 會被設起來，讀 DR 再讀 SR 清掉，之後 mbed 的 `spi.write()` 才不會讀到舊資料 |
| 畫布 | 送之前把畫布複製到另一塊 1024 byte 的 DMA buffer：DMA 還在送時被觸控叫醒、開始畫下一幀，也不會改到正在送的資料 |

## 🔍 結果

### 功能

| 測試 | 預期 | 實測 |
| --- | --- | --- |
| A／B／C 三種模式 | 畫面和 2-06 相同 | ✅ |
| 觸控換頁、USER 歸零 | 同 2-06 | ✅ |
| DMA 錯誤 | `[T]` 行的 `DMA errors` 一直是 0 | ✅ |

### 每幀時間（一般的一圈）

用 [`tools/frame_timing.py`](tools/frame_timing.py) 分析三份錄檔（各約 60 秒）：

| | A 逐 byte | B 整塊 polling | C 整塊 DMA |
| --- | --- | --- | --- |
| SPI 送一整頁（6 指令 ＋ 1024 資料） | 8.566 ms | 2.048 ms | **1.478 ms** |
| 每 byte | 8.32 µs | 1.99 µs | **1.44 µs** |
| CPU 被送畫面占住（UART） | 8568 µs | 2053 µs | **28 µs** |
| 一圈忙碌（BUSY HIGH） | 10.72 ms | 4.20 ms | **2.18 ms** |
| 其中 I²C | 1.792 ms | 1.792 ms | 1.792 ms |
| 迴圈週期（中位數） | 60.0 ms | 54.0 ms | 52.0 ms |
| BUSY 變 LOW 之後 SPI 還在送 | — | — | **1.45 ms** |

- **批次（A → B）**：CPU 時間 8.57 → 2.05 ms，省 76%。A 每個 byte 的 8.32 µs 裡，SPI 本身只占 1.4 µs，其餘是拉 CS 和兩次 `wait_us(1)`；2-05 量到的 8.35 µs／byte（758 byte）也是同一個原因
- **DMA（B → C）**：CPU 時間 2.05 ms → 28 µs（剩下送 6 個指令、複製畫布、設定 DMA）。SPI 本身也從 2.05 縮到 1.48 ms，因為 byte 之間的空檔不見了（LA 逐 byte 量相鄰兩個 byte 開頭的間隔）：
  - B：每個 byte 都要等 RXNE、讀回來才送下一個。一般間隔 1.875 µs ＝ 8 個 clock 約 1.42 µs ＋ 空 0.45 µs；偶爾有約 6.1 µs 的長間隔（約 2%），把平均拉到 1.99 µs，長間隔的原因這份資料看不出來
  - C：間隔 1.417 µs，就是 8 bit 在 5.63 MHz 下的 1.42 µs，byte 之間沒有空檔
  - 同一幀前面 6 個視窗指令仍是 CPU 送的，間隔 1.875 µs，跟 B 一樣
- **C 模式 CPU 和 SPI 同時做事**：BUSY 變 LOW 之後 SPI 還送了 1.45 ms
- 三種模式「忙碌 − I²C − 送畫面」都剩約 0.36 ms（算角度、畫畫布、`printf`）
- UART 計時和 LA 一致，例如 A 的送畫面 8568 vs 8566 µs、忙碌 10717 vs 10722 µs

### 觸控延遲

| | A | B | C |
| --- | --- | --- | --- |
| 碰的時候在等待 → 新頁第一個 byte | 30 下：112–151 µs | 33 下：111–161 µs | 36 下：111–163 µs |
| 碰的時候在等待 → **新頁整頁送完** | **8.36–8.40 ms** | **2.06–2.20 ms** | **1.59–1.64 ms** |
| 碰的時候在忙 → 新頁第一個 byte | 6 下：0.53–8.62 ms | 2 下：1.05–2.12 ms | 6 下：1.95–3.53 ms |
| 碰的時候在忙 → 新頁整頁送完 | 8.78–16.87 ms | 3.10–4.17 ms | 3.43–5.01 ms |

- **等待或在忙**：用碰的那一瞬間 BUSY 的電位判斷（2-06 是看觸控前 0.1 ms 內 I²C、SPI 有沒有動作）。每一下都有偵測到、也都有換頁；分類只是看碰的時候 CPU 在做什麼
- **在忙碌中碰到的次數**：A 忙碌約占 18%（10.7 ÷ 60），36 下有 6 下；B 約 8%，35 下有 2 下，兩者都和比例相符。C 約 4%，照比例 42 下約 1.8 下，實際 6 下；這 6 下碰的時候 BUSY 是 HIGH、I²C 正在動，延遲也符合下一點的拆解，所以確實是在忙碌中碰到，比比例多的原因這份資料看不出來
- **C 在忙碌中碰到，要多等上一幀的 DMA**：這一圈做完後 1.7 µs 就開始下一圈（觸控 flag 已設，等待立刻返回），但 `oled_flush()` 要等上一幀的 DMA 送完才能用 SPI，所以新的一圈從 BUSY 變 HIGH 到第一個 CS 下降緣，6 下都是 1447–1452 µs（畫新頁的約 150 µs 在這段裡做完）。延遲 ≈ 碰到之後這一圈剩下的時間 ＋ 1.45 ms，例如第 14 下 1944 ＋ 1.7 ＋ 1452 ≈ 3398 µs，實測 3397.8 µs
- **第一個 byte 比 2-06 晚約 100 µs**：2-06 換頁時第一個動作就是清屏指令（14 µs）；2-07 要先把整頁畫進畫布才開始送。換到 IMU 頁約 112 µs、換到傾斜頁約 150 µs（多畫泡泡圖）。所以這次用「新頁整頁送完」比較
- **換頁那一圈最長 10.8 ms（C）**：換頁那一圈的 I²C 最長 8.82 ms（一般的一圈固定 1.792 ms）。被觸控提早叫醒時，IMU 的下一筆資料（104 Hz）還沒好，程式一直讀 STATUS 等它。A 模式換頁時光送畫面就要 8.4 ms，I²C 最長 1.798 ms

## 🐛 問題與根因

| # | 現象 | 根因 | 解法 |
| --- | --- | --- | --- |
| ① | 編譯錯誤：`'void dma_init()' was declared 'extern' and later 'static'` | mbed 的 `hal/include/hal/dma_api.h` 已經宣告了 `void dma_init(void)`，driver 裡同名的 `static` 函式衝突 | 改名為 `spi1_tx_dma_init()`、`spi1_tx_dma_start()` |

## ✅ 結論

- OLED 更新慢主要不是 SPI 慢，而是每個 byte 的固定成本：改成一次 CS 送整頁，CPU 時間就從 8.57 ms 降到 2.05 ms
- DMA 再把剩下的 2.05 ms 降到 28 µs，SPI 也因為 byte 之間沒有空隙，從 2.05 縮到 1.48 ms；一圈的忙碌時間剩 2.18 ms，其中 1.79 ms 是 I²C
- 觸控換頁到整頁送完：A 約 8.4 ms、B 約 2.1 ms、C 約 1.6 ms（碰的時候在等待）
- C 在忙碌中碰到時，要等這一圈做完，再等上一幀的 DMA 送完（1.45 ms），最多 3.53 ms；換頁時舊畫面已經不用了，要再縮短可以直接停掉還在送的 DMA
- 用畫布要先畫完才送，第一個 byte 會晚約 100 µs；比較延遲時要講清楚量到哪裡

## 📁 檔案結構

```
Phase2_AttitudeSensing/07_SPI_DMA/
├── 07_main.cpp                        # 兩頁 UI、FLUSH_MODE 切換、BUSY、程式內部計時
├── Core/
│   ├── Inc/
│   │   ├── lsm6ds3.h                  # 與 2-06 相同
│   │   └── oled_ssd1306.h             # 畫布 API、三種 flush
│   └── Src/
│       ├── lsm6ds3.cpp                # 與 2-06 相同
│       └── oled_ssd1306.cpp           # 畫布、DMA2 Stream 3 設定與中斷
├── tools/
│   └── frame_timing.py                # 從 LA 原始資料算每幀時間、忙碌時間、觸控延遲
└── captures/
    ├── 20261125_dma.sal               # C，42 下（用 Logic 2 開啟）
    ├── 20261125_block.sal             # B，35 下
    └── 20261125_per_byte.sal          # A，36 下
```

- 原始資料 CSV 沒有放進 repo；用 Logic 2 開 `.sal` → File → Export Raw Data → CSV 即可重新產生

## 🔬 分析工具 `tools/frame_timing.py`

讀 Logic 2 匯出的原始資料 CSV（欄位順序 Time, SCL, SDA, SCLK, CS, MOSI, DC, TOUCH, BUSY），在 SCLK 上升緣取 MOSI、每 8 bit 解成一個 byte（所以一個 CS 視窗裡有很多 byte 也能解），找出 `21 00 7F 22 00 07` ＋ 1024 個資料 byte 當作一幀，從標題第一個字（T 或 I）判斷是哪一頁。

```powershell
python Phase2_AttitudeSensing/07_SPI_DMA/tools/frame_timing.py <raw.csv>
```

| 輸出 | 意思 |
| --- | --- |
| SPI per frame／per byte | 0x21 那個 byte 的 CS 下降緣 → 最後一個資料 byte 的 CS 上升緣 |
| busy | BUSY HIGH 的長度；分成一般的一圈（1 幀）和換頁那一圈（2 幀） |
| i2c | 這一圈第一個到最後一個 SCL 邊緣（包含等 IMU 資料的讀取） |
| SPI end - BUSY fall | BUSY 變 LOW 之後 SPI 還送了多久 |
| data start -> BUSY fall | 最後一幀的資料 CS 下降緣 → BUSY 變 LOW |
| byte gap (data／6 commands) | 相鄰兩個 byte 第一個 SCLK 上升緣的間隔（中位數、離中位數 0.1 µs 內的比例、超過 2 倍中位數的比例、平均） |
| 1-byte window | 一個 CS 只送一個 byte 時（A）：CS 下降緣 → 第一個 clock、最後一個 clock → CS 上升緣、CS 拉高的時間 |
| latency／page sent | TOUCH 上升緣 → 換頁後第一幀的開始／結束 |
| waiting: TOUCH -> BUSY rise | 在等待中碰到：TOUCH 上升緣 → 主迴圈醒來（BUSY 變 HIGH） |
| busy: BUSY LOW between passes／next BUSY rise -> CS | 在忙碌中碰到：這一圈結束到下一圈開始 BUSY LOW 多久；下一圈 BUSY 變 HIGH → 第一個 CS 下降緣 |

## 🛠 編譯與燒錄

在專案根目錄 `STM32_F446RE_Learning/` 下用 **PowerShell** 執行 [`build-day-from-portfolio.ps1`](../../build-day-from-portfolio.ps1)，編譯完會自動燒錄到板子：

```powershell
powershell -ExecutionPolicy Bypass -File .\build-day-from-portfolio.ps1 -Day Phase2_AttitudeSensing/07_SPI_DMA
```

- 要重現 A、B，把 `07_main.cpp` 的 `FLUSH_MODE` 改成 `OLED_FLUSH_PER_BYTE` 或 `OLED_FLUSH_BLOCK` 再編譯

**讀取執行結果**：用根目錄的 [`serial-monitor.ps1`](../../serial-monitor.ps1)（115200）；按板子 RESET 後第一行是 `[UI] config OK, flush mode C block DMA`。錄 LA 前要先關掉（見 [2-06](../06_Touch_UI/06_README.md) 問題 ①）。

```powershell
powershell -ExecutionPolicy Bypass -File .\serial-monitor.ps1
```

## 💡 學到的關鍵概念

| 重點 | 做法與結果 |
| --- | --- |
| 先找固定成本 | 每 byte 8.32 µs 裡 SPI 只占 1.4 µs；先批次（一次 CS）就省下 76% |
| 分開量批次和 DMA | 多一個 B 模式，才分得出改善來自哪裡 |
| 函式庫不一定做了 | mbed 的非同步 SPI 名字像 DMA，原始碼裡其實是中斷；要看原始碼確認 |
| DMA 完成 ≠ 傳完 | 傳輸完成中斷時最後一個 byte 還在 SPI 裡；等 `TXE`、`BSY` 再拉 CS |
| 只送不收會溢位 | 2-line 模式 RX 一直收，DMA 只送不讀，結束後要清 `OVR` |
| 用 BUSY 腳位看 CPU | LA 直接看到 CPU 已經在等、SPI 還在送；也用它判斷碰的時候在不在忙 |
| 延遲要講清楚量到哪 | 畫布讓第一個 byte 變晚，但整頁送完變快；只看第一個 byte 會得到相反的結論 |

## 🔗 與其他 Day / 專案的連結

- **← Phase 2-01**：SPI 8 MHz 設定（實際 5.63 MHz）、2-line 模式（MISO 要指定腳位）
- **← Phase 2-05**：每 byte 8.35 µs 的 OLED 更新時間，原因在這次確認
- **← Phase 2-06**：觸控換頁與延遲量法；這次多了 BUSY 腳位
- **→ Phase 2-08**：剩下的忙碌時間主要是 I²C（1.79 ms）和等 IMU 資料，在 2-08 用 RTOS 分成不同的 thread
