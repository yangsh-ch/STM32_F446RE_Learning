# Phase 2-06：Touch UI — TTP223 觸控換頁與反應延遲

## 📊 測試總覽

| 項目 | 內容 |
| --- | --- |
| 目的 | 用 TTP223 觸控按鍵切換 OLED 頁面，把 2-05 的傾斜計和 2-04 的六軸數值放在同一個程式；再用 LA 量出「觸控 → 開始換頁」的延遲，比較兩種迴圈等待方式 |
| 硬體 | OLED、IMU 接線與 [Phase 2-05](../05_Tilt_Meter/05_README.md) 相同；TTP223 的 I/O 接 **PB5（D4）**，VCC 接 3V3、GND 接 GND；背面 A／B 焊盤不焊（直接模式、高電位有效：手碰著時 HIGH） |
| 換頁 | PB5 上升緣中斷：ISR 只記下觸控時間（給程式內部計時用）、把觸控次數加一、設定 thread flag；主迴圈用「次數 ÷ 2 的餘數」決定頁面，換頁時清屏再畫固定文字。長按只有一個上升緣，所以只換一頁 |
| 等待方式 | `WAKE_ON_TOUCH = false`：每圈結束 `sleep_for(50ms)`，觸控要等睡完才處理（改善前）<br>`WAKE_ON_TOUCH = true`：改用 `ThisThread::flags_wait_any_for(TOUCH_FLAG, 50ms)`，觸控會提早結束等待（改善後，repo 裡的版本） |
| 輸出 | `printf` 走 ST-LINK 虛擬 COM port，115200 baud；每圈一行 `P1 Roll … Pitch …  A[mg] …  G[mdps] …`；換頁時多印一行 `[UI] page 2 (touch 3) latency 9 us, touched while waiting`（程式內部計時） |
| 量測 | Saleae Logic 2，24 MS/s；CH0／CH1 = SCL／SDA，CH2 = SCLK，CH3 = CS，CH4 = MOSI，CH5 = DC，CH6 = TOUCH（PB5） |

### OLED 畫面

兩頁的第 0 行都是「標題＋頁碼」，頁碼固定在第 7–9 欄，換頁時位置不變：

```
TILT   1/2  │ (泡泡水平儀)        IMU    2/2
[deg]       │                     ACC[mg]   GYR[dps]
R    -12.3  │                     X    31   X   2.2
P      4.5  │                     Y   -61   Y  -2.6
            │                     Z  1019   Z  -0.3
Ref (USER)  │
R      0.0  │
P      0.0  │
```

- 傾斜頁的右半邊是 64 × 64 的泡泡圖，頁碼只能放在左邊 10 個字裡，所以 2-05 的「TILT [deg]」拆成兩行
- 傾斜頁和 2-05 相同（數字、泡泡、USER 歸零）；IMU 頁的欄位和 2-04 相同

## 🔍 結果

### 功能

| 測試 | 預期 | 實測 |
| --- | --- | --- |
| 開機 | 傾斜頁，左上角 `TILT   1/2` | ✅ |
| 碰一下 | 換到 `IMU    2/2`，再碰回到傾斜頁 | ✅ |
| 長按約 3 秒 | 只換一頁 | ✅ |
| 快速連碰兩下 | 停在原來那一頁 | ✅ |
| USER 歸零 | 傾斜頁的 Ref 更新、R／P 歸零 | ✅ |

### 觸控延遲（LA：PB5 上升緣 → 換頁第一個 byte 的 CS 下降緣）

用 [`tools/touch_latency.py`](tools/touch_latency.py) 分析 [`captures/20261116_touch_latency_sleep.sal`](captures/20261116_touch_latency_sleep.sal)（改善前）和 [`captures/20261114_touch_latency_wake.sal`](captures/20261114_touch_latency_wake.sal)（改善後）：

| | 改善前 `sleep_for`（33 下） | 改善後 觸控喚醒（30 下） |
| --- | --- | --- |
| 中位數 | **30.6 ms** | **14.0 µs** |
| 平均 | 30.0 ms | 0.32 ms |
| 最大 | 56.6 ms | 6.0 ms |
| 碰的時候在等待 | 28 下：3.3–49.0 ms | 27 下：13.9–14.0 µs |
| 碰的時候在忙（讀 IMU、畫面） | 5 下：49.5–56.6 ms | 3 下：1.1–6.0 ms |

- **在等待中碰到**：改善前要等 50 ms 的 sleep 結束，延遲取決於碰在 sleep 的哪個時間點；改善後 thread flag 直接把主執行緒叫醒，27 下都在 13.9–14.0 µs
- **在忙碌中碰到**：改善前是「做完這一圈 + 整段 50 ms sleep」；改善後只要等這一圈做完，最多 6.0 ms，在 2-05 量到的一圈忙碌時間 8.26 ms 以內
- **判斷在等待或在忙**：觸控前 0.1 ms 內 I²C 或 SPI 有動作，就算在忙
- TTP223 輸出保持 HIGH 的時間是 44–221 ms（兩次錄檔共 63 下）
- 這裡量的是 PB5 變高之後的延遲；TTP223 晶片本身的反應時間（datasheet：fast mode 約 60 ms、low power mode 約 220 ms）發生在 PB5 變高之前，LA 看不到

### 程式內部計時（UART）對照

ISR 用 `Timer` 記下觸控時間，換頁開始時再讀一次相減：

| | 改善前（20 下） | 改善後（22 下） |
| --- | --- | --- |
| 碰的時候在等待 | 17 下：2.5–49.2 ms | 18 下：**8–9 µs** |
| 碰的時候在忙 | 3 下：51.6–56.0 ms | 4 下：1.8–7.9 ms |

- 在等待中碰到時，LA 量到 14 µs、程式內部量到 8–9 µs：程式只量得到「ISR 記時間 → 開始換頁」，LA 多了前面的「PB5 變高 → ISR 記時間」和後面的「開始換頁 → 第一個 byte 的 CS 拉低」，兩段合計約 5 µs
- 在忙碌中碰到的範圍，兩種量法一致

## 🐛 問題與根因

| # | 現象 | 根因 | 解法 |
| --- | --- | --- | --- |
| ① | LA 錄到一半跳出 `ReadTimeout`，改成錄 60 秒也一樣 | 錄 LA 的同時，電腦在背景用 COM port 錄 UART；2-04、2-05 錄 LA 時 UART 都是關著的 | 停掉 UART 擷取後，24 MS/s、60 秒正常錄完；LA 和 UART 改成分開錄 |
| ② | 分析工具找到 0 次觸控 | LA 的 CH3–CH6 夾錯線：依波形判斷，CH3 是 MOSI、CH4 是 DC、CH5 是 TOUCH、CH6 一直是 HIGH，CS 沒有錄到 | 照接線圖重夾後重錄；確認每個通道的邊緣數與名稱相符（CS 每 byte 拉低一次、TOUCH 的脈衝數等於觸控次數）再分析 |
## ✅ 結論

- 觸控換頁的延遲主要來自迴圈怎麼等，不是中斷本身：同樣的 ISR，`sleep_for(50ms)` 時中位數 30.6 ms、最大 56.6 ms，改成 thread flag 喚醒後中位數 14.0 µs
- 改善後還剩「碰在忙碌中」的情況，最多等一圈的忙碌時間（實測 6.0 ms）；要再縮短，就要讓畫面更新不擋住主迴圈（之後的 SPI DMA、FreeRTOS）
- 用觸控次數決定頁面，兩次檢查之間碰了幾下都不會漏算

## 📁 檔案結構

```
Phase2_AttitudeSensing/06_Touch_UI/
├── 06_main.cpp                        # 兩頁 UI、觸控中斷、WAKE_ON_TOUCH 切換、程式內部計時
├── Core/                              # 與 2-05 相同，沒有修改
│   ├── Inc/
│   │   ├── lsm6ds3.h
│   │   └── oled_ssd1306.h
│   └── Src/
│       ├── lsm6ds3.cpp
│       └── oled_ssd1306.cpp
├── tools/
│   └── touch_latency.py               # 從 LA 原始資料算每一下觸控的延遲
└── captures/
    ├── 20261114_touch_latency_wake.sal   # 改善後，30 下（用 Logic 2 開啟）
    └── 20261116_touch_latency_sleep.sal  # 改善前，33 下
```

- 原始資料 CSV 沒有放進 repo；用 Logic 2 開 `.sal` → File → Export Raw Data → CSV 即可重新產生

## 🔬 延遲分析工具 `tools/touch_latency.py`

讀 Logic 2 匯出的原始資料 CSV（欄位順序 Time, SCL, SDA, SCLK, CS, MOSI, DC, TOUCH），在 SCLK 上升緣取 MOSI 解出每個 SPI byte，找出換頁開頭的清屏指令 `21 00 7F 22 00 07`，算出每一下觸控的延遲、觸控前閒置多久、觸控保持多久。

```powershell
python Phase2_AttitudeSensing/06_Touch_UI/tools/touch_latency.py <raw.csv>
```

- 每次換頁會找到 2 組這串指令：清屏一組、畫標題第一個字一組；延遲用觸控後的第一組

## 🛠 編譯與燒錄

在專案根目錄 `STM32_F446RE_Learning/` 下用 **PowerShell** 執行 [`build-day-from-portfolio.ps1`](../../build-day-from-portfolio.ps1)，編譯完會自動燒錄到板子：

```powershell
powershell -ExecutionPolicy Bypass -File .\build-day-from-portfolio.ps1 -Day Phase2_AttitudeSensing/06_Touch_UI
```

- 要重現改善前的量測，把 `06_main.cpp` 的 `WAKE_ON_TOUCH` 改成 `false` 再編譯

**讀取執行結果**：用根目錄的 [`serial-monitor.ps1`](../../serial-monitor.ps1)（115200）；按板子 RESET 後第一行是 `[UI] config OK, wake on touch ON`。錄 LA 前要先關掉（見問題 ①）。

```powershell
powershell -ExecutionPolicy Bypass -File .\serial-monitor.ps1
```

## 💡 學到的關鍵概念

| 重點 | 做法與結果 |
| --- | --- |
| 反應時間看迴圈結構 | ISR 很快，但只設旗標的話，事件要等主迴圈下一次檢查；sleep 多久，最差就多慢 |
| 用 thread flag 叫醒 | `osThreadFlagsSet()` 可以在 ISR 裡呼叫；主迴圈用 `flags_wait_any_for()` 取代 `sleep_for()`，平常照樣每 50 ms 更新，有觸控就提早醒 |
| 用次數決定狀態 | 頁面 = 觸控次數 ÷ 頁數的餘數，ISR 不用碰頁面變數，也不會漏掉兩次檢查之間的觸控 |
| 內部計時 + 外部量測 | 程式用 `Timer` 計時不用接 LA；LA 量的範圍更完整，兩者的差就是軟體量不到的部分 |
| 先確認通道再分析 | 用每個通道的邊緣數、HIGH 的比例判斷實際夾到哪條線；這次靠這個發現 CH3–CH6 夾錯 |
| 量測範圍的邊界 | TTP223 的感應時間在 PB5 變高之前，LA 看不到；寫延遲時要講清楚是從哪裡量到哪裡 |

## 🔗 與其他 Day / 專案的連結

- **← Day 5**：同樣用 `InterruptIn`，這次是外部模組的數位輸出，沒有機械彈跳
- **← Phase 2-04、2-05**：兩頁的內容與 OLED driver；「在忙碌中碰到」的上限對照 2-05 量到的 8.26 ms 忙碌時間
- **→ Phase 2-07、2-08**：剩下的延遲來自畫面更新擋住主迴圈，之後用 SPI DMA、FreeRTOS 多工處理
