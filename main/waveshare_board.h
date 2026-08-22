/*
 * Waveshare board bring-up (ESP32-S3-Touch-LCD-3.5B and ESP32-S3-Touch-LCD-7).
 *
 * The 3.5B powers its AXS15231B display and touch controller from an AXP2101
 * PMIC and gates the display reset through a TCA9554 I/O expander, both on the
 * shared touch I2C bus. The LCD-7 instead gates its backlight and GT911 touch
 * reset through a CH422G I/O expander on the same kind of shared bus. Until
 * that bring-up has run the panel and/or touch controller do not respond, so
 * this must run before display and touch init.
 *
 * ASCII only. See AGENTS.md.
 */
#pragma once

#include "esp_err.h"
#include "driver/i2c_master.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Run the board-specific power/reset bring-up: program the AXP2101 rails and
 * release the display reset through the TCA9554 expander on the 3.5B, or reset
 * the GT911 through the CH422G expander on the LCD-7. On the Guition board (no
 * such devices) this is a no-op that returns ESP_OK. If a device cannot be
 * reached the function logs a warning and still returns ESP_OK so the firmware
 * boots for debugging.
 */
esp_err_t waveshare_board_bringup(void);

/*
 * Return the shared I2C master bus that waveshare_board_bringup() created for
 * the on-board power/expander devices, or NULL when there is no such bus
 * (Guition board, or the bus could not be created). The touch driver reuses
 * this handle so the on-board devices and the touch controller share one bus.
 * Ownership stays with this module; callers must not delete the returned bus.
 */
i2c_master_bus_handle_t waveshare_board_get_i2c_bus(void);

/*
 * Turn the backlight on where it is gated through an I/O expander rather than a
 * plain GPIO (the LCD-7's CH422G EXIO2). On every other board this is a no-op
 * that returns ESP_OK; those boards drive BOARD_LCD_BL_GPIO directly from
 * display.c instead.
 */
esp_err_t waveshare_board_backlight_on(void);

#ifdef __cplusplus
}
#endif
