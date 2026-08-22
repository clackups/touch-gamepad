/*
 * Capacitive touch controller driver wrapper.
 *
 * Two controllers are supported, selected by the board preset:
 *   - Guition ESP32-S3-4848S040 and Waveshare ESP32-S3-Touch-LCD-7: GT911
 *     (esp_lcd_touch_gt911). On the LCD-7 the GT911 is reset by
 *     waveshare_board_bringup() before touchpad_init() runs (see
 *     waveshare_board.c); the esp_lcd_touch reset/interrupt lines are unused.
 *   - Waveshare ESP32-S3-Touch-LCD-3.5B: AXS15231B (esp_lcd_touch driver bundled
 *     with esp_lcd_axs15231b).
 *
 * Both are read through the common esp_lcd_touch API into up to two simultaneous
 * touch points, which the gesture engine turns into taps and slides.
 *
 * ASCII only. See AGENTS.md.
 */
#include "touchpad.h"

#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"

#include "boards.h"
#include "waveshare_board.h"

#if defined(CONFIG_TOUCH_GAMEPAD_BOARD_GUITION4848S040) || defined(CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_7)
#include "esp_lcd_touch_gt911.h"
#elif defined(CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_35B)
#include "esp_lcd_axs15231b.h"
#endif

static const char *TAG = "touchpad";

#define TOUCHPAD_I2C_PORT I2C_NUM_0
#define TOUCHPAD_I2C_HZ 400000

static esp_lcd_touch_handle_t s_touch = NULL;

/*
 * Touch coordinate frame for the active layout. false: native portrait; true:
 * 480x320 landscape (the "sides" layout on boards that render it landscape).
 * Only the Waveshare read path rotates on it; the square Guition panel never
 * changes orientation.
 */
static bool s_touch_landscape = false;

void touchpad_set_orientation(bool landscape)
{
    s_touch_landscape = landscape;
}

static esp_err_t touchpad_get_bus(i2c_master_bus_handle_t *out_bus)
{
    /*
     * Reuse the shared I2C bus that the board bring-up already created for the
     * on-board I2C peripherals (the AXP2101 PMIC and the TCA9554 expander on the
     * Waveshare 3.5B) when it is available. That bus lives on the same I2C port
     * and pins as the touch controller, so opening a second bus here would fail.
     * On boards without such a bus (Guition) create a dedicated one here.
     */
    i2c_master_bus_handle_t bus_handle = waveshare_board_get_i2c_bus();
    if (bus_handle == NULL) {
        const i2c_master_bus_config_t bus_config = {
            .i2c_port = TOUCHPAD_I2C_PORT,
            .sda_io_num = BOARD_TOUCH_I2C_SDA_GPIO,
            .scl_io_num = BOARD_TOUCH_I2C_SCL_GPIO,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_config, &bus_handle), TAG, "i2c bus");
    }
    *out_bus = bus_handle;
    return ESP_OK;
}

#if defined(CONFIG_TOUCH_GAMEPAD_BOARD_GUITION4848S040) || defined(CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_7)

esp_err_t touchpad_init(void)
{
    i2c_master_bus_handle_t bus_handle = NULL;
    ESP_RETURN_ON_ERROR(touchpad_get_bus(&bus_handle), TAG, "bus");

    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_i2c_config_t io_config = ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
    /*
     * The GT911 answers on its primary address (0x5D) or its backup address
     * (0x14) depending on the INT/RST strapping at power-up. Probe both so the
     * driver binds to whichever the board exposes.
     */
    if (i2c_master_probe(bus_handle, io_config.dev_addr, 1000) != ESP_OK) {
        const uint32_t backup_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP;
        if (i2c_master_probe(bus_handle, backup_addr, 1000) == ESP_OK) {
            io_config.dev_addr = backup_addr;
        }
    }
    ESP_LOGI(TAG, "GT911 I2C address 0x%02x", (unsigned)io_config.dev_addr);
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(bus_handle, &io_config, &io_handle), TAG, "touch io");

    const esp_lcd_touch_config_t touch_config = {
        .x_max = BOARD_LCD_H_RES,
        .y_max = BOARD_LCD_V_RES,
        .rst_gpio_num = BOARD_TOUCH_RST_GPIO,
        .int_gpio_num = BOARD_TOUCH_INT_GPIO,
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = 0,
            .mirror_x = 0,
            .mirror_y = 0,
        },
    };
    ESP_RETURN_ON_ERROR(esp_lcd_touch_new_i2c_gt911(io_handle, &touch_config, &s_touch), TAG, "gt911");

    ESP_LOGI(TAG, "GT911 touch ready");
    return ESP_OK;
}

#elif defined(CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_35B)

/*
 * The AXS15231B panel supports two simultaneous touch points, but the bundled
 * espressif/esp_lcd_axs15231b touch driver hardcodes its read to a single point
 * (AXS_MAX_TOUCH_NUMBER == 1), so esp_lcd_touch_get_coordinates() never reports
 * a second finger. To recover two-finger gestures the Waveshare read path talks
 * to the controller directly through the panel IO handle and parses up to two
 * points, then applies the board's swap/mirror orientation by hand (the
 * esp_lcd_touch layer would otherwise do that inside get_coordinates()).
 *
 * Wire protocol (identical to the vendor driver, just with a larger point
 * count): write an 11-byte read command carrying the requested byte length
 * (N*6 + 2), then read that many bytes. Byte 1 is the reported finger count and
 * each point occupies 6 bytes starting at offset 2: x = (b0 & 0x0F) << 8 | b1,
 * y = (b2 & 0x0F) << 8 | b3.
 */
#define AXS_READ_POINTS TOUCHPAD_MAX_POINTS
#define AXS_READ_LEN ((AXS_READ_POINTS * 6) + 2)

static esp_lcd_panel_io_handle_t s_touch_io = NULL;

esp_err_t touchpad_init(void)
{
    i2c_master_bus_handle_t bus_handle = NULL;
    ESP_RETURN_ON_ERROR(touchpad_get_bus(&bus_handle), TAG, "bus");

    esp_lcd_panel_io_handle_t io_handle = NULL;
    /* workaround for https://github.com/espressif/esp-iot-solution/issues/756 */
    esp_lcd_panel_io_i2c_config_t io_config = ESP_LCD_TOUCH_IO_I2C_AXS15231B_CONFIG();
    io_config.scl_speed_hz = TOUCHPAD_I2C_HZ;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(bus_handle, &io_config, &io_handle), TAG, "touch io");

    const esp_lcd_touch_config_t touch_config = {
        .x_max = BOARD_LCD_H_RES,
        .y_max = BOARD_LCD_V_RES,
        .rst_gpio_num = BOARD_TOUCH_RST_GPIO,
        .int_gpio_num = BOARD_TOUCH_INT_GPIO,
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = BOARD_TOUCH_SWAP_XY,
            .mirror_x = BOARD_TOUCH_MIRROR_X,
            .mirror_y = BOARD_TOUCH_MIRROR_Y,
        },
    };
    ESP_RETURN_ON_ERROR(esp_lcd_touch_new_i2c_axs15231b(io_handle, &touch_config, &s_touch), TAG, "axs15231b");
    /* Keep the IO handle for the direct two-point read used by touchpad_read. */
    s_touch_io = io_handle;

    ESP_LOGI(TAG, "AXS15231B touch ready");
    return ESP_OK;
}

static void touchpad_axs_orient(uint16_t *x, uint16_t *y)
{
#if BOARD_TOUCH_SWAP_XY
    uint16_t tmp = *x;
    *x = *y;
    *y = tmp;
#endif
#if BOARD_TOUCH_MIRROR_X
    *x = (uint16_t)((BOARD_LCD_H_RES - 1) - *x);
#endif
#if BOARD_TOUCH_MIRROR_Y
    *y = (uint16_t)((BOARD_LCD_V_RES - 1) - *y);
#endif
}

uint8_t touchpad_read(touch_gamepad_point_t points[TOUCHPAD_MAX_POINTS])
{
    if (s_touch_io == NULL) {
        return 0;
    }

    uint8_t data[AXS_READ_LEN] = { 0 };
    const uint8_t read_cmd[11] = {
        0xB5, 0xAB, 0xA5, 0x5A, 0x00, 0x00,
        (uint8_t)(AXS_READ_LEN >> 8), (uint8_t)(AXS_READ_LEN & 0xFF),
        0x00, 0x00, 0x00,
    };

    if (esp_lcd_panel_io_tx_param(s_touch_io, -1, read_cmd, sizeof(read_cmd)) != ESP_OK) {
        return 0;
    }
    if (esp_lcd_panel_io_rx_param(s_touch_io, -1, data, sizeof(data)) != ESP_OK) {
        return 0;
    }

    uint8_t reported = (uint8_t)(data[1] & 0x0F);
    if (reported > AXS_READ_POINTS) {
        reported = AXS_READ_POINTS;
    }

    uint8_t count = 0;
    for (uint8_t i = 0; i < reported; ++i) {
        const uint8_t *record = &data[2 + (i * 6)];
        /*
         * The high nibble of the first record byte carries the touch event; a
         * live contact reports 0x04 (press/move) or 0x08. When only one finger
         * is down the controller can still tag the reported count as two and
         * leave a stale/garbage second record behind, so each point must be
         * validated before it is trusted. A phantom point would otherwise be
         * fed to the gesture engine as a real second finger, whose jittering
         * coordinates fail the tap test and keep resetting the corner-unlock
         * sequence -- making the menu impossible to open. Points are ordered,
         * so stop at the first invalid record and keep the valid ones ahead of
         * it. See the reference AXS15231B multitouch driver.
         */
        const uint8_t event = (uint8_t)(record[0] >> 4);
        uint16_t x = (uint16_t)(((record[0] & 0x0F) << 8) | record[1]);
        uint16_t y = (uint16_t)(((record[2] & 0x0F) << 8) | record[3]);

        if ((event != 0x04) && (event != 0x08)) {
            break;
        }
        if ((x >= BOARD_LCD_H_RES) || (y >= BOARD_LCD_V_RES)) {
            break;
        }

        if (s_touch_landscape) {
            /*
             * Landscape ("sides" layout). The controller reports coordinates in
             * the native portrait frame (x: 0..H_RES-1, y: 0..V_RES-1). Rotate
             * them into the 480x320 landscape frame LVGL renders: logical
             * x = native y, logical y = (H_RES-1) - native x. This is the exact
             * inverse of the display rotation in axs_flush_full().
             */
            points[count].x = (int16_t)y;
            points[count].y = (int16_t)((BOARD_LCD_H_RES - 1) - x);
        } else {
            touchpad_axs_orient(&x, &y);
            points[count].x = (int16_t)x;
            points[count].y = (int16_t)y;
        }
        count++;
    }

    return count;
}

#endif /* board-specific touchpad_init / read */

#if !defined(CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_35B)

/*
 * Generic read for boards whose esp_lcd_touch driver already reports every
 * supported point through get_coordinates() (e.g. the GT911 on Guition).
 */
uint8_t touchpad_read(touch_gamepad_point_t points[TOUCHPAD_MAX_POINTS])
{
    if (s_touch == NULL) {
        return 0;
    }

    uint16_t raw_x[TOUCHPAD_MAX_POINTS] = { 0 };
    uint16_t raw_y[TOUCHPAD_MAX_POINTS] = { 0 };
    uint16_t strength[TOUCHPAD_MAX_POINTS] = { 0 };
    uint8_t count = 0;

    esp_lcd_touch_read_data(s_touch);
    if (!esp_lcd_touch_get_coordinates(s_touch, raw_x, raw_y, strength, &count, TOUCHPAD_MAX_POINTS)) {
        return 0;
    }

    if (count > TOUCHPAD_MAX_POINTS) {
        count = TOUCHPAD_MAX_POINTS;
    }

    for (uint8_t i = 0; i < count; ++i) {
#if defined(BOARD_DISPLAY_ROTATE_CW90) && BOARD_DISPLAY_ROTATE_CW90
        /*
         * The touch controller reports coordinates in the panel's native
         * (unrotated) frame, but the image is turned 90 degrees clockwise in
         * software (see display.c). Apply the inverse rotation so a touch lands
         * on the control drawn under the finger. Clockwise image rotation maps a
         * logical point (lx, ly) to the native pixel (H-1-ly, lx); inverting that
         * gives lx = ny and ly = (H-1) - nx. The panel is square, so H == V_RES.
         */
        const uint16_t nx = raw_x[i];
        const uint16_t ny = raw_y[i];
        points[i].x = (int16_t)ny;
        points[i].y = (int16_t)((BOARD_LCD_V_RES - 1) - nx);
#else
        points[i].x = (int16_t)raw_x[i];
        points[i].y = (int16_t)raw_y[i];
#endif
    }

    return count;
}

#endif
