/*
 * Waveshare board bring-up implementation (ESP32-S3-Touch-LCD-3.5B and
 * ESP32-S3-Touch-LCD-7).
 *
 * The 3.5B powers its AXS15231B display and touch controller from an AXP2101
 * PMIC and gates the display reset through a TCA9554 I/O expander. The LCD-7
 * instead gates its backlight and its GT911 touch reset through a CH422G I/O
 * expander. On both boards the expander(s) share one I2C bus with the touch
 * controller (SDA/SCL from boards.h). This module creates that bus once and
 * keeps it alive: the touch driver reuses the same handle through
 * waveshare_board_get_i2c_bus() instead of opening a second bus on the same I2C
 * port.
 *
 * 3.5B bring-up mirrors the official Waveshare esp32-s3-touch-lcd-3.5b board
 * support package:
 *   - Program the AXP2101 rails (DC1 3.3V, ALDO1 3.3V, BLDO1 1.5V, BLDO2 2.8V)
 *     that feed the ESP32-S3, the panel and the touch controller.
 *   - Drive the TCA9554 outputs to release the display reset.
 *
 * LCD-7 bring-up mirrors the official Waveshare ESP32-S3-Touch-LCD-7 ESP-IDF
 * example (waveshare_esp32_s3_touch_reset() / waveshare_rgb_lcd_backlight_on()
 * in waveshareteam/ESP32-S3-Touch-LCD-7):
 *   - Enable the CH422G expander outputs (write 0x01 to its mode/system
 *     pseudo-address).
 *   - Reset the GT911 by driving BOARD_TOUCH_GT911_RESET_GPIO low while the
 *     CH422G output register's EXIO1 bit is low, then releasing EXIO1.
 *   - Later, once the panel and touch are up, drive the CH422G output register
 *     to also enable the backlight (EXIO2) -- see waveshare_board_backlight_on().
 *
 * Because these boards can keep power applied to the expander across an
 * ESP32-S3 warm reset, an interrupted transaction can leave the shared I2C bus
 * stuck (SDA held low). This code bit-bangs a recovery sequence before
 * installing the I2C driver so the first transaction does not NACK. Register
 * writes are done directly (no probe): the writes themselves are the presence
 * test, and a failure only warns (returning ESP_OK) so a board that still boots
 * without a rail can be debugged.
 *
 * ASCII only. See AGENTS.md.
 */
#include "waveshare_board.h"

#include "esp_log.h"

#include "boards.h"

static const char *TAG = "waveshare_board";

#if defined(CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_35B) || defined(CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_7)

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define WS_I2C_PORT I2C_NUM_0
#define WS_I2C_HZ 100000

#if defined(CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_35B)

/* AXP2101 register map (subset used to program the display/touch power rails). */
#define AXP2101_REG_PWRON_CFG 0x22
#define AXP2101_REG_PWROFF_CFG 0x27
#define AXP2101_REG_DCDC_CTRL 0x80
#define AXP2101_REG_LDO_CTRL0 0x90
#define AXP2101_REG_LDO_CTRL1 0x91
#define AXP2101_REG_DC1_VOLT 0x82
#define AXP2101_REG_ALDO1_VOLT 0x92
#define AXP2101_REG_BLDO1_VOLT 0x96
#define AXP2101_REG_BLDO2_VOLT 0x97
#define AXP2101_REG_CHG_VOLT 0x64
#define AXP2101_REG_CHG_PRECHG 0x61
#define AXP2101_REG_CHG_CURRENT 0x62
#define AXP2101_REG_CHG_TERM 0x63

/* TCA9554 register map (TI datasheet). */
#define TCA9554_REG_OUTPUT 0x01
#define TCA9554_REG_CONFIG 0x03 /* 1 = input, 0 = output (power-up default 0xFF) */
#define TCA9554_PIN0 (1 << 0)
#define TCA9554_PIN1 (1 << 1)

#else /* CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_7 */

/*
 * CH422G output register bit used during touch reset (from the vendor BSP). The
 * chip has 8 open-drain EXIO outputs written as a single byte to
 * BOARD_CH422G_OUTPUT_I2C_ADDR; the other bits set by the raw values below are
 * reproduced from the vendor sequence as-is (see ws_init_ch422g_touch_reset()
 * and waveshare_board_backlight_on()).
 */
#define CH422G_OUT_TOUCH_RESET_BIT (1 << 1) /* EXIO1: GT911 TP_RST */

#endif

/*
 * Persistent shared I2C bus. Created once during bring-up and kept alive for the
 * lifetime of the firmware so the touch driver can reuse it (see
 * waveshare_board_get_i2c_bus()). NULL until a bus is successfully created.
 */
static i2c_master_bus_handle_t s_i2c_bus = NULL;

#if defined(CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_35B)
static esp_err_t ws_write_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t value)
{
    const uint8_t buf[2] = { reg, value };
    return i2c_master_transmit(dev, buf, sizeof(buf), 1000);
}
#endif

/*
 * Recover a stuck I2C bus before installing the master driver: bit-bang up to
 * nine SCL pulses while SDA is held low, then a STOP, so a slave left
 * mid-transaction by a warm reset releases the bus and idles high.
 */
static void ws_i2c_bus_recover(void)
{
    const gpio_num_t sda = BOARD_TOUCH_I2C_SDA_GPIO;
    const gpio_num_t scl = BOARD_TOUCH_I2C_SCL_GPIO;

    const gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << sda) | (1ULL << scl),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
    esp_rom_delay_us(20);

    gpio_set_direction(scl, GPIO_MODE_OUTPUT_OD);
    gpio_set_pull_mode(scl, GPIO_PULLUP_ONLY);
    gpio_set_level(scl, 1);
    esp_rom_delay_us(10);
    for (int i = 0; i < 9 && gpio_get_level(sda) == 0; ++i) {
        gpio_set_level(scl, 0);
        esp_rom_delay_us(10);
        gpio_set_level(scl, 1);
        esp_rom_delay_us(10);
    }

    gpio_set_direction(sda, GPIO_MODE_OUTPUT_OD);
    gpio_set_pull_mode(sda, GPIO_PULLUP_ONLY);
    gpio_set_level(sda, 0);
    esp_rom_delay_us(10);
    gpio_set_level(scl, 1);
    esp_rom_delay_us(10);
    gpio_set_level(sda, 1);
    esp_rom_delay_us(10);

    gpio_set_direction(sda, GPIO_MODE_INPUT);
    gpio_set_direction(scl, GPIO_MODE_INPUT);
    gpio_set_pull_mode(sda, GPIO_PULLUP_ONLY);
    gpio_set_pull_mode(scl, GPIO_PULLUP_ONLY);
    vTaskDelay(pdMS_TO_TICKS(20));
}

static esp_err_t ws_create_bus(void)
{
    ws_i2c_bus_recover();

    const i2c_master_bus_config_t bus_config = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .sda_io_num = BOARD_TOUCH_I2C_SDA_GPIO,
        .scl_io_num = BOARD_TOUCH_I2C_SCL_GPIO,
        .i2c_port = WS_I2C_PORT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bus_config, &s_i2c_bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2c bus create failed: %s", esp_err_to_name(err));
        s_i2c_bus = NULL;
    }
    return err;
}

#if defined(CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_35B)

/*
 * Program the AXP2101 rails that power the ESP32-S3, the AXS15231B panel and the
 * touch controller. Voltages follow the Waveshare BSP: DC1 3.3V, ALDO1 3.3V,
 * BLDO1 1.5V, BLDO2 2.8V, with ALDO1/BLDO1/BLDO2 enabled.
 */
static esp_err_t ws_init_axp2101(void)
{
    const i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BOARD_AXP2101_I2C_ADDR,
        .scl_speed_hz = WS_I2C_HZ,
    };
    i2c_master_dev_handle_t dev = NULL;
    esp_err_t err = i2c_master_bus_add_device(s_i2c_bus, &dev_config, &dev);
    if (err != ESP_OK) {
        return err;
    }

    /* PWRON > OFFLEVEL as power-off source; hold 4s to power off. */
    if (err == ESP_OK) { err = ws_write_reg(dev, AXP2101_REG_PWRON_CFG, 0x06); }
    if (err == ESP_OK) { err = ws_write_reg(dev, AXP2101_REG_PWROFF_CFG, 0x10); }
    /* Disable every DC-DC but DC1 (which powers the ESP32-S3), and all LDOs. */
    if (err == ESP_OK) { err = ws_write_reg(dev, AXP2101_REG_DCDC_CTRL, 0x01); }
    if (err == ESP_OK) { err = ws_write_reg(dev, AXP2101_REG_LDO_CTRL0, 0x00); }
    if (err == ESP_OK) { err = ws_write_reg(dev, AXP2101_REG_LDO_CTRL1, 0x00); }
    /* Rail voltages: register value = (millivolts - base) / step. */
    if (err == ESP_OK) { err = ws_write_reg(dev, AXP2101_REG_DC1_VOLT, (3300 - 1500) / 100); }
    if (err == ESP_OK) { err = ws_write_reg(dev, AXP2101_REG_ALDO1_VOLT, (3300 - 500) / 100); }
    if (err == ESP_OK) { err = ws_write_reg(dev, AXP2101_REG_BLDO1_VOLT, (1500 - 500) / 100); }
    if (err == ESP_OK) { err = ws_write_reg(dev, AXP2101_REG_BLDO2_VOLT, (2800 - 500) / 100); }
    /* Enable ALDO1, BLDO1 and BLDO2. */
    if (err == ESP_OK) { err = ws_write_reg(dev, AXP2101_REG_LDO_CTRL0, 0x31); }
    /* Battery charger defaults (harmless when no battery is attached). */
    if (err == ESP_OK) { err = ws_write_reg(dev, AXP2101_REG_CHG_VOLT, 0x02); }
    if (err == ESP_OK) { err = ws_write_reg(dev, AXP2101_REG_CHG_PRECHG, 0x02); }
    if (err == ESP_OK) { err = ws_write_reg(dev, AXP2101_REG_CHG_CURRENT, 0x08); }
    if (err == ESP_OK) { err = ws_write_reg(dev, AXP2101_REG_CHG_TERM, 0x01); }

    i2c_master_bus_rm_device(dev);
    return err;
}

/*
 * Drive the TCA9554 outputs to release the display reset: configure pins 0 and 1
 * as outputs, pull both low, then raise pin 1. Mirrors the Waveshare BSP.
 */
static esp_err_t ws_init_tca9554(void)
{
    const i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BOARD_TCA9554_I2C_ADDR,
        .scl_speed_hz = WS_I2C_HZ,
    };
    i2c_master_dev_handle_t dev = NULL;
    esp_err_t err = i2c_master_bus_add_device(s_i2c_bus, &dev_config, &dev);
    if (err != ESP_OK) {
        return err;
    }

    /* Config register: 0 = output. Make pins 0 and 1 outputs, leave the rest inputs. */
    if (err == ESP_OK) {
        err = ws_write_reg(dev, TCA9554_REG_CONFIG, (uint8_t)(0xFF & ~(TCA9554_PIN0 | TCA9554_PIN1)));
    }
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(100));
        err = ws_write_reg(dev, TCA9554_REG_OUTPUT, 0x00);
    }
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(100));
        err = ws_write_reg(dev, TCA9554_REG_OUTPUT, TCA9554_PIN1);
    }

    i2c_master_bus_rm_device(dev);
    return err;
}

esp_err_t waveshare_board_bringup(void)
{
    if (ws_create_bus() != ESP_OK) {
        ESP_LOGW(TAG, "shared I2C bus unavailable; continuing without PMIC/expander bring-up");
        return ESP_OK;
    }

    esp_err_t err = ws_init_axp2101();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "AXP2101 (0x%02x) bring-up failed: %s", BOARD_AXP2101_I2C_ADDR, esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "AXP2101 rails programmed");
    }

    err = ws_init_tca9554();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "TCA9554 (0x%02x) bring-up failed: %s", BOARD_TCA9554_I2C_ADDR, esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "TCA9554 released display reset");
    }

    /* Give the rails and the released reset a moment to settle before display init. */
    vTaskDelay(pdMS_TO_TICKS(120));
    return ESP_OK;
}

/* The 3.5B backlight is a plain GPIO driven directly by display.c. */
esp_err_t waveshare_board_backlight_on(void)
{
    return ESP_OK;
}

#else /* CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_7 */

/*
 * Write a single byte to one of the CH422G's fixed pseudo-addresses. The chip
 * has no register byte of its own: the target address (mode/system, input or
 * output) selects the function and the one payload byte is the whole register
 * content.
 */
static esp_err_t ws_ch422g_write(uint8_t i2c_addr, uint8_t value)
{
    const i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = i2c_addr,
        .scl_speed_hz = WS_I2C_HZ,
    };
    i2c_master_dev_handle_t dev = NULL;
    esp_err_t err = i2c_master_bus_add_device(s_i2c_bus, &dev_config, &dev);
    if (err != ESP_OK) {
        return err;
    }

    err = i2c_master_transmit(dev, &value, 1, 1000);

    i2c_master_bus_rm_device(dev);
    return err;
}

/*
 * Reset the GT911 through the combination of a real ESP32-S3 GPIO and the
 * CH422G EXIO1 line, mirroring waveshare_esp32_s3_touch_reset() from the vendor
 * ESP-IDF example: enable the expander outputs, assert reset (EXIO1 low, with
 * the backlight bit already high so the panel is lit once the display comes
 * up), pulse the real GPIO low, then release EXIO1. The backlight bit set here
 * is re-affirmed by waveshare_board_backlight_on() later.
 */
static esp_err_t ws_init_ch422g_touch_reset(void)
{
    const gpio_config_t io_conf = {
        .pin_bit_mask = 1ULL << BOARD_TOUCH_GT911_RESET_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    esp_err_t err = ws_ch422g_write(BOARD_CH422G_MODE_I2C_ADDR, 0x01);
    if (err != ESP_OK) {
        return err;
    }
    err = gpio_config(&io_conf);
    if (err != ESP_OK) {
        return err;
    }

    err = ws_ch422g_write(BOARD_CH422G_OUTPUT_I2C_ADDR, 0x2C);
    if (err != ESP_OK) {
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(100));
    gpio_set_level(BOARD_TOUCH_GT911_RESET_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(100));
    err = ws_ch422g_write(BOARD_CH422G_OUTPUT_I2C_ADDR, 0x2C | CH422G_OUT_TOUCH_RESET_BIT);
    vTaskDelay(pdMS_TO_TICKS(200));
    return err;
}

esp_err_t waveshare_board_bringup(void)
{
    if (ws_create_bus() != ESP_OK) {
        ESP_LOGW(TAG, "shared I2C bus unavailable; continuing without CH422G bring-up");
        return ESP_OK;
    }

    esp_err_t err = ws_init_ch422g_touch_reset();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "CH422G (0x%02x/0x%02x) bring-up failed: %s",
                 BOARD_CH422G_MODE_I2C_ADDR, BOARD_CH422G_OUTPUT_I2C_ADDR, esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "CH422G reset the GT911 touch controller");
    }

    return ESP_OK;
}

/*
 * Enable the backlight through the CH422G output register. Matches the vendor
 * waveshare_rgb_lcd_backlight_on(): the touch-reset bit stays set (released)
 * here, which also leaves the TF card CS bit high (deasserted) and the USB/CAN
 * select bit low (USB mode), the same final register state the vendor sequence
 * produces.
 */
esp_err_t waveshare_board_backlight_on(void)
{
    if (s_i2c_bus == NULL) {
        return ESP_OK;
    }
    esp_err_t err = ws_ch422g_write(BOARD_CH422G_OUTPUT_I2C_ADDR, 0x1E);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "CH422G backlight enable failed: %s", esp_err_to_name(err));
    }
    return ESP_OK;
}

#endif

i2c_master_bus_handle_t waveshare_board_get_i2c_bus(void)
{
    return s_i2c_bus;
}

#else /* Guition: no PMIC / expander on this board */

esp_err_t waveshare_board_bringup(void)
{
    return ESP_OK;
}

esp_err_t waveshare_board_backlight_on(void)
{
    return ESP_OK;
}

i2c_master_bus_handle_t waveshare_board_get_i2c_bus(void)
{
    return NULL;
}

#endif
