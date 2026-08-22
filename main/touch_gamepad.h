#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TOUCH_GAMEPAD_TAP_BINDING_COUNT 8
#define TOUCH_GAMEPAD_BUTTON_NAME_LENGTH 12

/* Joystick sensitivity is an integer 1..5; higher values make the analog
 * joystick react more strongly to the same finger movement. The default sits in
 * the middle and preserves the original one-to-one scaling. */
#define TOUCH_GAMEPAD_SENSITIVITY_MIN 1U
#define TOUCH_GAMEPAD_SENSITIVITY_MAX 5U
#define TOUCH_GAMEPAD_SENSITIVITY_DEFAULT 3U

typedef enum {
    TOUCH_GAMEPAD_BOARD_GUITION4848S040 = 0,
    TOUCH_GAMEPAD_BOARD_WAVESHARE_35B,
    TOUCH_GAMEPAD_BOARD_WAVESHARE_7,
} touch_gamepad_board_t;

typedef enum {
    TOUCH_GAMEPAD_TRANSPORT_BLE = 0,
    TOUCH_GAMEPAD_TRANSPORT_USB,
} touch_gamepad_transport_t;

typedef enum {
    TOUCH_GAMEPAD_THEME_BLUE_ON_BLACK = 0,
    TOUCH_GAMEPAD_THEME_GREEN_ON_BLACK,
} touch_gamepad_theme_t;

typedef enum {
    /* Four tap zones in a 2x2 grid across the top third; joystick fills the
     * bottom two thirds. */
    TOUCH_GAMEPAD_LAYOUT_BUTTONS_TOP = 0,
    /* Two tap zones stacked along the left border and two along the right
     * border; the joystick occupies the whole-height middle column. */
    TOUCH_GAMEPAD_LAYOUT_BUTTONS_SIDES,
    TOUCH_GAMEPAD_LAYOUT_COUNT,
} touch_gamepad_layout_t;

typedef enum {
    TOUCH_GAMEPAD_MENU_SCREEN_MAIN = 0,
    TOUCH_GAMEPAD_MENU_SCREEN_MAPPING,
} touch_gamepad_menu_screen_t;

typedef enum {
    TOUCH_GAMEPAD_MENU_ROW_CHOICE = 0, /* value rotates when tapping left/right */
    TOUCH_GAMEPAD_MENU_ROW_ACTION,     /* runs an action when tapped */
} touch_gamepad_menu_row_kind_t;

typedef enum {
    TOUCH_GAMEPAD_MENU_RESULT_NONE = 0,
    TOUCH_GAMEPAD_MENU_RESULT_CHANGED,       /* a choice value changed, re-render */
    TOUCH_GAMEPAD_MENU_RESULT_THEME_CHANGED, /* theme changed, re-render + preview */
    TOUCH_GAMEPAD_MENU_RESULT_OPEN_MAPPING,  /* enter the mapping sub-menu */
    TOUCH_GAMEPAD_MENU_RESULT_REPAIR,        /* start BLE pairing */
    TOUCH_GAMEPAD_MENU_RESULT_RESET_DEFAULTS,/* draft reset to factory defaults */
    TOUCH_GAMEPAD_MENU_RESULT_SAVE,          /* Save item tapped */
    TOUCH_GAMEPAD_MENU_RESULT_CANCEL,        /* Cancel item tapped */
} touch_gamepad_menu_result_t;

typedef enum {
    TOUCH_GAMEPAD_GESTURE_NONE = 0,
    TOUCH_GAMEPAD_GESTURE_TAP,
    TOUCH_GAMEPAD_GESTURE_SLIDE,
    TOUCH_GAMEPAD_GESTURE_OPEN_MENU,
} touch_gamepad_gesture_type_t;

typedef struct {
    int16_t x;
    int16_t y;
} touch_gamepad_point_t;

typedef struct {
    uint8_t finger_count;
    touch_gamepad_point_t start[2];
    touch_gamepad_point_t end[2];
} touch_gamepad_touch_frame_t;

typedef struct {
    const char *board_name;
    bool supports_usb;
    bool supports_multitouch; /* hardware can report two simultaneous fingers */
    uint16_t screen_width;
    uint16_t screen_height;
    touch_gamepad_transport_t default_transport;
    /*
     * When true the "4 buttons on the sides" layout is rendered in landscape
     * (the panel's long edge becomes the horizontal axis) while the "4 buttons
     * on top" layout stays portrait. Boards whose panel is square (or already
     * landscape) leave this false and keep the native orientation for every
     * layout.
     */
    bool sides_layout_landscape;
} touch_gamepad_board_preset_t;

typedef struct {
    int8_t axis_x;
    int8_t axis_y;
} touch_gamepad_axis_binding_t;

/* Number of tap zones (configurable buttons split into one/two-finger bindings). */
#define TOUCH_GAMEPAD_TAP_ZONE_COUNT 4

typedef struct {
    int16_t x;
    int16_t y;
    int16_t w;
    int16_t h;
} touch_gamepad_rect_t;

/*
 * Resolved on-screen geometry for the selected layout. The four zone rectangles
 * and the joystick rectangle tile the screen without gaps, so any touch point
 * falls into exactly one region. width/height are the effective screen size for
 * the layout: the panel resolution for portrait layouts, or the panel
 * resolution with the axes swapped for a landscape layout.
 */
typedef struct {
    touch_gamepad_rect_t zones[TOUCH_GAMEPAD_TAP_ZONE_COUNT];
    touch_gamepad_rect_t joystick;
    uint16_t width;
    uint16_t height;
} touch_gamepad_layout_geometry_t;

typedef struct {
    touch_gamepad_transport_t transport_mode;
    touch_gamepad_theme_t theme;
    touch_gamepad_layout_t layout;
    uint8_t tap_buttons[TOUCH_GAMEPAD_TAP_BINDING_COUNT];
    touch_gamepad_axis_binding_t joystick_slide;
    uint8_t joystick_sensitivity; /* 1..5, higher reacts more strongly */
    bool disable_screen_updates;
    bool disable_two_finger;
    bool repair_requested;
} touch_gamepad_config_t;

typedef struct {
    bool open;
    touch_gamepad_menu_screen_t screen;
    uint8_t selected;
} touch_gamepad_menu_state_t;

#define TOUCH_GAMEPAD_MENU_LABEL_LENGTH 28
#define TOUCH_GAMEPAD_MENU_VALUE_LENGTH 20
#define TOUCH_GAMEPAD_MENU_MAX_ROWS 16

typedef struct {
    char label[TOUCH_GAMEPAD_MENU_LABEL_LENGTH];
    char value[TOUCH_GAMEPAD_MENU_VALUE_LENGTH];
    touch_gamepad_menu_row_kind_t kind;
} touch_gamepad_menu_row_t;

typedef struct {
    char title[TOUCH_GAMEPAD_MENU_LABEL_LENGTH];
    touch_gamepad_menu_row_t rows[TOUCH_GAMEPAD_MENU_MAX_ROWS];
    uint8_t count;
    uint8_t selected;
} touch_gamepad_menu_view_t;

typedef struct {
    uint8_t expected_corner_index;
} touch_gamepad_gesture_state_t;

typedef struct {
    touch_gamepad_gesture_type_t type;
    uint8_t finger_count;
    uint8_t tap_zone;      /* upper-half zone 0..3, valid only when tap_upper_half */
    bool tap_upper_half;   /* true when the tap started in the upper half */
    int16_t tap_x;         /* raw x of the tap (first finger), screen pixels */
    int16_t tap_y;         /* raw y of the tap (first finger), screen pixels */
    int16_t delta_x;
    int16_t delta_y;
} touch_gamepad_gesture_event_t;

typedef struct {
    uint8_t button;
    char label[TOUCH_GAMEPAD_BUTTON_NAME_LENGTH];
} touch_gamepad_tap_binding_t;

typedef struct {
    touch_gamepad_tap_binding_t tap_bindings[TOUCH_GAMEPAD_TAP_BINDING_COUNT];
    touch_gamepad_axis_binding_t joystick_slide;
} touch_gamepad_mapping_snapshot_t;

const touch_gamepad_board_preset_t *touch_gamepad_get_board_preset(void);

/* Height in pixels of the tap-zone band at the top of the screen. The four tap
 * zones occupy this band (the top third) and the analog joystick occupies the
 * remaining bottom two thirds. Shared so gesture detection and the UI agree on
 * the boundary. */
int16_t touch_gamepad_tap_area_height(const touch_gamepad_board_preset_t *preset);

const char *touch_gamepad_transport_name(touch_gamepad_transport_t transport_mode);
const char *touch_gamepad_theme_name(touch_gamepad_theme_t theme);
const char *touch_gamepad_layout_name(touch_gamepad_layout_t layout);

/*
 * True when the given layout is drawn in landscape on this board (only the "4
 * buttons on the sides" layout, and only when the preset opts in via
 * sides_layout_landscape). The "4 buttons on top" layout is always portrait.
 */
bool touch_gamepad_layout_is_landscape(const touch_gamepad_board_preset_t *preset,
                                       touch_gamepad_layout_t layout);

/*
 * Effective logical screen size for a layout. Matches the panel resolution for
 * portrait layouts; for a landscape layout the width and height are swapped so
 * the panel's long edge becomes the horizontal axis.
 */
void touch_gamepad_effective_screen_size(const touch_gamepad_board_preset_t *preset,
                                         touch_gamepad_layout_t layout,
                                         uint16_t *width, uint16_t *height);

/*
 * Record the layout currently applied to the screen. The gesture engine uses it
 * to interpret raw touch coordinates in the same (portrait or landscape) frame
 * the display and touch controller are configured for.
 */
void touch_gamepad_set_active_layout(touch_gamepad_layout_t layout);

/*
 * Resolve the on-screen geometry (four tap-zone rectangles and the joystick
 * rectangle) for the given board preset and layout. The "4 buttons on the
 * sides" layout gives the joystick 70% of the screen width and is drawn in
 * landscape on boards whose preset opts in (sides_layout_landscape); the "4
 * buttons on top" layout is always portrait.
 */
void touch_gamepad_compute_layout(const touch_gamepad_board_preset_t *preset,
                                  touch_gamepad_layout_t layout,
                                  touch_gamepad_layout_geometry_t *geometry);

/*
 * Classify a touch point against a resolved layout. Returns the tap-zone index
 * (0..TOUCH_GAMEPAD_TAP_ZONE_COUNT-1) that contains the point, or -1 when the
 * point is not in a zone. When -1 is returned, *in_joystick reports whether the
 * point lies inside the joystick area.
 */
int8_t touch_gamepad_layout_hit(const touch_gamepad_layout_geometry_t *geometry,
                                int16_t x, int16_t y, bool *in_joystick);

/* True when two-finger tap bindings should be used and shown: the board must
 * support multi-touch and the user must not have disabled two-finger input. */
bool touch_gamepad_two_finger_active(const touch_gamepad_config_t *config,
                                     const touch_gamepad_board_preset_t *preset);

/* Percentage multiplier applied to the joystick axis magnitude for the given
 * sensitivity level (1..5). 100 is the neutral one-to-one scaling; higher
 * sensitivity returns a larger percentage so the axes react more strongly. */
uint16_t touch_gamepad_sensitivity_scale_percent(uint8_t sensitivity);

/* Number of assignable gamepad buttons and the label for a given button. */
uint8_t touch_gamepad_button_count(void);
const char *touch_gamepad_button_label(uint8_t button);

void touch_gamepad_config_set_defaults(touch_gamepad_config_t *config);
esp_err_t touch_gamepad_config_load(touch_gamepad_config_t *config);
esp_err_t touch_gamepad_config_save(const touch_gamepad_config_t *config);

bool touch_gamepad_detect_gesture(touch_gamepad_gesture_state_t *state,
                                  const touch_gamepad_touch_frame_t *frame,
                                  touch_gamepad_gesture_event_t *event);

void touch_gamepad_menu_init(touch_gamepad_menu_state_t *menu_state);
void touch_gamepad_menu_open(touch_gamepad_menu_state_t *menu_state);

/* Number of rows on the menu screen the state currently points at. */
uint8_t touch_gamepad_menu_row_count(const touch_gamepad_menu_state_t *menu_state,
                                     const touch_gamepad_config_t *config,
                                     const touch_gamepad_board_preset_t *preset);

/* Build the renderable view (title, rows, values) for the current menu screen
 * from the supplied (draft) configuration. */
void touch_gamepad_menu_build_view(const touch_gamepad_menu_state_t *menu_state,
                                   const touch_gamepad_config_t *config,
                                   const touch_gamepad_board_preset_t *preset,
                                   touch_gamepad_menu_view_t *view);

/* Handle a one-finger tap on menu row `row`. `direction` is -1 for a tap on the
 * left half, +1 for the right half and 0 when the side is irrelevant; it rotates
 * the value of choice rows. The current selection is moved to `row`. Draft
 * configuration values are mutated in place (not persisted). Returns the
 * resulting action for the caller to carry out. */
touch_gamepad_menu_result_t touch_gamepad_menu_tap_row(touch_gamepad_menu_state_t *menu_state,
                                                       touch_gamepad_config_t *config,
                                                       const touch_gamepad_board_preset_t *preset,
                                                       uint8_t row,
                                                       int8_t direction);

void touch_gamepad_build_mapping_snapshot(const touch_gamepad_config_t *config,
                                          touch_gamepad_mapping_snapshot_t *snapshot);
esp_err_t touch_gamepad_set_tap_binding(touch_gamepad_config_t *config,
                                        uint8_t binding_index,
                                        uint8_t button);
esp_err_t touch_gamepad_set_slide_binding(touch_gamepad_config_t *config,
                                          int8_t axis_x,
                                          int8_t axis_y);
void touch_gamepad_log_configuration(const touch_gamepad_config_t *config);

#ifdef __cplusplus
}
#endif
