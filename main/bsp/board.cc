#include "board.h"
#include "board_config.h"

#include <algorithm>
#include <driver/gpio.h>
#include <driver/ledc.h>
#include <driver/spi_master.h>
#include <esp_heap_caps.h>
#include <esp_lcd_ili9341.h>
#include <esp_lcd_touch_ft5x06.h>
#include <esp_log.h>

namespace bsp {

namespace {

constexpr const char* kTag = "BSP";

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
    return ESP_OK;
}

esp_err_t Board::InitTouch() {
    if (i2c_master_probe(i2c_bus_, ESP_LCD_TOUCH_IO_I2C_FT5x06_ADDRESS, 30) != ESP_OK) {
        ESP_LOGW(kTag, "Touch FT6336/DFT6336G not found at 0x%02X",
                 ESP_LCD_TOUCH_IO_I2C_FT5x06_ADDRESS);
        return ESP_ERR_NOT_FOUND;
    }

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

    esp_err_t err = esp_lcd_touch_new_i2c_ft5x06(touch_io, &touch_cfg, &touch_);
    if (err == ESP_OK) {
        ESP_LOGI(kTag, "DFT6336G/FT6336 touch initialized at 0x%02X",
                 ESP_LCD_TOUCH_IO_I2C_FT5x06_ADDRESS);
    }
    return err;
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
    TouchPoint pt{};
    if (!touch_) {
        return pt;
    }
    if (esp_lcd_touch_read_data(touch_) != ESP_OK) {
        return pt;
    }
    esp_lcd_touch_point_data_t data[1] = {};
    uint8_t count = 0;
    if (esp_lcd_touch_get_data(touch_, data, &count, 1) == ESP_OK && count > 0) {
        pt.pressed = true;
        pt.x = data[0].x;
        pt.y = data[0].y;
    }
    return pt;
}

bool Board::IsBootButtonPressed() const {
    return gpio_get_level(BOARD_BOOT_BTN_PIN) == 0;
}

}  // namespace bsp
