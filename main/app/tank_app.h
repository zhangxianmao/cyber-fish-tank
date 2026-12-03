#pragma once

#include "gfx/canvas.h"
#include "sim/fish_manager.h"
#include "sim/tank_scene.h"

namespace app {

// 赛博霓虹像素鱼缸主应用（全屏 320x240 纯净离线版）
class TankApp {
public:
    bool Init();
    void RunLoop();

private:
    struct Ripple {
        bool active = false;
        int x = 0;
        int y = 0;
        float radius = 0.0f;
    };

    void Update(float dt_sec);
    void Render();
    void HandleButtons(float dt_sec);

    gfx::Canvas canvas_;
    sim::TankScene scene_;
    sim::FishManager fish_mgr_;

    Ripple ripple_ = {};
    bool prev_touch_pressed_ = false;

    bool prev_boot_pressed_ = false;
    float boot_hold_sec_ = 0.0f;
    bool boot_long_handled_ = false;
};

}  // namespace app
