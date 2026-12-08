# 锦鲤池水面：树影与共享波场

水面灵感来自 [Deskworlds 锦鲤场景](https://github.com/chaseleantj/deskworlds/tree/main/scenes/koiscape)：波峰改变反射所读的位置，倒影和高光由同一片水波驱动。本分支是 ESP32-S3 的独立简化实现，不使用其素材或 WebGL 代码。

- 41 × 31 个定点高度节点（间距 8 屏幕像素），30 Hz 更新；干岸节点不传播，原有 SDF 控制岸线渐隐。触摸投喂、鱼在表层的尾流、落叶和雨滴仍使用原来的触发时机。
- 两组低频微风让程序生成的天光／树影略微移动；水波斜率同时偏移倒影采样位置并改变有方向的高光。15 Hz 生成只读合成网格，分带绘制以整数插值混入 RGB565。
- 合成顺序：池底和鱼 → 水面 → 浮饵、荷叶和岸边遮挡层。不增加全屏离屏缓冲，不重采样鱼身，不改 `koi_pond.pak` 或游鱼／投喂规则。

## 验证

本地验证波场边界、传播、衰减和重置：

```sh
c++ -std=c++20 -O2 -Imain/koi tests/koi_water_surface_test.cc -o /tmp/koi-water-test
/tmp/koi-water-test
```

真机建议在相同固件设置下比较原版与本分支：锦鲤全量静置、中央单次投喂、靠岸投喂，以及 BOOT 的落叶／细雨事件。观察同一条波纹是否带动倒影、岸石是否不受影响，并记录串口 `FPS`、`draw`、`dirty` 和 `internal_free`。桌面输出不代表真机帧率或 LCD 色彩。
