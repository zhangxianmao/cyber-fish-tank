#pragma once

#include <cstdint>
#include <esp_err.h>
#include <esp_async_memcpy.h>
#include <driver/i2c_master.h>
#include <esp_attr.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

namespace bsp {

struct TouchPoint {
    bool pressed = false;
    uint16_t x = 0;
    uint16_t y = 0;
};

struct FlushStats {
    uint32_t frames = 0;
    uint64_t diff_us = 0;
    uint64_t pack_us = 0;
    uint64_t dma_wait_us = 0;
    uint64_t total_us = 0;
    uint64_t dirty_px = 0;
};

class Board {
public:
    static Board& GetInstance();

    esp_err_t Init();

    // 背光亮度控制 (0 ~ 100)
    void SetBacklight(uint8_t percent);

    // 将一整帧本地字节序 RGB565 缓冲异步分条 DMA 刷屏（同步等待完成）
    esp_err_t FlushFrame(const uint16_t* rgb565_buf, int width, int height);

    // 拷贝整帧到发送缓冲并唤醒 CPU1。wait_us 可接收等待缓冲的耗时，回退同步刷屏时为 0。
    // 该帧之后，CPU0 再写入画布前须先调用 FinishBackgroundCopy。
    esp_err_t SubmitFrameAsync(const uint16_t* rgb565_buf, int width, int height,
                               int64_t* wait_us = nullptr);

    // 预取下一帧底图；返回 false 时由 Render 执行同步拷贝。
    bool StartBackgroundCopy(uint16_t* dst, const uint16_t* src);
    // CPU0 绘制前等待本帧底图和仍在读取画布的提交操作；返回底图是否已就绪。
    bool FinishBackgroundCopy(bool started);

    // 取出并清零 CPU1 已处理帧的统计。
    FlushStats TakeFlushStats();

    // 查询后台刷屏与触摸任务的最小剩余栈空间（字节），用于运行期健康监测。
    void GetTaskStackWatermarks(uint32_t& flush_free_bytes, uint32_t& touch_free_bytes) const;

    // 读取当前触摸状态（返回后台中断任务缓存的最新状态，不阻塞 I2C）
    TouchPoint ReadTouch();

    // 从中断捕获队列取出一次点击事件（按下边沿锁存，防止渲染间隙漏点）
    bool PopTouchTap(TouchPoint& out);

    // 读取 BOOT 物理按键状态（低电平按下 -> true）
    bool IsBootButtonPressed() const;

    i2c_master_bus_handle_t GetI2cBus() const { return i2c_bus_; }

private:
    Board() = default;

    esp_err_t InitI2c();
    esp_err_t InitSpiDisplay();
    esp_err_t InitSpiHardwareOnCurrentCore();
    esp_err_t InitBacklight();
    esp_err_t InitTouch();
    esp_err_t InitBootButton();
    void ScanI2cBus();

    static bool IRAM_ATTR OnColorTransDone(esp_lcd_panel_io_handle_t panel_io,
                                           esp_lcd_panel_io_event_data_t* edata,
                                           void* user_ctx);
    static void FlushWorkerTask(void* arg);
    static void TouchWorkerTask(void* arg);
    static void IRAM_ATTR OnTouchInterrupt(void* arg);
    static bool IRAM_ATTR OnBackgroundCopyDone(async_memcpy_handle_t, async_memcpy_event_t*, void* arg);
    static bool IRAM_ATTR OnSubmitCopyDone(async_memcpy_handle_t, async_memcpy_event_t*, void* arg);
    void InitFrameCopy();
    bool ReadTouchHardware(TouchPoint& out, bool& i2c_ok);

    static constexpr int kStripLines = 15;  // 240 / 15 = 16 条细粒度脏区条带

    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    i2c_master_dev_handle_t touch_i2c_dev_ = nullptr;
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;

    SemaphoreHandle_t dma_done_sem_ = nullptr;
    uint16_t* dma_strip_buf_[2] = {nullptr, nullptr};
    int dma_buf_idx_ = 0;

    // CPU1 后台智能脏区刷屏双核流水线资源（位于 PSRAM）
    uint16_t* async_tx_buf_ = nullptr;
    uint16_t* prev_tx_buf_ = nullptr;
    bool force_full_refresh_ = true;
    bool async_flush_ready_ = false;
    async_memcpy_handle_t frame_copy_ = nullptr;
    SemaphoreHandle_t background_copy_done_ = nullptr;
    SemaphoreHandle_t submit_copy_done_ = nullptr;
    bool submit_copy_pending_ = false;
    SemaphoreHandle_t tx_idle_sem_ = nullptr;
    SemaphoreHandle_t tx_ready_sem_ = nullptr;
    SemaphoreHandle_t spi_init_done_sem_ = nullptr;
    esp_err_t spi_init_result_ = ESP_FAIL;
    TaskHandle_t flush_task_ = nullptr;
    TaskHandle_t touch_task_ = nullptr;
    portMUX_TYPE flush_stats_lock_ = portMUX_INITIALIZER_UNLOCKED;
    FlushStats flush_stats_ = {};
    SemaphoreHandle_t touch_int_sem_ = nullptr;
    QueueHandle_t touch_tap_queue_ = nullptr;
    portMUX_TYPE touch_state_lock_ = portMUX_INITIALIZER_UNLOCKED;
    TouchPoint latest_touch_ = {};
    bool initialized_ = false;
};

}  // namespace bsp
