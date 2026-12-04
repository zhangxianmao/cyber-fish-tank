#pragma once

#include <driver/gpio.h>

// ============================================================================
// 小智 ESP32-S3 开发套件 (quandong-s3-dev) 硬件引脚定义
// ============================================================================

// Display: ILI9341 SPI2 (横屏 320x240)
#define BOARD_LCD_SPI_HOST        SPI2_HOST
#define BOARD_LCD_SCK_PIN         GPIO_NUM_12
#define BOARD_LCD_MOSI_PIN        GPIO_NUM_11
#define BOARD_LCD_CS_PIN          GPIO_NUM_10
#define BOARD_LCD_DC_PIN          GPIO_NUM_46
#define BOARD_LCD_RST_PIN         GPIO_NUM_NC
// 40 MHz 为 ILI9341 绝对稳定上限（80 MHz 会导致屏幕地址错乱跳屏），配合 CPU1 智能脏区局部刷新实现高帧率
#define BOARD_LCD_PCLK_HZ         (40 * 1000 * 1000)

#define BOARD_LCD_WIDTH           320
#define BOARD_LCD_HEIGHT          240
#define BOARD_LCD_SWAP_XY         true
#define BOARD_LCD_MIRROR_X        true
#define BOARD_LCD_MIRROR_Y        false
#define BOARD_LCD_INVERT_COLOR    true

// Backlight: PWM (高电平有效)
#define BOARD_LCD_BL_PIN          GPIO_NUM_45
#define BOARD_LCD_BL_INVERT       false

// Shared I2C0 (DFT6336G/FT6336 触摸 + ES8311 音频 Codec)
#define BOARD_I2C_PORT            I2C_NUM_0
#define BOARD_I2C_SCL_PIN         GPIO_NUM_15
#define BOARD_I2C_SDA_PIN         GPIO_NUM_16
#define BOARD_I2C_FREQ_HZ         (400 * 1000)

// Touch: DFT6336G / FT6336 (0x38, 低电平中断)
#define BOARD_TOUCH_INT_PIN       GPIO_NUM_17
#define BOARD_TOUCH_RST_PIN       GPIO_NUM_NC

// Button: 板载 BOOT 键
#define BOARD_BOOT_BTN_PIN        GPIO_NUM_0

// Audio (预留，按需启用音效)
#define BOARD_AUDIO_PA_EN_PIN     GPIO_NUM_1   // 低电平使能功放
#define BOARD_AUDIO_MCLK_PIN      GPIO_NUM_4
#define BOARD_AUDIO_BCLK_PIN      GPIO_NUM_5
#define BOARD_AUDIO_DIN_PIN       GPIO_NUM_6
#define BOARD_AUDIO_WS_PIN        GPIO_NUM_7
#define BOARD_AUDIO_DOUT_PIN      GPIO_NUM_8

// ESP32-S3 GDMA 访问外部 RAM 使用整条 64 字节缓存线。
inline constexpr unsigned kFrameCopyAlignment = 64;
