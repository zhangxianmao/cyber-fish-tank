#include "board.h"
#include "board_config.h"

#include <algorithm>
#include <cstring>
#include <driver/gpio.h>
#include <driver/ledc.h>
#include <driver/spi_master.h>
#include <esp_heap_caps.h>
#include <esp_lcd_ili9341.h>
#include <esp_lcd_touch_ft5x06.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/task.h>

namespace bsp {

namespace {

constexpr const char* kTag = "BSP";
constexpr size_t kFrameBytes = BOARD_LCD_WIDTH * BOARD_LCD_HEIGHT * sizeof(uint16_t);
static_assert(kFrameBytes % kFrameCopyAlignment == 0);

// 小智 ESP32-S3 开发套件 (quandong-s3-dev) 实测 ILI9341 厂家初始化序列
const ili9341_lcd_init_cmd_t kVendorInitCmds[] = {
    {0xCF, (uint8_t[]){0x00, 0xC1, 0x30}, 3, 0},
    {0xED, (uint8_t[]){0x64, 0x03, 0x12, 0x81}, 4, 0},
    {0xE8, (uint8_t[]){0x85, 0x00, 0x78}, 3, 0},
    {0xCB, (uint8_t[]){0x39, 0x2C, 0x00, 0x34, 0x02}, 5, 0},
    {0xF7, (uint8_t[]){0x20}, 1, 0},
    {0xEA, (uint8_t[]){0x00, 0x00}, 2, 0},
    {0xC0, (uint8_t[]){0x13}, 1, 0},
    {0xC1, (uint8_t[]){0x13}, 1, 0},
    {0xC5, (uint8_t[]){0x22, 0x35}, 2, 0},
    {0xC7, (uint8_t[]){0xBD}, 1, 0},
    {0x00, (uint8_t[]){0}, 0x11, 0},
    {0x36, (uint8_t[]){0x08}, 1, 0},
    {0xB6, (uint8_t[]){0x0A, 0xA2}, 2, 0},
    {0x3A, (uint8_t[]){0x55}, 1, 0},
    {0xF6, (uint8_t[]){0x01, 0x30}, 2, 0},
    {0xB1, (uint8_t[]){0x00, 0x1B}, 2, 0},
    {0xF2, (uint8_t[]){0x00}, 1, 0},
    {0x26, (uint8_t[]){0x01}, 1, 0},
    {0xE0, (uint8_t[]){0x0F, 0x35, 0x31, 0x0B, 0x0E, 0x06, 0x49, 0xA7,
                       0x33, 0x07, 0x0F, 0x03, 0x0C, 0x0A, 0x00}, 15, 0},
    {0xE1, (uint8_t[]){0x00, 0x0A, 0x0F, 0x04, 0x11, 0x08, 0x36, 0x58,
                       0x4D, 0x07, 0x10, 0x0C, 0x32, 0x34, 0x0F}, 15, 0},
    {0x00, (uint8_t[]){0}, 0x11, 0},
    {0x00, (uint8_t[]){0}, 0x29, 0},
};

constexpr ledc_mode_t kBlLedcMode = LEDC_LOW_SPEED_MODE;
constexpr ledc_timer_t kBlLedcTimer = LEDC_TIMER_0;
constexpr ledc_channel_t kBlLedcChannel = LEDC_CHANNEL_0;
constexpr ledc_timer_bit_t kBlLedcRes = LEDC_TIMER_10_BIT;
constexpr uint32_t kBlMaxDuty = (1U << 10) - 1;

}  // namespace

Board& Board::GetInstance() {
    static Board instance;
    return instance;
}

bool IRAM_ATTR Board::OnColorTransDone(esp_lcd_panel_io_handle_t /*panel_io*/,
                                       esp_lcd_panel_io_event_data_t* /*edata*/,
                                       void* user_ctx) {
    auto* self = static_cast<Board*>(user_ctx);
    BaseType_t high_task_wakeup = pdFALSE;
    xSemaphoreGiveFromISR(self->dma_done_sem_, &high_task_wakeup);
    return high_task_wakeup == pdTRUE;
}

esp_err_t Board::Init() {
    if (initialized_) {
        return ESP_OK;
    }

    ESP_LOGI(kTag, "Initializing quandong-s3-dev BSP...");
    ESP_ERROR_CHECK(InitI2c());
    ESP_ERROR_CHECK(InitBacklight());
    SetBacklight(0);  // 先关背光，首帧准备好后再点亮，避免上电花屏

    ESP_ERROR_CHECK(InitSpiDisplay());
    InitTouch();  // 触摸可选，不因缺失阻塞启动
    ESP_ERROR_CHECK(InitBootButton());

    initialized_ = true;
    ESP_LOGI(kTag, "BSP ready: ILI9341 %dx%d @ %d MHz",
             BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT, BOARD_LCD_PCLK_HZ / 1000000);
    return ESP_OK;
}

esp_err_t Board::InitI2c() {
    i2c_master_bus_config_t bus_cfg = {};
    bus_cfg.i2c_port = BOARD_I2C_PORT;
    bus_cfg.sda_io_num = BOARD_I2C_SDA_PIN;
    bus_cfg.scl_io_num = BOARD_I2C_SCL_PIN;
    bus_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    bus_cfg.glitch_ignore_cnt = 7;
    bus_cfg.flags.enable_internal_pullup = 1;

    esp_err_t err = i2c_new_master_bus(&bus_cfg, &i2c_bus_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "i2c_new_master_bus failed: %s", esp_err_to_name(err));
        return err;
    }
    ScanI2cBus();
    return ESP_OK;
}

void Board::ScanI2cBus() {
    ESP_LOGI(kTag, "Scanning I2C0 (SDA=%d, SCL=%d)...", BOARD_I2C_SDA_PIN, BOARD_I2C_SCL_PIN);
    bool found = false;
    for (uint8_t addr = 0x03; addr < 0x78; ++addr) {
        if (i2c_master_probe(i2c_bus_, addr, 30) == ESP_OK) {
            ESP_LOGI(kTag, "  Found I2C device at 0x%02X", addr);
            found = true;
        }
    }
    if (!found) {
        ESP_LOGW(kTag, "  No I2C devices found");
    }
}

esp_err_t Board::InitBacklight() {
    ledc_timer_config_t timer_cfg = {};
    timer_cfg.speed_mode = kBlLedcMode;
    timer_cfg.duty_resolution = kBlLedcRes;
    timer_cfg.timer_num = kBlLedcTimer;
    timer_cfg.freq_hz = 20000;
    timer_cfg.clk_cfg = LEDC_AUTO_CLK;
    ESP_ERROR_CHECK(ledc_timer_config(&timer_cfg));

    ledc_channel_config_t ch_cfg = {};
    ch_cfg.gpio_num = BOARD_LCD_BL_PIN;
    ch_cfg.speed_mode = kBlLedcMode;
    ch_cfg.channel = kBlLedcChannel;
    ch_cfg.intr_type = LEDC_INTR_DISABLE;
    ch_cfg.timer_sel = kBlLedcTimer;
    ch_cfg.duty = 0;
    ch_cfg.hpoint = 0;
    ch_cfg.flags.output_invert = BOARD_LCD_BL_INVERT ? 1 : 0;
    return ledc_channel_config(&ch_cfg);
}

void Board::SetBacklight(uint8_t percent) {
    if (percent > 100) {
        percent = 100;
    }
    uint32_t duty = (kBlMaxDuty * percent) / 100;
    ledc_set_duty(kBlLedcMode, kBlLedcChannel, duty);
    ledc_update_duty(kBlLedcMode, kBlLedcChannel);
}

esp_err_t Board::InitSpiDisplay() {
    dma_done_sem_ = xSemaphoreCreateBinary();
    if (!dma_done_sem_) {
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreGive(dma_done_sem_);

    const size_t strip_bytes = BOARD_LCD_WIDTH * kStripLines * sizeof(uint16_t);
    for (int i = 0; i < 2; ++i) {
        dma_strip_buf_[i] = static_cast<uint16_t*>(
            heap_caps_malloc(strip_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
        if (!dma_strip_buf_[i]) {
            ESP_LOGE(kTag, "Failed to alloc DMA strip buffer %d (%u bytes)", i,
                     static_cast<unsigned>(strip_bytes));
            return ESP_ERR_NO_MEM;
        }
    }

    spi_bus_config_t buscfg = {};
    buscfg.mosi_io_num = BOARD_LCD_MOSI_PIN;
    buscfg.miso_io_num = GPIO_NUM_NC;
    buscfg.sclk_io_num = BOARD_LCD_SCK_PIN;
    buscfg.quadwp_io_num = GPIO_NUM_NC;
    buscfg.quadhd_io_num = GPIO_NUM_NC;
    buscfg.max_transfer_sz = static_cast<int>(strip_bytes + 64);
    ESP_ERROR_CHECK(spi_bus_initialize(BOARD_LCD_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_spi_config_t io_cfg = {};
    io_cfg.cs_gpio_num = BOARD_LCD_CS_PIN;
    io_cfg.dc_gpio_num = BOARD_LCD_DC_PIN;
    io_cfg.spi_mode = 0;
    io_cfg.pclk_hz = BOARD_LCD_PCLK_HZ;
    io_cfg.trans_queue_depth = 4;
    io_cfg.lcd_cmd_bits = 8;
    io_cfg.lcd_param_bits = 8;
    io_cfg.on_color_trans_done = OnColorTransDone;
    io_cfg.user_ctx = this;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(BOARD_LCD_SPI_HOST, &io_cfg, &panel_io_));

    const ili9341_vendor_config_t vendor_cfg = {
        .init_cmds = kVendorInitCmds,
        .init_cmds_size = sizeof(kVendorInitCmds) / sizeof(kVendorInitCmds[0]),
    };

    esp_lcd_panel_dev_config_t panel_cfg = {};
    panel_cfg.reset_gpio_num = BOARD_LCD_RST_PIN;
    panel_cfg.flags.reset_active_high = 1;
    panel_cfg.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
    panel_cfg.bits_per_pixel = 16;
    panel_cfg.vendor_config = const_cast<ili9341_vendor_config_t*>(&vendor_cfg);
    ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(panel_io_, &panel_cfg, &panel_));

    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel_, BOARD_LCD_INVERT_COLOR));
    ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel_, BOARD_LCD_SWAP_XY));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel_, BOARD_LCD_MIRROR_X, BOARD_LCD_MIRROR_Y));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

    // 初始化 CPU1 后台智能脏区刷屏流水线（利用空闲第二核 + PSRAM 帧对比，在稳健 40MHz 下大幅提升 FPS）
    async_tx_buf_ = static_cast<uint16_t*>(heap_caps_aligned_alloc(
        kFrameCopyAlignment, kFrameBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    prev_tx_buf_ = static_cast<uint16_t*>(
        heap_caps_malloc(kFrameBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    tx_idle_sem_ = xSemaphoreCreateBinary();
    tx_ready_sem_ = xSemaphoreCreateBinary();
    force_full_refresh_ = true;
    dma_buf_idx_ = 0;
    if (async_tx_buf_ && prev_tx_buf_ && tx_idle_sem_ && tx_ready_sem_ &&
        xTaskCreatePinnedToCore(FlushWorkerTask, "lcd_flush", 4096, this, 5, nullptr, 1) == pdPASS)
    {
        async_flush_ready_ = true;
        xSemaphoreGive(tx_idle_sem_);
        InitFrameCopy();
        ESP_LOGI(kTag, "Dual-core dirty-rect LCD flush worker started on CPU1");
    }
    else
    {
        heap_caps_free(async_tx_buf_);
        heap_caps_free(prev_tx_buf_);
        async_tx_buf_ = nullptr;
        prev_tx_buf_ = nullptr;
        if (tx_idle_sem_) vSemaphoreDelete(tx_idle_sem_);
        if (tx_ready_sem_) vSemaphoreDelete(tx_ready_sem_);
        tx_idle_sem_ = nullptr;
        tx_ready_sem_ = nullptr;
        ESP_LOGW(kTag, "LCD async pipeline unavailable, using synchronous flush");
    }
    return ESP_OK;
}

/*
 * 函数名称：Board::InitFrameCopy
 * 输入参数：无
 * 返回参数：无
 * 功能介绍：初始化串行执行两种帧拷贝请求的 GDMA 通道
 * 使用说明：SPI 刷屏任务创建后调用，初始化失败时保留 CPU 拷贝路径
 */
void Board::InitFrameCopy()
{
    background_copy_done_ = xSemaphoreCreateBinary();
    submit_copy_done_ = xSemaphoreCreateBinary();
    async_memcpy_config_t config = {};
    config.backlog = 2;
    config.dma_burst_size = kFrameCopyAlignment;
    if (background_copy_done_ && submit_copy_done_ &&
        esp_async_memcpy_install(&config, &frame_copy_) == ESP_OK)
    {
        ESP_LOGI(kTag, "Frame GDMA enabled | internal_free=%u B",
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
        return;
    }
    if (background_copy_done_) vSemaphoreDelete(background_copy_done_);
    if (submit_copy_done_) vSemaphoreDelete(submit_copy_done_);
    background_copy_done_ = nullptr;
    submit_copy_done_ = nullptr;
    ESP_LOGW(kTag, "Frame GDMA unavailable, using CPU memcpy");
}

/*
 * 函数名称：Board::OnBackgroundCopyDone
 * 输入参数：GDMA 句柄、事件和底图完成信号量
 * 返回参数：是否唤醒了更高优先级任务
 * 功能介绍：通知 CPU0 底图可供绘制
 * 使用说明：GDMA 中断上下文调用
 */
bool Board::OnBackgroundCopyDone(async_memcpy_handle_t, async_memcpy_event_t*, void* arg)
{
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(static_cast<SemaphoreHandle_t>(arg), &wake);
    return wake == pdTRUE;
}

/*
 * 函数名称：Board::OnSubmitCopyDone
 * 输入参数：GDMA 句柄、事件和 Board 实例
 * 返回参数：是否唤醒了更高优先级任务
 * 功能介绍：通知 CPU1 发送数据已就绪，同时释放 CPU0 画布读租用
 * 使用说明：GDMA 中断上下文调用，驱动已同步目标缓存
 */
bool Board::OnSubmitCopyDone(async_memcpy_handle_t, async_memcpy_event_t*, void* arg)
{
    auto* self = static_cast<Board*>(arg);
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(self->submit_copy_done_, &wake);
    xSemaphoreGiveFromISR(self->tx_ready_sem_, &wake);
    return wake == pdTRUE;
}

/*
 * 函数名称：Board::StartBackgroundCopy
 * 输入参数：dst，画布；src，当前缸底图，均为一整帧
 * 返回参数：是否成功排入 GDMA
 * 功能介绍：在模拟更新期间预取底图到画布
 * 使用说明：切缸处理后调用，驱动 FIFO 保证先完成上一帧对画布的读操作
 */
bool Board::StartBackgroundCopy(uint16_t* dst, const uint16_t* src)
{
    return frame_copy_ && esp_async_memcpy(frame_copy_, dst, const_cast<uint16_t*>(src),
        kFrameBytes, OnBackgroundCopyDone, background_copy_done_) == ESP_OK;
}

/*
 * 函数名称：Board::FinishBackgroundCopy
 * 输入参数：started，本帧底图是否交给 GDMA
 * 返回参数：无
 * 功能介绍：等待底图写入和上一帧的画布读取都结束
 * 使用说明：模拟更新后、开始绘制前调用，回退 CPU 拷贝时也须调用
 */
void Board::FinishBackgroundCopy(bool started)
{
    if (started)
    {
        xSemaphoreTake(background_copy_done_, portMAX_DELAY);
    }
    if (submit_copy_pending_)
    {
        xSemaphoreTake(submit_copy_done_, portMAX_DELAY);
        submit_copy_pending_ = false;
    }
}

/*
 * 函数名称：Board::FlushWorkerTask
 * 输入参数：arg，Board 实例
 * 返回参数：无
 * 功能介绍：扫描并发送脏区，累计实际排入 SPI DMA 的像素和各阶段耗时
 * 使用说明：CPU1 刷屏任务入口，末段 DMA 可与下一帧重叠
 */
void Board::FlushWorkerTask(void* arg)
{
    auto* self = static_cast<Board*>(arg);
    while (true)
    {
        if (xSemaphoreTake(self->tx_ready_sem_, portMAX_DELAY) == pdTRUE)
        {
            const int64_t frame_start_us = esp_timer_get_time();
            FlushStats frame_stats = {};
            const bool full = self->force_full_refresh_;
            self->force_full_refresh_ = false;

            for (int y = 0; y < BOARD_LCD_HEIGHT; y += kStripLines)
            {
                const int64_t diff_start_us = esp_timer_get_time();
                const int lines = std::min(kStripLines, BOARD_LCD_HEIGHT - y);
                constexpr int kColBlocks = 5;
                constexpr int kWordsPerRow = BOARD_LCD_WIDTH / 2;
                constexpr int kWordsPerBlock = kWordsPerRow / kColBlocks;
                constexpr int kMergeGapPx = 32;
                static_assert(BOARD_LCD_WIDTH % (2 * kColBlocks) == 0);
                struct Span {
                    int first = BOARD_LCD_WIDTH;
                    int last = -1;
                };
                Span blocks[kColBlocks];
                if (full)
                {
                    blocks[0] = {0, BOARD_LCD_WIDTH - 1};
                }
                else
                {
                    for (int row = 0; row < lines; ++row)
                    {
                        const auto* cur32 = reinterpret_cast<const uint32_t*>(
                            self->async_tx_buf_ + (y + row) * BOARD_LCD_WIDTH);
                        const auto* prev32 = reinterpret_cast<const uint32_t*>(
                            self->prev_tx_buf_ + (y + row) * BOARD_LCD_WIDTH);
                        for (int block = 0; block < kColBlocks; ++block)
                        {
                            auto& span = blocks[block];
                            const int end = (block + 1) * kWordsPerBlock;
                            for (int w = block * kWordsPerBlock; w < end; ++w)
                            {
                                if (cur32[w] != prev32[w])
                                {
                                    // 一个 32 位字含两个像素，传输起点和宽度天然对齐。
                                    span.first = std::min(span.first, w * 2);
                                    span.last = std::max(span.last, w * 2 + 1);
                                }
                            }
                        }
                    }
                }

                Span segments[kColBlocks];
                int segment_count = 0;
                int previous_block = -2;
                for (int block = 0; block < kColBlocks; ++block)
                {
                    const auto& span = blocks[block];
                    if (span.first > span.last)
                    {
                        continue;
                    }
                    if (segment_count && (block == previous_block + 1 ||
                        span.first - segments[segment_count - 1].last - 1 < kMergeGapPx))
                    {
                        segments[segment_count - 1].last = span.last;
                    }
                    else
                    {
                        segments[segment_count++] = span;
                    }
                    previous_block = block;
                }
                int64_t pack_start_us = esp_timer_get_time();
                frame_stats.diff_us += pack_start_us - diff_start_us;

                for (int segment = 0; segment < segment_count; ++segment)
                {
                    const int min_x = segments[segment].first;
                    const int max_x = segments[segment].last;
                    const int dirty_w = max_x - min_x + 1;
                    const int dirty_words = dirty_w >> 1;

                    const int cur_buf = self->dma_buf_idx_;
                    uint32_t* dst32 = reinterpret_cast<uint32_t*>(self->dma_strip_buf_[cur_buf]);

                    // 仅拷贝并交换脏矩形像素到内部 DMA 缓冲，同时更新 prev_tx_buf_
                    for (int row = 0; row < lines; ++row)
                    {
                        const uint32_t* src32 = reinterpret_cast<const uint32_t*>(
                            self->async_tx_buf_ + (y + row) * BOARD_LCD_WIDTH + min_x);
                        uint32_t* prev32 = reinterpret_cast<uint32_t*>(
                            self->prev_tx_buf_ + (y + row) * BOARD_LCD_WIDTH + min_x);
                        for (int w = 0; w < dirty_words; ++w)
                        {
                            const uint32_t v = src32[w];
                            prev32[w] = v;
                            *dst32++ = ((v & 0x00FF00FFU) << 8) | ((v & 0xFF00FF00U) >> 8);
                        }
                    }

                    const int64_t dma_wait_start_us = esp_timer_get_time();
                    frame_stats.pack_us += dma_wait_start_us - pack_start_us;
                    xSemaphoreTake(self->dma_done_sem_, portMAX_DELAY);
                    frame_stats.dma_wait_us += esp_timer_get_time() - dma_wait_start_us;
                    const esp_err_t err = esp_lcd_panel_draw_bitmap(
                        self->panel_, min_x, y, min_x + dirty_w, y + lines,
                        self->dma_strip_buf_[cur_buf]);
                    if (err != ESP_OK)
                    {
                        // prev_tx_buf_ 已写入，下一帧全刷才能重新与面板同步。
                        self->force_full_refresh_ = true;
                        xSemaphoreGive(self->dma_done_sem_);
                        ESP_LOGE(kTag, "LCD strip submit failed: %s", esp_err_to_name(err));
                        break;
                    }
                    frame_stats.dirty_px += dirty_w * lines;
                    self->dma_buf_idx_ ^= 1;
                    pack_start_us = esp_timer_get_time();
                }
                if (self->force_full_refresh_)
                {
                    break;
                }
            }
            frame_stats.total_us = esp_timer_get_time() - frame_start_us;
            portENTER_CRITICAL(&self->flush_stats_lock_);
            ++self->flush_stats_.frames;
            self->flush_stats_.diff_us += frame_stats.diff_us;
            self->flush_stats_.pack_us += frame_stats.pack_us;
            self->flush_stats_.dma_wait_us += frame_stats.dma_wait_us;
            self->flush_stats_.total_us += frame_stats.total_us;
            self->flush_stats_.dirty_px += frame_stats.dirty_px;
            portEXIT_CRITICAL(&self->flush_stats_lock_);
            // 所有脏区像素已脱离 async_tx_buf_，安全释放给 CPU0；且跨帧严格交替 dma_buf_idx_ 防冲突
            xSemaphoreGive(self->tx_idle_sem_);
        }
    }
}

/*
 * 函数名称：Board::SubmitFrameAsync
 * 输入参数：rgb565_buf、width、height，整帧像素与尺寸；wait_us，可选的等待耗时输出
 * 返回参数：ESP_OK 或提交错误
 * 功能介绍：等待异步发送缓冲可用，拷贝帧后通知刷屏任务
 * 使用说明：CPU0 渲染完成后调用，允许 wait_us 为空
 */
esp_err_t Board::SubmitFrameAsync(const uint16_t* rgb565_buf, int width, int height,
                                  int64_t* wait_us)
{
    if (wait_us)
    {
        *wait_us = 0;
    }
    if (!async_flush_ready_)
    {
        return FlushFrame(rgb565_buf, width, height);
    }
    if (!rgb565_buf || width != BOARD_LCD_WIDTH || height != BOARD_LCD_HEIGHT)
    {
        return ESP_ERR_INVALID_ARG;
    }
    const int64_t wait_start_us = wait_us ? esp_timer_get_time() : 0;
    xSemaphoreTake(tx_idle_sem_, portMAX_DELAY);
    if (wait_us)
    {
        *wait_us = esp_timer_get_time() - wait_start_us;
    }
    if (frame_copy_ && esp_async_memcpy(frame_copy_, async_tx_buf_,
        const_cast<uint16_t*>(rgb565_buf), kFrameBytes, OnSubmitCopyDone, this) == ESP_OK)
    {
        submit_copy_pending_ = true;
        return ESP_OK;
    }
    std::memcpy(async_tx_buf_, rgb565_buf, kFrameBytes);
    xSemaphoreGive(tx_ready_sem_);
    return ESP_OK;
}

/*
 * 函数名称：Board::TakeFlushStats
 * 输入参数：无
 * 返回参数：自上次读取以来 CPU1 已处理帧的累计统计
 * 功能介绍：在同一临界区内读取并清零统计
 * 使用说明：由 CPU0 在帧率日志窗口结束时调用
 */
FlushStats Board::TakeFlushStats()
{
    portENTER_CRITICAL(&flush_stats_lock_);
    const FlushStats stats = flush_stats_;
    flush_stats_ = {};
    portEXIT_CRITICAL(&flush_stats_lock_);
    return stats;
}

esp_err_t Board::InitTouch() {
    if (i2c_master_probe(i2c_bus_, ESP_LCD_TOUCH_IO_I2C_FT5x06_ADDRESS, 30) != ESP_OK) {
        ESP_LOGW(kTag, "Touch FT6336/DFT6336G not found at 0x%02X",
                 ESP_LCD_TOUCH_IO_I2C_FT5x06_ADDRESS);
        return ESP_ERR_NOT_FOUND;
    }

    // 安装共享 GPIO ISR 服务（若其他驱动已安装则返回 ESP_ERR_INVALID_STATE，直接忽略）。
    const esp_err_t isr_err = gpio_install_isr_service(0);
    if (isr_err != ESP_OK && isr_err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(kTag, "gpio_install_isr_service failed: %s", esp_err_to_name(isr_err));
    }

    touch_int_sem_ = xSemaphoreCreateBinary();
    touch_tap_queue_ = xQueueCreate(8, sizeof(TouchPoint));

    esp_lcd_panel_io_handle_t touch_io = nullptr;
    esp_lcd_panel_io_i2c_config_t touch_io_cfg = {};
    touch_io_cfg.dev_addr = ESP_LCD_TOUCH_IO_I2C_FT5x06_ADDRESS;
    touch_io_cfg.control_phase_bytes = 1;
    touch_io_cfg.dc_bit_offset = 0;
    touch_io_cfg.lcd_cmd_bits = 8;
    touch_io_cfg.lcd_param_bits = 0;
    touch_io_cfg.flags.disable_control_phase = 1;
    touch_io_cfg.scl_speed_hz = BOARD_I2C_FREQ_HZ;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c_bus_, &touch_io_cfg, &touch_io));

    esp_lcd_touch_config_t touch_cfg = {};
    touch_cfg.x_max = BOARD_LCD_HEIGHT;  // 物理 240
    touch_cfg.y_max = BOARD_LCD_WIDTH;   // 物理 320
    touch_cfg.rst_gpio_num = BOARD_TOUCH_RST_PIN;
    touch_cfg.int_gpio_num = BOARD_TOUCH_INT_PIN;
    touch_cfg.levels.reset = 0;
    touch_cfg.levels.interrupt = 0;
    touch_cfg.flags.swap_xy = BOARD_LCD_SWAP_XY;
    touch_cfg.flags.mirror_x = BOARD_LCD_MIRROR_X;
    touch_cfg.flags.mirror_y = BOARD_LCD_MIRROR_Y;
    touch_cfg.interrupt_callback = OnTouchInterrupt;

    esp_err_t err = esp_lcd_touch_new_i2c_ft5x06(touch_io, &touch_cfg, &touch_);
    if (err == ESP_OK) {
        // 确保 INT 引脚具有上拉，避免悬空干扰。
        gpio_set_pull_mode(BOARD_TOUCH_INT_PIN, GPIO_PULLUP_ONLY);

        // esp_lcd_touch_ft5x06 默认把 THGROUP 写到 70，对小屏 FT6336 偏钝；调低到 28 提升轻点灵敏度。
        const uint8_t th_group = 28;
        const uint8_t th_peak = 40;
        esp_lcd_panel_io_tx_param(touch_io, 0x80, &th_group, 1);
        esp_lcd_panel_io_tx_param(touch_io, 0x81, &th_peak, 1);

        // 启动独立高响应触摸任务（放 CPU1，不阻塞 CPU0 渲染，确保快速轻点零漏点）。
        xTaskCreatePinnedToCore(TouchWorkerTask, "touch_irq", 2560, this, 6, nullptr, 1);

        ESP_LOGI(kTag, "DFT6336G/FT6336 touch initialized at 0x%02X (GPIO%d IRQ + queue)",
                 ESP_LCD_TOUCH_IO_I2C_FT5x06_ADDRESS, static_cast<int>(BOARD_TOUCH_INT_PIN));
    }
    return err;
}

void IRAM_ATTR Board::OnTouchInterrupt(esp_lcd_touch_handle_t /*tp*/) {
    auto& self = Board::GetInstance();
    if (!self.touch_int_sem_) return;
    BaseType_t hp_task_woken = pdFALSE;
    xSemaphoreGiveFromISR(self.touch_int_sem_, &hp_task_woken);
    if (hp_task_woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

void Board::TouchWorkerTask(void* arg) {
    auto* self = static_cast<Board*>(arg);
    bool was_pressed = false;
    int64_t last_tap_us = 0;

    while (true) {
        // 未按下时等待 INT 下降沿中断唤醒（25 ms 兜底防漏），按住时 12 ms 跟踪抬手边沿。
        const TickType_t wait_ticks = pdMS_TO_TICKS(was_pressed ? 12 : 25);
        xSemaphoreTake(self->touch_int_sem_, wait_ticks);

        TouchPoint pt{};
        if (self->touch_ && esp_lcd_touch_read_data(self->touch_) == ESP_OK) {
            esp_lcd_touch_point_data_t data[1] = {};
            uint8_t count = 0;
            if (esp_lcd_touch_get_data(self->touch_, data, &count, 1) == ESP_OK && count > 0) {
                pt.pressed = true;
                pt.x = data[0].x;
                pt.y = data[0].y;
            }
        }

        portENTER_CRITICAL(&self->touch_state_lock_);
        self->latest_touch_ = pt;
        portEXIT_CRITICAL(&self->touch_state_lock_);

        if (pt.pressed && !was_pressed) {
            const int64_t now_us = esp_timer_get_time();
            // 50 ms 去抖，防止单次电容抖动误触发两次，同时支持快速连点。
            if (now_us - last_tap_us >= 50000) {
                last_tap_us = now_us;
                if (self->touch_tap_queue_) {
                    if (xQueueSend(self->touch_tap_queue_, &pt, 0) != pdTRUE) {
                        TouchPoint dropped{};
                        xQueueReceive(self->touch_tap_queue_, &dropped, 0);
                        xQueueSend(self->touch_tap_queue_, &pt, 0);
                    }
                }
            }
        }
        was_pressed = pt.pressed;
    }
}

esp_err_t Board::InitBootButton() {
    gpio_config_t io_conf = {};
    io_conf.pin_bit_mask = (1ULL << BOARD_BOOT_BTN_PIN);
    io_conf.mode = GPIO_MODE_INPUT;
    io_conf.pull_up_en = GPIO_PULLUP_ENABLE;
    io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io_conf.intr_type = GPIO_INTR_DISABLE;
    return gpio_config(&io_conf);
}

esp_err_t Board::FlushFrame(const uint16_t* rgb565_buf, int width, int height) {
    if (!panel_ || !rgb565_buf || width != BOARD_LCD_WIDTH || height != BOARD_LCD_HEIGHT) {
        return ESP_ERR_INVALID_ARG;
    }

    int buf_idx = 0;
    for (int y = 0; y < height; y += kStripLines) {
        const int lines = std::min(kStripLines, height - y);
        const int count = width * lines;
        const uint16_t* src = rgb565_buf + y * width;
        uint16_t* dst = dma_strip_buf_[buf_idx];

        // 转换字节序到 SPI 大端 RGB565，同时允许上一条 DMA 在后台并行发送
        for (int i = 0; i < count; ++i) {
            dst[i] = __builtin_bswap16(src[i]);
        }

        xSemaphoreTake(dma_done_sem_, portMAX_DELAY);
        esp_err_t err = esp_lcd_panel_draw_bitmap(panel_, 0, y, width, y + lines, dst);
        if (err != ESP_OK) {
            xSemaphoreGive(dma_done_sem_);
            return err;
        }
        buf_idx ^= 1;
    }

    // 等待最后一条 DMA 完成，保证调用返回后帧发送彻底结束
    xSemaphoreTake(dma_done_sem_, portMAX_DELAY);
    xSemaphoreGive(dma_done_sem_);
    return ESP_OK;
}

TouchPoint Board::ReadTouch() {
    portENTER_CRITICAL(&touch_state_lock_);
    const TouchPoint pt = latest_touch_;
    portEXIT_CRITICAL(&touch_state_lock_);
    return pt;
}

bool Board::PopTouchTap(TouchPoint& out) {
    if (!touch_tap_queue_) {
        return false;
    }
    return xQueueReceive(touch_tap_queue_, &out, 0) == pdTRUE;
}

bool Board::IsBootButtonPressed() const {
    return gpio_get_level(BOARD_BOOT_BTN_PIN) == 0;
}

}  // namespace bsp
