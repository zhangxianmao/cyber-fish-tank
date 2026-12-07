#include "tank_app.h"
#include "assets/asset_store.h"
#include "board_config.h"
#include "bsp/board.h"
#include "sim/tank_tuning.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace app {

namespace {
constexpr const char* kTag = "TankApp";
constexpr int64_t kFpsWindowUs = 8000000;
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
    bsp::TouchPoint tap{};
    while (bsp::Board::GetInstance().PopTouchTap(tap)) {
        tank_.OnTouch(static_cast<int>(tap.x), static_cast<int>(tap.y));
    }

    tank_.Update(dt_sec);
}

void TankApp::Render(bool background_ready) {
    tank_.Render(canvas_, background_ready);
}

/*
 * 函数名称：TankApp::RunLoop
 * 输入参数：无
 * 返回参数：无
 * 功能介绍：更新、绘制和提交帧，每 8 秒输出双核帧统计
 * 使用说明：由 CPU0 在应用初始化成功后调用
 */
void TankApp::RunLoop()
{
    auto& board = bsp::Board::GetInstance();
    int64_t last_us = esp_timer_get_time();
    int64_t fps_window_start_us = last_us;
    int64_t update_accum_us = 0;
    int64_t draw_accum_us = 0;
    int64_t background_wait_accum_us = 0;
    int64_t submit_wait_accum_us = 0;
    uint32_t frame_count = 0;
    uint32_t shark_frame_count = 0;
    TickType_t last_wake = xTaskGetTickCount();
    constexpr TickType_t kPeriodTicks = configTICK_RATE_HZ / sim::tuning::kTargetFps;
    constexpr TickType_t kRemainder = configTICK_RATE_HZ % sim::tuning::kTargetFps;
    static_assert(kPeriodTicks > 0);
    TickType_t remainder = 0;

    // 注册主渲染循环到 Task Watchdog（10 s 超时自动复位恢复，防止任何异常死锁导致画面永久定格）。
    const esp_err_t wdt_err = esp_task_wdt_add(nullptr);
    if (wdt_err != ESP_OK && wdt_err != ESP_ERR_INVALID_ARG)
    {
        ESP_LOGW(kTag, "esp_task_wdt_add failed: %s", esp_err_to_name(wdt_err));
    }

    while (true)
    {
        const int64_t now_us = esp_timer_get_time();
        float dt_sec = static_cast<float>(now_us - last_us) * 1e-6f;
        last_us = now_us;
        if (dt_sec > 0.1f)
        {
            dt_sec = 0.1f;
        }

        HandleButtons(dt_sec);
        const bool bg_started = board.StartBackgroundCopy(canvas_.data(), tank_.BackgroundPixels());
        Update(dt_sec);
        const int64_t after_update_us = esp_timer_get_time();
        const bool background_ready = board.FinishBackgroundCopy(bg_started);
        const int64_t draw_start_us = esp_timer_get_time();
        Render(background_ready);
        const int64_t after_render_us = esp_timer_get_time();
        update_accum_us += after_update_us - now_us;
        background_wait_accum_us += draw_start_us - after_update_us;
        draw_accum_us += after_render_us - draw_start_us;

        int64_t submit_wait_us = 0;
        const esp_err_t submit_err =
            board.SubmitFrameAsync(canvas_.data(), canvas_.width(), canvas_.height(), &submit_wait_us);
        submit_wait_accum_us += submit_wait_us;
        if (submit_err == ESP_OK)
        {
            esp_task_wdt_reset();
        }

        ++frame_count;
        shark_frame_count += tank_.IsSharkActive();
        const int64_t window_end_us = esp_timer_get_time();
        const int64_t window_us = window_end_us - fps_window_start_us;
        if (window_us >= kFpsWindowUs)
        {
            const bsp::FlushStats flush = board.TakeFlushStats();
            const float fps = frame_count * 1e6f / static_cast<float>(window_us);
            const float cpu0_ms = 0.001f / frame_count;
            const float cpu1_ms = flush.frames ? 0.001f / flush.frames : 0.0f;
            const float dirty_pct = flush.frames
                ? 100.0f * static_cast<float>(flush.dirty_px) /
                      (flush.frames * static_cast<float>(BOARD_LCD_WIDTH * BOARD_LCD_HEIGHT))
                : 0.0f;
            uint32_t flush_stk = 0;
            uint32_t touch_stk = 0;
            board.GetTaskStackWatermarks(flush_stk, touch_stk);
            ESP_LOGI(kTag,
                     "FPS %.1f | CPU0 upd=%.2f draw=%.2f wait=%.2f bg_wait=%.2f ms "
                     "| CPU1 total=%.2f diff=%.2f pack=%.2f dma_wait=%.2f ms frames=%u "
                     "| dirty=%.1f%% | Biome:%s Fish:%d/%d Benthic:%d Shark:%s (%u/%u frames) "
                     "Replenish:%s | internal_free=%u B | stk(r1/fl/tc)=%u/%u/%u B",
                     fps, update_accum_us * cpu0_ms, draw_accum_us * cpu0_ms,
                     submit_wait_accum_us * cpu0_ms, background_wait_accum_us * cpu0_ms,
                     flush.total_us * cpu1_ms,
                     flush.diff_us * cpu1_ms, flush.pack_us * cpu1_ms, flush.dma_wait_us * cpu1_ms,
                     static_cast<unsigned>(flush.frames), dirty_pct, tank_.CurrentBiomeName(),
                     tank_.EdibleFishCount(), sim::RealisticTank::MaxEdibleFish(), tank_.BenthicCount(),
                     tank_.IsSharkActive() ? "HUNT" : "idle",
                     static_cast<unsigned>(shark_frame_count), static_cast<unsigned>(frame_count),
                     tank_.IsReplenishing() ? "ON" : "off",
                     static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                     static_cast<unsigned>(tank_.RenderWorkerStackFreeBytes()),
                     static_cast<unsigned>(flush_stk),
                     static_cast<unsigned>(touch_stk));
            frame_count = 0;
            shark_frame_count = 0;
            update_accum_us = 0;
            draw_accum_us = 0;
            background_wait_accum_us = 0;
            submit_wait_accum_us = 0;
            fps_window_start_us = window_end_us;
        }

        // 1000 Hz 下交替使用 33/34 tick，长期维持 30 FPS 的节拍。
        remainder += kRemainder;
        TickType_t period = kPeriodTicks;
        if (remainder >= sim::tuning::kTargetFps)
        {
            remainder -= sim::tuning::kTargetFps;
            ++period;
        }
        if (xTaskDelayUntil(&last_wake, period) == pdFALSE)
        {
            // 超时后从实际等待点重新计时，避免连续追赶错过的节拍。
            last_wake = xTaskGetTickCount();
        }
    }
}

}  // namespace app
