/*
 * Display bring-up plus the LVGL port. The panel family depends on the board
 * preset: ST7701 480x480 RGB on Guition, plain 800x480 RGB on Waveshare LCD-7,
 * AXS15231B 320x480 QSPI on Waveshare 3.5B.
 *
 * ASCII only. See AGENTS.md.
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "esp_lcd_types.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Initialize the RGB panel, its backlight and the LVGL port. On success the
 * caller receives the active LVGL display handle. LVGL calls must be guarded by
 * display_lock()/display_unlock() when made outside the LVGL task.
 */
esp_err_t display_init(lv_display_t **out_display);

/* Grab the LVGL port mutex. timeout_ms < 0 waits forever. */
bool display_lock(int timeout_ms);

/* Release the LVGL port mutex. */
void display_unlock(void);

/*
 * Select the panel orientation for the active screen layout. When landscape is
 * true the logical frame is rotated so the panel's long edge is horizontal
 * (used by the "4 buttons on the sides" layout); when false the native frame is
 * used. This is a no-op on boards whose panel orientation does not change per
 * layout (e.g. the square Guition panel).
 */
void display_set_layout_orientation(bool landscape);

#ifdef __cplusplus
}
#endif
