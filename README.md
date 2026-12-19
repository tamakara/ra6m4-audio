# ra6m4-audio — 瑞萨 RA6M4 车规座舱全双工音频 DSP 与 UDS CAN 节点

基于 **Renesas RA6M4 (`R7FA6M4AF3CFP`, Arm Cortex-M33 @ 192 MHz, RASC / FSP 6.7.0, FreeRTOS, CMake + ARM GCC)** 构建的车规座舱独立提示音（Chime）发生器与数字音频管理节点。

系统面向“独立于启动慢或异常的 Android/Linux 车机大屏、高可靠播报车载告警音”的真实车规场景，完整闭环了 **全双工 I2S 实时音频 DSP 引擎（防 Pop 爆音 + DDS 合成 + Ducking 闪避 + Biquad EQ + 播音门控 SVC 噪底自适应）**、**500 kbps CAN / `.dbc` 信号矩阵**、**轻量 ISO-TP + UDS 五服务诊断与片内 8 KB Data Flash 持久化**，以及 **Software Standby 低功耗三源唤醒**。

---

## 系统架构

```mermaid
flowchart LR
    PC["PC 仿真与诊断上位机\ncan_sim.py / uds_diag.py"] <-->|"CAN 500 kbps\n(CANable 2.0)"| TJA["TJA1042\nCAN 收发器"]
    TJA <-->|"CAN0 (P102/P103)\nSTB (P105) / Wake (P101)"| MCU["Renesas RA6M4 (Cortex-M33)\nFreeRTOS + FSP 6.7.0"]
    MCU -->|"Data Flash 8 KB"| NVM["EQ / SVC / DTC\n掉电持久化"]
    MCU <-->|"LPM Software Standby"| PWR["三源唤醒\nSW1 / CAN / 32.768kHz RTC"]
    MCU -->|"SSIE0 TX + DTC 双缓冲\nSD_MODE (P104)"| AMP["MAX98357A D类功放\n→ 3W 8Ω 喇叭"]
    MIC["INMP441\n24-bit 数字麦"] -->|"SSIE0 RX + DTC 双缓冲\n同源 BCLK/WS"| MCU
```

### 音频 DSP 实时处理流水线

```text
INMP441 (24-bit RX) ──► 符号扩展 & 去直流 ──► RMS/dBFS ──► 播音门控(防自激) ──► SVC 平滑增益 (+0..+12 dB)
                                                                                       │
DDS + ADSR (转向灯/安全带/雷达/ADAS) ──► 混音 + Ducking(-12dB) ──► 120Hz HPF ──► 3档 Biquad EQ ──► 峰值限幅 ──► 防 Pop 状态机 ──► MAX98357A
```

---

## 目录结构

```text
ra6m4-audio/
├── app/                            # RA6M4 固件工程 (RASC + FSP 6.7.0 + CMake/Ninja)
│   └── src/
│       ├── app_main_thread_entry.c # FreeRTOS 主线程入口
│       ├── bsp/
│       │   ├── bsp_io.{h,c}        # 板载 LED1~3 与 SW1~2 封装
│       │   └── bsp_uart.{h,c}      # SCI9 线程安全中断串口日志 (Mutex + 二值信号量)
│       ├── drivers/
│       │   ├── drv_can.{h,c}       # CAN0 500 kbps 驱动、接收队列与 TJA1042 STB 控制
│       │   ├── drv_nvm.{h,c}       # 8 KB Data Flash (BlankCheck + Magic + CRC32)
│       │   ├── drv_power.{h,c}     # Software Standby 低功耗与三源唤醒 (SW1/CAN/RTC)
│       │   └── drv_audio.{h,c}     # GPT0→AUDIO_CLK + SSIE0 全双工独立双缓冲 DTC + DWT 测时
│       ├── middleware/
│       │   ├── can_matrix.{h,c}    # 纯 C Intel/Motorola 跨字节编解码、Rolling Counter 与超时监测
│       │   ├── isotp.{h,c}         # 轻量 ISO 15765-2 (SF / FF / FC / CF 流控与超时)
│       │   ├── uds_server.{h,c}    # ISO 14229 UDS 五服务 (10/22/2E/27/3E) + 0x14 清 DTC + NRC
│       │   └── audio_dsp.{h,c}     # DDS/ADSR 合成、Ducking、Biquad HPF/EQ、限幅、防 Pop 与 SVC
│       └── app/
│           └── app_main.{h,c}      # 多任务调度、CAN↔DSP 联动、休眠锁止与状态心跳
├── dbc/
│   └── cockpit_audio.dbc           # 标准车规 DBC 信号矩阵 (0x100 / 0x110 / 0x200)
└── tools/
    ├── can_sim.py                  # 基于 python-can + cantools 的双向 DBC 仿真与断包测试脚本
    └── uds_diag.py                 # ISO-TP + UDS 全套 15 项自动化验收与掉电校验脚本
```

---

## 硬件连接总览（`RA-Eco-RA6M4-100PIN-V2.0`）

| 功能 | MCU 引脚 | 外接模块 / 说明 |
|---|---|---|
| 外部主/副晶振 | `X2 = 12.000 MHz` / `X1 = 32.768 kHz` | 主频 `ICLK = 192 MHz`、`PCLKA = 96 MHz`、`PCLKB = 48 MHz` |
| 调试串口 `SCI9` | `P109 (TXD9)` / `P110 (RXD9)` | 板载 `CH340G` Type-C (`115200 8N1`，DEBUG 切 2 线 SWD) |
| 原生 `CAN0` | `P102 (CRX0)` / `P103 (CTX0)` | 接 `TJA1042`（实测 `CRX` 4.9V，经 `1kΩ + 2kΩ` 分压至实测 `3.088V` 保护非 5V 耐压 IO） |
| CAN 待机与唤醒 | `P105 (CAN_STB)` / `P101 (IRQ1)` | `P105` 控制 `TJA1042 STB`；`P101` 并联 `CRX` 分压点实现 Standby 首帧唤醒 |
| 全双工 `SSIE0` | `P112 (BCLK)` / `P113 (WS)` / `P114 (RX)` / `P115 (TX)` | `BCLK/WS` 同源并联驱动 `MAX98357A` 与 `INMP441` (`3.3V`) |
| 功放防 Pop 静音 | `P104 (AMP_SD_MODE)` | 低电平硬件关断静音，配合 24 ms 全零稳偏置 + 16 ms Fade-in/out |
| 音频主时钟回环 | `P415 (GTIOC0A)` ↔ `P708 (AUDIO_CLK)` | `GPT0` 输出 `2.087 MHz` 50% 方波 → `SSIE0` `/2` 得 `16,304 Hz` 全双工采样率 |

---

## 协议摘要

### 1. CAN / DBC 矩阵 (`dbc/cockpit_audio.dbc`)
- **`0x100 BCM_VehicleState`** (PC→MCU, 100 ms)：`VehicleSpeed`（12-bit **Motorola 大端** `7|12@0+`）、`TurnSignal`、`SeatbeltUnbuckled`、`GearPos`、`AliveCounter`
- **`0x110 ADAS_AlertCmd`** (PC→MCU, 50 ms)：`RadarDistance_cm`（12-bit **Intel 小端** `0|12@1+`）、`AdasAlertLevel`、`ChimeMuteReq`、`EqPresetReq`、`AliveCounter`
- **`0x200 AUDIO_NodeStatus`** (MCU→PC, 100 ms)：`ActiveChimeType`、`NodeState`、`BcmTimeoutFlag`、`CurrentGain_dB`、`AmbientNoise_dBFS`、`RxErrorCount`、`AliveCounter`

### 2. UDS 诊断服务 (`RX=0x700` / `TX=0x708`, ISO-TP `SF/FF/FC/CF`)
- **`0x10`**：默认 (`01`) / 扩展 (`03`) 会话控制，`S3 = 5000 ms` 无交互自动回退默认并强制重锁 `0x27`
- **`0x22`**：`0xF195`（23 B 版本号，走 ISO-TP 多帧）、`0x0100`（EQ/SVC 配置）、`0x0101`（唤醒源与实时噪底 dBFS）、`0x0102`（历史 DTC `0xC10087`）
- **`0x27`**：Seed & Key 安全解锁，连续 3 次错钥触发 10 s 惩罚（`NRC 0x35 → 0x36 → 0x37`）
- **`0x2E`**：在线改写 `0x0100`（EQ 预设与 SVC 开关）并立即落盘至 8 KB Data Flash（需扩展会话 + 解锁）
- **`0x3E` / `0x14`**：TesterPresent 保活（支持 `3E 80` 抑制正响应）与清除全部历史 DTC

---

## 真机实测数据汇总

| 模块 | 测试项 | 真机实测结果 |
|---|---|---|
| **时钟与 RTOS** | 12 MHz 外部晶振 PLL 与 FreeRTOS 堆 | `ICLK = 192 MHz`、`PCLKA = 96 MHz`、`PCLKB = 48 MHz`；4 业务任务运行后空闲堆 `23,408 B` |
| **CAN / DBC** | 500 kbps 双向收发、周期抖动与断包超时 | 15 s 实收 **`151` 帧 0 丢帧**，平均周期 **`99.982 ms`**；停发 `0x100` 后 **`454.1 ms`** 置位 `BcmTimeoutFlag=1` 并落盘 DTC，恢复后 **`100.0 ms`** 清零 |
| **ISO-TP / UDS** | 正负响应自动化测试与 Data Flash 掉电保持 | `uds_diag.py` **`15/15 PASS`**（含 26 B 多帧 `0x22 F195`、S3 超时、错钥 3 次惩罚）；彻底拔电重启回读 `EQ/SVC` 完好保留 |
| **低功耗与唤醒** | Software Standby 电流 (`ZT-109`) 与三源唤醒 | 整机电流 **`29.9 mA → 11.8 mA`（降幅 `60.5%`）**（扣除板载 `CH340G ~9 mA` + `CRX` 分压 `1.63 mA` + LDO/LED `~0.5 mA`）；`SW1 (IRQ10)`、`CAN (IRQ1)`、`32.768 kHz RTC` 三源唤醒全部通过且无缝恢复通信 |
| **全双工音频 DSP** | `SSIE0` 独立双缓冲零错流、DWT 耗时与 SVC | 实测 `4,567` 块 **`Err = 0`**，实测采样率 **`16,304.6 Hz`**（偏差 `0.002%`）；DWT 常态 **`35 µs`（CPU `0.4%`）**、满载峰值 **`214 µs`（CPU `2.7%`）**；安静底噪 `-64 dBFS (+0 dB)` → 强噪 `-12~-2 dBFS` 自动补偿 **`+12 dB`**，播音门控 **0 自激** |

---

## 构建与运行

1. **编译固件**（需设置环境变量 `ARM_GCC_TOOLCHAIN_PATH` 与 `RASC_EXE_PATH`）：
   ```powershell
   cmake -S app -B app/build/Debug -G Ninja -DCMAKE_TOOLCHAIN_FILE=app/cmake/gcc.cmake -DCMAKE_BUILD_TYPE=Debug
   cmake --build app/build/Debug
   ```
2. **烧录**（`DAPLink` + `pyOCD`）：
   ```powershell
   py -m pyocd flash -t r7fa6m4af app/build/Debug/app.elf
   ```
3. **PC 端仿真与诊断测试**（`CANable 2.0`，替换 `COM8` 为实际端口）：
   ```powershell
   py -m pip install python-can cantools
   py tools/can_sim.py --interface slcan --channel COM8 --mode normal --duration 15
   py tools/can_sim.py --interface slcan --channel COM8 --mode timeout
   py tools/uds_diag.py --interface slcan --channel COM8 --mode full
   ```
