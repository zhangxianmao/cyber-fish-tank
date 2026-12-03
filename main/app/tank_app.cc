#include "tank_app.h"
#include "board_config.h"
#include "bsp/board.h"

#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace app {

namespace {
constexpr const char* kTag = "TankApp";
constexpr uint32_t kTargetFrameUs = 33333;  // 目标 30 FPS
}  // namespace

bool TankApp::Init() {
    if (!canvas_.Allocate(BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT)) {
        ESP_LOGE(kTag, "Canvas allocation failed");
        return false;
    }

    scene_.Init(BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT);
    fish_mgr_.Init(BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT);

    // 首帧渲染完成后开启背光，避免上电花屏
    Render();
    bsp::Board::GetInstance().FlushFrame(canvas_.data(), canvas_.width(), canvas_.height());
    bsp::Board::GetInstance().SetBacklight(95);

    ESP_LOGI(kTag, "Cyber Fish Tank running (Theme=%s, Fish=%d)",
             scene_.CurrentThemeName(), fish_mgr_.ActiveCount());
    return true;
}

void TankApp::HandleButtons(float dt_sec) {
    const bool pressed = bsp::Board::GetInstance().IsBootButtonPressed();
    if (pressed) {
        boot_hold_sec_ += dt_sec;
        // 长按 BOOT (>= 0.8s)：切换赛博鱼缸氛围光主题色盘
        if (!boot_long_handled_ && boot_hold_sec_ >= 0.8f) {
            boot_long_handled_ = true;
            scene_.NextTheme();
            ESP_LOGI(kTag, "Switched cyber theme -> %s", scene_.CurrentThemeName());
        }
    } else if (prev_boot_pressed_) {
        // 短按松开 BOOT：赛博传送光束随机刷出一条新鱼
        if (!boot_long_handled_ && boot_hold_sec_ >= 0.04f) {
            fish_mgr_.SummonRandomFish(true);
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
        ripple_ = {true, static_cast<int>(touch.x), static_cast<int>(touch.y), 4.0f};
        fish_mgr_.OnTouch(ripple_.x, ripple_.y);
    }
    prev_touch_pressed_ = touch.pressed;

    if (ripple_.active) {
        ripple_.radius += 96.0f * dt_sec;
        if (ripple_.radius > 42.0f) {
            ripple_.active = false;
        }
    }

    scene_.Update(dt_sec);
    fish_mgr_.Update(dt_sec, scene_);
}

void TankApp::Render() {
    // 1. 远景与中景（深海渐变、丁达尔光束、赛博网格、底部晶簇与电路砂床、后景光纤水草、水面波光）
    scene_.RenderBackground(canvas_);

    // 2. 鱼群、尾迹粒子、赛博传送光束与专属光晕
    fish_mgr_.Render(canvas_);

    // 3. 前景光纤水草与上升气泡（自然遮挡游过的鱼，营造纵深感）
    scene_.RenderForeground(canvas_);

    // 4. 触摸水波纹反馈
    if (ripple_.active) {
        const int r = static_cast<int>(ripple_.radius);
        const uint8_t alpha = static_cast<uint8_t>(210.0f * (1.0f - ripple_.radius / 42.0f));
        canvas_.DrawCircle(ripple_.x, ripple_.y, r, gfx::Rgb565(255, 65, 210), alpha);
        if (r > 7) {
            canvas_.DrawCircle(ripple_.x, ripple_.y, r - 7, gfx::Rgb565(0, 245, 255), alpha / 2);
        }
    }
}

void TankApp::RunLoop() {
    int64_t last_us = esp_timer_get_time();
    int64_t fps_window_start_us = last_us;
    uint32_t frame_count = 0;

    while (true) {
        const int64_t now_us = esp_timer_get_time();
        float dt_sec = static_cast<float>(now_us - last_us) * 1e-6f;
        last_us = now_us;
        if (dt_sec > 0.1f) dt_sec = 0.1f;

        Update(dt_sec);
        Render();
        bsp::Board::GetInstance().FlushFrame(canvas_.data(), canvas_.width(), canvas_.height());

        ++frame_count;
        if (now_us - fps_window_start_us >= 10000000LL) {
            const float fps = static_cast<float>(frame_count) * 1e6f /
                              static_cast<float>(now_us - fps_window_start_us);
            ESP_LOGI(kTag, "FPS: %.1f | Fish: %d | Theme: %s | Free SRAM: %u B",
                     fps, fish_mgr_.ActiveCount(), scene_.CurrentThemeName(),
                     static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
            frame_count = 0;
            fps_window_start_us = now_us;
        }

        const int64_t frame_cost_us = esp_timer_get_time() - now_us;
        if (frame_cost_us < static_cast<int64_t>(kTargetFrameUs)) {
            const uint32_t sleep_ms = static_cast<uint32_t>(
                (kTargetFrameUs - frame_cost_us) / 1000);
            if (sleep_ms > 0) {
                vTaskDelay(pdMS_TO_TICKS(sleep_ms));
            }
        }
    }
}

}  // namespace app
