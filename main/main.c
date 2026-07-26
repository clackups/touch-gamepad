/*
 * Touch Gamepad application entry point.
 *
 * Boot sequence:
 *   1. Initialize NVS and load the persisted configuration.
 *   2. Bring up the display, LVGL UI and the touch controller.
 *   3. Start the selected gamepad transport (BLE, or USB on capable boards).
 *   4. Poll touch input, turn completed gestures into gamepad reports, and open
 *      or drive the configuration menu on the unlock sequence.
 *
 * The gesture engine and persistence live in touch_gamepad.c; this file owns
 * the hardware wiring and the runtime event loop.
 *
 * ASCII only. See AGENTS.md.
 */
#include "touch_gamepad.h"

#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "display.h"
#include "gamepad_backend.h"
#include "touchpad.h"
#include "ui.h"
#include "waveshare_board.h"

static const char *TAG = "app_main";

#define APP_POLL_INTERVAL_MS 20
#define APP_TAP_ZONE_COUNT 4

typedef struct {
    bool active;
    uint8_t finger_count;
    touch_gamepad_point_t start[TOUCHPAD_MAX_POINTS];
    touch_gamepad_point_t last[TOUCHPAD_MAX_POINTS];
} app_touch_tracker_t;

/*
 * Live gameplay input state. Buttons and the joystick are driven in real time:
 * a zone is held for as long as a finger rests on it and the joystick tracks the
 * finger continuously, so the HID report mirrors the actual touch state instead
 * of firing only when the finger lifts.
 */
/*
 * zone_binding[] tracks which tap binding is currently held for each upper-half
 * zone: -1 when no finger rests on it, 0 when a single finger holds the zone's
 * one-finger button, and 1 when two or more fingers hold its two-finger button.
 * Each zone owns two configurable buttons (tap_buttons[zone * 2 + binding]), so
 * the count of fingers inside the zone selects which of the two is pressed.
 *
 * The joystick is one-finger only: it tracks the first finger resting in the
 * lower joystick area and ignores any additional fingers. joystick_active is
 * true while a finger drives it. show_dx/show_dy cache the vector last drawn on
 * the UI so a stationary finger does not re-invalidate the joystick every poll.
 */
typedef struct {
    int8_t zone_binding[APP_TAP_ZONE_COUNT];
    bool joystick_active;
    int8_t axis_x;
    int8_t axis_y;
    int16_t show_dx;
    int16_t show_dy;
} app_live_state_t;

static touch_gamepad_config_t s_config;
static touch_gamepad_config_t s_draft;
static touch_gamepad_config_t s_mapping_backup;
static touch_gamepad_menu_state_t s_menu;
static touch_gamepad_gesture_state_t s_gesture_state;
static app_live_state_t s_live;
static const touch_gamepad_board_preset_t *s_preset;
/* Resolved on-screen geometry for the active layout. Recomputed whenever the
 * layout changes so gameplay classification matches what the UI draws. */
static touch_gamepad_layout_geometry_t s_geometry;
/* Cached effective two-finger state (board supports it AND user enabled it).
 * When false, a zone with any number of fingers presses its one-finger button. */
static bool s_two_finger_active;

/* Recompute the layout geometry from the active config and mirror it to the UI
 * so the tap zones and joystick are drawn where gameplay expects them. The
 * display and touch controller are switched to the layout's orientation
 * (portrait, or landscape for the "sides" layout on capable boards) first so the
 * UI is positioned in the same frame gameplay classifies touches against. */
static void app_apply_layout(void)
{
    const bool landscape = touch_gamepad_layout_is_landscape(s_preset, s_config.layout);

    touch_gamepad_set_active_layout(s_config.layout);
    touch_gamepad_compute_layout(s_preset, s_config.layout, &s_geometry);
    display_set_layout_orientation(landscape);
    touchpad_set_orientation(landscape);
    ui_set_layout(&s_config, s_preset);
}

/* Recompute the effective two-finger state from the active config and mirror it
 * to the UI so the tap zones show the right assignments. */
static void app_apply_two_finger(void)
{
    s_two_finger_active = touch_gamepad_two_finger_active(&s_config, s_preset);
    ui_set_two_finger_enabled(s_two_finger_active);
}

/* Reset the live gameplay state so no zone or the joystick is considered held. */
static void app_live_state_reset(void)
{
    memset(&s_live, 0, sizeof(s_live));
    for (uint8_t zone = 0; zone < APP_TAP_ZONE_COUNT; ++zone) {
        s_live.zone_binding[zone] = -1;
    }
    s_live.show_dx = INT16_MIN;
    s_live.show_dy = INT16_MIN;
}

/* Gamepad button configured for a zone's one-finger (binding 0) or two-finger
 * (binding 1) hold. */
static uint8_t app_zone_button(uint8_t zone, int8_t binding)
{
    return s_config.tap_buttons[(zone * 2U) + (uint8_t)binding];
}

/* Slide axis binding for the lower-half joystick. */
static const touch_gamepad_axis_binding_t *app_slide_binding(void)
{
    return &s_config.joystick_slide;
}

/* Zero the joystick slide axes on the backend. */
static void app_slide_binding_center(void)
{
    const touch_gamepad_axis_binding_t *axes = app_slide_binding();

    if (axes->axis_x >= 0) {
        gamepad_backend_set_axis((uint8_t)axes->axis_x, 0);
    }
    if (axes->axis_y >= 0) {
        gamepad_backend_set_axis((uint8_t)axes->axis_y, 0);
    }
}

static int8_t app_scale_axis(int16_t delta, uint16_t span)
{
    if (span == 0U) {
        return 0;
    }

    int32_t value = ((int32_t)delta * 127) / (int32_t)(span / 2U);

    /* Amplify or dampen the response by the configured joystick sensitivity so
     * higher levels react more strongly to the same finger movement. */
    value = (value * (int32_t)touch_gamepad_sensitivity_scale_percent(s_config.joystick_sensitivity)) / 100;

    if (value > 127) {
        value = 127;
    } else if (value < -127) {
        value = -127;
    }
    return (int8_t)value;
}

/* Re-center the joystick axes and hide its indicator. */
static void app_joystick_center(void)
{
    if (s_live.joystick_active) {
        app_slide_binding_center();
    }
    s_live.axis_x = 0;
    s_live.axis_y = 0;
    s_live.joystick_active = false;
    /* Invalidate the cached vector so the next touch always redraws it, even if
     * the finger lands at the same offset the joystick was last shown at. */
    s_live.show_dx = INT16_MIN;
    s_live.show_dy = INT16_MIN;
    ui_hide_joystick();
}

/* Release every held button and the joystick, transmitting once if needed. */
static void app_gameplay_release_all(void)
{
    bool changed = false;

    for (uint8_t zone = 0; zone < APP_TAP_ZONE_COUNT; ++zone) {
        if (s_live.zone_binding[zone] >= 0) {
            gamepad_backend_set_button(app_zone_button(zone, s_live.zone_binding[zone]), false);
            s_live.zone_binding[zone] = -1;
            ui_set_zone_active(zone, false);
            changed = true;
        }
    }

    if (s_live.joystick_active) {
        app_joystick_center();
        changed = true;
    }

    if (changed) {
        gamepad_backend_send();
    }
}

/*
 * Translate the current set of touch points into live button and joystick state
 * (menu closed only). Fingers in the top tap band press their zone's button; the
 * number of fingers resting inside a zone selects the one-finger or two-finger
 * binding for that zone. The joystick is one-finger only: it tracks the first
 * finger found in the lower joystick area (any additional fingers there are
 * ignored) and drives the joystick slide axes from that finger's distance to the
 * fixed central point.
 */
static void app_gameplay_update(const touch_gamepad_point_t *points, uint8_t count)
{
    uint8_t zone_fingers[APP_TAP_ZONE_COUNT] = { 0, 0, 0, 0 };
    bool joystick_touched = false;
    touch_gamepad_point_t joystick = { 0, 0 };

    for (uint8_t i = 0; i < count; ++i) {
        bool in_joystick = false;
        const int8_t zone = touch_gamepad_layout_hit(&s_geometry, points[i].x, points[i].y, &in_joystick);

        if ((zone >= 0) && (zone < APP_TAP_ZONE_COUNT)) {
            if (zone_fingers[zone] < 0xFFU) {
                zone_fingers[zone]++;
            }
        } else if (in_joystick && !joystick_touched) {
            /* One-finger joystick: latch onto the first joystick-area finger and
             * ignore any others. */
            joystick_touched = true;
            joystick = points[i];
        }
    }

    bool changed = false;

    for (uint8_t zone = 0; zone < APP_TAP_ZONE_COUNT; ++zone) {
        /* No finger: -1. With two-finger active, one finger selects binding 0 and
         * two or more fingers select binding 1 (the zone's two-finger button).
         * When two-finger input is disabled or unsupported, any finger count
         * presses the zone's one-finger button (binding 0). */
        int8_t desired;
        if (zone_fingers[zone] == 0U) {
            desired = -1;
        } else if (s_two_finger_active && (zone_fingers[zone] >= 2U)) {
            desired = 1;
        } else {
            desired = 0;
        }
        const int8_t current = s_live.zone_binding[zone];

        if (desired != current) {
            if (current >= 0) {
                gamepad_backend_set_button(app_zone_button(zone, current), false);
            }
            if (desired >= 0) {
                gamepad_backend_set_button(app_zone_button(zone, desired), true);
            }
            s_live.zone_binding[zone] = desired;
            ui_set_zone_active(zone, desired >= 0);
            changed = true;
        }
    }

    if (joystick_touched) {
        const int16_t center_x = (int16_t)(s_geometry.joystick.x + (s_geometry.joystick.w / 2));
        const int16_t center_y = (int16_t)(s_geometry.joystick.y + (s_geometry.joystick.h / 2));
        const int16_t delta_x = (int16_t)(joystick.x - center_x);
        const int16_t delta_y = (int16_t)(joystick.y - center_y);
        const int8_t value_x = app_scale_axis(delta_x, (uint16_t)s_geometry.joystick.w);
        const int8_t value_y = app_scale_axis(delta_y, (uint16_t)s_geometry.joystick.h);

        if (!s_live.joystick_active || (value_x != s_live.axis_x) || (value_y != s_live.axis_y)) {
            const touch_gamepad_axis_binding_t *binding = app_slide_binding();
            if (binding->axis_x >= 0) {
                gamepad_backend_set_axis((uint8_t)binding->axis_x, value_x);
            }
            if (binding->axis_y >= 0) {
                gamepad_backend_set_axis((uint8_t)binding->axis_y, value_y);
            }
            s_live.axis_x = value_x;
            s_live.axis_y = value_y;
            changed = true;
        }
        s_live.joystick_active = true;

        /* Only redraw the joystick vector when it actually moves so a stationary
         * finger does not re-invalidate the surface on every poll. */
        if ((delta_x != s_live.show_dx) || (delta_y != s_live.show_dy)) {
            s_live.show_dx = delta_x;
            s_live.show_dy = delta_y;
            ui_show_joystick(delta_x, delta_y);
        }
    } else if (s_live.joystick_active) {
        app_joystick_center();
        changed = true;
    }

    if (changed) {
        gamepad_backend_send();
    }
}

static void app_switch_transport(void)
{
    esp_err_t err = gamepad_backend_start(s_config.transport_mode);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Transport start failed: %s", esp_err_to_name(err));
        return;
    }
    ui_set_status(s_config.transport_mode, gamepad_backend_connected());
}

static void app_close_menu(void)
{
    s_menu.open = false;
    ui_hide_menu();
}

/* Persist the edited draft, apply live side effects and leave the menu. */
static void app_menu_save(void)
{
    const touch_gamepad_transport_t previous_transport = s_config.transport_mode;

    s_config = s_draft;
    esp_err_t err = touch_gamepad_config_save(&s_config);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Config save failed: %s", esp_err_to_name(err));
    }

    ui_set_theme(s_config.theme);
    ui_set_screen_updates(!s_config.disable_screen_updates);
    app_apply_two_finger();
    app_apply_layout();
    ui_set_zone_bindings(&s_config);
    /*
     * Redraw the status line so it reflects the current connection state after
     * the menu closes; screen updates may have just been re-enabled while it was
     * frozen, leaving a stale value.
     */
    ui_set_status(s_config.transport_mode, gamepad_backend_connected());
    if (s_config.transport_mode != previous_transport) {
        app_switch_transport();
    }
    touch_gamepad_log_configuration(&s_config);
    app_close_menu();
    ESP_LOGI(TAG, "Menu saved");
}

/* Drop the draft edits and leave the menu, restoring the previewed theme. */
static void app_menu_cancel(void)
{
    ui_set_theme(s_config.theme);
    app_close_menu();
    ESP_LOGI(TAG, "Menu cancelled");
}

static void app_handle_menu_result(touch_gamepad_menu_result_t result)
{
    switch (result) {
    case TOUCH_GAMEPAD_MENU_RESULT_THEME_CHANGED:
        ui_set_theme(s_draft.theme);
        ui_show_menu(&s_menu, &s_draft, s_preset);
        break;
    case TOUCH_GAMEPAD_MENU_RESULT_CHANGED:
        ui_show_menu(&s_menu, &s_draft, s_preset);
        break;
    case TOUCH_GAMEPAD_MENU_RESULT_RESET_DEFAULTS:
        /* The draft was reset to factory defaults; re-preview the default theme
         * and redraw the (possibly reordered) menu rows. */
        ui_set_theme(s_draft.theme);
        ui_show_menu(&s_menu, &s_draft, s_preset);
        break;
    case TOUCH_GAMEPAD_MENU_RESULT_OPEN_MAPPING:
        s_mapping_backup = s_draft;
        s_menu.screen = TOUCH_GAMEPAD_MENU_SCREEN_MAPPING;
        s_menu.selected = 0U;
        ui_show_menu(&s_menu, &s_draft, s_preset);
        break;
    case TOUCH_GAMEPAD_MENU_RESULT_REPAIR:
        if (s_draft.transport_mode == TOUCH_GAMEPAD_TRANSPORT_BLE) {
            gamepad_backend_restart_pairing();
        }
        ui_show_menu(&s_menu, &s_draft, s_preset);
        break;
    case TOUCH_GAMEPAD_MENU_RESULT_SAVE:
        if (s_menu.screen == TOUCH_GAMEPAD_MENU_SCREEN_MAPPING) {
            /* Keep the mapping edits in the draft and return to the main menu. */
            s_menu.screen = TOUCH_GAMEPAD_MENU_SCREEN_MAIN;
            s_menu.selected = 0U;
            ui_show_menu(&s_menu, &s_draft, s_preset);
        } else {
            app_menu_save();
        }
        break;
    case TOUCH_GAMEPAD_MENU_RESULT_CANCEL:
        if (s_menu.screen == TOUCH_GAMEPAD_MENU_SCREEN_MAPPING) {
            /* Discard the mapping edits made since entering the sub-menu. */
            s_draft = s_mapping_backup;
            s_menu.screen = TOUCH_GAMEPAD_MENU_SCREEN_MAIN;
            s_menu.selected = 0U;
            ui_show_menu(&s_menu, &s_draft, s_preset);
        } else {
            app_menu_cancel();
        }
        break;
    case TOUCH_GAMEPAD_MENU_RESULT_NONE:
    default:
        break;
    }
}

static void app_handle_gesture(const touch_gamepad_gesture_event_t *event)
{
    if (event->type == TOUCH_GAMEPAD_GESTURE_OPEN_MENU) {
        if (s_menu.open) {
            /* The unlock sequence closes the menu, discarding any draft edits. */
            app_menu_cancel();
        } else {
            /* Drop any held button/joystick input before entering the menu. */
            app_gameplay_release_all();
            s_draft = s_config;
            touch_gamepad_menu_open(&s_menu);
            ui_show_menu(&s_menu, &s_draft, s_preset);
            ESP_LOGI(TAG, "Menu opened");
        }
        return;
    }

    if (s_menu.open) {
        /*
         * The configuration menu is driven by one-finger taps only. A tap on a
         * row selects it: choice rows rotate their value depending on whether
         * the left or right half of the row was tapped, action rows run their
         * action. A one-finger slide scrolls tall menus.
         */
        if ((event->type == TOUCH_GAMEPAD_GESTURE_TAP) && (event->finger_count == 1U)) {
            uint8_t row = 0;
            int8_t direction = 0;
            if (ui_menu_hit_test(event->tap_x, event->tap_y, &row, &direction)) {
                const touch_gamepad_menu_result_t result =
                    touch_gamepad_menu_tap_row(&s_menu, &s_draft, s_preset, row, direction);
                app_handle_menu_result(result);
            }
        } else if (event->type == TOUCH_GAMEPAD_GESTURE_SLIDE) {
            ui_menu_scroll(event->delta_y);
        }
        return;
    }

    /*
     * During gameplay, buttons and the joystick are driven in real time by
     * app_gameplay_update(); completed-gesture events other than the menu
     * unlock sequence handled above are intentionally ignored here.
     */
}

static void app_process_release(app_touch_tracker_t *tracker)
{
    touch_gamepad_touch_frame_t frame;
    touch_gamepad_gesture_event_t event;

    memset(&frame, 0, sizeof(frame));
    frame.finger_count = tracker->finger_count;
    for (uint8_t i = 0; i < tracker->finger_count && i < 2U; ++i) {
        frame.start[i] = tracker->start[i];
        frame.end[i] = tracker->last[i];
    }

    if (touch_gamepad_detect_gesture(&s_gesture_state, &frame, &event)) {
        app_handle_gesture(&event);
    }
}

static void app_event_loop(void)
{
    app_touch_tracker_t tracker;
    memset(&tracker, 0, sizeof(tracker));

    /*
     * Remember the connection state last shown on the status line so it can be
     * refreshed as soon as the backend connects or disconnects. Without this the
     * label was only updated on finger release, so the screen could keep showing
     * "waiting" long after a host had connected (and vice versa).
     */
    bool last_connected = gamepad_backend_connected();

    for (;;) {
        touch_gamepad_point_t points[TOUCHPAD_MAX_POINTS];
        const uint8_t count = touchpad_read(points);

        const bool connected = gamepad_backend_connected();
        if (connected != last_connected) {
            last_connected = connected;
            ui_set_status(s_config.transport_mode, connected);
        }

        if (count > 0U) {
            if (!tracker.active) {
                tracker.active = true;
                tracker.finger_count = count;
                for (uint8_t i = 0; i < count; ++i) {
                    tracker.start[i] = points[i];
                    tracker.last[i] = points[i];
                }
            } else {
                for (uint8_t i = 0; i < count && i < TOUCHPAD_MAX_POINTS; ++i) {
                    if (i >= tracker.finger_count) {
                        /*
                         * A finger that lands after the initial touch-down.
                         * Record its starting position so multi-finger taps are
                         * measured from where each finger actually touched down;
                         * otherwise its start stays at the origin and the tap is
                         * misread as a large slide, which breaks two-finger tap
                         * gestures such as menu activation.
                         */
                        tracker.start[i] = points[i];
                    }
                    tracker.last[i] = points[i];
                }
                if (count > tracker.finger_count) {
                    tracker.finger_count = count;
                }
            }
        } else if (tracker.active) {
            app_process_release(&tracker);
            memset(&tracker, 0, sizeof(tracker));
            ui_set_status(s_config.transport_mode, gamepad_backend_connected());
        }

        /*
         * Drive buttons and the joystick from the live touch state every poll so
         * the HID report tracks press, hold and release in real time. When the
         * menu is open, gameplay input is suspended (and already released on
         * open).
         */
        if (!s_menu.open) {
            app_gameplay_update(points, count);
        }

        vTaskDelay(pdMS_TO_TICKS(APP_POLL_INTERVAL_MS));
    }
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    s_preset = touch_gamepad_get_board_preset();
    ESP_ERROR_CHECK(touch_gamepad_config_load(&s_config));
    touch_gamepad_menu_init(&s_menu);
    memset(&s_gesture_state, 0, sizeof(s_gesture_state));
    app_live_state_reset();

    if (!s_preset->supports_usb && s_config.transport_mode == TOUCH_GAMEPAD_TRANSPORT_USB) {
        s_config.transport_mode = TOUCH_GAMEPAD_TRANSPORT_BLE;
        ESP_ERROR_CHECK(touch_gamepad_config_save(&s_config));
    }

    ESP_LOGI(TAG, "Board preset: %s (%ux%u, USB %s)",
             s_preset->board_name, s_preset->screen_width, s_preset->screen_height,
             s_preset->supports_usb ? "yes" : "no");
    touch_gamepad_log_configuration(&s_config);

    ESP_ERROR_CHECK(waveshare_board_bringup());
    ESP_ERROR_CHECK(display_init(NULL));
    /* Apply the persisted layout's orientation before the UI is built so the
     * first frame is rendered in the correct (portrait or landscape) frame. */
    touch_gamepad_set_active_layout(s_config.layout);
    display_set_layout_orientation(touch_gamepad_layout_is_landscape(s_preset, s_config.layout));
    ESP_ERROR_CHECK(ui_init(&s_config, s_preset));
    /* Apply the effective two-finger state so the tap zones start with the
     * correct one/two-finger label layout for this board and configuration. */
    app_apply_two_finger();
    /* Resolve the layout geometry and position the tap zones / joystick. */
    app_apply_layout();
    ui_set_zone_bindings(&s_config);
    err = touchpad_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Touch init failed (%s); continuing without touch input",
                 esp_err_to_name(err));
    }

    err = gamepad_backend_start(s_config.transport_mode);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Falling back to BLE transport");
        s_config.transport_mode = TOUCH_GAMEPAD_TRANSPORT_BLE;
        ESP_ERROR_CHECK(gamepad_backend_start(s_config.transport_mode));
    }
    ui_set_status(s_config.transport_mode, gamepad_backend_connected());

    /*
     * Apply the "disable screen updates" preference last so the initial gameplay
     * layout and status are drawn once before updates are (optionally) frozen.
     */
    ui_set_screen_updates(!s_config.disable_screen_updates);

    ESP_LOGI(TAG, "Entering touch event loop");
    app_event_loop();
}
