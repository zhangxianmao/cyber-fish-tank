#include "tank_app.h"
#include "assets/asset_store.h"
#include "board_config.h"
#include "bsp/board.h"

#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace app {

namespace {
constexpr const char* kTag = "TankApp";
}  // namespace

bool TankApp::Init() {
    if (assets::AssetStore::GetInstance().Init() != ESP_OK) {
        ESP_LOGE(kTag, "AssetStore init failed! Did SPIFFS assets partition flash?");
        return false;
    }

    if (!canvas_.Allocate(BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT)) {
        ESP_LOGE(kTag, "Canvas allocation failed");
        return false;
    }

    if (!tank_.Init(BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT)) {
        ESP_LOGE(kTag, "RealisticTank init failed");
        return false;
    }

    Render();
    bsp::Board::GetInstance().FlushFrame(canvas_.data(), canvas_.width(), canvas_.height());
    bsp::Board::GetInstance().SetBacklight(95);

    ESP_LOGI(kTag, "3D Realistic Aquarium running (Biome=%s, Fish=%d, Benthic=%d)",
             tank_.CurrentBiomeName(), tank_.EdibleFishCount(), tank_.BenthicCount());
    return true;
}

void TankApp::HandleButtons(float dt_sec) {
    const bool pressed = bsp::Board::GetInstance().IsBootButtonPressed();
    if (pressed) {
        boot_hold_sec_ += dt_sec;
        // 长按 BOOT (>= 0.8s)：在海水礁缸和淡水草缸之间切换。
        if (!boot_long_handled_ && boot_hold_sec_ >= 0.8f) {
            boot_long_handled_ = true;
            tank_.NextBiome();
        }
    } else if (prev_boot_pressed_) {
        // 短按 BOOT：海水缸召唤鲨鱼（在场时补鱼），淡水缸补鱼。
        if (!boot_long_handled_ && boot_hold_sec_ >= 0.04f) {
            tank_.TriggerSharkOrSpawn();
        }
        boot_hold_sec_ = 0.0f;
        boot_long_handled_ = false;
    }
    prev_boot_pressed_ = pressed;
}

void TankApp::Update(float dt_sec) {
    HandleButtons(dt_sec);

    const auto touch = bsp::Board::GetInstance().ReadTouch();
    if (touch.pressed && !prev_touch_pressed_) {
        tank_.OnTouch(static_cast<int>(touch.x), static_cast<int>(touch.y));
    }
    prev_touch_pressed_ = touch.pressed;

    tank_.Update(dt_sec);
}

void TankApp::Render() {
    tank_.Render(canvas_);
}

void TankApp::RunLoop() {
    int64_t last_us = esp_timer_get_time();
    int64_t fps_window_start_us = last_us;
    int64_t update_accum_us = 0;
    int64_t render_accum_us = 0;
    int64_t submit_accum_us = 0;
    uint32_t frame_count = 0;

    while (true) {
        const int64_t now_us = esp_timer_get_time();
        float dt_sec = static_cast<float>(now_us - last_us) * 1e-6f;
        last_us = now_us;
        if (dt_sec > 0.1f) dt_sec = 0.1f;

        Update(dt_sec);
        const int64_t after_update_us = esp_timer_get_time();
        Render();
        const int64_t after_render_us = esp_timer_get_time();
        update_accum_us += after_update_us - now_us;
        render_accum_us += (after_render_us - now_us);

        // 解除 30 FPS 人为封顶：由 CPU1 的 SPI DMA 完成信号自然节拍，榨干硬件最高帧率！
        bsp::Board::GetInstance().SubmitFrameAsync(canvas_.data(), canvas_.width(), canvas_.height());
        submit_accum_us += (esp_timer_get_time() - after_render_us);

        ++frame_count;
        if (now_us - fps_window_start_us >= 8000000LL) {
            const float fps = static_cast<float>(frame_count) * 1e6f /
                              static_cast<float>(now_us - fps_window_start_us);
            const float avg_update_ms = static_cast<float>(update_accum_us) / (frame_count * 1000.0f);
            const float avg_render_ms = static_cast<float>(render_accum_us) / (frame_count * 1000.0f);
            const float avg_submit_ms = static_cast<float>(submit_accum_us) / (frame_count * 1000.0f);
            ESP_LOGI(kTag, "FPS: %.1f (render=%.1fms update=%.1fms draw=%.1fms submit=%.1fms) | Fish:%d/50 Benthic:%d Shark:%s Replenish:%s",
                     fps, avg_render_ms, avg_update_ms, avg_render_ms - avg_update_ms, avg_submit_ms,
                     tank_.EdibleFishCount(), tank_.BenthicCount(),
                     tank_.IsSharkActive() ? "HUNT" : "idle",
                     tank_.IsReplenishing() ? "ON" : "off");
            frame_count = 0;
            update_accum_us = 0;
            render_accum_us = 0;
            submit_accum_us = 0;
            fps_window_start_us = now_us;
        }
    }
}

}  // namespace app
