# Cyber Fish Tank (小智 ESP32-S3 赛博霓虹像素鱼缸)

基于 **小智 ESP32-S3 开发套件 (`quandong-s3-dev`)** 与 **ESP-IDF v5.5.4** 打造的离线纯净版 **320×240 赛博霓虹像素鱼缸**。

## 硬件规格（对齐知识库 `quandong-s3-dev`）

- **MCU**: ESP32-S3 @ 240 MHz / 16 MB QIO Flash / Octal PSRAM 80 MHz
- **显示屏**: ILI9341 SPI2 (60 MHz + 乒乓 DMA), 横屏 `320×240`, RGB565, 反色开启
  - `SCK=GPIO12`, `MOSI=GPIO11`, `CS=GPIO10`, `DC=GPIO46`, `BL=GPIO45` (PWM)
- **触摸屏**: DFT6336G / FT6336 (`I2C0` `SCL=GPIO15`, `SDA=GPIO16`, `0x38`, `INT=GPIO17`)
- **按键**: `BOOT=GPIO0`
- **烧录与日志**: USB Serial/JTAG (`115200`)

## 功能特性

- **全屏纯净赛博水景**（无 HUD 遮挡）：深海渐变 + 扫描线纹理 + 3 道摆动水下丁达尔光束 + 赛博透视网格 + 底部电路砂床与发光晶簇 + 前/后景 8 株摇曳光纤水草 + 浮游微粒 + 双层气泡系统
- **8 种赛博像素海洋生物 + 随机配色基因 + 稀有度刷新**：
  - `Common`：霓虹灯鱼（2~3 条小群游入）、赛博锦鲤、全息神仙鱼
  - `Uncommon`：脉冲河豚（受惊充气闪烁警戒光）、赛博水母（脉冲收缩上浮/舒展下沉）
  - `Rare`：电光蝠鲼（翼展滑翔）、深海机械灯笼鱼（前端实时高亮探照光晕）
  - `Legendary`：全息量子龙鱼（实时 HSV 彩虹霓虹流光 + 星尘尾迹）
- **自然生态更替**：每隔数秒随机按稀有度权重刷出新鱼（边缘自然游入或赛博全息扫描光束传送入场），停留到期后优雅游出屏幕，缸内始终保持 6~11 条活跃鱼群
- **极简无干扰轻互动**：
  - **轻点屏幕**：触发霓虹水波纹，轻柔惊动附近鱼群（附近河豚会瞬间充气发光）
  - **短按 `BOOT` 键**：立刻以赛博全息光束随机空降一条新鱼（提高稀有鱼出率）
  - **长按 `BOOT` 键 (≥ 0.8s)**：循环切换 3 套赛博鱼缸氛围光主题（`CyberAbyss` 深海青 / `NeonTokyo` 东京夜紫 / `BioMatrix` 幽冥翡翠）

## 目录结构

```text
cyber_fish_tank/
├── CMakeLists.txt
├── partitions.csv          # 16MB 分区表（含 10MB SPIFFS assets 分区）
├── sdkconfig.defaults      # ESP32-S3 / 16MB QIO / Octal PSRAM / USB Serial JTAG
└── main/
    ├── board_config.h      # quandong-s3-dev 引脚与屏幕参数
    ├── bsp/                # ILI9341 DMA 分条刷屏、PWM 背光、FT6336 触摸、BOOT 键
    ├── gfx/                # RGB565 2D 软件画布（渐变、加色光晕、HSV 流光、调色板精灵）
    ├── sim/                # 鱼种基因库、赛博海底造景、随机刷鱼与自然游动 AI 引擎
    ├── app/                # 主渲染循环与轻互动调度
    └── main.cc
```

## 编译与烧录

```bash
source /Users/xianmao/esp/esp-idf-v5.5.4/export.sh
cd "/Users/xianmao/Desktop/项目/esp32 烧录器/cyber_fish_tank"
idf.py build
idf.py -p /dev/cu.usbmodem* flash monitor
```
