/*
 * Transport-agnostic gamepad backend dispatcher.
 *
 * Holds the cached gamepad report and forwards it to whichever transport is
 * currently active. USB support is only linked in when the board exposes a USB
 * device port.
 *
 * ASCII only. See AGENTS.md.
 */
#include "gamepad_backend.h"

#include <string.h>

#include "esp_log.h"

#include "ble_gamepad.h"
#include "usb_gamepad.h"

static const char *TAG = "gamepad_backend";

/*
 * Logical gamepad state maintained by the application: a bit per named button
 * and six signed 8-bit axes. It is translated into the Xbox Wireless
 * Controller input report by gamepad_backend_build_report() at send time.
 */
static uint16_t s_buttons;
static int8_t s_axes[GAMEPAD_AXIS_COUNT];
static touch_gamepad_transport_t s_transport = TOUCH_GAMEPAD_TRANSPORT_BLE;
static bool s_active = false;

/* Map a signed 8-bit axis [-127, 127] onto an Xbox stick value [0, 65535]. */
static uint16_t gamepad_backend_axis_to_stick(int8_t value)
{
    int32_t scaled = (int32_t)GAMEPAD_HID_STICK_CENTER + (int32_t)value * 256;
    if (scaled < 0) {
        scaled = 0;
    } else if (scaled > GAMEPAD_HID_STICK_MAX) {
        scaled = GAMEPAD_HID_STICK_MAX;
    }
    return (uint16_t)scaled;
}

/*
 * Translate the logical button/axis state into an Xbox Wireless Controller
 * input report. The tap-binding button order (A, B, X, Y, L1, R1, L2, R2,
 * START, SELECT, L3, R3) matches the labels shown in the mapping UI; L2/R2 map
 * onto the analog triggers, everything else onto the Xbox button field.
 */
static void gamepad_backend_build_report(gamepad_report_t *report)
{
    memset(report, 0, sizeof(*report));

    report->x = gamepad_backend_axis_to_stick(s_axes[0]);
    report->y = gamepad_backend_axis_to_stick(s_axes[1]);
    report->z = gamepad_backend_axis_to_stick(s_axes[2]);
    report->rz = gamepad_backend_axis_to_stick(s_axes[3]);
    report->rx = gamepad_backend_axis_to_stick(s_axes[4]);
    report->ry = gamepad_backend_axis_to_stick(s_axes[5]);

    uint16_t xbox_buttons = 0;
    if (s_buttons & (1U << 0)) {
        xbox_buttons |= GAMEPAD_HID_BTN_A;
    }
    if (s_buttons & (1U << 1)) {
        xbox_buttons |= GAMEPAD_HID_BTN_B;
    }
    if (s_buttons & (1U << 2)) {
        xbox_buttons |= GAMEPAD_HID_BTN_X;
    }
    if (s_buttons & (1U << 3)) {
        xbox_buttons |= GAMEPAD_HID_BTN_Y;
    }
    if (s_buttons & (1U << 4)) {
        xbox_buttons |= GAMEPAD_HID_BTN_LB;
    }
    if (s_buttons & (1U << 5)) {
        xbox_buttons |= GAMEPAD_HID_BTN_RB;
    }
    if (s_buttons & (1U << 6)) {
        report->brake = GAMEPAD_HID_TRIGGER_MAX;
    }
    if (s_buttons & (1U << 7)) {
        report->accelerator = GAMEPAD_HID_TRIGGER_MAX;
    }
    if (s_buttons & (1U << 8)) {
        xbox_buttons |= GAMEPAD_HID_BTN_MENU;
    }
    if (s_buttons & (1U << 9)) {
        xbox_buttons |= GAMEPAD_HID_BTN_VIEW;
    }
    if (s_buttons & (1U << 10)) {
        xbox_buttons |= GAMEPAD_HID_BTN_LS;
    }
    if (s_buttons & (1U << 11)) {
        xbox_buttons |= GAMEPAD_HID_BTN_RS;
    }
    report->buttons = xbox_buttons;
}

esp_err_t gamepad_backend_start(touch_gamepad_transport_t transport)
{
    esp_err_t err;

    if (s_active) {
        gamepad_backend_stop();
    }

    gamepad_backend_reset_state();

    if (transport == TOUCH_GAMEPAD_TRANSPORT_USB) {
#if CONFIG_TOUCH_GAMEPAD_ENABLE_USB
        err = usb_gamepad_start();
#else
        ESP_LOGE(TAG, "USB transport requested but not supported on this board");
        return ESP_ERR_NOT_SUPPORTED;
#endif
    } else {
        err = ble_gamepad_start();
    }

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start %s transport: %s",
                 touch_gamepad_transport_name(transport), esp_err_to_name(err));
        return err;
    }

    s_transport = transport;
    s_active = true;
    return ESP_OK;
}

void gamepad_backend_stop(void)
{
    if (!s_active) {
        return;
    }

    if (s_transport == TOUCH_GAMEPAD_TRANSPORT_USB) {
        usb_gamepad_stop();
    } else {
        ble_gamepad_stop();
    }

    s_active = false;
}

bool gamepad_backend_connected(void)
{
    if (!s_active) {
        return false;
    }

    return (s_transport == TOUCH_GAMEPAD_TRANSPORT_USB) ? usb_gamepad_connected()
                                                        : ble_gamepad_connected();
}

void gamepad_backend_set_button(uint8_t button_index, bool pressed)
{
    if (button_index >= GAMEPAD_BUTTON_COUNT) {
        return;
    }

    const uint16_t mask = (uint16_t)(1U << button_index);
    if (pressed) {
        s_buttons |= mask;
    } else {
        s_buttons &= (uint16_t)~mask;
    }
}

void gamepad_backend_set_axis(uint8_t axis_index, int8_t value)
{
    if (axis_index >= GAMEPAD_AXIS_COUNT) {
        return;
    }

    s_axes[axis_index] = value;
}

void gamepad_backend_reset_state(void)
{
    s_buttons = 0;
    memset(s_axes, 0, sizeof(s_axes));
}

void gamepad_backend_send(void)
{
    if (!s_active) {
        return;
    }

    gamepad_report_t report;
    gamepad_backend_build_report(&report);

    if (s_transport == TOUCH_GAMEPAD_TRANSPORT_USB) {
        usb_gamepad_send(&report);
    } else {
        ble_gamepad_send(&report);
    }
}

esp_err_t gamepad_backend_restart_pairing(void)
{
    if (s_active && s_transport == TOUCH_GAMEPAD_TRANSPORT_BLE) {
        return ble_gamepad_restart_pairing();
    }

    return ESP_OK;
}
