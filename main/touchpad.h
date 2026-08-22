/*
 * Capacitive touch input (GT911 on Guition and Waveshare LCD-7, AXS15231B on
 * Waveshare 3.5B).
 *
 * ASCII only. See AGENTS.md.
 */
#pragma once

#include <stdint.h>

#include "esp_err.h"

#include "touch_gamepad.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TOUCHPAD_MAX_POINTS 2

/* Initialize the I2C bus and the touch controller. */
esp_err_t touchpad_init(void);

/*
 * Select the touch coordinate frame for the active screen layout. When
 * landscape is true the reported points are rotated into the 480x320 landscape
 * frame used by the "sides" layout (matching display_set_layout_orientation);
 * when false the native portrait frame is used. No-op on boards whose touch
 * frame does not change per layout.
 */
void touchpad_set_orientation(bool landscape);

/*
 * Read the currently pressed points. Returns the number of active touch points
 * (0..TOUCHPAD_MAX_POINTS) and fills points[] with their coordinates.
 */
uint8_t touchpad_read(touch_gamepad_point_t points[TOUCHPAD_MAX_POINTS]);

#ifdef __cplusplus
}
#endif
