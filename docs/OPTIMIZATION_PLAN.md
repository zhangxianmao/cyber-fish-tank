# 赛博鱼缸优化实施方案（交给 AI 执行用）

> 基线：分支 `codex/fish-swim-smoothing`，提交 `635c3b3`（APP v0.1.0 鱼群画质与鲨鱼巡游版，CRC32 B7AC1633）。
> 文中的行号都以该提交为准。代码改动后行号会漂移，请以函数名和代码片段为准重新定位。
> 本文档面向执行优化的 AI，每个任务都写明**背景 → 改动点 → 参考实现 → 验收标准**。

---

## 0. 必读：工程背景与硬约束

### 0.1 硬件与工具链
- 板子：小智 ESP32-S3 开发套件 `quandong-s3-dev`，240 MHz 双核，**512 KB 内部 SRAM**，8 MB Octal PSRAM（80 MHz），16 MB Flash。
- 屏幕：ILI9341，SPI2，**40 MHz（硬上限）**，横屏 320×240，RGB565。
- ESP-IDF v5.5.4。编译与烧录：
  ```bash
  source /Users/xianmao/esp/esp-idf-v5.5.4/export.sh
  cd "/Users/xianmao/Desktop/项目/esp32 烧录器/cyber_fish_tank"
  idf.py build
  idf.py -p /dev/cu.usbmodem* flash monitor
  ```
- 素材：`tools/pack_realistic_assets.py` 把 `assets_realistic/raw/*` 打包成 `spiffs_assets/aquarium.pak`（SPIFFS 分区 `assets`，启动时整包加载到 PSRAM）。**改素材后必须重跑打包脚本**，并同时烧录 assets 分区。

### 0.2 不允许做的事
1. **不要把 SPI 提到 40 MHz 以上**。80 MHz 已验证会花屏；ESP32-S3 的 GPSPI 从 80 MHz 整数分频，40 MHz 往上只有 80 MHz 一档。
2. **不要把大缓冲随意放进内部 SRAM**。现在 canvas（150 KB）已经在内部 SRAM，鱼纹理缓存也在 SRAM（约 8 B/像素）。新增常驻内部 SRAM 的内存时，必须在日志里打印 `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)`，并保证剩余 ≥ 40 KB。
3. 不要删除鲸鲨相关代码。它由 `kEnableWhalePair=false` 暂停，保留即可。
4. 不要改分区表和 `sdkconfig.defaults` 里的 PSRAM/Flash 配置，除非任务明确要求。
5. 保持现有交互不变：轻点屏幕产生波纹并惊散鱼；短按 BOOT 召唤鲨鱼或补鱼；长按 BOOT ≥0.8 s 切换海水/淡水缸。

### 0.3 关键文件地图
| 文件 | 职责 |
|---|---|
| `main/app/tank_app.cc` | 主循环 `RunLoop`、FPS 日志、按键与触摸 |
| `main/bsp/board.cc` | LCD 初始化；CPU1 上的 `FlushWorkerTask` 做脏区 diff 和 DMA；`SubmitFrameAsync` |
| `main/bsp/board.h` | `kStripLines = 15`（16 个条带） |
| `main/gfx/canvas.cc/.h` | 软件光栅：`BlitFish`（普通鱼，浮点中心 + 双线性 + 覆盖度）、`BlitSwimWave`（鲨鱼、底栖、虾，整数中心 + 最近邻）、`BlitPlantSway`、`BlitAdditiveWave`（水母）、阴影 |
| `main/sim/realistic_tank.cc/.h` | 全部模拟和渲染：鱼、鲨鱼、底栖生物、气泡、光束、微尘 |
| `tools/pack_realistic_assets.py` | 素材缩放、抠图、锐化、打包 |

### 0.4 当前帧管线（理解瓶颈必看）
```
CPU0: Update() → Render(): CopyFrom(baked_bg_ 在 PSRAM) → 光束/闪光/焦散 → 阴影 → 按 wz 排序绘制 → 微尘/粒子/气泡
      → SubmitFrameAsync(): 等 tx_idle_sem → memcpy canvas(SRAM) → async_tx_buf_(PSRAM) → 给 tx_ready_sem
CPU1: FlushWorkerTask: 每 15 行条带对 async_tx_buf_ 和 prev_tx_buf_ 做 32-bit diff → 得到单个 [min_x,max_x]
      → 拷贝、字节交换到 DMA 乒乓缓冲 → esp_lcd_panel_draw_bitmap
```
**核心结论**：满载时 SPI 整屏发送约 30.7 ms，上限约 32 FPS。光束、水面闪光、沙面焦散每帧都在变化，鱼又遍布全屏，导致每帧几乎整屏都是脏区。**想提升帧率，主要靠缩小每帧的脏区面积。**

### 0.5 通用验收方式
- 每个任务完成后 `idf.py build` 必须零 error，且不新增 warning。
- 上板后看串口里 `TankApp` 每 8 s 打印一次的 FPS 日志（任务 F1 会扩展日志字段），记录**优化前后**的数值，写进提交说明。
- 视觉检查：至少观察 60 s 海水缸 + 鲨鱼一个来回 + 切到淡水缸 30 s。
- 提交规范沿用仓库习惯：中文提交信息 `feat: ...` / `perf: ...` / `fix: ...`，说明里写清 APP 镜像 CRC32 和 SHA-256；素材改了的话，也写素材镜像的 CRC32 和 SHA-256。
- **每个任务单独提交**，方便回退。

---

## 任务总览与执行顺序

| 顺序 | ID | 任务 | 方面 | 优先级 | 依赖 |
|---|---|---|---|---|---|
| 1 | F1 | 帧统计补齐（CPU1 耗时、脏区占比） | 帧率 | P0 | — |
| 2 | F2 | 全屏常驻特效降频（相位量化） | 帧率 | P0 | F1 |
| 3 | S1 | 摆尾改成"水平收放为主" | 形态 | P0 | — |
| 4 | F3 | 固定帧节奏（锁 30/40 FPS） | 帧率 | P1 | F1 |
| 5 | Q1 | 鲨鱼改走 `BlitFish` 高质量路径 | 画质 | P1 | S1 |
| 6 | K1 | 鲨鱼捕猎状态机 | 鲨鱼 | P1 | Q1 |
| 7 | K2 | 鱼群对鲨鱼的反应升级 | 鲨鱼 | P1 | K1 |
| 8 | S2 | 屏内掉头（启用 `turn_side`）+ 放宽纵深 | 形态 | P1 | S1 |
| 9 | F4 | 条带内多段脏区 | 帧率 | P2 | F1 |
| 10 | F5 | 用 GDMA 异步拷贝减少 PSRAM 争用 | 帧率 | P2 | F1 |
| 11 | S3 | 冲刺-滑行推力模型 + 悬停胸鳍 | 形态 | P2 | S1 |
| 12 | S4 | Boids 群游（按品种区分习性） | 形态 | P2 | — |
| 13 | Q2 | 鱼素材 2× 分辨率 + 2 级 mip | 画质 | P2 | — |
| 14 | Q3 | 去网点、加抖动、去色带 | 画质 | P2 | F2 |
| 15 | Q4 | 水下光照（红光衰减、顶部受光）+ 统一雾化 | 画质 | P3 | — |
| 16 | Q5 | 小元素亚像素化（气泡、微尘、碎片） | 画质 | P3 | — |
| 17 | K3 | 鲨鱼细节修正（排序、螃蟹、饥饿值） | 鲨鱼 | P3 | K1 |

---

# 一、帧率

## F1. 帧统计补齐【P0】

**背景**
- `tank_app.cc` `RunLoop`（约 L78-L122）：`render_accum_us += (after_render_us - now_us)` 实际包含 update，日志里的 `draw` 是两项相减得到的。
- CPU1 的耗时和脏区面积完全没有统计，无法判断瓶颈在 CPU0 还是 SPI。

**改动点**
1. `tank_app.cc`：分别累计 `update_us`、`draw_us`（Render 本身）和 `submit_wait_us`（`SubmitFrameAsync` 里等 `tx_idle_sem_` 的时间）。
2. `board.h/.cc`：在 `Board` 里加一个统计结构，由 CPU1 累加、CPU0 读取并清零（读写用 `portMUX` 自旋锁或原子操作）：
   ```cpp
   struct FlushStats {
       uint32_t frames;
       uint64_t diff_us;      // diff 扫描耗时
       uint64_t pack_us;      // 拷贝 + 字节交换耗时
       uint64_t dma_wait_us;  // 等 dma_done_sem_ 的耗时
       uint64_t total_us;     // 每帧从拿到 tx_ready 到给出 tx_idle 的耗时
       uint64_t dirty_px;     // 实际发送的像素数
   };
   FlushStats TakeFlushStats();  // 原子地拷出并清零
   ```
3. FPS 日志改为类似：
   `FPS 29.8 | cpu0 upd=1.2 draw=14.3 wait=15.1 | cpu1 total=33.0 diff=3.1 pack=2.2 dma=27.4 | dirty=93% | Fish:50 ...`

**验收**
- 日志字段齐全，`dirty%` = dirty_px / (frames × 76800)。
- 记录满载基线（海水缸 50 条鱼、鲨鱼不在场；鲨鱼在场）写入提交说明，后续任务都和这个基线对比。

---

## F2. 全屏常驻特效降频（相位量化）【P0】

**背景**
`RealisticTank::Render`（约 L1413-L1459）中三类效果每帧都在变化，占满上半屏：
- 3 道光束：`base_x` 用 `sinf(elapsed*0.42)` 摆动，`breath` 用 `sinf(elapsed*0.75)` 呼吸，覆盖 y=14~142。
- 水面闪光：`sinf(x*0.045 + elapsed*2.4) + cosf(...)`，y≈8~16，横跨全宽。
- 沙面焦散：8 段 `DrawHLine`，y=190~224。

**改动点**
1. 给每类效果单独设置"有效时间"，把相位量化，**相位不变的帧像素完全一致**，CPU1 的 diff 就会跳过这些区域：
   ```cpp
   // 新增常量，放在 realistic_tank.cc 匿名命名空间
   constexpr float kRayUpdateHz     = 6.0f;   // 光束本来就很慢，6 Hz 肉眼看不出台阶
   constexpr float kGlintUpdateHz   = 10.0f;
   constexpr float kCausticUpdateHz = 8.0f;
   inline float Quantize(float t, float hz) { return std::floor(t * hz) / hz; }

   const float t_ray = Quantize(elapsed_sec_, kRayUpdateHz);
   // 光束、闪光、焦散里原来用 elapsed_sec_ 的地方分别换成 t_ray / t_glint / t_caustic
   ```
2. 光束的摆动位置 `base_x` 先四舍五入到整数像素再用，避免亚像素抖动导致每次更新都整片变化。
3. 水面闪光改用 `FastSin` 查表。注意 `FastSin` 目前定义在 `canvas.cc` 的匿名命名空间里，需要挪到 `canvas.h` 作为 `gfx::FastSin` 公开出来。
4. （可选，收益更大）把光束预渲染成"alpha 遮罩"，按 6 Hz 更新到一张小缓冲里，每帧只做叠加。

**验收**
- 鲨鱼不在场、鱼群满载时，`dirty%` 明显下降，FPS 提升（目标是满载从约 30 提升到 ≥36）。
- 视觉上光束仍是平滑缓慢的呼吸，看不出明显的跳帧台阶。如果看得出来，就提高 Hz，宁可少降一点。

---

## F3. 固定帧节奏【P1】

**背景**
主循环不封顶，FPS 会在 30~56 之间跳动，主观上有顿挫感。`dt` 是真实时间，所以运动速度是对的，但节奏不稳。

**改动点**（`tank_app.cc` `RunLoop`）
1. 新增 `constexpr int kTargetFps = 30;`（根据 F1/F2 实测，如果满载能稳定 ≥40 再改成 40）。
2. 每帧提交后，如果离下一个节拍还有时间，就用 `vTaskDelayUntil` 等到下一个节拍。`FREERTOS_HZ=1000`，精度 1 ms 足够：
   ```cpp
   TickType_t last_wake = xTaskGetTickCount();
   const TickType_t period = pdMS_TO_TICKS(1000 / kTargetFps);
   while (true) {
       ... Update / Render / Submit ...
       vTaskDelayUntil(&last_wake, period);  // 超时帧会立即返回，不会累积
   }
   ```
3. `dt` 仍然用真实时间（保留 0.1 s 上限）。不要强行改成固定 dt，否则卡顿帧会让模拟变慢。
4. 如果 `quandong-s3-dev` 引出了 ILI9341 的 TE 引脚（需查原理图，不确定就跳过），可以改成按 TE 中断开始发送一帧，减少撕裂。**没有 TE 就不要做。**

**验收**
- 满载时 FPS 日志稳定在目标值 ±1；鲨鱼进出场时 FPS 不再大幅跳变。

---

## F4. 条带内多段脏区【P2】

**背景**
`board.cc` `FlushWorkerTask`（约 L237-L297）每个 15 行条带只计算一个 `[min_x, max_x]`，左右两侧各有一条小鱼时就会整行发送。

**改动点**
1. 把每条带分成 `kColBlocks = 5` 个 64 px 宽的列块。diff 时记录每个块的脏标记（只需 5 bit），并保留块内的精确 min/max。
2. 合并相邻的脏块，得到若干段 `[x0, x1]`。如果两段之间的干净间隔 < 32 px，也合并成一段（避免命令开销）。
3. 每一段单独执行"拷贝 + 字节交换到 DMA 缓冲 → `draw_bitmap`"。DMA 乒乓缓冲大小为 `320*15*2`，单段肯定装得下；**每段都要轮换一次 `dma_buf_idx_`，并遵守 `dma_done_sem_` 的先取后发规则**（和现有写法一致）。
4. 字节交换要求起止像素为偶数，保持现有的 `min_x &= ~1; max_x |= 1;` 对齐规则。

**验收**
- 鲨鱼不在场、F2 已完成时，`dirty%` 继续下降；屏幕上没有残影、错位或花屏（重点看鱼游过两个列块交界处）。

---

## F5. 用 GDMA 异步拷贝减少 PSRAM 争用【P2】

**背景**
每帧 PSRAM 流量约 600 KB：`CopyFrom(baked_bg_)` 读 150 KB，`SubmitFrameAsync` memcpy 写 150 KB，CPU1 diff 读 2×150 KB，再回写 prev。两个核在抢同一条总线。

**改动点**
1. 用 ESP-IDF 的 `esp_async_memcpy`（`esp_async_memcpy.h`，GDMA 后端，需要 `MALLOC_CAP_DMA` 对齐；**PSRAM 侧要满足 S3 的 64 B 对齐要求**，必要时改用 `heap_caps_aligned_alloc(64, …)` 分配）。
2. `CopyFrom(baked_bg_)` 改成在 `Update()` 之前发起异步拷贝，`Update()` 结束后等待完成，再开始绘制。
3. `SubmitFrameAsync` 的拷贝也改为异步，完成回调里给 `tx_ready_sem_`。
4. （进阶，可选）渲染器直接产出脏区包围盒：每个精灵记录本帧和上一帧的屏幕包围盒，求并集后作为脏区列表交给 CPU1，省掉整帧 diff 和 prev 缓冲。前提是 F2 已经让背景特效变成低频；低频特效那一帧的整块区域也要标脏。**这一步复杂，做之前先评估 F1 数据中 diff_us 的占比。**

**验收**
- F1 日志中 `draw` 和 `diff` 时间下降；画面无撕裂、无错帧。如果出现 cache 一致性问题（画面局部是旧数据），需要在 DMA 前后调用 `esp_cache_msync`。

---

# 二、鱼游动形态

## S1. 摆尾改成"水平收放为主"【P0，真实感提升最明显】

**背景**
- `canvas.cc` `BlitFish` 的列预计算（约 L466-L482）只做了**纵向**偏移：
  `bend = FastSin(wave_phase - toward_tail*4.2) * wave_amp * tail_flex²`，然后 `dy = local_x*screen_pitch + bend`。
- 侧视时纵向摆尾像海豚或鲸（鲸豚类才是上下拍尾）。硬骨鱼和鲨鱼是**左右摆尾**，侧视时的主要视觉特征是：
  1. 尾柄和尾鳍转向镜头或背离镜头时，**水平投影长度周期性缩短**（透视收缩）；
  2. 每个摆尾周期左右各摆一次，所以**收缩频率是摆尾频率的 2 倍**；
  3. 头部有很轻的反向回摆。
- 旧的 `BlitSwimWave` 有 `tail_swish` 水平伸缩（canvas.cc 约 L566-L577），可以参考。

**改动点**（`Canvas::BlitFish` 列循环）
```cpp
// 参数：在 BlitFish 签名中新增 float tail_swish_amp（默认 0.14f），调用处传入
// 每条鱼计算一次：
const float swish = (0.5f - 0.5f * FastSin(wave_phase * 2.0f + 1.5708f)) * tail_swish_amp; // 0..amp，2 倍频
const float head_recoil = FastSin(wave_phase + 3.1416f) * 0.25f * side_weight;              // 像素，反向回摆

for (int x = x0; x < x1; ++x) {
    const float local_x = x - center_x - head_recoil;
    float sx = source_cx + local_x * inv_scale_x;
    float toward_tail = 1.0f - std::clamp(sx * inv_tail_length, 0.0f, 1.0f);
    // 尾段（toward_tail > 0.5）做透视收缩：屏幕上同一列采样到更靠尾部的源像素
    if (toward_tail > 0.5f) {
        const float w = (toward_tail - 0.5f) / 0.5f;
        const float extra = swish * w * w * (sw - 1);   // 源像素偏移量
        sx -= extra;                                    // 素材默认朝右，尾巴在 sx 小的一侧
        toward_tail = 1.0f - std::clamp(sx * inv_tail_length, 0.0f, 1.0f);
    }
    // 纵向弯曲降为辅助，幅度乘 0.3
    const float bend = FastSin(wave_phase - toward_tail * 4.2f) * wave_amp * 0.3f * tail_flex * tail_flex;
    ...
}
```
注意：
- 采样超出 `sx < 0` 时就是透明，尾巴自然变短，不用修改包围盒。
- **朝左**时 `inv_scale_x` 为负，`sx` 的方向是在源图空间计算的，所以上面的写法对两个朝向都成立。必须分别目测朝左和朝右两种情况。
- `turn_side` 交叉混合（`kTurning` 路径）中镜像列的 `sx` 也要做同样的偏移，否则掉头时尾巴会闪。
- 收缩幅度 `tail_swish_amp` 建议 0.10~0.18，和 `tail_drive` 成正比：`tail_swish_amp = 0.15f * f.tail_drive`。

**同步调整**（`realistic_tank.cc` `Render` 里鱼的分支，约 L1589-L1601）
- `tail_amp` 从 `width*0.067` 降到约 `width*0.03`（纵向只保留轻微翘动）。

**验收**
- 近景放大的鱼可以清楚看到尾鳍周期性地"变窄—恢复"，不再像上下拍水。
- 鱼身头部稳定，没有撕裂或断列；朝左、朝右、掉头三种情况都正常。
- F1 日志中 draw 耗时增加 ≤ 5%。

---

## S2. 屏内掉头 + 放宽纵深运动【P1】

**背景**
- 普通鱼只能在完全游出屏幕后掉头（`TurnFishOutsideView`，约 L576-L591），`Update` 又强制 `vx` 保持朝向（约 L1302-L1306、L1320-L1322），`vz` 限制在 ±20。结果 50 条鱼都在左右横穿，看起来像传送带。
- `BlitFish` 已经支持 `turn_side ∈ [-1,1]`，掉头时两个侧面交叉混合（canvas.cc 约 L445-L448、L503-L513），但 `Render` 里只传了 `±1`（约 L1590），**这段能力没有用上**。

**改动点**
1. `Swimmer` 新增字段：
   ```cpp
   float turn_side = 1.0f;     // 渲染用，+1 朝右，-1 朝左，中间值表示掉头过程
   float turn_timer = 0.0f;    // >0 表示正在屏内掉头
   float turn_duration = 0.5f;
   ```
2. 触发条件（满足任意一条，且鱼完整显示在屏内，`panic_timer<=0`）：
   - 悬停心情结束时，有 25% 概率掉头；
   - 前方 40 单位内有同层的其他鱼迎面而来，或者有礁石区域（可以简单按 x 边界判断）；
   - 鲨鱼从正前方接近（见 K2）。
3. 掉头过程（`turn_duration` 取 0.4~0.7 s，大鱼更慢）：
   - `turn_side` 按 smoothstep 从 `+1` 过渡到 `-1`（或反向）。过半时翻转 `facing_right`，`vx` 的符号也同时翻转；
   - 期间 `vx` 先衰减到接近 0 再反向加速，`vz` 叠加一个 ±25 的弧线分量（掉头时先转向纵深再转回来）；
   - `yaw_squash` 跟随 `|turn_side|`：`yaw_squash = 0.35 + 0.65*|turn_side|`。
4. `Render` 里把 `side` 改成传 `f.turn_side`。`screen_pitch` 的符号仍按 `facing_right` 决定。
5. 放宽纵深：可食用鱼的 `des_vz` 上限从 ±20 改为 ±35；`yaw_squash` 改为由航向角决定：`cos_yaw = |vx| / sqrt(vx²+vz²)`，`target = 0.45 + 0.55*cos_yaw`（和非食用鱼一致，约 L1341-L1344）。
6. `TurnFishOutsideView` 保留，作为兜底。

**验收**
- 观察 60 s，能看到若干次自然的屏内掉头：身体先变窄，两侧交叉过渡，然后反向游走，过程中没有单帧镜像跳变。
- 鱼群纵深分布更明显，有鱼斜着游近或游远。

---

## S3. 冲刺-滑行推力模型 + 悬停胸鳍【P2】

**背景**
- `UpdateFishPose`（约 L593-L611）：`tail_drive` 下限 0.32，悬停时尾巴仍按约 1.3 Hz 摆动；摆尾频率 `5.2 + 9*drive` rad/s，所有品种都一样。
- 速度通过 `cur_speed_mult` 心情切换后直接 lerp 到目标值（约 L1240-L1310），没有"摆几下、滑一段"的节奏。

**改动点**
1. 品种参数表（和 `GetSpeciesSpeedRange` 放在一起，可以合并成一个 `SpeciesTraits` 结构）：
   ```cpp
   struct SpeciesTraits {
       float speed_min, speed_max;
       bool hover_prone;
       float beat_hz;        // 巡航摆尾频率：霓虹灯/孔雀 4.5，小丑/倒吊 3.2，神仙/七彩/蝴蝶 1.8，箱鲀 2.2
       float swish_amp;      // S1 中的尾鳍收缩幅度：侧扁鱼小（0.08），纺锤形鱼大（0.16）
       float glide_ratio;    // 滑行时间占比：倒吊/霓虹灯 0.45，神仙 0.2
       uint8_t school;       // 群游倾向 0..2（S4 使用）
   };
   ```
2. 推力模型：每条鱼维护 `beat_phase_state ∈ {kBeat, kGlide}`。
   - kBeat：持续 1~3 个摆尾周期，沿朝向施加推力 `a = thrust`，`tail_drive→1`；
   - kGlide：持续 `glide_ratio` 对应的时长，推力为 0，阻力 `v *= exp(-k*dt)`（k≈1.2），`tail_drive→0.05`（尾巴基本停摆，只保留极小抖动）；
   - 速度低于 0.7×目标速度时强制回到 kBeat。
   - 转向（目标点、群游）仍然通过修改速度方向实现，只是**速度大小**由推力和阻力决定。
3. 悬停（`cur_speed_mult < 0.4`）：`tail_drive` 目标值为 0.05，再加上**胸鳍扇动**：在 `BlitFish` 中给鱼身中前部、腹侧一小块区域（`toward_tail ∈ [0.25,0.45]` 且位于下半身的列）施加 ±0.4 px、5 Hz 的纵向小幅形变。实现方式是增加参数 `float fin_phase, float fin_amp`，只作用于这些列。
4. 摆尾频率：`wave_phase += dt * 2π * beat_hz * (0.4 + 0.6*tail_drive)`；惊逃时 ×1.8。

**验收**
- 能观察到明显的"加速摆尾 → 滑行停摆"交替；悬停的鱼尾巴基本静止，看起来像在用鳍保持姿态。
- 不同品种的节奏有明显差异：霓虹灯快而碎，神仙鱼慢而优雅。

---

## S4. Boids 群游（按品种区分习性）【P2】

**背景**
邻居循环（约 L1271-L1287）：
- 分离力按轴取符号 `rx>0 ? push : -push`，是"方块形"的力，近距离会抖动；
- 对齐只取同种鱼速度的 8%，没有聚合力；
- O(N²) 循环里每次都算 `sqrt`。

另外 L1266-L1267 的上下浮动 `sinf(elapsed*2 + i*1.7)*3.5`，所有鱼频率都一样。

**改动点**
1. 分离：沿归一化方向，强度 ∝ (R−d)/R，R 按两条鱼体型之和取（约 `14*(scale_i+scale_j)` 世界单位）。
2. 群游鱼种（`school=2`：霓虹灯、天竺鲷、蓝倒吊、孔雀）：
   - 对齐：同种鱼、半径 70 内的平均速度方向，权重 0.25；
   - 聚合：同种鱼、半径 90 内的质心方向，权重 0.15；
   - **注意**：可食用鱼的朝向只能通过掉头（S2）改变。如果对齐结果和当前朝向相反，就不要直接反转 vx，可以在合适时机触发掉头。
3. 独游鱼种（`school=0`：神仙、箱鲀、七彩、火焰鹰）：只保留分离力。
4. 性能：先用平方距离剔除（`r2 > R_max²` 就跳过），再对 x 做 8 格分桶，只遍历相邻的桶。
5. 上下浮动频率改为每条鱼随机：在 `Swimmer` 中加 `bob_freq ∈ [1.2, 2.6]`、`bob_phase`。

**验收**
- 霓虹灯、蓝倒吊会形成松散的小群并一起游动；神仙鱼独来独往；近距离不再抖动；F1 中 update 耗时不增加，最好还能下降。

---

# 三、画质

## Q1. 鲨鱼改走 `BlitFish` 高质量路径【P1】

**背景**
- 鲨鱼用 `BlitSwimWave`（`Render` 约 L1610-L1619）：整数中心 `proj.sx/sy`，水平方向**最近邻采样** `col_sx`（canvas.cc 约 L580）。112 px 的图最大放大到约 175 px，以约 3 px/帧的速度移动时，纹理会爬行闪烁，边缘有锯齿。
- `BlitSwimWave` 的摆尾也是纵向的（L583-L593），和 S1 的问题一样。

**改动点**
1. 鲨鱼改用 `canvas.BlitFish(...)`，中心传 `proj.subpixel_x/y`，`turn_side` 传 ±1（K1 增加掉头后再传中间值）。
2. `BlitFish` 里 `kMaxColumns=320`，并且会把 `scale_x` 限制为 `319/(sw+1)`。sw=112 时最大约 2.8 倍，够用。
3. 鲨鱼纹理缓存：在 `CacheFishTextures` 中额外为 `kSharkCruise/kSharkBite` 建立缓存，**放在 PSRAM**（`MALLOC_CAP_SPIRAM`），以免占用 SRAM。也可以不缓存，走 `alpha_blocks=nullptr` 路径，先测一下耗时。
4. 鲨鱼的摆尾使用 S1 的水平收缩（`tail_swish_amp≈0.12`），纵向幅度很小（`wave_amp ≈ 0.8*sc`）。
5. 处理 bite 帧（112×48）和 cruise 帧（112×46）高度不一致的问题：打包时统一成相同高度（`pack_realistic_assets.py` 中把两者的 max_h 都设为 48，并上下补透明边），或者渲染时按帧高度修正中心点。

**验收**
- 鲨鱼移动时边缘平滑、纹理不闪烁；切换 bite 帧时没有 1 px 跳动；单帧绘制耗时可以接受（在 F1 日志里对比鲨鱼在场和不在场的 draw 耗时）。

---

## Q2. 鱼素材 2× 分辨率 + 2 级 mip【P2】

**背景**
- 鱼源图只有 26~40 px 宽（`pack_realistic_assets.py` 约 L332-L352、L419-L422），而投影缩放范围是 0.61~1.66，再乘 `base_scale` 0.88~1.12，**近景放大接近 1.9 倍**，所以发糊；远景缩小到 0.6 倍时又会闪烁。
- 原有的 6 种淡水鱼、6 种海水鱼和鲨鱼都来自 `*_sheet.jpg` 白底抠图，容易出现 JPEG 色块和白边。大白鲨的白腹部和白底阈值（235）冲突。

**改动点**
1. 素材（这一步需要人或图像生成 AI 配合）：给原 12 种鱼和鲨鱼准备**带 alpha 的 PNG 源图**，分辨率不低于目标尺寸的 2 倍，和新增 4 种海水鱼的 `marine_rgba_specs` 处理方式一致。没有新素材时，至少先把 JPG 源图换成更高分辨率的版本。
2. 打包：每种鱼输出两级，L0 为当前 max_w/max_h 的 2 倍（例如小丑鱼 60×36），L1 为 1 倍（当前尺寸）。`AssetId` 可以扩展出 `kFishXxx_L0`，或者在 pak 格式里给每个资源加一个 mip 子表，同时更新 `asset_store.h/.cc`。
3. 渲染选级：`effective_scale = proj.scale * base_scale`。>1.05 用 L0（传 `scale/2`），否则用 L1。为避免切换时跳变，在 0.95~1.15 之间做滞回（每条鱼记住当前使用的级别）。
4. 内存：L1 纹理缓存保留在 SRAM（现状）。L0 纹理缓存放 PSRAM，因为近景鱼数量少，PSRAM 带宽可以承受。如果 SRAM 紧张，可以把缓存格式从 8 B/px（`alpha_blocks` 4B + 展开色 4B）改成 3 B/px（RGB565 + A8 交错），在采样时再展开，代价是采样稍慢。先测再决定。
5. 锐化 `sharpen_fish_details` 只对 L1 使用，L0 不需要。

**验收**
- 近景鱼的鳞片和条纹清晰可见，边缘没有白边；远景鱼不闪烁；SRAM 剩余 ≥ 40 KB；FPS 不下降超过 5%。

---

## Q3. 去网点、加抖动、去色带【P2】

**背景**
- 光束用 `x += 2` 隔列、隔行错位的棋盘格方式绘制（约 L1421-L1434），屏上能看到网点纹理。
- 背景水体渐变和雾化在 RGB565 下有明显色带。

**改动点**
1. 光束改成逐像素绘制。alpha 按比例降低，保持总亮度不变（原来覆盖率约 50%，新的 alpha ≈ 原值 × 0.5）。再叠加 4×4 Bayer 抖动：`a' = a + (bayer[y&3][x&3] - 8) * 0.25`。配合 F2 降频后，逐像素的额外开销只会出现在需要重绘的帧里（实际上每帧都要重新叠加，但额外开销只有约 1 ms，可以接受；如果做了 F2 的预渲染遮罩，开销更小）。
2. 打包脚本中，背景（`resize_rgb_cover` 之后）和硬景素材转 RGB565 前加**有序抖动**：
   ```python
   BAYER4 = np.array([[0,8,2,10],[12,4,14,6],[3,11,1,9],[15,7,13,5]]) / 16.0 - 0.5
   # R/B 量化步长 8，G 步长 4
   rgb[..., 0] += BAYER4_tiled * 8; rgb[..., 1] += BAYER4_tiled * 4; rgb[..., 2] += BAYER4_tiled * 8
   ```
3. 鱼素材不要加抖动（会产生噪点，鱼又是动的）。

**验收**
- 光束区域没有网点；背景渐变没有可见色带。

---

## Q4. 水下光照与统一雾化【P3】

**背景**
- 鲨鱼和底栖生物用 `Project3D` 的 `haze`（depth_t×112，最大 112，约 L218-L219）；鱼用 `fish_haze`（从 z=245 开始，最大 68，约 L1593-L1595）。**同一深度鲨鱼比鱼更灰。**
- 雾化只是和水色做线性混合，没有光照变化。

**改动点**
1. 统一使用一个函数 `uint8_t DepthHaze(float wz)`。所有实体（鱼、鲨鱼、底栖、虾）都用它，曲线以鱼当前的效果为基准。
2. 新增每个实体的"亮度系数"，在 `BlitFish` 中加参数 `uint8_t light`（0~255，128 表示不变），在雾化之前对颜色做乘法：
   - 顶部受光：`light = 128 + (wy - (-56)) / (78 - (-56)) * 40`，越靠近水面越亮；
   - 光束增亮：根据鱼的屏幕 x 和当前 3 道光束中心的距离，最多 +25；
   - 红光吸收：远景鱼的 R 通道额外衰减（`R *= 1 - depth_t*0.35`）。可以在展开色 `expanded` 的 R 分量上直接按比例处理。
3. 鱼的地面阴影跟随光束：鱼在光束内时，阴影 alpha ×1.2。

**验收**
- 远景鱼偏蓝、偏绿，近景鱼颜色鲜艳；靠近水面的鱼更亮；鲨鱼和同深度的鱼雾化一致。

---

## Q5. 小元素亚像素化【P3】

**改动点**
1. 气泡（约 L1666-L1678）：预生成 4 档（r=1,2,3,4）抗锯齿气泡精灵（RGB565+A8，带左上高光），可以在代码里程序生成，不必放进 pak。半径随上升逐渐变大：`r = r0 * (1 + (start_y - y)/start_y * 0.4)`。
2. 微尘（约 L1648-L1656）：从整数 `AddPixel` 改为 2×2 双线性 splat：按 subpixel 的小数部分把 alpha 分到 4 个像素。
3. 咬合碎片（约 L1659-L1663）：同样改成 2×2 splat，再加一点速度方向的拖尾（1 px）。

**验收**
- 气泡圆润、带高光；微尘缓慢移动时不再一格一格跳。

---

# 四、鲨鱼行为

## K1. 鲨鱼捕猎状态机【P1】

**背景**
- `StartSharkRaid`（约 L929-L956）：入场时就确定了深度 wz、高度 wy、恒定速度 ±104，之后一直直线横穿。
- `UpdateShark`（约 L1000-L1061）：嘴扫过的线段 20 单位内有鱼就进入 kBiting，0.14 s 内把鱼吸入嘴里并缩小，然后 kLeaving 匀速离开。摆尾频率固定 8 rad/s，pitch 固定 0。
- 问题在于没有捕猎节奏，咬合靠"碰巧撞上"。

**新状态机**
```
kHidden → kEntering/kCruising → kStalking（锁定目标）→ kLunging（冲刺 + 张嘴）
       → kBiting（咬合 0.12 s）→ kShaking（甩头 0.4 s）→ kSated（饱食慢游）→ 出屏 → kHidden
                              ↘ kMissed（扑空 0.6 s，减速）→ kCruising / 出屏
```
`Shark` 结构新增：`vy, vz, speed, target_speed, pitch, jaw_open (0..1), state_timer, hunger, turn_side`。

**各状态要点**
1. **入场多样化**（`StartSharkRaid`）：
   - 70%：维持现在的侧面入场（近、中、远景概率 30/50/20 保持不变）；
   - 30%：**从远景雾中斜向游近**，起点 wz≈450，`vz=-60~-80`，在 wz≈250~300 时 vz 回到 0，`sprite_scale` **每帧按当前 wz 重新计算**（不能只在入场时算一次）；雾化随深度自然变化。
2. **kCruising**：`speed` 在 60~80 之间缓慢变化。`wy` 叠加 `sin(t*0.5)*12` 的起伏，`wz` 叠加 `sin(t*0.3)*15` 的漂移。`pitch = clamp(-vy/speed*0.3, ±0.12)`，并传给渲染。摆尾频率 `= 0.9 Hz * (speed/70)`。
3. **kStalking**：感知视锥为前方 140 单位、水平 ±35°、纵深 ±40。目标评分：`score = 1/距离 + 落单加成`（周围 40 单位内同类鱼少于 2 条时 +0.5）。锁定后，在 y/z 方向以限定速率转向追踪（`|Δvy| ≤ 40/s`，`|Δvz| ≤ 30/s`），x 方向保持前进。
4. **kLunging**：距离 < 60 时进入。`target_speed=190`，加速度 400/s²，持续 ≤0.5 s；`jaw_open` 在 0.2 s 内从 0 升到 1。渲染时 `jaw_open<0.5` 用 cruise 帧，`≥0.5` 用 bite 帧；如果有条件，加一个中间帧，或者在 0.4~0.6 之间做交叉淡入（两帧各画一次，各用一半 alpha，开销翻倍但只持续很短）。
5. **判定**：嘴部距离 < 22 时进行成功判定，成功率 `p = 0.45 + hunger*0.3`（hunger 取 0~1）。
   - 成功 → kBiting（沿用现有的吸入逻辑），然后 → kShaking：`wave_amp` 瞬间 ×2.5，pitch 做 3 次 ±0.1 抖动，用时 0.4 s，期间触发 `EmitBiteBurst` 和 `TriggerBiteShockwave`；
   - 失败 → kMissed：目标鱼获得一次垂直方向的惊逃（K2）；鲨鱼 `target_speed=50` 减速，0.6 s 后回到 kCruising。每次巡游最多扑空 2 次，之后直接离场。
6. **kSated**：`target_speed=55`，摆尾幅度减小，离场。`hunger -= 0.6`。
7. **饥饿值**：kHidden 期间 `hunger += dt/40`（上限 1）。冷却时间改为 `lerp(30, 5, hunger) ± 3 s`，取代纯随机的 5~30 s。
8. 保留的规则：每趟最多吃 1 条；只吃 `is_edible_fish`；鱼数 ≤15 时自动补鱼；BOOT 短按召唤；海水缸专属。

**验收**
- 一次完整巡游能看到：缓慢巡游 → 盯上一条鱼并调整高度 → 明显加速冲刺并张嘴 → 咬合后甩头 → 慢慢游走。
- 约有一半的攻击会扑空，扑空的鱼会急转逃开。
- 日志打印状态切换，便于调参：`SHARK state=Lunging target=#23 dist=48`。

---

## K2. 鱼群对鲨鱼的反应升级【P1】

**背景**
- 避让逻辑（约 L1187-L1202）按到**鲨鱼中心**的 3D 距离 < 58 判断。但中景鲨鱼的半身长约 `56*sprite_scale*wz/260 ≈ 69` 世界单位，**鱼可能已经和鲨鱼身体重叠了还没反应。**
- 逃逸方向是背离鲨鱼中心，横向分量常常被"保持朝向"的约束吃掉（可食用鱼的 vx 被强制沿 facing 方向）。

**改动点**
1. 威胁区域改为**胶囊体加前方预测**：
   - 身体胶囊：线段从尾部 `shark.wx - dir*L` 到嘴部 `shark.wx + dir*L`，半径 `R_body = 22*world_scale`；
   - 前方预测：把嘴部按当前速度外推 0.6 s 得到预测点，以它为球心、半径 50 的球。
   - 鱼进入"警戒圈"（胶囊半径 + 45）就开始警觉：速度略升，群游鱼聚合权重加大，表现为收紧鱼群。
2. 逃逸方向：以**垂直于鲨鱼前进方向**为主，按鱼相对鲨鱼的位置向上下、纵深散开（`ny`、`nz` 为主，`nx` 为辅）。如果鱼在鲨鱼正前方迎面而来，触发 S2 的屏内掉头，或者直接竖直闪避。
3. 喷泉效应（群游鱼种）：鲨鱼经过后 1~2 s，被惊散的同种鱼在鲨鱼身后重新聚合（提高聚合权重）。
4. 恐慌传播：一条鱼进入 panic 后，半径 50 内的同种鱼在 0.15 s 后也进入轻度 panic（强度 ×0.6），最多传播 2 跳。用一个"传播深度"字段防止无限传播。
5. kMissed 时被扑的目标鱼：`panic_timer=1.5`，竖直方向爆发速度 160。

**验收**
- 鲨鱼游过时，前方鱼群提前向上下散开、身后重新汇合；鲨鱼身体不再和未受惊的鱼重叠穿过。

---

## K3. 鲨鱼细节修正【P3】

1. **咬合时的排序**：猎物被拉到 `shark_.wz`（约 L1025），和鲨鱼深度相同，排序结果不确定，猎物可能画在鲨鱼脸前面。改成猎物 `wz = shark_.wz + 0.5f`，保证画在后面；或者 bite 阶段直接不画猎物，只用鲨鱼 bite 帧 + 粒子表现。
2. **螃蟹躲避条件**：现在的条件 `shark_.wy < -15.0f`（约 L733），而鲨鱼高度范围是 [-16, 44]，几乎不会触发。改为：鲨鱼距离沙面的投影高度小于某个阈值时，或者鲨鱼的地面阴影经过螃蟹时，螃蟹就逃跑。另外增加 15% 概率的"贴底巡游"路线（wy∈[-40,-25]），让螃蟹逃跑能被看到。
3. 鲨鱼的地面阴影随 wz、wy 动态变化（K1 让 wz 变化之后必须同步修改，当前实现里 `sprite_scale` 只在入场时计算一次）。
4. 统一雾化（Q4）后，确认鲨鱼和同深度的鱼雾化一致。

---

## 附录 A：调参常量建议集中管理
新建 `main/sim/tank_tuning.h`，把散落在各处的魔法数字集中起来，方便 AI 和人一起调参：
```cpp
namespace sim::tuning {
// 帧率
inline constexpr int   kTargetFps        = 30;
inline constexpr float kRayUpdateHz      = 6.0f;
inline constexpr float kGlintUpdateHz    = 10.0f;
inline constexpr float kCausticUpdateHz  = 8.0f;
// 鱼
inline constexpr float kTailSwishAmp     = 0.15f;
inline constexpr float kTailBendScale    = 0.30f;
inline constexpr float kTurnMinSec       = 0.4f, kTurnMaxSec = 0.7f;
// 鲨鱼
inline constexpr float kSharkCruiseMin   = 60.0f, kSharkCruiseMax = 80.0f;
inline constexpr float kSharkLungeSpeed  = 190.0f;
inline constexpr float kSharkBaseSuccess = 0.45f;
}
```

## 附录 B：给执行 AI 的工作方式要求
1. 严格按"任务总览"的顺序推进，每完成一个任务：编译 → 让用户烧录验证（或者自己烧录，如果有串口权限）→ 记录 FPS 日志 → 单独提交。
2. 修改 `canvas.cc` 热路径（`BlitFish` 内循环）时，不要在内循环里新增浮点运算、分支或除法；能放到列预计算或每条鱼预计算的就放出去。
3. 每个任务的提交说明里写清：改了什么、F1 日志的前后对比、已知副作用。
4. 遇到效果和性能冲突时，优先保证**满载 ≥ 30 FPS 稳定**，再追求效果。
5. 任务全部完成后更新 `README.md` 的"核心特性"一节。
