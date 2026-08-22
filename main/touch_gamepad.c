#include "touch_gamepad.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#define TOUCH_GAMEPAD_NVS_NAMESPACE "touchgp"
#define TOUCH_GAMEPAD_NVS_KEY "config"
#define TOUCH_GAMEPAD_CONFIG_VERSION 4U
#define TOUCH_GAMEPAD_TAP_DISTANCE_LIMIT 32
#define TOUCH_GAMEPAD_SLIDE_DISTANCE_MINIMUM 24
#define TOUCH_GAMEPAD_TAP_DISTANCE_LIMIT_SQUARED (TOUCH_GAMEPAD_TAP_DISTANCE_LIMIT * TOUCH_GAMEPAD_TAP_DISTANCE_LIMIT)
#define TOUCH_GAMEPAD_SLIDE_DISTANCE_MINIMUM_SQUARED (TOUCH_GAMEPAD_SLIDE_DISTANCE_MINIMUM * TOUCH_GAMEPAD_SLIDE_DISTANCE_MINIMUM)
/* Fraction of the screen width given to the joystick area in the "4 buttons on
 * the sides" layout; the two side columns share the remaining width. */
#define TOUCH_GAMEPAD_SIDES_JOYSTICK_WIDTH_PERCENT 70

static const char *TAG = "touch_gamepad";

enum {
    TOUCH_GAMEPAD_CORNER_LOWER_LEFT = 0,
    TOUCH_GAMEPAD_CORNER_UPPER_LEFT,
    TOUCH_GAMEPAD_CORNER_UPPER_RIGHT,
    TOUCH_GAMEPAD_CORNER_LOWER_RIGHT,
    TOUCH_GAMEPAD_CORNER_COUNT,
    TOUCH_GAMEPAD_CORNER_INVALID = 255,
};

typedef struct {
    uint32_t version;
    touch_gamepad_transport_t transport_mode;
    touch_gamepad_theme_t theme;
    touch_gamepad_layout_t layout;
    uint8_t tap_buttons[TOUCH_GAMEPAD_TAP_BINDING_COUNT];
    touch_gamepad_axis_binding_t joystick_slide;
    uint8_t joystick_sensitivity;
    bool disable_screen_updates;
    bool disable_two_finger;
} touch_gamepad_persisted_config_t;

static const uint8_t s_default_tap_buttons[TOUCH_GAMEPAD_TAP_BINDING_COUNT] = {
    0, 1, 2, 3, 4, 5, 6, 7,
};

static const char *const s_button_labels[] = {
    "A",
    "B",
    "X",
    "Y",
    "L1",
    "R1",
    "L2",
    "R2",
    "START",
    "SELECT",
    "L3",
    "R3",
};

#define TOUCH_GAMEPAD_BUTTON_LABEL_COUNT ((uint8_t)(sizeof(s_button_labels) / sizeof(s_button_labels[0])))

#if CONFIG_TOUCH_GAMEPAD_BOARD_GUITION4848S040
static const touch_gamepad_board_preset_t s_guition_preset = {
    .board_name = "Guition ESP32-S3-4848S040",
    .supports_usb = false,
    .supports_multitouch = true,
    .screen_width = CONFIG_TOUCH_GAMEPAD_SCREEN_WIDTH,
    .screen_height = CONFIG_TOUCH_GAMEPAD_SCREEN_HEIGHT,
    .default_transport = TOUCH_GAMEPAD_TRANSPORT_BLE,
    /* Square 480x480 panel: landscape and portrait are identical, so the sides
     * layout keeps the native orientation. */
    .sides_layout_landscape = false,
};
#elif CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_7
static const touch_gamepad_board_preset_t s_waveshare7_preset = {
    .board_name = "Waveshare ESP32-S3-Touch-LCD-7",
    .supports_usb = true,
    .supports_multitouch = true,
    .screen_width = CONFIG_TOUCH_GAMEPAD_SCREEN_WIDTH,
    .screen_height = CONFIG_TOUCH_GAMEPAD_SCREEN_HEIGHT,
    .default_transport = TOUCH_GAMEPAD_TRANSPORT_BLE,
    /* 800x480 landscape panel with no hardware rotation: both layouts keep the
     * native orientation, like the square Guition panel. */
    .sides_layout_landscape = false,
};
#else
static const touch_gamepad_board_preset_t s_waveshare_preset = {
    .board_name = "Waveshare ESP32-S3-Touch-LCD-3.5B",
    .supports_usb = true,
    .supports_multitouch = true,
    .screen_width = CONFIG_TOUCH_GAMEPAD_SCREEN_WIDTH,
    .screen_height = CONFIG_TOUCH_GAMEPAD_SCREEN_HEIGHT,
    .default_transport = TOUCH_GAMEPAD_TRANSPORT_BLE,
    /* 320x480 portrait panel: the sides layout is rendered in landscape. */
    .sides_layout_landscape = true,
};
#endif

/*
 * Layout currently applied to the screen. The gesture engine reads it so raw
 * touch coordinates are interpreted in the same (portrait or landscape) frame
 * the display and touch controller are configured for. Defaults to the portrait
 * "top" layout until app_apply_layout() records the active one.
 */
static touch_gamepad_layout_t s_active_layout = TOUCH_GAMEPAD_LAYOUT_BUTTONS_TOP;

bool touch_gamepad_layout_is_landscape(const touch_gamepad_board_preset_t *preset,
                                       touch_gamepad_layout_t layout)
{
    return (layout == TOUCH_GAMEPAD_LAYOUT_BUTTONS_SIDES) && preset->sides_layout_landscape;
}

void touch_gamepad_effective_screen_size(const touch_gamepad_board_preset_t *preset,
                                         touch_gamepad_layout_t layout,
                                         uint16_t *width, uint16_t *height)
{
    if (touch_gamepad_layout_is_landscape(preset, layout)) {
        *width = preset->screen_height;
        *height = preset->screen_width;
    } else {
        *width = preset->screen_width;
        *height = preset->screen_height;
    }
}

void touch_gamepad_set_active_layout(touch_gamepad_layout_t layout)
{
    s_active_layout = layout;
}

/* Effective logical screen size for the active layout (see
 * touch_gamepad_effective_screen_size). Used by the gesture helpers so corner
 * detection and the tap band match the orientation the touch is reported in. */
static void touch_gamepad_active_screen_size(const touch_gamepad_board_preset_t *preset,
                                             int16_t *width, int16_t *height)
{
    uint16_t w = 0;
    uint16_t h = 0;
    touch_gamepad_effective_screen_size(preset, s_active_layout, &w, &h);
    *width = (int16_t)w;
    *height = (int16_t)h;
}

static uint8_t touch_gamepad_identify_corner(const touch_gamepad_point_t *point, const touch_gamepad_board_preset_t *preset)
{
    int16_t width = 0;
    int16_t height = 0;
    touch_gamepad_active_screen_size(preset, &width, &height);
    const int16_t margin = CONFIG_TOUCH_GAMEPAD_CORNER_MARGIN;

    if ((point->x <= margin) && (point->y >= (height - margin))) {
        return TOUCH_GAMEPAD_CORNER_LOWER_LEFT;
    }

    if ((point->x <= margin) && (point->y <= margin)) {
        return TOUCH_GAMEPAD_CORNER_UPPER_LEFT;
    }

    if ((point->x >= (width - margin)) && (point->y <= margin)) {
        return TOUCH_GAMEPAD_CORNER_UPPER_RIGHT;
    }

    if ((point->x >= (width - margin)) && (point->y >= (height - margin))) {
        return TOUCH_GAMEPAD_CORNER_LOWER_RIGHT;
    }

    return TOUCH_GAMEPAD_CORNER_INVALID;
}

static bool touch_gamepad_is_tap(const touch_gamepad_touch_frame_t *frame)
{
    uint8_t index;

    for (index = 0; index < frame->finger_count; ++index) {
        const int16_t delta_x = frame->end[index].x - frame->start[index].x;
        const int16_t delta_y = frame->end[index].y - frame->start[index].y;
        const int32_t distance_squared = ((int32_t)delta_x * delta_x) + ((int32_t)delta_y * delta_y);

        if (distance_squared > TOUCH_GAMEPAD_TAP_DISTANCE_LIMIT_SQUARED) {
            return false;
        }
    }

    return true;
}

/* Height of the tap-zone band in the active layout's effective frame. Matches
 * touch_gamepad_tap_area_height() for portrait layouts and follows the swapped
 * height in landscape so the corner/slide gating stays consistent with the
 * frame the touch is reported in. */
static int16_t touch_gamepad_active_tap_height(const touch_gamepad_board_preset_t *preset)
{
    int16_t width = 0;
    int16_t height = 0;
    touch_gamepad_active_screen_size(preset, &width, &height);
    return (int16_t)(height / 3);
}

static uint8_t touch_gamepad_upper_half_zone(const touch_gamepad_point_t *point, const touch_gamepad_board_preset_t *preset)
{
    int16_t width = 0;
    int16_t height = 0;
    touch_gamepad_active_screen_size(preset, &width, &height);
    const int16_t tap_height = (int16_t)(height / 3);
    const int16_t row_height = (int16_t)(tap_height / 2);
    const int16_t column_width = (int16_t)(width / 2);
    const uint8_t row = (point->y >= row_height) ? 1U : 0U;
    const uint8_t column = (point->x >= column_width) ? 1U : 0U;

    return (uint8_t)((row * 2U) + column);
}

static bool touch_gamepad_all_points_in_upper_half(const touch_gamepad_touch_frame_t *frame,
                                                   const touch_gamepad_board_preset_t *preset)
{
    const int16_t tap_height = touch_gamepad_active_tap_height(preset);
    uint8_t index;

    for (index = 0; index < frame->finger_count; ++index) {
        if (frame->start[index].y >= tap_height) {
            return false;
        }
    }

    return true;
}

static bool touch_gamepad_all_points_in_lower_half(const touch_gamepad_touch_frame_t *frame,
                                                   const touch_gamepad_board_preset_t *preset)
{
    const int16_t tap_height = touch_gamepad_active_tap_height(preset);
    uint8_t index;

    for (index = 0; index < frame->finger_count; ++index) {
        if (frame->start[index].y < tap_height) {
            return false;
        }
    }

    return true;
}

static void touch_gamepad_copy_persisted_to_runtime(const touch_gamepad_persisted_config_t *persisted,
                                                    touch_gamepad_config_t *config)
{
    config->transport_mode = persisted->transport_mode;
    config->theme = persisted->theme;
    config->layout = persisted->layout;
    memcpy(config->tap_buttons, persisted->tap_buttons, sizeof(config->tap_buttons));
    config->joystick_slide = persisted->joystick_slide;
    config->joystick_sensitivity = persisted->joystick_sensitivity;
    config->disable_screen_updates = persisted->disable_screen_updates;
    config->disable_two_finger = persisted->disable_two_finger;
    config->repair_requested = false;
}

static void touch_gamepad_copy_runtime_to_persisted(const touch_gamepad_config_t *config,
                                                    touch_gamepad_persisted_config_t *persisted)
{
    memset(persisted, 0, sizeof(*persisted));
    persisted->version = TOUCH_GAMEPAD_CONFIG_VERSION;
    persisted->transport_mode = config->transport_mode;
    persisted->theme = config->theme;
    persisted->layout = config->layout;
    memcpy(persisted->tap_buttons, config->tap_buttons, sizeof(config->tap_buttons));
    persisted->joystick_slide = config->joystick_slide;
    persisted->joystick_sensitivity = config->joystick_sensitivity;
    persisted->disable_screen_updates = config->disable_screen_updates;
    persisted->disable_two_finger = config->disable_two_finger;
}

static bool touch_gamepad_axis_pair_is_known(const touch_gamepad_axis_binding_t *binding);

static void touch_gamepad_sanitize_config(touch_gamepad_config_t *config)
{
    const touch_gamepad_board_preset_t *preset = touch_gamepad_get_board_preset();
    size_t index;

    if (config->transport_mode > TOUCH_GAMEPAD_TRANSPORT_USB) {
        ESP_LOGW(TAG, "Invalid stored transport mode %d, restoring default", (int)config->transport_mode);
        config->transport_mode = preset->default_transport;
    }

    if ((!preset->supports_usb) && (config->transport_mode == TOUCH_GAMEPAD_TRANSPORT_USB)) {
        ESP_LOGW(TAG, "Stored USB mode is not supported on %s, forcing BLE", preset->board_name);
        config->transport_mode = TOUCH_GAMEPAD_TRANSPORT_BLE;
    }

    if (config->theme > TOUCH_GAMEPAD_THEME_GREEN_ON_BLACK) {
        ESP_LOGW(TAG, "Invalid stored theme %d, restoring default", (int)config->theme);
#if CONFIG_TOUCH_GAMEPAD_DEFAULT_THEME_GREEN
        config->theme = TOUCH_GAMEPAD_THEME_GREEN_ON_BLACK;
#else
        config->theme = TOUCH_GAMEPAD_THEME_BLUE_ON_BLACK;
#endif
    }

    if (config->layout >= TOUCH_GAMEPAD_LAYOUT_COUNT) {
        ESP_LOGW(TAG, "Invalid stored layout %d, restoring default", (int)config->layout);
        config->layout = TOUCH_GAMEPAD_LAYOUT_BUTTONS_TOP;
    }

    for (index = 0; index < TOUCH_GAMEPAD_TAP_BINDING_COUNT; ++index) {
        if (config->tap_buttons[index] >= TOUCH_GAMEPAD_BUTTON_LABEL_COUNT) {
            ESP_LOGW(TAG,
                     "Invalid stored button index %u for tap binding %u, restoring default",
                     (unsigned)config->tap_buttons[index],
                     (unsigned)index);
            config->tap_buttons[index] = s_default_tap_buttons[index];
        }
    }

    if (!touch_gamepad_axis_pair_is_known(&config->joystick_slide)) {
        ESP_LOGW(TAG, "Invalid stored joystick axis pair %d,%d, restoring default",
                 (int)config->joystick_slide.axis_x, (int)config->joystick_slide.axis_y);
        config->joystick_slide.axis_x = 0;
        config->joystick_slide.axis_y = 1;
    }

    if ((config->joystick_sensitivity < TOUCH_GAMEPAD_SENSITIVITY_MIN) ||
        (config->joystick_sensitivity > TOUCH_GAMEPAD_SENSITIVITY_MAX)) {
        ESP_LOGW(TAG, "Invalid stored joystick sensitivity %u, restoring default",
                 (unsigned)config->joystick_sensitivity);
        config->joystick_sensitivity = TOUCH_GAMEPAD_SENSITIVITY_DEFAULT;
    }
}

const touch_gamepad_board_preset_t *touch_gamepad_get_board_preset(void)
{
#if CONFIG_TOUCH_GAMEPAD_BOARD_GUITION4848S040
    return &s_guition_preset;
#elif CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_7
    return &s_waveshare7_preset;
#else
    return &s_waveshare_preset;
#endif
}

const char *touch_gamepad_transport_name(touch_gamepad_transport_t transport_mode)
{
    return (transport_mode == TOUCH_GAMEPAD_TRANSPORT_USB) ? "USB" : "BLE";
}

int16_t touch_gamepad_tap_area_height(const touch_gamepad_board_preset_t *preset)
{
    /* Tap zones occupy the top third of the screen; the joystick fills the
     * remaining bottom two thirds. */
    return (int16_t)(preset->screen_height / 3U);
}

const char *touch_gamepad_theme_name(touch_gamepad_theme_t theme)
{
    return (theme == TOUCH_GAMEPAD_THEME_GREEN_ON_BLACK) ? "green-on-black" : "blue-on-black";
}

const char *touch_gamepad_layout_name(touch_gamepad_layout_t layout)
{
    return (layout == TOUCH_GAMEPAD_LAYOUT_BUTTONS_SIDES) ? "4 buttons on the sides"
                                                          : "4 buttons on top";
}

void touch_gamepad_compute_layout(const touch_gamepad_board_preset_t *preset,
                                  touch_gamepad_layout_t layout,
                                  touch_gamepad_layout_geometry_t *geometry)
{
    memset(geometry, 0, sizeof(*geometry));

    if (layout == TOUCH_GAMEPAD_LAYOUT_BUTTONS_SIDES) {
        /*
         * "4 buttons on the sides": two zones stacked on the left border, two on
         * the right border, and a whole-height joystick column in the middle
         * that takes 70% of the screen width (the two side columns share the
         * remaining 30%). On boards that opt in (sides_layout_landscape) the
         * layout is drawn in landscape: the effective width/height swap the panel
         * axes and display.c / touchpad.c rotate the panel and touch to match.
         */
        uint16_t eff_w = 0;
        uint16_t eff_h = 0;
        touch_gamepad_effective_screen_size(preset, layout, &eff_w, &eff_h);
        const int16_t width = (int16_t)eff_w;
        const int16_t height = (int16_t)eff_h;
        const int16_t joystick_w = (int16_t)(((int32_t)width * TOUCH_GAMEPAD_SIDES_JOYSTICK_WIDTH_PERCENT) / 100);
        const int16_t col_w = (int16_t)((width - joystick_w) / 2);
        const int16_t top_h = (int16_t)(height / 2);

        geometry->width = eff_w;
        geometry->height = eff_h;

        /* zone 0: left-top, 1: right-top, 2: left-bottom, 3: right-bottom. */
        geometry->zones[0].x = 0;
        geometry->zones[0].y = 0;
        geometry->zones[0].w = col_w;
        geometry->zones[0].h = top_h;

        geometry->zones[1].x = (int16_t)(width - col_w);
        geometry->zones[1].y = 0;
        geometry->zones[1].w = col_w;
        geometry->zones[1].h = top_h;

        geometry->zones[2].x = 0;
        geometry->zones[2].y = top_h;
        geometry->zones[2].w = col_w;
        geometry->zones[2].h = (int16_t)(height - top_h);

        geometry->zones[3].x = (int16_t)(width - col_w);
        geometry->zones[3].y = top_h;
        geometry->zones[3].w = col_w;
        geometry->zones[3].h = (int16_t)(height - top_h);

        geometry->joystick.x = col_w;
        geometry->joystick.y = 0;
        geometry->joystick.w = (int16_t)(width - (2 * col_w));
        geometry->joystick.h = height;
        return;
    }

    /*
     * "4 buttons on top" (default): four tap zones in a 2x2 grid across the top
     * third, joystick filling the bottom two thirds.
     */
    {
        const int16_t width = (int16_t)preset->screen_width;
        const int16_t height = (int16_t)preset->screen_height;
        const int16_t tap_height = touch_gamepad_tap_area_height(preset);
        const int16_t cell_w = (int16_t)(width / 2);
        const int16_t cell_h = (int16_t)(tap_height / 2);

        geometry->width = preset->screen_width;
        geometry->height = preset->screen_height;

        for (uint8_t i = 0; i < TOUCH_GAMEPAD_TAP_ZONE_COUNT; ++i) {
            const int16_t row = (int16_t)(i / 2);
            const int16_t col = (int16_t)(i % 2);
            geometry->zones[i].x = (int16_t)(col * cell_w);
            geometry->zones[i].y = (int16_t)(row * cell_h);
            geometry->zones[i].w = cell_w;
            geometry->zones[i].h = cell_h;
        }

        geometry->joystick.x = 0;
        geometry->joystick.y = tap_height;
        geometry->joystick.w = width;
        geometry->joystick.h = (int16_t)(height - tap_height);
    }
}

static bool touch_gamepad_rect_contains(const touch_gamepad_rect_t *rect, int16_t x, int16_t y)
{
    return (x >= rect->x) && (x < (int16_t)(rect->x + rect->w)) &&
           (y >= rect->y) && (y < (int16_t)(rect->y + rect->h));
}

int8_t touch_gamepad_layout_hit(const touch_gamepad_layout_geometry_t *geometry,
                                int16_t x, int16_t y, bool *in_joystick)
{
    if (in_joystick != NULL) {
        *in_joystick = false;
    }

    for (uint8_t i = 0; i < TOUCH_GAMEPAD_TAP_ZONE_COUNT; ++i) {
        if (touch_gamepad_rect_contains(&geometry->zones[i], x, y)) {
            return (int8_t)i;
        }
    }

    if ((in_joystick != NULL) && touch_gamepad_rect_contains(&geometry->joystick, x, y)) {
        *in_joystick = true;
    }

    return -1;
}

bool touch_gamepad_two_finger_active(const touch_gamepad_config_t *config,
                                     const touch_gamepad_board_preset_t *preset)
{
    return preset->supports_multitouch && !config->disable_two_finger;
}

uint16_t touch_gamepad_sensitivity_scale_percent(uint8_t sensitivity)
{
    /* Percentage multiplier per sensitivity level. Level 3 is the neutral 100%
     * (unchanged from the original scaling); lower levels dampen the response
     * and higher levels amplify it. */
    static const uint16_t percents[TOUCH_GAMEPAD_SENSITIVITY_MAX] = {
        50U, 75U, 100U, 150U, 200U,
    };

    if ((sensitivity < TOUCH_GAMEPAD_SENSITIVITY_MIN) ||
        (sensitivity > TOUCH_GAMEPAD_SENSITIVITY_MAX)) {
        sensitivity = (uint8_t)TOUCH_GAMEPAD_SENSITIVITY_DEFAULT;
    }

    return percents[sensitivity - TOUCH_GAMEPAD_SENSITIVITY_MIN];
}

/* Axis names indexed by the axis number used in an axis binding. */
static const char *const s_axis_names[] = { "X", "Y", "Z", "Rz", "Rx", "Ry" };
#define TOUCH_GAMEPAD_AXIS_NAME_COUNT ((int8_t)(sizeof(s_axis_names) / sizeof(s_axis_names[0])))

/*
 * Candidate joystick axis pairs cycled through by the slide mapping rows.
 * X/Y is the Xbox left stick and Z/Rz the Xbox-native right stick. Hosts that
 * map the pad from the HID report map instead of the fixed Xbox layout usually
 * expect the right stick on Rx/Ry, so that pair is offered as well.
 */
static const touch_gamepad_axis_binding_t s_axis_pairs[] = {
    { 0, 1 }, { 2, 3 }, { 4, 5 }, { 0, 2 }, { 1, 3 },
};
#define TOUCH_GAMEPAD_AXIS_PAIR_COUNT ((uint8_t)(sizeof(s_axis_pairs) / sizeof(s_axis_pairs[0])))

static bool touch_gamepad_axis_pair_is_known(const touch_gamepad_axis_binding_t *binding)
{
    for (uint8_t i = 0; i < TOUCH_GAMEPAD_AXIS_PAIR_COUNT; ++i) {
        if ((s_axis_pairs[i].axis_x == binding->axis_x) && (s_axis_pairs[i].axis_y == binding->axis_y)) {
            return true;
        }
    }

    return false;
}

static void touch_gamepad_rotate_axis_binding(touch_gamepad_axis_binding_t *binding, int8_t direction)
{
    uint8_t index = 0;

    for (uint8_t i = 0; i < TOUCH_GAMEPAD_AXIS_PAIR_COUNT; ++i) {
        if ((s_axis_pairs[i].axis_x == binding->axis_x) && (s_axis_pairs[i].axis_y == binding->axis_y)) {
            index = i;
            break;
        }
    }

    if (direction < 0) {
        index = (uint8_t)((index + TOUCH_GAMEPAD_AXIS_PAIR_COUNT - 1U) % TOUCH_GAMEPAD_AXIS_PAIR_COUNT);
    } else {
        index = (uint8_t)((index + 1U) % TOUCH_GAMEPAD_AXIS_PAIR_COUNT);
    }

    *binding = s_axis_pairs[index];
}

static void touch_gamepad_format_axis_pair(const touch_gamepad_axis_binding_t *binding, char *out, size_t out_len)
{
    const int8_t axis_x = ((binding->axis_x >= 0) && (binding->axis_x < TOUCH_GAMEPAD_AXIS_NAME_COUNT))
                              ? binding->axis_x : 0;
    const int8_t axis_y = ((binding->axis_y >= 0) && (binding->axis_y < TOUCH_GAMEPAD_AXIS_NAME_COUNT))
                              ? binding->axis_y : 1;

    snprintf(out, out_len, "%s/%s", s_axis_names[axis_x], s_axis_names[axis_y]);
}

uint8_t touch_gamepad_button_count(void)
{
    return TOUCH_GAMEPAD_BUTTON_LABEL_COUNT;
}

const char *touch_gamepad_button_label(uint8_t button)
{
    if (button >= TOUCH_GAMEPAD_BUTTON_LABEL_COUNT) {
        return "?";
    }
    return s_button_labels[button];
}

void touch_gamepad_config_set_defaults(touch_gamepad_config_t *config)
{
    const touch_gamepad_board_preset_t *preset = touch_gamepad_get_board_preset();

    memset(config, 0, sizeof(*config));
    config->transport_mode = preset->default_transport;
#if CONFIG_TOUCH_GAMEPAD_DEFAULT_THEME_GREEN
    config->theme = TOUCH_GAMEPAD_THEME_GREEN_ON_BLACK;
#else
    config->theme = TOUCH_GAMEPAD_THEME_BLUE_ON_BLACK;
#endif
    memcpy(config->tap_buttons, s_default_tap_buttons, sizeof(config->tap_buttons));
    config->layout = TOUCH_GAMEPAD_LAYOUT_BUTTONS_TOP;
    config->joystick_slide.axis_x = 0;
    config->joystick_slide.axis_y = 1;
    config->joystick_sensitivity = TOUCH_GAMEPAD_SENSITIVITY_DEFAULT;
    config->disable_screen_updates = false;
    config->disable_two_finger = false;
    config->repair_requested = false;
}

esp_err_t touch_gamepad_config_load(touch_gamepad_config_t *config)
{
    touch_gamepad_persisted_config_t persisted = { 0 };
    nvs_handle_t handle;
    size_t required_size = sizeof(persisted);
    esp_err_t err = nvs_open(TOUCH_GAMEPAD_NVS_NAMESPACE, NVS_READONLY, &handle);

    if (err == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGI(TAG, "No stored config found, using defaults");
        touch_gamepad_config_set_defaults(config);
        return ESP_OK;
    }

    if (err != ESP_OK) {
        return err;
    }

    err = nvs_get_blob(handle, TOUCH_GAMEPAD_NVS_KEY, &persisted, &required_size);
    nvs_close(handle);

    if ((err != ESP_OK) || (required_size != sizeof(persisted)) || (persisted.version != TOUCH_GAMEPAD_CONFIG_VERSION)) {
        ESP_LOGW(TAG,
                 "Stored config invalid (err=%s size=%u version=%u), using defaults",
                 esp_err_to_name(err),
                 (unsigned)required_size,
                 (unsigned)persisted.version);
        touch_gamepad_config_set_defaults(config);
        return ESP_OK;
    }

    touch_gamepad_copy_persisted_to_runtime(&persisted, config);
    touch_gamepad_sanitize_config(config);

    return ESP_OK;
}

esp_err_t touch_gamepad_config_save(const touch_gamepad_config_t *config)
{
    touch_gamepad_persisted_config_t persisted;
    nvs_handle_t handle;

    touch_gamepad_copy_runtime_to_persisted(config, &persisted);
    esp_err_t err = nvs_open(TOUCH_GAMEPAD_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }

    err = nvs_set_blob(handle, TOUCH_GAMEPAD_NVS_KEY, &persisted, sizeof(persisted));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }

    nvs_close(handle);
    return err;
}

bool touch_gamepad_detect_gesture(touch_gamepad_gesture_state_t *state,
                                  const touch_gamepad_touch_frame_t *frame,
                                  touch_gamepad_gesture_event_t *event)
{
    const touch_gamepad_board_preset_t *preset = touch_gamepad_get_board_preset();
    const bool is_tap = touch_gamepad_is_tap(frame);

    memset(event, 0, sizeof(*event));
    event->type = TOUCH_GAMEPAD_GESTURE_NONE;

    if ((frame->finger_count == 0U) || (frame->finger_count > 2U)) {
        state->expected_corner_index = 0U;
        return false;
    }

    if (is_tap) {
        const uint8_t corner = touch_gamepad_identify_corner(&frame->start[0], preset);
        const bool upper_half = touch_gamepad_all_points_in_upper_half(frame, preset);
        static const uint8_t expected_corners[TOUCH_GAMEPAD_CORNER_COUNT] = {
            TOUCH_GAMEPAD_CORNER_LOWER_LEFT,
            TOUCH_GAMEPAD_CORNER_UPPER_LEFT,
            TOUCH_GAMEPAD_CORNER_UPPER_RIGHT,
            TOUCH_GAMEPAD_CORNER_LOWER_RIGHT,
        };

        if (corner == expected_corners[state->expected_corner_index]) {
            state->expected_corner_index += 1U;
            if (state->expected_corner_index == TOUCH_GAMEPAD_CORNER_COUNT) {
                state->expected_corner_index = 0U;
                event->type = TOUCH_GAMEPAD_GESTURE_OPEN_MENU;
                return true;
            }
        } else {
            state->expected_corner_index = (corner == expected_corners[0]) ? 1U : 0U;
        }

        /*
         * Report every tap with its raw coordinates so the configuration menu
         * can hit-test rows anywhere on the screen. The gameplay handler only
         * acts on taps whose start is in the upper half (tap_upper_half), so
         * lower-half taps stay inert during normal play but remain available to
         * the full-screen menu overlay.
         */
        event->type = TOUCH_GAMEPAD_GESTURE_TAP;
        event->finger_count = frame->finger_count;
        event->tap_upper_half = upper_half;
        event->tap_x = frame->start[0].x;
        event->tap_y = frame->start[0].y;
        event->tap_zone = upper_half ? touch_gamepad_upper_half_zone(&frame->start[0], preset) : 0U;
        return true;
    }

    if (touch_gamepad_all_points_in_lower_half(frame, preset)) {
        const int16_t delta_x = frame->end[0].x - frame->start[0].x;
        const int16_t delta_y = frame->end[0].y - frame->start[0].y;
        const int32_t distance_squared = ((int32_t)delta_x * delta_x) + ((int32_t)delta_y * delta_y);

        state->expected_corner_index = 0U;
        if (distance_squared <= TOUCH_GAMEPAD_SLIDE_DISTANCE_MINIMUM_SQUARED) {
            return false;
        }

        event->type = TOUCH_GAMEPAD_GESTURE_SLIDE;
        event->finger_count = frame->finger_count;
        event->delta_x = delta_x;
        event->delta_y = delta_y;
        return true;
    }

    state->expected_corner_index = 0U;
    return false;
}

/*
 * Row layout for each menu screen. The main screen lists the four configuration
 * choices followed by Save/Cancel; the mapping sub-screen lists the eight tap
 * bindings, both slide axis pairs, then Save/Cancel.
 */
/*
 * The main configuration screen is built from an ordered list of logical row
 * ids so a row can be omitted on boards that lack a feature (for example the
 * two-finger toggle is hidden on single-finger-only boards). build and tap both
 * derive the same ordering from touch_gamepad_main_menu_layout() so a visible
 * row index always maps back to the correct logical id.
 */
enum {
    TOUCH_GAMEPAD_MAIN_ID_TRANSPORT = 0,
    TOUCH_GAMEPAD_MAIN_ID_THEME,
    TOUCH_GAMEPAD_MAIN_ID_LAYOUT,
    TOUCH_GAMEPAD_MAIN_ID_SCREEN_UPDATES,
    TOUCH_GAMEPAD_MAIN_ID_TWO_FINGER,
    TOUCH_GAMEPAD_MAIN_ID_SENSITIVITY,
    TOUCH_GAMEPAD_MAIN_ID_MAPPING,
    TOUCH_GAMEPAD_MAIN_ID_REPAIR,
    TOUCH_GAMEPAD_MAIN_ID_RESET,
    TOUCH_GAMEPAD_MAIN_ID_SAVE,
    TOUCH_GAMEPAD_MAIN_ID_CANCEL,
};

static uint8_t touch_gamepad_main_menu_layout(const touch_gamepad_board_preset_t *preset,
                                              uint8_t ids[TOUCH_GAMEPAD_MENU_MAX_ROWS])
{
    uint8_t n = 0;

    ids[n++] = TOUCH_GAMEPAD_MAIN_ID_TRANSPORT;
    ids[n++] = TOUCH_GAMEPAD_MAIN_ID_THEME;
    ids[n++] = TOUCH_GAMEPAD_MAIN_ID_LAYOUT;
    ids[n++] = TOUCH_GAMEPAD_MAIN_ID_SCREEN_UPDATES;
    if (preset->supports_multitouch) {
        ids[n++] = TOUCH_GAMEPAD_MAIN_ID_TWO_FINGER;
    }
    ids[n++] = TOUCH_GAMEPAD_MAIN_ID_SENSITIVITY;
    ids[n++] = TOUCH_GAMEPAD_MAIN_ID_MAPPING;
    ids[n++] = TOUCH_GAMEPAD_MAIN_ID_REPAIR;
    ids[n++] = TOUCH_GAMEPAD_MAIN_ID_RESET;
    ids[n++] = TOUCH_GAMEPAD_MAIN_ID_SAVE;
    ids[n++] = TOUCH_GAMEPAD_MAIN_ID_CANCEL;

    return n;
}

/*
 * Mapping sub-screen row layout. The leading rows are the per-zone button
 * bindings (eight when two-finger is active, one per zone otherwise), followed
 * by the joystick axes choice and the Save/Cancel actions.
 */
static uint8_t touch_gamepad_mapping_tap_rows(const touch_gamepad_config_t *config,
                                              const touch_gamepad_board_preset_t *preset)
{
    return touch_gamepad_two_finger_active(config, preset)
               ? (uint8_t)TOUCH_GAMEPAD_TAP_BINDING_COUNT
               : (uint8_t)(TOUCH_GAMEPAD_TAP_BINDING_COUNT / 2U);
}

static uint8_t touch_gamepad_mapping_binding_index(const touch_gamepad_config_t *config,
                                                   const touch_gamepad_board_preset_t *preset,
                                                   uint8_t visible_row)
{
    /* With two-finger active every binding has its own row; otherwise only the
     * one-finger bindings (even indices) are exposed, one per zone. */
    return touch_gamepad_two_finger_active(config, preset)
               ? visible_row
               : (uint8_t)(visible_row * 2U);
}

void touch_gamepad_menu_init(touch_gamepad_menu_state_t *menu_state)
{
    memset(menu_state, 0, sizeof(*menu_state));
    menu_state->screen = TOUCH_GAMEPAD_MENU_SCREEN_MAIN;
    menu_state->selected = 0U;
}

void touch_gamepad_menu_open(touch_gamepad_menu_state_t *menu_state)
{
    menu_state->open = true;
    menu_state->screen = TOUCH_GAMEPAD_MENU_SCREEN_MAIN;
    menu_state->selected = 0U;
}

uint8_t touch_gamepad_menu_row_count(const touch_gamepad_menu_state_t *menu_state,
                                     const touch_gamepad_config_t *config,
                                     const touch_gamepad_board_preset_t *preset)
{
    if (menu_state->screen == TOUCH_GAMEPAD_MENU_SCREEN_MAPPING) {
        return (uint8_t)(touch_gamepad_mapping_tap_rows(config, preset) + 3U);
    }

    uint8_t ids[TOUCH_GAMEPAD_MENU_MAX_ROWS];
    return touch_gamepad_main_menu_layout(preset, ids);
}

static void touch_gamepad_fill_main_row(uint8_t id,
                                        const touch_gamepad_config_t *config,
                                        const touch_gamepad_board_preset_t *preset,
                                        touch_gamepad_menu_row_t *row)
{
    switch (id) {
    case TOUCH_GAMEPAD_MAIN_ID_TRANSPORT:
        snprintf(row->label, TOUCH_GAMEPAD_MENU_LABEL_LENGTH, "Transport");
        snprintf(row->value, TOUCH_GAMEPAD_MENU_VALUE_LENGTH, "%s%s",
                 touch_gamepad_transport_name(config->transport_mode),
                 preset->supports_usb ? "" : " (fixed)");
        row->kind = preset->supports_usb ? TOUCH_GAMEPAD_MENU_ROW_CHOICE : TOUCH_GAMEPAD_MENU_ROW_ACTION;
        break;
    case TOUCH_GAMEPAD_MAIN_ID_THEME:
        snprintf(row->label, TOUCH_GAMEPAD_MENU_LABEL_LENGTH, "Color theme");
        snprintf(row->value, TOUCH_GAMEPAD_MENU_VALUE_LENGTH, "%s",
                 config->theme == TOUCH_GAMEPAD_THEME_GREEN_ON_BLACK ? "green" : "blue");
        row->kind = TOUCH_GAMEPAD_MENU_ROW_CHOICE;
        break;
    case TOUCH_GAMEPAD_MAIN_ID_LAYOUT:
        snprintf(row->label, TOUCH_GAMEPAD_MENU_LABEL_LENGTH, "Screen layout");
        snprintf(row->value, TOUCH_GAMEPAD_MENU_VALUE_LENGTH, "%s",
                 config->layout == TOUCH_GAMEPAD_LAYOUT_BUTTONS_SIDES ? "sides" : "top");
        row->kind = TOUCH_GAMEPAD_MENU_ROW_CHOICE;
        break;
    case TOUCH_GAMEPAD_MAIN_ID_SCREEN_UPDATES:
        snprintf(row->label, TOUCH_GAMEPAD_MENU_LABEL_LENGTH, "Screen updates");
        snprintf(row->value, TOUCH_GAMEPAD_MENU_VALUE_LENGTH, "%s",
                 config->disable_screen_updates ? "off" : "on");
        row->kind = TOUCH_GAMEPAD_MENU_ROW_CHOICE;
        break;
    case TOUCH_GAMEPAD_MAIN_ID_TWO_FINGER:
        snprintf(row->label, TOUCH_GAMEPAD_MENU_LABEL_LENGTH, "Two-finger");
        snprintf(row->value, TOUCH_GAMEPAD_MENU_VALUE_LENGTH, "%s",
                 config->disable_two_finger ? "off" : "on");
        row->kind = TOUCH_GAMEPAD_MENU_ROW_CHOICE;
        break;
    case TOUCH_GAMEPAD_MAIN_ID_SENSITIVITY:
        snprintf(row->label, TOUCH_GAMEPAD_MENU_LABEL_LENGTH, "Joystick sensitivity");
        snprintf(row->value, TOUCH_GAMEPAD_MENU_VALUE_LENGTH, "%u",
                 (unsigned)config->joystick_sensitivity);
        row->kind = TOUCH_GAMEPAD_MENU_ROW_CHOICE;
        break;
    case TOUCH_GAMEPAD_MAIN_ID_MAPPING:
        snprintf(row->label, TOUCH_GAMEPAD_MENU_LABEL_LENGTH, "Buttons and axes");
        snprintf(row->value, TOUCH_GAMEPAD_MENU_VALUE_LENGTH, "tap to edit");
        row->kind = TOUCH_GAMEPAD_MENU_ROW_ACTION;
        break;
    case TOUCH_GAMEPAD_MAIN_ID_REPAIR:
        snprintf(row->label, TOUCH_GAMEPAD_MENU_LABEL_LENGTH, "BLE pairing reset");
        snprintf(row->value, TOUCH_GAMEPAD_MENU_VALUE_LENGTH, "%s",
                 config->transport_mode == TOUCH_GAMEPAD_TRANSPORT_BLE ? "tap to re-pair" : "BLE only");
        row->kind = TOUCH_GAMEPAD_MENU_ROW_ACTION;
        break;
    case TOUCH_GAMEPAD_MAIN_ID_RESET:
        snprintf(row->label, TOUCH_GAMEPAD_MENU_LABEL_LENGTH, "Reset to defaults");
        snprintf(row->value, TOUCH_GAMEPAD_MENU_VALUE_LENGTH, "tap to reset");
        row->kind = TOUCH_GAMEPAD_MENU_ROW_ACTION;
        break;
    case TOUCH_GAMEPAD_MAIN_ID_SAVE:
        snprintf(row->label, TOUCH_GAMEPAD_MENU_LABEL_LENGTH, "Save");
        row->value[0] = '\0';
        row->kind = TOUCH_GAMEPAD_MENU_ROW_ACTION;
        break;
    case TOUCH_GAMEPAD_MAIN_ID_CANCEL:
    default:
        snprintf(row->label, TOUCH_GAMEPAD_MENU_LABEL_LENGTH, "Cancel");
        row->value[0] = '\0';
        row->kind = TOUCH_GAMEPAD_MENU_ROW_ACTION;
        break;
    }
}

static void touch_gamepad_menu_build_main_view(const touch_gamepad_config_t *config,
                                               const touch_gamepad_board_preset_t *preset,
                                               touch_gamepad_menu_view_t *view)
{
    uint8_t ids[TOUCH_GAMEPAD_MENU_MAX_ROWS];
    const uint8_t count = touch_gamepad_main_menu_layout(preset, ids);

    snprintf(view->title, sizeof(view->title), "Configuration");
    view->count = count;

    for (uint8_t i = 0; i < count; ++i) {
        touch_gamepad_fill_main_row(ids[i], config, preset, &view->rows[i]);
    }
}

static void touch_gamepad_menu_build_mapping_view(const touch_gamepad_config_t *config,
                                                  const touch_gamepad_board_preset_t *preset,
                                                  touch_gamepad_menu_view_t *view)
{
    const bool two_finger = touch_gamepad_two_finger_active(config, preset);
    const uint8_t tap_rows = touch_gamepad_mapping_tap_rows(config, preset);
    const uint8_t slide_row = tap_rows;
    const uint8_t save_row = (uint8_t)(tap_rows + 1U);
    const uint8_t cancel_row = (uint8_t)(tap_rows + 2U);

    snprintf(view->title, sizeof(view->title), "Buttons and axes");
    view->count = (uint8_t)(tap_rows + 3U);

    for (uint8_t i = 0; i < tap_rows; ++i) {
        const uint8_t binding = touch_gamepad_mapping_binding_index(config, preset, i);
        const uint8_t zone = (uint8_t)(binding / 2U);
        uint8_t button = config->tap_buttons[binding];

        if (button >= TOUCH_GAMEPAD_BUTTON_LABEL_COUNT) {
            button = s_default_tap_buttons[binding];
        }

        if (two_finger) {
            const uint8_t finger_count = (uint8_t)((binding % 2U) + 1U);
            snprintf(view->rows[i].label, TOUCH_GAMEPAD_MENU_LABEL_LENGTH, "Zone %u %u-finger",
                     (unsigned)(zone + 1U), (unsigned)finger_count);
        } else {
            snprintf(view->rows[i].label, TOUCH_GAMEPAD_MENU_LABEL_LENGTH, "Zone %u",
                     (unsigned)(zone + 1U));
        }
        snprintf(view->rows[i].value, TOUCH_GAMEPAD_MENU_VALUE_LENGTH, "%s", s_button_labels[button]);
        view->rows[i].kind = TOUCH_GAMEPAD_MENU_ROW_CHOICE;
    }

    snprintf(view->rows[slide_row].label, TOUCH_GAMEPAD_MENU_LABEL_LENGTH, "Joystick axes");
    touch_gamepad_format_axis_pair(&config->joystick_slide,
                                   view->rows[slide_row].value,
                                   TOUCH_GAMEPAD_MENU_VALUE_LENGTH);
    view->rows[slide_row].kind = TOUCH_GAMEPAD_MENU_ROW_CHOICE;

    snprintf(view->rows[save_row].label, TOUCH_GAMEPAD_MENU_LABEL_LENGTH, "Save");
    view->rows[save_row].value[0] = '\0';
    view->rows[save_row].kind = TOUCH_GAMEPAD_MENU_ROW_ACTION;

    snprintf(view->rows[cancel_row].label, TOUCH_GAMEPAD_MENU_LABEL_LENGTH, "Cancel");
    view->rows[cancel_row].value[0] = '\0';
    view->rows[cancel_row].kind = TOUCH_GAMEPAD_MENU_ROW_ACTION;
}

void touch_gamepad_menu_build_view(const touch_gamepad_menu_state_t *menu_state,
                                   const touch_gamepad_config_t *config,
                                   const touch_gamepad_board_preset_t *preset,
                                   touch_gamepad_menu_view_t *view)
{
    memset(view, 0, sizeof(*view));

    if (menu_state->screen == TOUCH_GAMEPAD_MENU_SCREEN_MAPPING) {
        touch_gamepad_menu_build_mapping_view(config, preset, view);
    } else {
        touch_gamepad_menu_build_main_view(config, preset, view);
    }

    view->selected = (menu_state->selected < view->count) ? menu_state->selected : 0U;
}

static touch_gamepad_menu_result_t touch_gamepad_menu_tap_main(touch_gamepad_menu_state_t *menu_state,
                                                               touch_gamepad_config_t *config,
                                                               const touch_gamepad_board_preset_t *preset,
                                                               uint8_t row,
                                                               int8_t direction)
{
    uint8_t ids[TOUCH_GAMEPAD_MENU_MAX_ROWS];
    const uint8_t count = touch_gamepad_main_menu_layout(preset, ids);

    (void)menu_state;

    if (row >= count) {
        return TOUCH_GAMEPAD_MENU_RESULT_NONE;
    }

    switch (ids[row]) {
    case TOUCH_GAMEPAD_MAIN_ID_TRANSPORT:
        if (preset->supports_usb) {
            config->transport_mode = (config->transport_mode == TOUCH_GAMEPAD_TRANSPORT_BLE)
                                         ? TOUCH_GAMEPAD_TRANSPORT_USB
                                         : TOUCH_GAMEPAD_TRANSPORT_BLE;
            return TOUCH_GAMEPAD_MENU_RESULT_CHANGED;
        }
        return TOUCH_GAMEPAD_MENU_RESULT_NONE;
    case TOUCH_GAMEPAD_MAIN_ID_THEME:
        config->theme = (config->theme == TOUCH_GAMEPAD_THEME_BLUE_ON_BLACK)
                            ? TOUCH_GAMEPAD_THEME_GREEN_ON_BLACK
                            : TOUCH_GAMEPAD_THEME_BLUE_ON_BLACK;
        return TOUCH_GAMEPAD_MENU_RESULT_THEME_CHANGED;
    case TOUCH_GAMEPAD_MAIN_ID_LAYOUT:
        config->layout = (config->layout == TOUCH_GAMEPAD_LAYOUT_BUTTONS_TOP)
                             ? TOUCH_GAMEPAD_LAYOUT_BUTTONS_SIDES
                             : TOUCH_GAMEPAD_LAYOUT_BUTTONS_TOP;
        return TOUCH_GAMEPAD_MENU_RESULT_CHANGED;
    case TOUCH_GAMEPAD_MAIN_ID_SCREEN_UPDATES:
        config->disable_screen_updates = !config->disable_screen_updates;
        return TOUCH_GAMEPAD_MENU_RESULT_CHANGED;
    case TOUCH_GAMEPAD_MAIN_ID_TWO_FINGER:
        config->disable_two_finger = !config->disable_two_finger;
        return TOUCH_GAMEPAD_MENU_RESULT_CHANGED;
    case TOUCH_GAMEPAD_MAIN_ID_SENSITIVITY: {
        /* Tapping the right half raises the level, the left half lowers it, both
         * clamped to the 1..5 range (no wrap). */
        int16_t level = (int16_t)config->joystick_sensitivity + ((direction < 0) ? -1 : 1);
        if (level < (int16_t)TOUCH_GAMEPAD_SENSITIVITY_MIN) {
            level = (int16_t)TOUCH_GAMEPAD_SENSITIVITY_MIN;
        } else if (level > (int16_t)TOUCH_GAMEPAD_SENSITIVITY_MAX) {
            level = (int16_t)TOUCH_GAMEPAD_SENSITIVITY_MAX;
        }
        config->joystick_sensitivity = (uint8_t)level;
        return TOUCH_GAMEPAD_MENU_RESULT_CHANGED;
    }
    case TOUCH_GAMEPAD_MAIN_ID_MAPPING:
        return TOUCH_GAMEPAD_MENU_RESULT_OPEN_MAPPING;
    case TOUCH_GAMEPAD_MAIN_ID_REPAIR:
        return TOUCH_GAMEPAD_MENU_RESULT_REPAIR;
    case TOUCH_GAMEPAD_MAIN_ID_RESET:
        touch_gamepad_config_set_defaults(config);
        return TOUCH_GAMEPAD_MENU_RESULT_RESET_DEFAULTS;
    case TOUCH_GAMEPAD_MAIN_ID_SAVE:
        return TOUCH_GAMEPAD_MENU_RESULT_SAVE;
    case TOUCH_GAMEPAD_MAIN_ID_CANCEL:
        return TOUCH_GAMEPAD_MENU_RESULT_CANCEL;
    default:
        return TOUCH_GAMEPAD_MENU_RESULT_NONE;
    }
}

static touch_gamepad_menu_result_t touch_gamepad_menu_tap_mapping(touch_gamepad_config_t *config,
                                                                  const touch_gamepad_board_preset_t *preset,
                                                                  uint8_t row,
                                                                  int8_t direction)
{
    const int8_t step = (direction < 0) ? -1 : 1;
    const uint8_t tap_rows = touch_gamepad_mapping_tap_rows(config, preset);

    if (row < tap_rows) {
        const uint8_t count = TOUCH_GAMEPAD_BUTTON_LABEL_COUNT;
        const uint8_t binding = touch_gamepad_mapping_binding_index(config, preset, row);
        uint8_t button = config->tap_buttons[binding];

        if (button >= count) {
            button = s_default_tap_buttons[binding];
        }
        button = (step < 0) ? (uint8_t)((button + count - 1U) % count)
                            : (uint8_t)((button + 1U) % count);
        config->tap_buttons[binding] = button;
        return TOUCH_GAMEPAD_MENU_RESULT_CHANGED;
    }

    if (row == tap_rows) { /* joystick axes */
        touch_gamepad_rotate_axis_binding(&config->joystick_slide, step);
        return TOUCH_GAMEPAD_MENU_RESULT_CHANGED;
    }
    if (row == (uint8_t)(tap_rows + 1U)) { /* Save */
        return TOUCH_GAMEPAD_MENU_RESULT_SAVE;
    }
    if (row == (uint8_t)(tap_rows + 2U)) { /* Cancel */
        return TOUCH_GAMEPAD_MENU_RESULT_CANCEL;
    }
    return TOUCH_GAMEPAD_MENU_RESULT_NONE;
}

touch_gamepad_menu_result_t touch_gamepad_menu_tap_row(touch_gamepad_menu_state_t *menu_state,
                                                       touch_gamepad_config_t *config,
                                                       const touch_gamepad_board_preset_t *preset,
                                                       uint8_t row,
                                                       int8_t direction)
{
    if (!menu_state->open || (row >= touch_gamepad_menu_row_count(menu_state, config, preset))) {
        return TOUCH_GAMEPAD_MENU_RESULT_NONE;
    }

    menu_state->selected = row;

    if (menu_state->screen == TOUCH_GAMEPAD_MENU_SCREEN_MAPPING) {
        return touch_gamepad_menu_tap_mapping(config, preset, row, direction);
    }

    return touch_gamepad_menu_tap_main(menu_state, config, preset, row, direction);
}

void touch_gamepad_build_mapping_snapshot(const touch_gamepad_config_t *config,
                                          touch_gamepad_mapping_snapshot_t *snapshot)
{
    size_t index;

    memset(snapshot, 0, sizeof(*snapshot));
    snapshot->joystick_slide = config->joystick_slide;

    for (index = 0; index < TOUCH_GAMEPAD_TAP_BINDING_COUNT; ++index) {
        uint8_t button = config->tap_buttons[index];

        if (button >= TOUCH_GAMEPAD_BUTTON_LABEL_COUNT) {
            button = s_default_tap_buttons[index];
        }

        snapshot->tap_bindings[index].button = button;
        snprintf(snapshot->tap_bindings[index].label,
                 sizeof(snapshot->tap_bindings[index].label),
                 "%s",
                 s_button_labels[button]);
    }
}

esp_err_t touch_gamepad_set_tap_binding(touch_gamepad_config_t *config, uint8_t binding_index, uint8_t button)
{
    if ((binding_index >= TOUCH_GAMEPAD_TAP_BINDING_COUNT) || (button >= TOUCH_GAMEPAD_BUTTON_LABEL_COUNT)) {
        return ESP_ERR_INVALID_ARG;
    }

    config->tap_buttons[binding_index] = button;
    return touch_gamepad_config_save(config);
}

esp_err_t touch_gamepad_set_slide_binding(touch_gamepad_config_t *config,
                                          int8_t axis_x,
                                          int8_t axis_y)
{
    config->joystick_slide.axis_x = axis_x;
    config->joystick_slide.axis_y = axis_y;
    return touch_gamepad_config_save(config);
}

void touch_gamepad_log_configuration(const touch_gamepad_config_t *config)
{
    touch_gamepad_mapping_snapshot_t snapshot;
    size_t index;

    touch_gamepad_build_mapping_snapshot(config, &snapshot);
    ESP_LOGI(TAG, "Transport: %s", touch_gamepad_transport_name(config->transport_mode));
    ESP_LOGI(TAG, "Theme: %s", touch_gamepad_theme_name(config->theme));
    ESP_LOGI(TAG, "Layout: %s", touch_gamepad_layout_name(config->layout));
    ESP_LOGI(TAG, "Screen updates: %s", config->disable_screen_updates ? "disabled" : "enabled");
    ESP_LOGI(TAG, "Two-finger input: %s", config->disable_two_finger ? "disabled" : "enabled");
    ESP_LOGI(TAG, "Joystick slide axes: %d,%d", snapshot.joystick_slide.axis_x, snapshot.joystick_slide.axis_y);
    ESP_LOGI(TAG, "Joystick sensitivity: %u", (unsigned)config->joystick_sensitivity);

    for (index = 0; index < TOUCH_GAMEPAD_TAP_BINDING_COUNT; ++index) {
        ESP_LOGI(TAG,
                 "Tap binding %u -> %s (button %u)",
                 (unsigned)index,
                 snapshot.tap_bindings[index].label,
                 (unsigned)snapshot.tap_bindings[index].button);
    }

    if (config->repair_requested) {
        ESP_LOGI(TAG, "BLE repair was requested and should clear the previous bond before advertising again.");
    }
}
