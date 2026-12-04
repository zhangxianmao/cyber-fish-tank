#pragma once

#include "gfx/canvas.h"
#include "sim/realistic_tank.h"

namespace app {

// 仿真写实水族箱主应用（全屏 320x240 + 鲨鱼随机捕食 + 自动补鱼循环）
class TankApp {
public:
    bool Init();
    void RunLoop();

private:
    void Update(float dt_sec);
    void Render(bool background_ready = false);
    void HandleButtons(float dt_sec);

    gfx::Canvas canvas_;
    sim::RealisticTank tank_;

    bool prev_touch_pressed_ = false;
    bool prev_boot_pressed_ = false;
    float boot_hold_sec_ = 0.0f;
    bool boot_long_handled_ = false;
};

}  // namespace app
