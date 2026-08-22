/*
 * Board hardware definitions for the supported ESP32-S3 touch panels.
 *
 * The three presets use different display and touch controllers:
 *   - Guition ESP32-S3-4848S040: 480x480 ST7701 RGB panel + GT911 I2C touch.
 *   - Waveshare ESP32-S3-Touch-LCD-3.5B: 320x480 (portrait) AXS15231B QSPI panel
 *     + AXS15231B I2C touch, with an AXP2101 PMIC and a TCA9554 I/O expander on
 *     the shared touch I2C bus.
 *   - Waveshare ESP32-S3-Touch-LCD-7: 800x480 (landscape) plain RGB panel (no
 *     command interface) + GT911 I2C touch, with a CH422G I/O expander on the
 *     shared touch I2C bus gating the backlight and the touch reset line.
 *
 * The pin numbers below come from the vendor reference designs and community
 * projects linked in README.md. They are centralized here so a single edit
 * adapts the firmware to a wiring revision.
 *
 * ASCII only. See AGENTS.md.
 */
#pragma once

#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(CONFIG_TOUCH_GAMEPAD_BOARD_GUITION4848S040)

#define BOARD_NAME "Guition ESP32-S3-4848S040"

/* 480x480 square RGB panel. */
#define BOARD_LCD_H_RES 480
#define BOARD_LCD_V_RES 480
#define BOARD_LCD_BITS_PER_PIXEL 16

/* Backlight control (active high). */
#define BOARD_LCD_BL_GPIO 38
#define BOARD_LCD_BL_ON_LEVEL 1

/* ST7701 3-wire SPI initialization bus (bit-banged by the ST7701 component). */
#define BOARD_LCD_SPI_CS_GPIO 39
#define BOARD_LCD_SPI_SCK_GPIO 48
#define BOARD_LCD_SPI_SDA_GPIO 47

/* RGB parallel control signals. */
#define BOARD_LCD_DE_GPIO 18
#define BOARD_LCD_VSYNC_GPIO 17
#define BOARD_LCD_HSYNC_GPIO 16
#define BOARD_LCD_PCLK_GPIO 21
#define BOARD_LCD_DISP_GPIO (-1)

/*
 * RGB565 data lines in data_gpio_nums[] order: B0..B4, G0..G5, R0..R4.
 * These match the Guition ESP32-S3-4848S040 PCB routing confirmed across the
 * Espressif ESP32_Display_Panel test, the fasmide bootstrap, ESPHome, LovyanGFX
 * and the pljakobs driver (B0 = GPIO4, R0 = GPIO11).
 */
#define BOARD_LCD_DATA_GPIOS { 4, 5, 6, 7, 15, 8, 20, 3, 46, 9, 10, 11, 12, 13, 14, 0 }

/*
 * RGB panel timing. The ST7701 latches pixel data on the rising edge of PCLK,
 * so pclk_active_neg must be 0; driving it as 1 samples every pixel half a clock
 * off and produces scrambled colored lines. 12 MHz with these porches matches
 * the known-good ESPHome/native-IDF configurations for this panel.
 */
#define BOARD_LCD_PCLK_HZ (12 * 1000 * 1000)
#define BOARD_LCD_HSYNC_PULSE_WIDTH 8
#define BOARD_LCD_HSYNC_BACK_PORCH 20
#define BOARD_LCD_HSYNC_FRONT_PORCH 10
#define BOARD_LCD_VSYNC_PULSE_WIDTH 8
#define BOARD_LCD_VSYNC_BACK_PORCH 10
#define BOARD_LCD_VSYNC_FRONT_PORCH 10
#define BOARD_LCD_PCLK_ACTIVE_NEG 0

/* GT911 touch controller on I2C. */
#define BOARD_TOUCH_I2C_SDA_GPIO 19
#define BOARD_TOUCH_I2C_SCL_GPIO 45
#define BOARD_TOUCH_INT_GPIO (-1)
#define BOARD_TOUCH_RST_GPIO (-1)

/*
 * Whole-screen orientation. The panel is mounted so that its native scan puts
 * the USB port on the side; rotating the displayed image 90 degrees clockwise
 * moves the USB port to the top. The ST7701 RGB controller cannot rotate in
 * hardware, so the rotation is done in software: LVGL renders into the logical
 * (upright) frame and esp_lvgl_port rotates each flushed area onto the panel
 * (see display.c), while the GT911 touch coordinates are rotated by the same
 * amount in the opposite direction (see touchpad.c) so touch and image stay
 * aligned. The panel is square (480x480) so the logical resolution is
 * unchanged. Set to 0 to display the panel in its native orientation.
 */
#define BOARD_DISPLAY_ROTATE_CW90 1

#elif defined(CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_35B)

#define BOARD_NAME "Waveshare ESP32-S3-Touch-LCD-3.5B"

/*
 * The Waveshare ESP32-S3-Touch-LCD-3.5B carries a 320x480 AXS15231B panel. The
 * panel is addressed in its native portrait orientation (column range 320, row
 * range 480), so the firmware runs it portrait: 320 wide by 480 tall.
 */
#define BOARD_LCD_H_RES 320
#define BOARD_LCD_V_RES 480
#define BOARD_LCD_BITS_PER_PIXEL 16

/*
 * Backlight is a plain GPIO PWM/output on this board (active high); it is not
 * gated behind the I/O expander. All pins below match the official Waveshare
 * esp32-s3-touch-lcd-3.5b board support package.
 */
#define BOARD_LCD_BL_GPIO 6
#define BOARD_LCD_BL_ON_LEVEL 1

/*
 * AXS15231B QSPI display bus on SPI2_HOST. The controller is driven over a
 * 4-data-line quad SPI interface; there is no separate D/C line (commands carry
 * it in the 32-bit command phase) and the reset line is not wired to an
 * ESP32-S3 GPIO (it is released by the PMIC / expander bring-up).
 */
#define BOARD_LCD_QSPI_HOST 1 /* SPI2_HOST (spi_host_device_t enum value 1) */
#define BOARD_LCD_QSPI_CS_GPIO 12
#define BOARD_LCD_QSPI_CLK_GPIO 5
#define BOARD_LCD_QSPI_D0_GPIO 1
#define BOARD_LCD_QSPI_D1_GPIO 2
#define BOARD_LCD_QSPI_D2_GPIO 3
#define BOARD_LCD_QSPI_D3_GPIO 4
#define BOARD_LCD_RST_GPIO (-1)
#define BOARD_LCD_QSPI_PCLK_HZ (40 * 1000 * 1000)

/*
 * AXS15231B capacitive touch controller shares the I2C bus with the AXP2101
 * PMIC (0x34) and the TCA9554 I/O expander (0x20). The reset and interrupt lines
 * are not wired to ESP32-S3 GPIOs.
 */
#define BOARD_TOUCH_I2C_SDA_GPIO 8
#define BOARD_TOUCH_I2C_SCL_GPIO 7
#define BOARD_TOUCH_INT_GPIO (-1)
#define BOARD_TOUCH_RST_GPIO (-1)

/*
 * Touch-to-display orientation. The image is rotated 180 degrees in software
 * (see axs_flush_full() in display.c) so that the panel reads upright with the
 * USB port at the top. The AXS15231B touch axes are mapped to match that
 * rotated frame: mirror_y aligns the vertical axis with the flipped rows and
 * mirror_x aligns the horizontal axis with the flipped columns. Without this the
 * touch and display run opposite (e.g. tapping the right side would trigger the
 * controls on the left side).
 */
#define BOARD_TOUCH_SWAP_XY 0
#define BOARD_TOUCH_MIRROR_X 1
#define BOARD_TOUCH_MIRROR_Y 1

/* On-board I2C devices that gate power and reset for the display and touch. */
#define BOARD_AXP2101_I2C_ADDR 0x34
#define BOARD_TCA9554_I2C_ADDR 0x20

#elif defined(CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_7)

#define BOARD_NAME "Waveshare ESP32-S3-Touch-LCD-7"

/*
 * The Waveshare ESP32-S3-Touch-LCD-7 carries an 800x480 landscape RGB panel.
 * Unlike the other two boards it has no command interface at all (no 3-wire SPI
 * and no QSPI): it is a plain RGB TFT cell driven purely by the RGB timing
 * signals, so display.c talks to it with the bare esp_lcd_rgb_panel driver and
 * no vendor init sequence. Both screen layouts are drawn in this native
 * landscape orientation (see the board preset in touch_gamepad.c) instead of
 * rotating one of them to portrait, so no software rotation is required for
 * either the display or the touch controller.
 */
#define BOARD_LCD_H_RES 800
#define BOARD_LCD_V_RES 480
#define BOARD_LCD_BITS_PER_PIXEL 16

/*
 * The backlight is gated through the CH422G I/O expander (EXIO2), not a plain
 * GPIO, so there is no BOARD_LCD_BL_GPIO to drive; waveshare_board.c turns it on
 * over I2C (see waveshare_board_backlight_on()).
 */
#define BOARD_LCD_BL_GPIO (-1)
#define BOARD_LCD_BL_ON_LEVEL 1

/* RGB parallel control signals. */
#define BOARD_LCD_DE_GPIO 5
#define BOARD_LCD_VSYNC_GPIO 3
#define BOARD_LCD_HSYNC_GPIO 46
#define BOARD_LCD_PCLK_GPIO 7
#define BOARD_LCD_DISP_GPIO (-1)

/*
 * RGB565 data lines in data_gpio_nums[] order: B0..B4, G0..G5, R0..R4. These
 * match the official Waveshare ESP32-S3-Touch-LCD-7 ESP-IDF board support
 * package (examples/ESP-IDF/09_lvgl_v9_demo/components/waveshare_rgb_lcd_port.h
 * in the waveshareteam/ESP32-S3-Touch-LCD-7 GitHub repository).
 */
#define BOARD_LCD_DATA_GPIOS { 14, 38, 18, 17, 10, 39, 0, 45, 48, 47, 21, 1, 2, 42, 41, 40 }

/*
 * RGB panel timing, taken from the same vendor reference. This panel has no
 * command interface, so there is no pclk-edge constraint imposed by a display
 * controller; pclk_active_neg = 1 matches the vendor-verified example.
 */
#define BOARD_LCD_PCLK_HZ (16 * 1000 * 1000)
#define BOARD_LCD_HSYNC_PULSE_WIDTH 4
#define BOARD_LCD_HSYNC_BACK_PORCH 8
#define BOARD_LCD_HSYNC_FRONT_PORCH 8
#define BOARD_LCD_VSYNC_PULSE_WIDTH 4
#define BOARD_LCD_VSYNC_BACK_PORCH 8
#define BOARD_LCD_VSYNC_FRONT_PORCH 8
#define BOARD_LCD_PCLK_ACTIVE_NEG 1

/*
 * GT911 touch controller on the I2C bus shared with the CH422G expander. The
 * esp_lcd_touch reset/interrupt lines are not used (both -1): the vendor
 * bring-up sequence resets the GT911 through a combination of a real ESP32-S3
 * GPIO (BOARD_TOUCH_GT911_RESET_GPIO below) and the CH422G EXIO1 line before the
 * touch driver is created (see waveshare_board.c), matching the official
 * waveshare_esp32_s3_touch_reset() sequence.
 */
#define BOARD_TOUCH_I2C_SDA_GPIO 8
#define BOARD_TOUCH_I2C_SCL_GPIO 9
#define BOARD_TOUCH_INT_GPIO (-1)
#define BOARD_TOUCH_RST_GPIO (-1)

/* Real ESP32-S3 GPIO pulsed low as part of the GT911 reset sequence, alongside
 * the CH422G EXIO1 line. See waveshare_board.c. */
#define BOARD_TOUCH_GT911_RESET_GPIO 4

/*
 * CH422G I/O expander pseudo-addresses. The chip has no register byte: instead
 * each function is selected by which of these fixed I2C addresses is written
 * (0x24 the mode/system register that enables the expander outputs, 0x38 the
 * output register whose bits drive EXIO0..EXIO7). Not configurable.
 */
#define BOARD_CH422G_MODE_I2C_ADDR 0x24
#define BOARD_CH422G_OUTPUT_I2C_ADDR 0x38

#else
#error "No touch-gamepad board preset selected in Kconfig"
#endif

#ifdef __cplusplus
}
#endif
