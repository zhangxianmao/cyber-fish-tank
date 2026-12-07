# 普通鱼转身贴图

## 其余 15 种鱼

海水缸与淡水缸的普通鱼均支持同一套转向系统。每鱼生成朝向和背离镜头各 7 个姿态（18° 到 90°），每个姿态有普通、高清两级。蓝吊、七彩神仙等直接使用各自原有侧身纹理与透明轮廓，从按鱼种调节的近似体积离线投影，不套用小丑鱼图，也不需要运行时 3D 光栅。各鱼种单独标注背鳍根部，顶鳍从躯干过渡到薄片，正视不会跟躯干一样厚。见[分鱼种预览表](species_contact_sheet.png)。

生成结果为 APP 中只读的 `main/fish_turn_atlas.bin`（约 2.1 MiB）及 C++ 索引，不改 SPIFFS。鱼太小时仍走轻量过渡。鲨鱼、鲸鲨和水母不属于这批素材。

```sh
python tools/generate_fish_turn_atlas.py
python tools/generate_fish_turn_atlas.py --check
```

## 小丑鱼

每个姿态提供 30 × 18 与 60 × 36（`@2x`）两级透明 RGBA 贴图，从同一高分辨率渲染分别采样，共用机位尺度和鱼身中心。近景切换条件与侧身图一致。正向序列
`Front18` 到 `HeadOn` 为头部朝镜头，反向序列 `Rear18` 到 `TailOn`
为背离镜头；两套均以朝右的侧游姿态为起点。反向游动时镜像整套画面，
不将前视和后视画面互相替代。看整体轮廓可打开
[接触表](contact_sheet.png)。

精灵由同一轻量体积模型离线渲染，颜色参考仓库原有小丑鱼侧面素材。
固件内嵌 RGB565 和 8 位透明度；14 个姿态的两级贴图合计约 110.7 KiB 原始像素数据，
不改 `aquarium.pak`。正常巡航继续用原有侧面精灵。

重新生成（Python 3、NumPy、Pillow）：

```sh
python tools/generate_clownfish_turn.py
python tools/generate_clownfish_turn.py --check
```

## 小丑鱼近景胸鳍

近景胸鳍使用独立透明贴图，围绕固定的鳍根摆动。侧面保留既有轮廓，只在胸鳍位置补回躯干纹理；转向用去掉静态胸鳍的 2× 身体图，再画胸鳍层。远景和其他鱼种不增加绘制层。生成时读取现有 SPIFFS 素材，但不修改它：

```sh
python tools/generate_clownfish_pectoral.py
python tools/generate_clownfish_pectoral.py --check
```

## 其他鱼种的近景胸鳍

另外 15 种普通鱼各有独立的鳍根、鳍形、颜色和节奏，见[素材表](pectoral_species_sheet.png)。原侧身与低清转向图仍用于远景。高清侧身还原胸鳍下的局部体色，高清转身沿用该纹理，胸鳍由轻量变换绘制。近景侧身复用原有纹理缓存槽，不另存一套缓存；鲨鱼、鲸鲨和非鱼类保持原样。

```sh
python tools/generate_fish_pectoral_rigs.py
python tools/generate_fish_turn_atlas.py
```
