#pragma once

#include <cstdint>
#include <esp_err.h>
#include <driver/i2c_master.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_touch.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

namespace bsp {

struct TouchPoint {
    bool pressed = false;
    uint16_t x = 0;
    uint16_t y = 0;
};

class Board {
public:
    static Board& GetInstance();

    esp_err_t Init();

    // 背光亮度控制 (0 ~ 100)
    void SetBacklight(uint8_t percent);

    // 将一整帧本地字节序 RGB565 缓冲异步分条 DMA 刷屏（自动处理 SPI 大端字节序）
    esp_err_t FlushFrame(const uint16_t* rgb565_buf, int width, int height);

    // 读取当前触摸状态（无触摸芯片时安全返回 pressed=false）
    TouchPoint ReadTouch();

    // 读取 BOOT 物理按键状态（低电平按下 -> true）
    bool IsBootButtonPressed() const;

    i2c_master_bus_handle_t GetI2cBus() const { return i2c_bus_; }

private:
    Board() = default;

    esp_err_t InitI2c();
    esp_err_t InitSpiDisplay();
    esp_err_t InitBacklight();
    esp_err_t InitTouch();
    esp_err_t InitBootButton();
    void ScanI2cBus();

    static bool IRAM_ATTR OnColorTransDone(esp_lcd_panel_io_handle_t panel_io,
                                           esp_lcd_panel_io_event_data_t* edata,
                                           void* user_ctx);

    static constexpr int kStripLines = 24;  // 240 / 24 = 10 strips

    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    esp_lcd_touch_handle_t touch_ = nullptr;

    SemaphoreHandle_t dma_done_sem_ = nullptr;
    uint16_t* dma_strip_buf_[2] = {nullptr, nullptr};
    bool initialized_ = false;
};

}  // namespace bsp
