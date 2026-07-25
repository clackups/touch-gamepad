/*
 * Waveshare ESP32-S3-Touch-LCD-3.5B board bring-up.
 *
 * The 3.5B powers its AXS15231B display and touch controller from an AXP2101
 * PMIC and gates the display reset through a TCA9554 I/O expander, both on the
 * shared touch I2C bus. Until the PMIC rails are up and the reset is released the
 * panel and touch controller do not respond, so this must run before display and
 * touch init.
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
 * Program the AXP2101 power rails and release the display reset through the
 * TCA9554 expander. On non-Waveshare boards this is a no-op that returns ESP_OK.
 * If a device cannot be reached the function logs a warning and still returns
 * ESP_OK so the firmware boots for debugging.
 */
esp_err_t waveshare_board_bringup(void);

/*
 * Return the shared I2C master bus that waveshare_board_bringup() created for the
 * on-board AXP2101 PMIC and TCA9554 expander, or NULL when there is no such bus
 * (non-Waveshare board, or the bus could not be created). The touch driver reuses
 * this handle so the on-board devices and the touch controller share one bus.
 * Ownership stays with this module; callers must not delete the returned bus.
 */
i2c_master_bus_handle_t waveshare_board_get_i2c_bus(void);

#ifdef __cplusplus
}
#endif
