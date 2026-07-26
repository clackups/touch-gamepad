/*
 * Shared HID gamepad definition used by both the BLE and USB backends.
 *
 * The device presents itself as a Microsoft Xbox Wireless Controller (model
 * 1914, VID 0x045E / PID 0x0B13). The report map and the input report layout
 * below are the ones a genuine Xbox Wireless Controller exposes over Bluetooth
 * LE, so hosts recognise the device as an Xbox pad and apply their standard
 * button and axis mapping. Keeping a single descriptor guarantees the host sees
 * an identical device regardless of the active transport.
 *
 * The report map and the input report carry two extra 16-bit axes (Rx and Ry)
 * appended after the genuine Xbox fields. Hosts that map an Xbox pad by its
 * fixed report layout are unaffected (the leading 16 bytes are byte identical),
 * while hosts that parse the report map can drive their right stick from the
 * Rx/Ry usages, which is what the "Buttons and axes" menu offers as an
 * alternative to the Xbox-native Z/Rz right stick.
 *
 * The application still works with a simple logical model (a bitmask of named
 * buttons and six signed 8-bit axes); gamepad_backend.c translates that model
 * into the Xbox input report at send time.
 *
 * ASCII only. See AGENTS.md.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Logical model exposed to the rest of the firmware (tap/slide bindings). */
#define GAMEPAD_AXIS_COUNT 6
#define GAMEPAD_BUTTON_COUNT 16

/* Report IDs declared by the Xbox report map. */
#define GAMEPAD_HID_INPUT_REPORT_ID 0x01
#define GAMEPAD_HID_OUTPUT_REPORT_ID 0x03

/* USB / BLE device identity (Xbox Wireless Controller, model 1914). */
#define GAMEPAD_HID_VENDOR_ID 0x045E
#define GAMEPAD_HID_PRODUCT_ID 0x0B13
#define GAMEPAD_HID_VERSION 0x0509
#define GAMEPAD_HID_PRODUCT_NAME "Xbox Wireless Controller"
#define GAMEPAD_HID_MANUFACTURER_NAME "Microsoft"

/* Xbox input report field ranges. */
#define GAMEPAD_HID_STICK_CENTER 0x8000
#define GAMEPAD_HID_STICK_MAX 0xFFFF
#define GAMEPAD_HID_TRIGGER_MAX 0x03FF

/* Xbox button bitmasks (as packed in the 15-bit buttons field). */
#define GAMEPAD_HID_BTN_A 0x0001
#define GAMEPAD_HID_BTN_B 0x0002
#define GAMEPAD_HID_BTN_X 0x0008
#define GAMEPAD_HID_BTN_Y 0x0010
#define GAMEPAD_HID_BTN_LB 0x0040
#define GAMEPAD_HID_BTN_RB 0x0080
#define GAMEPAD_HID_BTN_VIEW 0x0400   /* "Select"/View */
#define GAMEPAD_HID_BTN_MENU 0x0800   /* "Start"/Menu */
#define GAMEPAD_HID_BTN_HOME 0x1000   /* Xbox/Guide */
#define GAMEPAD_HID_BTN_LS 0x2000     /* Left stick click */
#define GAMEPAD_HID_BTN_RS 0x4000     /* Right stick click */

/*
 * Xbox Wireless Controller input report (report ID 0x01). Field order and sizes
 * match the report map below exactly, so the packed struct maps 1:1 onto the
 * bytes sent to the host.
 */
typedef struct __attribute__((packed)) {
    uint16_t x;            /* Left stick X  (0..65535, center 0x8000) */
    uint16_t y;            /* Left stick Y  (0..65535, center 0x8000) */
    uint16_t z;            /* Right stick X (0..65535, center 0x8000) */
    uint16_t rz;           /* Right stick Y (0..65535, center 0x8000) */
    uint16_t brake;        /* Left trigger  (10 bits + 6 bits padding) */
    uint16_t accelerator;  /* Right trigger (10 bits + 6 bits padding) */
    uint8_t hat;           /* D-pad hat switch (4 bits + 4 bits padding) */
    uint16_t buttons;      /* 15 buttons + 1 bit padding */
    uint8_t share;         /* Record/Share button (1 bit + 7 bits padding) */
    uint16_t rx;           /* Alternate right stick X (0..65535, center 0x8000) */
    uint16_t ry;           /* Alternate right stick Y (0..65535, center 0x8000) */
} gamepad_report_t;

/*
 * Xbox Wireless Controller (model 1914) HID report descriptor, reused by the
 * BLE HID report map and the USB HID interface. It declares a gamepad input
 * report (ID 1) and a rumble output report (ID 3). The only deviation from the
 * genuine controller is the trailing Rx/Ry axis pair described above.
 */
#define GAMEPAD_HID_REPORT_DESCRIPTOR                                          \
    0x05, 0x01,       /* Usage Page (Generic Desktop) */                      \
    0x09, 0x05,       /* Usage (Game Pad) */                                  \
    0xA1, 0x01,       /* Collection (Application) */                          \
    0x85, GAMEPAD_HID_INPUT_REPORT_ID, /*   Report ID (1) */                  \
    0x09, 0x01,       /*   Usage (Pointer) */                                 \
    0xA1, 0x00,       /*   Collection (Physical) */                           \
    0x09, 0x30,       /*     Usage (X) */                                     \
    0x09, 0x31,       /*     Usage (Y) */                                     \
    0x15, 0x00,       /*     Logical Minimum (0) */                           \
    0x27, 0xFF, 0xFF, 0x00, 0x00, /*     Logical Maximum (65535) */           \
    0x95, 0x02,       /*     Report Count (2) */                              \
    0x75, 0x10,       /*     Report Size (16) */                              \
    0x81, 0x02,       /*     Input (Data,Var,Abs) */                          \
    0xC0,             /*   End Collection */                                  \
    0x09, 0x01,       /*   Usage (Pointer) */                                 \
    0xA1, 0x00,       /*   Collection (Physical) */                           \
    0x09, 0x32,       /*     Usage (Z) */                                     \
    0x09, 0x35,       /*     Usage (Rz) */                                    \
    0x15, 0x00,       /*     Logical Minimum (0) */                           \
    0x27, 0xFF, 0xFF, 0x00, 0x00, /*     Logical Maximum (65535) */           \
    0x95, 0x02,       /*     Report Count (2) */                              \
    0x75, 0x10,       /*     Report Size (16) */                              \
    0x81, 0x02,       /*     Input (Data,Var,Abs) */                          \
    0xC0,             /*   End Collection */                                  \
    0x05, 0x02,       /*   Usage Page (Simulation Controls) */                \
    0x09, 0xC5,       /*   Usage (Brake) */                                   \
    0x15, 0x00,       /*   Logical Minimum (0) */                             \
    0x26, 0xFF, 0x03, /*   Logical Maximum (1023) */                          \
    0x95, 0x01,       /*   Report Count (1) */                                \
    0x75, 0x0A,       /*   Report Size (10) */                                \
    0x81, 0x02,       /*   Input (Data,Var,Abs) */                            \
    0x15, 0x00,       /*   Logical Minimum (0) */                             \
    0x25, 0x00,       /*   Logical Maximum (0) */                             \
    0x75, 0x06,       /*   Report Size (6) */                                 \
    0x95, 0x01,       /*   Report Count (1) */                                \
    0x81, 0x03,       /*   Input (Const,Var,Abs) padding */                   \
    0x05, 0x02,       /*   Usage Page (Simulation Controls) */                \
    0x09, 0xC4,       /*   Usage (Accelerator) */                             \
    0x15, 0x00,       /*   Logical Minimum (0) */                             \
    0x26, 0xFF, 0x03, /*   Logical Maximum (1023) */                          \
    0x95, 0x01,       /*   Report Count (1) */                                \
    0x75, 0x0A,       /*   Report Size (10) */                                \
    0x81, 0x02,       /*   Input (Data,Var,Abs) */                            \
    0x15, 0x00,       /*   Logical Minimum (0) */                             \
    0x25, 0x00,       /*   Logical Maximum (0) */                             \
    0x75, 0x06,       /*   Report Size (6) */                                 \
    0x95, 0x01,       /*   Report Count (1) */                                \
    0x81, 0x03,       /*   Input (Const,Var,Abs) padding */                   \
    0x05, 0x01,       /*   Usage Page (Generic Desktop) */                    \
    0x09, 0x39,       /*   Usage (Hat switch) */                              \
    0x15, 0x01,       /*   Logical Minimum (1) */                             \
    0x25, 0x08,       /*   Logical Maximum (8) */                             \
    0x35, 0x00,       /*   Physical Minimum (0) */                            \
    0x46, 0x3B, 0x01, /*   Physical Maximum (315) */                          \
    0x66, 0x14, 0x00, /*   Unit (Degrees) */                                  \
    0x75, 0x04,       /*   Report Size (4) */                                 \
    0x95, 0x01,       /*   Report Count (1) */                                \
    0x81, 0x42,       /*   Input (Data,Var,Abs,Null) */                       \
    0x75, 0x04,       /*   Report Size (4) */                                 \
    0x95, 0x01,       /*   Report Count (1) */                                \
    0x15, 0x00,       /*   Logical Minimum (0) */                             \
    0x25, 0x00,       /*   Logical Maximum (0) */                             \
    0x35, 0x00,       /*   Physical Minimum (0) */                            \
    0x45, 0x00,       /*   Physical Maximum (0) */                            \
    0x65, 0x00,       /*   Unit (None) */                                     \
    0x81, 0x03,       /*   Input (Const,Var,Abs) padding */                   \
    0x05, 0x09,       /*   Usage Page (Button) */                             \
    0x19, 0x01,       /*   Usage Minimum (Button 1) */                        \
    0x29, 0x0F,       /*   Usage Maximum (Button 15) */                       \
    0x15, 0x00,       /*   Logical Minimum (0) */                             \
    0x25, 0x01,       /*   Logical Maximum (1) */                             \
    0x75, 0x01,       /*   Report Size (1) */                                 \
    0x95, 0x0F,       /*   Report Count (15) */                               \
    0x81, 0x02,       /*   Input (Data,Var,Abs) */                            \
    0x15, 0x00,       /*   Logical Minimum (0) */                             \
    0x25, 0x00,       /*   Logical Maximum (0) */                             \
    0x75, 0x01,       /*   Report Size (1) */                                 \
    0x95, 0x01,       /*   Report Count (1) */                                \
    0x81, 0x03,       /*   Input (Const,Var,Abs) padding */                   \
    0x05, 0x0C,       /*   Usage Page (Consumer) */                           \
    0x0A, 0xB2, 0x00, /*   Usage (Record) */                                  \
    0x15, 0x00,       /*   Logical Minimum (0) */                             \
    0x25, 0x01,       /*   Logical Maximum (1) */                             \
    0x95, 0x01,       /*   Report Count (1) */                                \
    0x75, 0x01,       /*   Report Size (1) */                                 \
    0x81, 0x02,       /*   Input (Data,Var,Abs) */                            \
    0x15, 0x00,       /*   Logical Minimum (0) */                             \
    0x25, 0x00,       /*   Logical Maximum (0) */                             \
    0x75, 0x07,       /*   Report Size (7) */                                 \
    0x95, 0x01,       /*   Report Count (1) */                                \
    0x81, 0x03,       /*   Input (Const,Var,Abs) padding */                   \
    0x05, 0x01,       /*   Usage Page (Generic Desktop) */                    \
    0x09, 0x01,       /*   Usage (Pointer) */                                 \
    0xA1, 0x00,       /*   Collection (Physical) */                           \
    0x09, 0x33,       /*     Usage (Rx) */                                    \
    0x09, 0x34,       /*     Usage (Ry) */                                    \
    0x15, 0x00,       /*     Logical Minimum (0) */                           \
    0x27, 0xFF, 0xFF, 0x00, 0x00, /*     Logical Maximum (65535) */           \
    0x95, 0x02,       /*     Report Count (2) */                              \
    0x75, 0x10,       /*     Report Size (16) */                              \
    0x81, 0x02,       /*     Input (Data,Var,Abs) */                          \
    0xC0,             /*   End Collection */                                  \
    0x05, 0x0F,       /*   Usage Page (Physical Interface Device) */          \
    0x09, 0x21,       /*   Usage (Set Effect Report) */                       \
    0x85, GAMEPAD_HID_OUTPUT_REPORT_ID, /*   Report ID (3) */                 \
    0xA1, 0x02,       /*   Collection (Logical) */                            \
    0x09, 0x97,       /*     Usage (DC Enable Actuators) */                   \
    0x15, 0x00,       /*     Logical Minimum (0) */                           \
    0x25, 0x01,       /*     Logical Maximum (1) */                           \
    0x75, 0x04,       /*     Report Size (4) */                               \
    0x95, 0x01,       /*     Report Count (1) */                              \
    0x91, 0x02,       /*     Output (Data,Var,Abs) */                         \
    0x15, 0x00,       /*     Logical Minimum (0) */                           \
    0x25, 0x00,       /*     Logical Maximum (0) */                           \
    0x75, 0x04,       /*     Report Size (4) */                               \
    0x95, 0x01,       /*     Report Count (1) */                              \
    0x91, 0x03,       /*     Output (Const,Var,Abs) padding */                \
    0x09, 0x70,       /*     Usage (Magnitude) */                             \
    0x15, 0x00,       /*     Logical Minimum (0) */                           \
    0x25, 0x64,       /*     Logical Maximum (100) */                         \
    0x75, 0x08,       /*     Report Size (8) */                               \
    0x95, 0x04,       /*     Report Count (4) */                              \
    0x91, 0x02,       /*     Output (Data,Var,Abs) */                         \
    0x09, 0x50,       /*     Usage (Duration) */                              \
    0x66, 0x01, 0x10, /*     Unit (Seconds) */                                \
    0x55, 0x0E,       /*     Unit Exponent (-2) */                            \
    0x15, 0x00,       /*     Logical Minimum (0) */                           \
    0x26, 0xFF, 0x00, /*     Logical Maximum (255) */                         \
    0x75, 0x08,       /*     Report Size (8) */                               \
    0x95, 0x01,       /*     Report Count (1) */                              \
    0x91, 0x02,       /*     Output (Data,Var,Abs) */                         \
    0x09, 0xA7,       /*     Usage (Start Delay) */                           \
    0x15, 0x00,       /*     Logical Minimum (0) */                           \
    0x26, 0xFF, 0x00, /*     Logical Maximum (255) */                         \
    0x75, 0x08,       /*     Report Size (8) */                               \
    0x95, 0x01,       /*     Report Count (1) */                              \
    0x91, 0x02,       /*     Output (Data,Var,Abs) */                         \
    0x65, 0x00,       /*     Unit (None) */                                   \
    0x55, 0x00,       /*     Unit Exponent (0) */                             \
    0x09, 0x7C,       /*     Usage (Loop Count) */                            \
    0x15, 0x00,       /*     Logical Minimum (0) */                           \
    0x26, 0xFF, 0x00, /*     Logical Maximum (255) */                         \
    0x75, 0x08,       /*     Report Size (8) */                               \
    0x95, 0x01,       /*     Report Count (1) */                              \
    0x91, 0x02,       /*     Output (Data,Var,Abs) */                         \
    0xC0,             /*   End Collection */                                  \
    0xC0              /* End Collection */

#ifdef __cplusplus
}
#endif
