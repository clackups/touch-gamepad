# AGENTS.md

## Scope

This repository is an ESP-IDF 6.x project for ESP32-S3 touch display boards that
emulate a BLE or USB gamepad.

## Current board presets

- Guition ESP32-S3-4848S040: BLE only (validated, primary target). 480x480
  ST7701 RGB panel with a GT911 touch controller.
- Waveshare ESP32-S3-Touch-LCD-3.5B: BLE or USB (untested on hardware). 320x480
  AXS15231B panel driven over QSPI in portrait orientation, with an AXS15231B
  touch controller, an AXP2101 PMIC and a TCA9554 I/O expander on the shared
  touch I2C bus.
- Waveshare ESP32-S3-Touch-LCD-7: BLE or USB (untested on hardware). 800x480
  plain RGB panel (no command interface) driven in its native landscape
  orientation, with a GT911 touch controller and a CH422G I/O expander on the
  shared touch I2C bus gating the backlight and the touch reset line.

## Source layout

- `main/main.c`: boot sequence and the touch event loop.
- `main/touch_gamepad.c` / `main/touch_gamepad.h`: board presets, gesture engine,
  menu state machine, and NVS-backed configuration.
- `main/boards.h`: per-board display and touch pin assignments.
- `main/display.c` / `main/display.h`: panel and LVGL port bring-up (ST7701 RGB
  on Guition, plain RGB on Waveshare LCD-7, AXS15231B QSPI on Waveshare 3.5B).
- `main/touchpad.c` / `main/touchpad.h`: touch controller wrapper (GT911 on
  Guition and Waveshare LCD-7, AXS15231B on Waveshare 3.5B).
- `main/waveshare_board.c` / `main/waveshare_board.h`: I2C bring-up for the
  Waveshare boards' on-board expanders/PMIC (AXP2101 + TCA9554 on the 3.5B,
  CH422G on the LCD-7); a no-op on Guition.
- `main/ui.c` / `main/ui.h`: LVGL tap zones, slide surface, menu and mapping UI.
- `main/gamepad_hid.h`: shared HID report descriptor and report struct.
- `main/gamepad_backend.c` / `main/gamepad_backend.h`: transport dispatcher.
- `main/ble_gamepad.c` / `main/ble_gamepad.h`: BLE HID backend (Bluedroid + esp_hid).
- `main/usb_gamepad.c` / `main/usb_gamepad.h`: USB HID backend (TinyUSB).
- `main/idf_component.yml`: managed component dependencies.

## Implementation notes

- Support selectable screen layouts (config->layout), chosen on the "Screen
  layout" menu row. "4 buttons on top" places the four tap zones in a 2x2 grid
  across the top third with the joystick in the bottom two thirds. "4 buttons on
  the sides" places two tap zones on the left border and two on the right border
  with the joystick occupying the whole-height middle column, sized to 70% of
  the screen width. The "sides" layout is drawn in landscape on boards whose
  preset sets sides_layout_landscape (the Waveshare 3.5B): the effective
  width/height swap the panel axes and display.c / touchpad.c rotate the panel
  and touch 90 degrees at runtime (display_set_layout_orientation() /
  touchpad_set_orientation()), while the "top" layout stays portrait. The square
  Guition panel and the landscape Waveshare LCD-7 panel both keep their native
  orientation for every layout instead (sides_layout_landscape stays false).
  Zone/joystick
  geometry is resolved centrally by touch_gamepad_compute_layout()/
  touch_gamepad_layout_hit() (using touch_gamepad_effective_screen_size() for the
  landscape swap) so the gesture code and the UI agree.
- Keep the tap zones mapped so touching a zone presses its bound button and
  lifting the finger releases it (real-time hold), and the zone lights up while
  held. Each zone shows its current assignments: the one-finger button on the
  left and the two-finger button on the right.
- Keep the joystick area mapped to a one-finger analog joystick: a fixed central
  point, axes proportional to the finger's distance from the center, and a drawn
  vector from the center to the touch point. The joystick tracks a single finger
  (additional joystick-area fingers are ignored). Re-center on release.
- Preserve the menu unlock sequence: lower-left, upper-left, upper-right,
  lower-right.
- Drive the menu with one-finger taps only: tapping a choice row's left or right
  half rotates its value, tapping an action row runs it. Keep the main menu rows
  limited to transport mode, theme selection, screen layout, screen-updates
  toggle, mapping, BLE pairing reset, and the Save/Cancel actions unless
  requirements change. Menu edits apply to a draft copy and are only persisted to
  NVS on Save.
- Support a "Screen updates" setting that, when off, freezes the live gameplay
  screen (tap-zone highlights, joystick vector, status line) without affecting
  gameplay or HID output; the menu overlay must still render so it can be toggled
  back on.
- Allow the menu list to scroll (one-finger slide) when it is taller than the
  screen so every row remains reachable.
- Store runtime configuration in NVS so gesture mappings and theme changes
  survive a reboot.
- The three boards use different display and touch controllers (see the board
  presets above); keep the shared HID report descriptor identical across the BLE
  and USB transports regardless of board.
- Only compile the USB backend when the board exposes a USB device port
  (`CONFIG_TOUCH_GAMEPAD_ENABLE_USB`).

## Source file rule

Use ASCII characters only in every source file in this repository.
