#pragma once

#include "gfx/band_worker.h"
#include "gfx/canvas.h"
#include "koi/koi_pond_scene.h"
#include "sim/realistic_tank.h"

#include <cstdint>

namespace app {

enum class SceneMode : uint8_t {
    kKoiPond = 0,            // 中式俯视锦鲤池（新默认场景）
    kMarineReef = 1,         // 海水珊瑚礁 3D 缸
    kFreshwaterPlanted = 2,  // 淡水自然水草 3D 缸
};

// 多场景仿真水族应用（中式俯视锦鲤池 + 海水/淡水 3D 缸，长按 BOOT 切换并记忆到 NVS）
class TankApp {
public:
    bool Init();
    void RunLoop();

private:
    void Update(float dt_sec);
    void Render(bool background_ready = false);
    void HandleButtons(float dt_sec);
    void SwitchToScene(SceneMode mode, bool persist);
    SceneMode LoadSavedSceneMode() const;
    void SaveSceneMode(SceneMode mode) const;
    const uint16_t* ActiveBackgroundPixels() const;
    const char* ActiveSceneName() const;

    gfx::Canvas canvas_;
    gfx::BandWorker band_worker_;
    sim::RealisticTank tank_;
    koi::KoiPondScene koi_pond_;

    SceneMode scene_mode_ = SceneMode::kKoiPond;
    bool koi_ready_ = false;

    bool prev_boot_pressed_ = false;
    float boot_hold_sec_ = 0.0f;
    bool boot_long_handled_ = false;
};

}  // namespace app
