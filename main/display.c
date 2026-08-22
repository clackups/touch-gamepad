/*
 * Display bring-up and LVGL port integration.
 *
 * Three panel families are supported, selected by the board preset:
 *   - Guition ESP32-S3-4848S040: ST7701 480x480 RGB panel. The controller is
 *     initialized over a 3-wire SPI bus while pixel data travels over the 16-bit
 *     RGB parallel bus.
 *   - Waveshare ESP32-S3-Touch-LCD-7: plain 800x480 RGB panel with no command
 *     interface at all -- pixel data travels over the same kind of 16-bit RGB
 *     parallel bus as the Guition panel, but there is no vendor init sequence to
 *     send, so it is driven with the bare esp_lcd_rgb_panel API.
 *   - Waveshare ESP32-S3-Touch-LCD-3.5B: AXS15231B 320x480 panel driven over a
 *     quad SPI (QSPI) bus in portrait orientation.
 *
 * LVGL is driven through the esp_lvgl_port helper which owns the flush task and
 * tick source.
 *
 * ASCII only. See AGENTS.md.
 */
#include "display.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"

#include "boards.h"
#include "waveshare_board.h"

#if defined(CONFIG_TOUCH_GAMEPAD_BOARD_GUITION4848S040)
#include "esp_lcd_panel_io_additions.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_lcd_st7701.h"
#elif defined(CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_7)
#include "esp_lcd_panel_rgb.h"
#elif defined(CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_35B)
#include <string.h>

#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

static const char *TAG = "display";

#if defined(CONFIG_TOUCH_GAMEPAD_BOARD_GUITION4848S040) || defined(CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_7)
static esp_lcd_panel_handle_t s_panel = NULL;
#endif
static lv_display_t *s_display = NULL;

/*
 * Height (in scan lines) of each LVGL draw buffer. LVGL renders only the
 * invalidated (dirty) areas into these buffers and esp_lvgl_port pushes just
 * those rectangles to the panel, so the buffers only need to hold the largest
 * expected dirty region rather than the whole screen. A quarter-screen buffer
 * comfortably covers the moving joystick vector while keeping partial updates
 * cheap.
 */
#define BOARD_LCD_DRAW_BUFFER_LINES (BOARD_LCD_V_RES / 4)

static esp_err_t display_backlight_on(void)
{
#if BOARD_LCD_BL_GPIO >= 0
    const gpio_config_t bl_cfg = {
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = 1ULL << BOARD_LCD_BL_GPIO,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&bl_cfg), TAG, "backlight gpio");
    ESP_RETURN_ON_ERROR(gpio_set_level(BOARD_LCD_BL_GPIO, BOARD_LCD_BL_ON_LEVEL), TAG, "backlight level");
#endif
    /* No-op on boards where the backlight is a plain GPIO (BOARD_LCD_BL_GPIO
     * above); on the Waveshare LCD-7 it drives the CH422G output register. */
    ESP_RETURN_ON_ERROR(waveshare_board_backlight_on(), TAG, "backlight expander");
    return ESP_OK;
}

#if defined(CONFIG_TOUCH_GAMEPAD_BOARD_GUITION4848S040) || defined(CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_7)

/*
 * Height (in scan lines) of the internal SRAM bounce buffer used by the RGB
 * panel. Without a bounce buffer the LCD DMA reads pixels straight from PSRAM
 * over the shared AHB bus; under heavy PSRAM traffic those reads stall and the
 * panel shows random colorful parallel lines instead of the framebuffer. A
 * small bounce buffer (a handful of lines) is copied from PSRAM in an ISR and
 * fed to the panel from fast internal RAM, which removes the artifacts. Ten
 * lines is a small fraction of either panel's height and fits comfortably in
 * internal RAM.
 */
#define BOARD_LCD_BOUNCE_BUFFER_LINES 10

static const esp_lcd_rgb_timing_t s_panel_timing = {
    .pclk_hz = BOARD_LCD_PCLK_HZ,
    .h_res = BOARD_LCD_H_RES,
    .v_res = BOARD_LCD_V_RES,
    .hsync_pulse_width = BOARD_LCD_HSYNC_PULSE_WIDTH,
    .hsync_back_porch = BOARD_LCD_HSYNC_BACK_PORCH,
    .hsync_front_porch = BOARD_LCD_HSYNC_FRONT_PORCH,
    .vsync_pulse_width = BOARD_LCD_VSYNC_PULSE_WIDTH,
    .vsync_back_porch = BOARD_LCD_VSYNC_BACK_PORCH,
    .vsync_front_porch = BOARD_LCD_VSYNC_FRONT_PORCH,
    .flags.pclk_active_neg = BOARD_LCD_PCLK_ACTIVE_NEG,
};

#if defined(CONFIG_TOUCH_GAMEPAD_BOARD_GUITION4848S040)

/*
 * Vendor-specific ST7701 initialization sequence for the Guition
 * ESP32-S3-4848S040 panel (the "type9" sequence shared by the Espressif
 * ESP32_Display_Panel test, the fasmide bootstrap, ESPHome, LovyanGFX and the
 * pljakobs driver). The esp_lcd_st7701 component default targets a different
 * panel variant (different power/gamma/GIP tables) and leaves this panel showing
 * scrambled colored lines, so the correct sequence must be supplied explicitly.
 * The sequence ends with sleep-out (0x11) and display-on (0x29) because
 * auto_del_panel_io deletes the 3-wire SPI IO right after these commands are
 * sent, leaving no way to issue display-on later.
 */
static const st7701_lcd_init_cmd_t s_st7701_init_cmds[] = {
    { 0xFF, (uint8_t []){ 0x77, 0x01, 0x00, 0x00, 0x10 }, 5, 0 },
    { 0xC0, (uint8_t []){ 0x3B, 0x00 }, 2, 0 },
    { 0xC1, (uint8_t []){ 0x0D, 0x02 }, 2, 0 },
    { 0xC2, (uint8_t []){ 0x31, 0x05 }, 2, 0 },
    { 0xCD, (uint8_t []){ 0x00 }, 1, 0 },
    { 0xB0, (uint8_t []){ 0x00, 0x11, 0x18, 0x0E, 0x11, 0x06, 0x07, 0x08,
                          0x07, 0x22, 0x04, 0x12, 0x0F, 0xAA, 0x31, 0x18 }, 16, 0 },
    { 0xB1, (uint8_t []){ 0x00, 0x11, 0x19, 0x0E, 0x12, 0x07, 0x08, 0x08,
                          0x08, 0x22, 0x04, 0x11, 0x11, 0xA9, 0x32, 0x18 }, 16, 0 },
    { 0xFF, (uint8_t []){ 0x77, 0x01, 0x00, 0x00, 0x11 }, 5, 0 },
    { 0xB0, (uint8_t []){ 0x60 }, 1, 0 },
    { 0xB1, (uint8_t []){ 0x32 }, 1, 0 },
    { 0xB2, (uint8_t []){ 0x07 }, 1, 0 },
    { 0xB3, (uint8_t []){ 0x80 }, 1, 0 },
    { 0xB5, (uint8_t []){ 0x49 }, 1, 0 },
    { 0xB7, (uint8_t []){ 0x85 }, 1, 0 },
    { 0xB8, (uint8_t []){ 0x21 }, 1, 0 },
    { 0xC1, (uint8_t []){ 0x78 }, 1, 0 },
    { 0xC2, (uint8_t []){ 0x78 }, 1, 0 },
    { 0xE0, (uint8_t []){ 0x00, 0x1B, 0x02 }, 3, 0 },
    { 0xE1, (uint8_t []){ 0x08, 0xA0, 0x00, 0x00, 0x07, 0xA0, 0x00, 0x00,
                          0x00, 0x44, 0x44 }, 11, 0 },
    { 0xE2, (uint8_t []){ 0x11, 0x11, 0x44, 0x44, 0xED, 0xA0, 0x00, 0x00,
                          0xEC, 0xA0, 0x00, 0x00 }, 12, 0 },
    { 0xE3, (uint8_t []){ 0x00, 0x00, 0x11, 0x11 }, 4, 0 },
    { 0xE4, (uint8_t []){ 0x44, 0x44 }, 2, 0 },
    { 0xE5, (uint8_t []){ 0x0A, 0xE9, 0xD8, 0xA0, 0x0C, 0xEB, 0xD8, 0xA0,
                          0x0E, 0xED, 0xD8, 0xA0, 0x10, 0xEF, 0xD8, 0xA0 }, 16, 0 },
    { 0xE6, (uint8_t []){ 0x00, 0x00, 0x11, 0x11 }, 4, 0 },
    { 0xE7, (uint8_t []){ 0x44, 0x44 }, 2, 0 },
    { 0xE8, (uint8_t []){ 0x09, 0xE8, 0xD8, 0xA0, 0x0B, 0xEA, 0xD8, 0xA0,
                          0x0D, 0xEC, 0xD8, 0xA0, 0x0F, 0xEE, 0xD8, 0xA0 }, 16, 0 },
    { 0xEB, (uint8_t []){ 0x02, 0x00, 0xE4, 0xE4, 0x88, 0x00, 0x40 }, 7, 0 },
    { 0xEC, (uint8_t []){ 0x3C, 0x00 }, 2, 0 },
    { 0xED, (uint8_t []){ 0xAB, 0x89, 0x76, 0x54, 0x02, 0xFF, 0xFF, 0xFF,
                          0xFF, 0xFF, 0xFF, 0x20, 0x45, 0x67, 0x98, 0xBA }, 16, 0 },
    { 0xFF, (uint8_t []){ 0x77, 0x01, 0x00, 0x00, 0x13 }, 5, 0 },
    { 0xE5, (uint8_t []){ 0xE4 }, 1, 0 },
    { 0xFF, (uint8_t []){ 0x77, 0x01, 0x00, 0x00, 0x00 }, 5, 0 },
    { 0x11, NULL, 0, 120 },
    { 0x29, NULL, 0, 0 },
};

static esp_err_t display_panel_init(void)
{
    esp_lcd_panel_io_handle_t io_handle = NULL;

    const esp_lcd_panel_io_3wire_spi_config_t io_config = {
        .line_config = {
            .cs_io_type = IO_TYPE_GPIO,
            .cs_gpio_num = BOARD_LCD_SPI_CS_GPIO,
            .scl_io_type = IO_TYPE_GPIO,
            .scl_gpio_num = BOARD_LCD_SPI_SCK_GPIO,
            .sda_io_type = IO_TYPE_GPIO,
            .sda_gpio_num = BOARD_LCD_SPI_SDA_GPIO,
        },
        .expect_clk_speed = PANEL_IO_3WIRE_SPI_CLK_MAX,
        .spi_mode = 0,
        .lcd_cmd_bytes = 1,
        .lcd_param_bytes = 1,
        .flags = {
            .use_dc_bit = 1,
            .dc_zero_on_data = 0,
            .lsb_first = 0,
            .cs_high_active = 0,
            .del_keep_cs_inactive = 1,
        },
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_3wire_spi(&io_config, &io_handle), TAG, "3-wire spi io");

    const int data_gpios[] = BOARD_LCD_DATA_GPIOS;
    esp_lcd_rgb_panel_config_t rgb_config = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .dma_burst_size = 64,
        .data_width = 16,
        .de_gpio_num = BOARD_LCD_DE_GPIO,
        .pclk_gpio_num = BOARD_LCD_PCLK_GPIO,
        .vsync_gpio_num = BOARD_LCD_VSYNC_GPIO,
        .hsync_gpio_num = BOARD_LCD_HSYNC_GPIO,
        .disp_gpio_num = BOARD_LCD_DISP_GPIO,
        .num_fbs = 1,
        .bounce_buffer_size_px = BOARD_LCD_H_RES * BOARD_LCD_BOUNCE_BUFFER_LINES,
        .timings = s_panel_timing,
        .flags.fb_in_psram = 1,
    };
    for (size_t i = 0; i < sizeof(data_gpios) / sizeof(data_gpios[0]); ++i) {
        rgb_config.data_gpio_nums[i] = data_gpios[i];
    }

    st7701_vendor_config_t vendor_config = {
        .rgb_config = &rgb_config,
        .init_cmds = s_st7701_init_cmds,
        .init_cmds_size = sizeof(s_st7701_init_cmds) / sizeof(s_st7701_init_cmds[0]),
        .flags = {
            .auto_del_panel_io = 1,
        },
    };

    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = -1,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = BOARD_LCD_BITS_PER_PIXEL,
        .vendor_config = &vendor_config,
    };

    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7701(io_handle, &panel_config, &s_panel), TAG, "st7701 panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init");
    /*
     * Do not call esp_lcd_panel_disp_on_off() here. With auto_del_panel_io set,
     * the ST7701 driver sends the init sequence (which already includes the
     * display-on command 0x29) and then deletes the 3-wire SPI IO. Because
     * disp_gpio_num is -1 the driver routes display on/off through that IO, so a
     * later disp_on_off call would fail with "Panel IO is deleted". The panel is
     * already on once the RGB signals are running.
     */
    return ESP_OK;
}

#else /* CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_7 */

/*
 * The Waveshare ESP32-S3-Touch-LCD-7 panel has no command interface: it is a
 * plain RGB cell driven purely by the timing signals above, so there is no
 * vendor init sequence and no 3-wire SPI IO to set up -- just the bare
 * esp_lcd_rgb_panel driver, matching the official Waveshare ESP-IDF example
 * (waveshare_esp32_s3_rgb_lcd_init() in waveshareteam/ESP32-S3-Touch-LCD-7).
 */
static esp_err_t display_panel_init(void)
{
    const int data_gpios[] = BOARD_LCD_DATA_GPIOS;
    esp_lcd_rgb_panel_config_t rgb_config = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .dma_burst_size = 64,
        .data_width = 16,
        .de_gpio_num = BOARD_LCD_DE_GPIO,
        .pclk_gpio_num = BOARD_LCD_PCLK_GPIO,
        .vsync_gpio_num = BOARD_LCD_VSYNC_GPIO,
        .hsync_gpio_num = BOARD_LCD_HSYNC_GPIO,
        .disp_gpio_num = BOARD_LCD_DISP_GPIO,
        .num_fbs = 1,
        .bounce_buffer_size_px = BOARD_LCD_H_RES * BOARD_LCD_BOUNCE_BUFFER_LINES,
        .timings = s_panel_timing,
        .flags.fb_in_psram = 1,
    };
    for (size_t i = 0; i < sizeof(data_gpios) / sizeof(data_gpios[0]); ++i) {
        rgb_config.data_gpio_nums[i] = data_gpios[i];
    }

    ESP_RETURN_ON_ERROR(esp_lcd_new_rgb_panel(&rgb_config, &s_panel), TAG, "rgb panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init");
    return ESP_OK;
}

#endif /* board-specific display_panel_init */

static esp_err_t display_lvgl_init(void)
{
    const lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    ESP_RETURN_ON_ERROR(lvgl_port_init(&port_cfg), TAG, "lvgl port");

    const lvgl_port_display_cfg_t disp_cfg = {
        .panel_handle = s_panel,
        .buffer_size = BOARD_LCD_H_RES * BOARD_LCD_DRAW_BUFFER_LINES,
        /*
         * A single draw buffer is enough. For an RGB panel in partial mode the
         * esp_lvgl_port flush is a synchronous copy of the dirty rectangle into
         * the panel's framebuffer (it calls lv_disp_flush_ready() immediately),
         * so there is no asynchronous DMA transfer for a second buffer to overlap
         * with. A second draw buffer would only double the PSRAM traffic and
         * compete with the RGB panel's bounce-buffer DMA, which is exactly the
         * contention that produces the whole-frame disturbance we are trying to
         * avoid.
         */
        .double_buffer = false,
        .hres = BOARD_LCD_H_RES,
        .vres = BOARD_LCD_V_RES,
        .monochrome = false,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {
            .buff_dma = false,
            .buff_spiram = true,
            .swap_bytes = false,
            /*
             * Partial rendering. LVGL renders only the invalidated areas into
             * the smaller draw buffers above and esp_lvgl_port pushes just those
             * rectangles to the panel (the "else" branch of its flush callback).
             * full_refresh/direct_mode are deliberately left off: for an RGB
             * panel both of those repaint and re-transmit the entire framebuffer
             * on every flush and, with two framebuffers, swap between them, which
             * is exactly what made the whole picture jerk when the joystick moved.
             * A single framebuffer (num_fbs = 1) with partial writes updates only
             * the changed pixels in place.
             */
            .full_refresh = false,
            .direct_mode = false,
#if defined(BOARD_DISPLAY_ROTATE_CW90) && BOARD_DISPLAY_ROTATE_CW90
            /*
             * Software rotation. The RGB panel cannot rotate in hardware, so
             * esp_lvgl_port rotates each flushed partial area on the CPU (there
             * is no PPA on the ESP32-S3) into an extra rotation buffer before
             * pushing it to the panel. This keeps the partial-update path above;
             * only the dirty rectangle is rotated and transmitted per flush.
             */
            .sw_rotate = true,
#endif
        },
    };
    const lvgl_port_display_rgb_cfg_t rgb_cfg = {
        .flags = {
            .bb_mode = true,
            /*
             * avoid_tearing would make LVGL draw straight into the panel's
             * framebuffers and force full-frame transfers; keep it off so the
             * partial-update path above is used.
             */
            .avoid_tearing = false,
        },
    };

    s_display = lvgl_port_add_disp_rgb(&disp_cfg, &rgb_cfg);
    if (s_display == NULL) {
        return ESP_FAIL;
    }
#if defined(BOARD_DISPLAY_ROTATE_CW90) && BOARD_DISPLAY_ROTATE_CW90
    /*
     * Rotate the whole screen 90 degrees clockwise (USB port at the top). The
     * ST7701 RGB panel has no hardware rotation, so esp_lvgl_port performs the
     * rotation in software: it rotates every flushed area with lv_draw_sw_rotate
     * and redirects it to the rotated panel coordinates. LV_DISPLAY_ROTATION_270
     * is the LVGL rotation whose area mapping turns the rendered content
     * clockwise on this panel; the matching inverse touch transform lives in
     * touchpad.c. sw_rotate is requested through disp_cfg.flags above so the port
     * allocates the extra rotation buffer.
     */
    lv_display_set_rotation(s_display, LV_DISPLAY_ROTATION_270);
#endif
    return ESP_OK;
}

/*
 * No runtime rotation on either board built from this branch: the Guition
 * panel is square (480x480), so the "sides" layout uses the same orientation as
 * every other layout; the Waveshare LCD-7 panel is landscape (800x480) and its
 * preset keeps every layout in that native orientation instead (see
 * sides_layout_landscape in touch_gamepad.c).
 */
void display_set_layout_orientation(bool landscape)
{
    (void)landscape;
}

#elif defined(CONFIG_TOUCH_GAMEPAD_BOARD_WAVESHARE_35B)

/*
 * Raw-QSPI AXS15231B backend for the Waveshare ESP32-S3-Touch-LCD-3.5B panel.
 *
 * The managed esp_lcd_axs15231b component leaves this panel black at boot: its
 * draw path emits one esp_lcd transaction per chunk, which pulses CS between
 * chunks. The AXS15231B's QSPI memory-write protocol instead requires CS held
 * LOW across the whole pixel burst -- the controller resets its implicit
 * column/page pointer on every CS rising edge, so only the first chunk would
 * land at the RAMWR origin and the rest is dropped. This backend therefore
 * drives the QSPI bus directly and toggles CS by hand:
 *   - Vendor / DCS writes: 8-bit cmd 0x02 + 24-bit addr 0x00 <reg> 0x00, both
 *     phases on all four data lines (MULTILINE); optional parameters on one line.
 *   - Pixel writes: 8-bit cmd 0x32 + 24-bit addr 0x00 <operand> 0x00, data in
 *     QIO mode. operand 0x2C (RAMWR) anchors the write pointer at the CASET
 *     origin for the first chunk; 0x3C (RAMWRC) continues from the current
 *     pointer for the rest of the same CS-low burst.
 * The approach is ported from the hardware-verified driver in
 * Smart-Inclusive-Keyboard/esp32s3_smart_keyboard.
 */

#define AXS_SPI_HOST ((spi_host_device_t)BOARD_LCD_QSPI_HOST)

/* QSPI command preamble for vendor / DCS writes (sent on all four lines). */
#define AXS_CMD_PREAMBLE 0x02
/* QSPI preamble byte for pixel ("memory write") bursts. */
#define AXS_DATA_PREAMBLE_BYTE 0x32
#define AXS_QSPI_MEMWR_RAMWR 0x2C  /* anchor pointer at CASET origin */
#define AXS_QSPI_MEMWR_RAMWRC 0x3C /* continue from current pointer  */

static spi_device_handle_t s_spi = NULL;
/* Per-row DMA scratch (internal RAM): one panel row, big-endian RGB565. */
static uint8_t *s_row_buf = NULL;
/*
 * Logical orientation currently rendered by LVGL. false: native 320x480
 * portrait (used by the "top" layout). true: 480x320 landscape (used by the
 * "sides" layout) -- LVGL renders into a landscape frame and axs_flush_full()
 * rotates it onto the physical portrait panel.
 */
static bool s_landscape = false;

static inline void axs_cs_low(void)
{
    gpio_set_level(BOARD_LCD_QSPI_CS_GPIO, 0);
}

static inline void axs_cs_high(void)
{
    gpio_set_level(BOARD_LCD_QSPI_CS_GPIO, 1);
}

/*
 * Send a vendor / DCS command with optional parameter bytes inside one CS-low
 * pulse. The cmd (0x02) and 24-bit address (0x00 <cmd> 0x00) phases must be sent
 * MULTILINE or the AXS15231B silently drops the frame; parameters go single-line.
 */
static void axs_send_cmd(uint8_t cmd, const uint8_t *params, size_t n_params)
{
    axs_cs_low();

    spi_transaction_ext_t tx = { 0 };
    tx.base.flags = SPI_TRANS_MULTILINE_CMD | SPI_TRANS_MULTILINE_ADDR;
    tx.base.cmd = AXS_CMD_PREAMBLE;
    tx.base.addr = ((uint32_t)cmd) << 8;
    if (n_params > 0) {
        tx.base.length = n_params * 8;
        tx.base.tx_buffer = params;
    }
    ESP_ERROR_CHECK(spi_device_polling_transmit(s_spi, (spi_transaction_t *)&tx));

    axs_cs_high();
}

/*
 * First chunk of a pixel-write burst: carries the QSPI memory-write preamble
 * (cmd 0x32, addr 0x00 <operand> 0x00) with the data phase in 4-line mode. The
 * caller drives CS LOW before this call and keeps it LOW until the last chunk.
 */
static void axs_send_pixels_first(uint8_t operand, const uint8_t *data, size_t n_bytes)
{
    spi_transaction_ext_t tx = { 0 };
    tx.base.flags = SPI_TRANS_MODE_QIO;
    tx.base.cmd = AXS_DATA_PREAMBLE_BYTE;
    tx.base.addr = ((uint32_t)operand) << 8;
    tx.base.length = n_bytes * 8;
    tx.base.tx_buffer = data;
    ESP_ERROR_CHECK(spi_device_polling_transmit(s_spi, (spi_transaction_t *)&tx));
}

/*
 * Continuation chunk of a pixel-write burst: no cmd / addr / dummy phases (the
 * VARIABLE_* flags with the matching _bits = 0 suppress the device-default 8-bit
 * cmd and 24-bit addr), so the panel keeps streaming from the current pointer.
 */
static void axs_send_pixels_cont(const uint8_t *data, size_t n_bytes)
{
    spi_transaction_ext_t tx = { 0 };
    tx.base.flags = SPI_TRANS_MODE_QIO | SPI_TRANS_VARIABLE_CMD |
                    SPI_TRANS_VARIABLE_ADDR | SPI_TRANS_VARIABLE_DUMMY;
    tx.command_bits = 0;
    tx.address_bits = 0;
    tx.dummy_bits = 0;
    tx.base.length = n_bytes * 8;
    tx.base.tx_buffer = data;
    ESP_ERROR_CHECK(spi_device_polling_transmit(s_spi, (spi_transaction_t *)&tx));
}

/* CASET (column address set). RASET (0x2B) is intentionally not sent: the
 * AXS15231B silently ignores it over QSPI and the row pointer is tracked
 * implicitly, so every flush streams the full panel starting at row 0. */
static void axs_set_caset(int x0, int x1)
{
    uint8_t caset[] = {
        (uint8_t)((x0 >> 8) & 0xFF), (uint8_t)(x0 & 0xFF),
        (uint8_t)((x1 >> 8) & 0xFF), (uint8_t)(x1 & 0xFF),
    };
    axs_send_cmd(0x2A, caset, sizeof(caset));
}

/*
 * One vendor-init step. Compound-literal parameter arrays used in the static
 * table below have static storage duration, so the pointers stay valid.
 */
typedef struct {
    uint8_t cmd;
    const uint8_t *data;
    uint8_t len;
    uint16_t delay_ms;
} axs_init_cmd_t;

/*
 * Vendor initialization sequence, transcribed from the hardware-verified
 * driver. SWRESET (0x01) restores POR defaults; SLPOUT (0x11) is issued before
 * any vendor-register writes so the analog rails power up and the writes latch;
 * 0xBB with the 0x5A 0xA5 magic unlocks the write-protected vendor window (and a
 * trailing zero-key 0xBB re-locks it). MADCTL (0x36) stays 0x00 -- the MV bit is
 * unreliable on this silicon, so the 180-degree rotation that puts the USB port
 * at the top is done in software in axs_flush_full() instead. COLMOD is
 * deliberately omitted (0xA0 already sets RGB565
 * QSPI). The sequence ends with DISPON (0x29) and a dummy RAMWR that primes the
 * write pointer.
 */
static const axs_init_cmd_t s_axs15231b_init_cmds[] = {
    { 0x01, NULL, 0, 120 },
    { 0x11, NULL, 0, 120 },
    { 0xBB, (const uint8_t []){ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5A, 0xA5 }, 8, 0 },
    { 0xA0, (uint8_t []){ 0xC0, 0x10, 0x00, 0x02, 0x00, 0x00, 0x04, 0x3F, 0x20, 0x05, 0x3F, 0x3F, 0x00, 0x00, 0x00, 0x00, 0x00 }, 17, 0 },
    { 0xA2, (uint8_t []){ 0x30, 0x3C, 0x24, 0x14, 0xD0, 0x20, 0xFF, 0xE0, 0x40, 0x19, 0x80, 0x80, 0x80, 0x20, 0xF9, 0x10, 0x02, 0xFF, 0xFF, 0xF0, 0x90, 0x01, 0x32, 0xA0, 0x91, 0xE0, 0x20, 0x7F, 0xFF, 0x00, 0x5A }, 31, 0 },
    { 0xD0, (uint8_t []){ 0xE0, 0x40, 0x51, 0x24, 0x08, 0x05, 0x10, 0x01, 0x20, 0x15, 0x42, 0xC2, 0x22, 0x22, 0xAA, 0x03, 0x10, 0x12, 0x60, 0x14, 0x1E, 0x51, 0x15, 0x00, 0x8A, 0x20, 0x00, 0x03, 0x3A, 0x12 }, 30, 0 },
    { 0xA3, (uint8_t []){ 0xA0, 0x06, 0xAA, 0x00, 0x08, 0x02, 0x0A, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x55, 0x55 }, 22, 0 },
    { 0xC1, (uint8_t []){ 0x31, 0x04, 0x02, 0x02, 0x71, 0x05, 0x24, 0x55, 0x02, 0x00, 0x41, 0x00, 0x53, 0xFF, 0xFF, 0xFF, 0x4F, 0x52, 0x00, 0x4F, 0x52, 0x00, 0x45, 0x3B, 0x0B, 0x02, 0x0D, 0x00, 0xFF, 0x40 }, 30, 0 },
    { 0xC3, (uint8_t []){ 0x00, 0x00, 0x00, 0x50, 0x03, 0x00, 0x00, 0x00, 0x01, 0x80, 0x01 }, 11, 0 },
    { 0xC4, (uint8_t []){ 0x00, 0x24, 0x33, 0x80, 0x00, 0xEA, 0x64, 0x32, 0xC8, 0x64, 0xC8, 0x32, 0x90, 0x90, 0x11, 0x06, 0xDC, 0xFA, 0x00, 0x00, 0x80, 0xFE, 0x10, 0x10, 0x00, 0x0A, 0x0A, 0x44, 0x50 }, 29, 0 },
    { 0xC5, (uint8_t []){ 0x18, 0x00, 0x00, 0x03, 0xFE, 0x3A, 0x4A, 0x20, 0x30, 0x10, 0x88, 0xDE, 0x0D, 0x08, 0x0F, 0x0F, 0x01, 0x3A, 0x4A, 0x20, 0x10, 0x10, 0x00 }, 23, 0 },
    { 0xC6, (uint8_t []){ 0x05, 0x0A, 0x05, 0x0A, 0x00, 0xE0, 0x2E, 0x0B, 0x12, 0x22, 0x12, 0x22, 0x01, 0x03, 0x00, 0x3F, 0x6A, 0x18, 0xC8, 0x22 }, 20, 0 },
    { 0xC7, (uint8_t []){ 0x50, 0x32, 0x28, 0x00, 0xA2, 0x80, 0x8F, 0x00, 0x80, 0xFF, 0x07, 0x11, 0x9C, 0x67, 0xFF, 0x24, 0x0C, 0x0D, 0x0E, 0x0F }, 20, 0 },
    { 0xC9, (uint8_t []){ 0x33, 0x44, 0x44, 0x01 }, 4, 0 },
    { 0xCF, (uint8_t []){ 0x2C, 0x1E, 0x88, 0x58, 0x13, 0x18, 0x56, 0x18, 0x1E, 0x68, 0x88, 0x00, 0x65, 0x09, 0x22, 0xC4, 0x0C, 0x77, 0x22, 0x44, 0xAA, 0x55, 0x08, 0x08, 0x12, 0xA0, 0x08 }, 27, 0 },
    { 0xD5, (uint8_t []){ 0x40, 0x8E, 0x8D, 0x01, 0x35, 0x04, 0x92, 0x74, 0x04, 0x92, 0x74, 0x04, 0x08, 0x6A, 0x04, 0x46, 0x03, 0x03, 0x03, 0x03, 0x82, 0x01, 0x03, 0x00, 0xE0, 0x51, 0xA1, 0x00, 0x00, 0x00 }, 30, 0 },
    { 0xD6, (uint8_t []){ 0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE, 0x93, 0x00, 0x01, 0x83, 0x07, 0x07, 0x00, 0x07, 0x07, 0x00, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x00, 0x84, 0x00, 0x20, 0x01, 0x00 }, 30, 0 },
    { 0xD7, (uint8_t []){ 0x03, 0x01, 0x0B, 0x09, 0x0F, 0x0D, 0x1E, 0x1F, 0x18, 0x1D, 0x1F, 0x19, 0x40, 0x8E, 0x04, 0x00, 0x20, 0xA0, 0x1F }, 19, 0 },
    { 0xD8, (uint8_t []){ 0x02, 0x00, 0x0A, 0x08, 0x0E, 0x0C, 0x1E, 0x1F, 0x18, 0x1D, 0x1F, 0x19 }, 12, 0 },
    { 0xD9, (uint8_t []){ 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F }, 12, 0 },
    { 0xDD, (uint8_t []){ 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F }, 12, 0 },
    { 0xDF, (uint8_t []){ 0x44, 0x73, 0x4B, 0x69, 0x00, 0x0A, 0x02, 0x90 }, 8, 0 },
    { 0xE0, (uint8_t []){ 0x3B, 0x28, 0x10, 0x16, 0x0C, 0x06, 0x11, 0x28, 0x5C, 0x21, 0x0D, 0x35, 0x13, 0x2C, 0x33, 0x28, 0x0D }, 17, 0 },
    { 0xE1, (uint8_t []){ 0x37, 0x28, 0x10, 0x16, 0x0B, 0x06, 0x11, 0x28, 0x5C, 0x21, 0x0D, 0x35, 0x14, 0x2C, 0x33, 0x28, 0x0F }, 17, 0 },
    { 0xE2, (uint8_t []){ 0x3B, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x35, 0x44, 0x32, 0x0C, 0x14, 0x14, 0x36, 0x3A, 0x2F, 0x0D }, 17, 0 },
    { 0xE3, (uint8_t []){ 0x37, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x35, 0x44, 0x32, 0x0C, 0x14, 0x14, 0x36, 0x32, 0x2F, 0x0F }, 17, 0 },
    { 0xE4, (uint8_t []){ 0x3B, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x39, 0x44, 0x2E, 0x0C, 0x14, 0x14, 0x36, 0x3A, 0x2F, 0x0D }, 17, 0 },
    { 0xE5, (uint8_t []){ 0x37, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x39, 0x44, 0x2E, 0x0C, 0x14, 0x14, 0x36, 0x3A, 0x2F, 0x0F }, 17, 0 },
    { 0xA4, (uint8_t []){ 0x85, 0x85, 0x95, 0x82, 0xAF, 0xAA, 0xAA, 0x80, 0x10, 0x30, 0x40, 0x40, 0x20, 0xFF, 0x60, 0x30 }, 16, 0 },
    { 0xA4, (uint8_t []){ 0x85, 0x85, 0x95, 0x85 }, 4, 0 },
    { 0xBB, (const uint8_t []){ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 8, 0 },
    /* MADCTL = 0x00 (RGB, no mirror/swap); rotation is unreliable in hardware. */
    { 0x36, (const uint8_t []){ 0x00 }, 1, 0 },
    /* Tearing-effect line on (V-blank only). */
    { 0x35, (const uint8_t []){ 0x00 }, 1, 0 },
    /* Normal Display Mode On. */
    { 0x13, NULL, 0, 0 },
    /* Redundant SLPOUT (no-op on the awake panel), then DISPON. */
    { 0x11, NULL, 0, 10 },
    { 0x29, NULL, 0, 100 },
    /* Prime the write pointer with a dummy memory-write (4 zero bytes). */
    { 0x2C, (const uint8_t []){ 0x00, 0x00, 0x00, 0x00 }, 4, 0 },
};

static void axs15231b_init_sequence(void)
{
    for (size_t i = 0; i < sizeof(s_axs15231b_init_cmds) / sizeof(s_axs15231b_init_cmds[0]); ++i) {
        const axs_init_cmd_t *c = &s_axs15231b_init_cmds[i];
        axs_send_cmd(c->cmd, c->len ? c->data : NULL, c->len);
        if (c->delay_ms) {
            vTaskDelay(pdMS_TO_TICKS(c->delay_ms));
        }
    }
}

/* Stream one full RGB565 frame to the panel inside a single CS-low burst. */
static void axs_flush_full(const uint16_t *fb)
{
    ESP_ERROR_CHECK(spi_device_acquire_bus(s_spi, portMAX_DELAY));

    axs_set_caset(0, BOARD_LCD_H_RES - 1);

    axs_cs_low();
    for (int row = 0; row < BOARD_LCD_V_RES; ++row) {
        uint8_t *dst = s_row_buf;
        if (s_landscape) {
            /*
             * Landscape ("sides" layout). LVGL renders a 480x320 frame
             * (fb width = V_RES, height = H_RES). The physical panel is streamed
             * in its native portrait order (row = native ny, col = native nx),
             * so each native pixel (nx, ny) is fed from the logical landscape
             * pixel (lx = ny, ly = (H_RES-1) - nx). This is a 90-degree rotation;
             * touchpad.c applies the exact inverse so a touch lands on the
             * control drawn under the finger.
             */
            const int lx = row; /* row == native ny, 0..V_RES-1 -> landscape x */
            for (int col = 0; col < BOARD_LCD_H_RES; ++col) {
                const int ly = (BOARD_LCD_H_RES - 1) - col;
                uint16_t px = fb[(size_t)ly * BOARD_LCD_V_RES + lx];
                *dst++ = (uint8_t)(px >> 8);
                *dst++ = (uint8_t)(px & 0xFF);
            }
        } else {
            /*
             * Portrait ("top" layout). 180-degree rotation performed in
             * software: native row `row` is fed from LVGL row (V_RES-1-row) with
             * the columns reversed, so the picture stays upright when the board
             * is held with the USB port at the top. The panel streams native rows
             * sequentially from row 0 (RASET is ignored over QSPI) and its MADCTL
             * rotation bits are unreliable, hence the manual flip.
             */
            const uint16_t *src = fb + (size_t)(BOARD_LCD_V_RES - 1 - row) * BOARD_LCD_H_RES;
            for (int col = 0; col < BOARD_LCD_H_RES; ++col) {
                uint16_t px = src[BOARD_LCD_H_RES - 1 - col];
                /* LVGL renders little-endian RGB565; the panel expects MSB first. */
                *dst++ = (uint8_t)(px >> 8);
                *dst++ = (uint8_t)(px & 0xFF);
            }
        }
        if (row == 0) {
            axs_send_pixels_first(AXS_QSPI_MEMWR_RAMWR, s_row_buf, (size_t)BOARD_LCD_H_RES * 2);
        } else {
            axs_send_pixels_cont(s_row_buf, (size_t)BOARD_LCD_H_RES * 2);
        }
    }
    axs_cs_high();

    spi_device_release_bus(s_spi);
}

static esp_err_t display_panel_init(void)
{
    /* Drive CS by hand so the pixel burst stays within a single CS-low pulse. */
    const gpio_config_t cs_cfg = {
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = 1ULL << BOARD_LCD_QSPI_CS_GPIO,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&cs_cfg), TAG, "cs gpio");
    axs_cs_high();

    const spi_bus_config_t bus_config = {
        .data0_io_num = BOARD_LCD_QSPI_D0_GPIO,
        .data1_io_num = BOARD_LCD_QSPI_D1_GPIO,
        .data2_io_num = BOARD_LCD_QSPI_D2_GPIO,
        .data3_io_num = BOARD_LCD_QSPI_D3_GPIO,
        .sclk_io_num = BOARD_LCD_QSPI_CLK_GPIO,
        .max_transfer_sz = BOARD_LCD_H_RES * 2 + 16,
        .flags = SPICOMMON_BUSFLAG_QUAD,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(AXS_SPI_HOST, &bus_config, SPI_DMA_CH_AUTO), TAG, "qspi bus");

    const spi_device_interface_config_t dev_config = {
        .command_bits = 8,
        .address_bits = 24,
        .mode = 0,
        .clock_speed_hz = BOARD_LCD_QSPI_PCLK_HZ,
        .spics_io_num = -1, /* CS driven manually */
        .queue_size = 7,
        .flags = SPI_DEVICE_HALFDUPLEX,
    };
    ESP_RETURN_ON_ERROR(spi_bus_add_device(AXS_SPI_HOST, &dev_config, &s_spi), TAG, "qspi dev");

    s_row_buf = heap_caps_malloc((size_t)BOARD_LCD_H_RES * 2, MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
    if (s_row_buf == NULL) {
        ESP_LOGE(TAG, "row scratch alloc failed");
        return ESP_ERR_NO_MEM;
    }

    axs15231b_init_sequence();

    /*
     * Clear the on-chip GRAM to black before the backlight comes up. The init
     * sequence ends with DISPON, so the panel is already scanning out whatever
     * random bits powered up in GRAM; painting it black now avoids a flash of
     * garbage before the first LVGL flush arrives.
     */
    memset(s_row_buf, 0, (size_t)BOARD_LCD_H_RES * 2);
    ESP_ERROR_CHECK(spi_device_acquire_bus(s_spi, portMAX_DELAY));
    axs_set_caset(0, BOARD_LCD_H_RES - 1);
    axs_cs_low();
    for (int row = 0; row < BOARD_LCD_V_RES; ++row) {
        if (row == 0) {
            axs_send_pixels_first(AXS_QSPI_MEMWR_RAMWR, s_row_buf, (size_t)BOARD_LCD_H_RES * 2);
        } else {
            axs_send_pixels_cont(s_row_buf, (size_t)BOARD_LCD_H_RES * 2);
        }
    }
    axs_cs_high();
    spi_device_release_bus(s_spi);

    return ESP_OK;
}

/*
 * LVGL flush callback. The display is created in direct render mode with a
 * single full-screen buffer, so px_map always points at the whole frame; push
 * it once per refresh (on the last dirty area) and report completion.
 */
static void axs_lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    (void)area;
    if (lv_display_flush_is_last(disp)) {
        axs_flush_full((const uint16_t *)px_map);
    }
    lv_display_flush_ready(disp);
}

static esp_err_t display_lvgl_init(void)
{
    const lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    ESP_RETURN_ON_ERROR(lvgl_port_init(&port_cfg), TAG, "lvgl port");

    const size_t fb_bytes = (size_t)BOARD_LCD_H_RES * BOARD_LCD_V_RES * sizeof(uint16_t);
    void *draw_buf = heap_caps_malloc(fb_bytes, MALLOC_CAP_SPIRAM);
    if (draw_buf == NULL) {
        ESP_LOGE(TAG, "draw buffer alloc failed (%u B)", (unsigned)fb_bytes);
        return ESP_ERR_NO_MEM;
    }

    /* Create the display under the port lock so the LVGL task does not race it. */
    if (!lvgl_port_lock(0)) {
        return ESP_FAIL;
    }
    s_display = lv_display_create(BOARD_LCD_H_RES, BOARD_LCD_V_RES);
    if (s_display != NULL) {
        lv_display_set_color_format(s_display, LV_COLOR_FORMAT_RGB565);
        lv_display_set_flush_cb(s_display, axs_lvgl_flush_cb);
        lv_display_set_buffers(s_display, draw_buf, NULL, fb_bytes, LV_DISPLAY_RENDER_MODE_DIRECT);
    }
    lvgl_port_unlock();

    return (s_display != NULL) ? ESP_OK : ESP_FAIL;
}

/*
 * Switch the LVGL logical frame between native portrait (320x480) and landscape
 * (480x320). Both frames have the same pixel count, so the existing DIRECT-mode
 * draw buffer is reused; axs_flush_full() reads s_landscape to pick the rotation
 * that maps the logical frame onto the physical portrait panel. The whole screen
 * is invalidated so LVGL repaints it in the new orientation.
 */
void display_set_layout_orientation(bool landscape)
{
    if (s_display == NULL) {
        return;
    }
    if (!lvgl_port_lock(0)) {
        return;
    }
    if (landscape != s_landscape) {
        s_landscape = landscape;
        if (landscape) {
            lv_display_set_resolution(s_display, BOARD_LCD_V_RES, BOARD_LCD_H_RES);
        } else {
            lv_display_set_resolution(s_display, BOARD_LCD_H_RES, BOARD_LCD_V_RES);
        }
    }
    lv_obj_invalidate(lv_screen_active());
    lvgl_port_unlock();
}

#endif

esp_err_t display_init(lv_display_t **out_display)
{
    ESP_RETURN_ON_ERROR(display_panel_init(), TAG, "panel");
    ESP_RETURN_ON_ERROR(display_backlight_on(), TAG, "backlight");
    ESP_RETURN_ON_ERROR(display_lvgl_init(), TAG, "lvgl");

    if (out_display != NULL) {
        *out_display = s_display;
    }

    ESP_LOGI(TAG, "Display ready (%dx%d)", BOARD_LCD_H_RES, BOARD_LCD_V_RES);
    return ESP_OK;
}

bool display_lock(int timeout_ms)
{
    /*
     * esp_lvgl_port treats a timeout of 0 as "wait forever", so map a negative
     * request (block indefinitely) onto 0 and pass positive timeouts through.
     */
    return lvgl_port_lock(timeout_ms < 0 ? 0 : (uint32_t)timeout_ms);
}

void display_unlock(void)
{
    lvgl_port_unlock();
}
