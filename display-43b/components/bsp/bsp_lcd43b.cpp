// Board support for the Waveshare ESP32-S3-Touch-LCD-4.3B. Based on the smart
// alarm clock's 7C board file (same 800x480 RGB panel size and GT911 touch);
// the pins, panel timings and CH422G sequence follow Waveshare's ESP-IDF
// examples for the 4.3B.
#include "bsp.h"
#include "bsp_internal.h"

#include "esp_check.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "bsp";

// ---- I2C ----

static i2c_master_bus_handle_t s_i2c_bus;

i2c_master_bus_handle_t bsp_i2c_bus(void) { return s_i2c_bus; }

static esp_err_t i2c_init(void)
{
    i2c_master_bus_config_t cfg = {};
    cfg.i2c_port = BSP_I2C_PORT;
    cfg.sda_io_num = BSP_I2C_SDA;
    cfg.scl_io_num = BSP_I2C_SCL;
    cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    cfg.glitch_ignore_cnt = 7;
    cfg.flags.enable_internal_pullup = 1;
    return i2c_new_master_bus(&cfg, &s_i2c_bus);
}

// ---- CH422G IO expander ----
// The CH422G has no registers: each command is one byte written to its own
// I2C address. 0x24 sets the mode (0x01 = EXIO0..7 are outputs), 0x38 sets
// the EXIO0..7 output levels.
//   EXIO1 touch reset, EXIO2 backlight (DISP), EXIO3 panel reset,
//   EXIO4 microSD chip select (kept high = not selected).

#define CH422G_MODE_ADDR   0x24
#define CH422G_OUT_ADDR    0x38
#define EXIO_TOUCH_RESET   (1u << 1)
#define EXIO_BACKLIGHT     (1u << 2)
#define EXIO_LCD_RESET     (1u << 3)
#define EXIO_SD_CS         (1u << 4)

static i2c_master_dev_handle_t s_ch422g_mode, s_ch422g_out;
static uint8_t s_exio = EXIO_TOUCH_RESET | EXIO_LCD_RESET | EXIO_SD_CS;  // backlight off until ready
static SemaphoreHandle_t s_exio_lock;

static esp_err_t ch422g_add(uint8_t addr, i2c_master_dev_handle_t *out)
{
    i2c_device_config_t cfg = {};
    cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    cfg.device_address = addr;
    cfg.scl_speed_hz = 400 * 1000;
    return i2c_master_bus_add_device(s_i2c_bus, &cfg, out);
}

static esp_err_t exio_write_locked(void)
{
    return i2c_master_transmit(s_ch422g_out, &s_exio, 1, 100);
}

static esp_err_t exio_set(uint8_t mask, bool high)
{
    if (!s_ch422g_out) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_exio_lock, portMAX_DELAY);
    s_exio = high ? (s_exio | mask) : (s_exio & ~mask);
    esp_err_t err = exio_write_locked();
    xSemaphoreGive(s_exio_lock);
    return err;
}

static esp_err_t expander_init(void)
{
    s_exio_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_ERROR(ch422g_add(CH422G_MODE_ADDR, &s_ch422g_mode), TAG, "CH422G mode");
    ESP_RETURN_ON_ERROR(ch422g_add(CH422G_OUT_ADDR, &s_ch422g_out), TAG, "CH422G out");
    uint8_t mode = 0x01;  // IO_OE: EXIO0..7 are push-pull outputs
    ESP_RETURN_ON_ERROR(i2c_master_transmit(s_ch422g_mode, &mode, 1, 100), TAG, "CH422G not answering");
    return exio_set(0, true);
}

esp_err_t bsp_backlight_on(bool on) { return exio_set(EXIO_BACKLIGHT, on); }

// ---- display ----

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_touch_handle_t s_touch;

static esp_err_t display_init(esp_lcd_panel_handle_t *panel)
{
    esp_lcd_rgb_panel_config_t cfg = {};
    cfg.clk_src = LCD_CLK_SRC_DEFAULT;
    cfg.timings.pclk_hz = 16 * 1000 * 1000;
    cfg.timings.h_res = BSP_LCD_H_RES;
    cfg.timings.v_res = BSP_LCD_V_RES;
    cfg.timings.hsync_pulse_width = 4;
    cfg.timings.hsync_back_porch = 8;
    cfg.timings.hsync_front_porch = 8;
    cfg.timings.vsync_pulse_width = 4;
    cfg.timings.vsync_back_porch = 8;
    cfg.timings.vsync_front_porch = 8;
    cfg.timings.flags.pclk_active_neg = 1;
    cfg.data_width = 16;
    cfg.bits_per_pixel = 16;
    cfg.num_fbs = 1;
    // The panel reads its frame buffer (PSRAM) through small bounce buffers in
    // internal RAM, so PSRAM traffic from other work doesn't make it flicker.
    cfg.bounce_buffer_size_px = BSP_LCD_H_RES * 10;
    cfg.dma_burst_size = 64;
    cfg.hsync_gpio_num = GPIO_NUM_46;
    cfg.vsync_gpio_num = GPIO_NUM_3;
    cfg.de_gpio_num = GPIO_NUM_5;
    cfg.pclk_gpio_num = GPIO_NUM_7;
    cfg.disp_gpio_num = GPIO_NUM_NC;
    const int data[16] = {
        14, 38, 18, 17, 10,       // B3..B7
        39, 0, 45, 48, 47, 21,    // G2..G7
        1, 2, 42, 41, 40,         // R3..R7
    };
    for (int i = 0; i < 16; i++) cfg.data_gpio_nums[i] = data[i];
    cfg.flags.fb_in_psram = 1;
    ESP_RETURN_ON_ERROR(esp_lcd_new_rgb_panel(&cfg, panel), TAG, "rgb panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(*panel), TAG, "reset");
    return esp_lcd_panel_init(*panel);
}

static esp_err_t touch_init(esp_lcd_touch_handle_t *touch)
{
    // GT911 picks its I2C address while reset is released: INT held low
    // selects 0x5D (Waveshare's sequence for this board).
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << BSP_TOUCH_INT;
    io.mode = GPIO_MODE_OUTPUT;
    gpio_config(&io);
    exio_set(EXIO_TOUCH_RESET, false);
    vTaskDelay(pdMS_TO_TICKS(100));
    gpio_set_level(BSP_TOUCH_INT, 0);
    vTaskDelay(pdMS_TO_TICKS(100));
    exio_set(EXIO_TOUCH_RESET, true);
    vTaskDelay(pdMS_TO_TICKS(200));
    gpio_set_direction(BSP_TOUCH_INT, GPIO_MODE_INPUT);

    esp_lcd_panel_io_handle_t tp_io = nullptr;
    esp_lcd_panel_io_i2c_config_t io_cfg = {};
    io_cfg.dev_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS;
    io_cfg.scl_speed_hz = 400 * 1000;
    io_cfg.control_phase_bytes = 1;
    io_cfg.dc_bit_offset = 0;
    io_cfg.lcd_cmd_bits = 16;
    io_cfg.flags.disable_control_phase = 1;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(s_i2c_bus, &io_cfg, &tp_io), TAG, "touch io");

    esp_lcd_touch_config_t cfg = {};
    cfg.x_max = BSP_LCD_H_RES;
    cfg.y_max = BSP_LCD_V_RES;
    cfg.rst_gpio_num = GPIO_NUM_NC;  // on the expander, done above
    cfg.int_gpio_num = GPIO_NUM_NC;  // polled
    return esp_lcd_touch_new_i2c_gt911(tp_io, &cfg, touch);
}

esp_err_t bsp_init(lv_display_t **out_display)
{
    ESP_RETURN_ON_ERROR(i2c_init(), TAG, "i2c");
    ESP_RETURN_ON_ERROR(expander_init(), TAG, "expander");
    // Panel reset pulse.
    exio_set(EXIO_LCD_RESET, false);
    vTaskDelay(pdMS_TO_TICKS(20));
    exio_set(EXIO_LCD_RESET, true);
    vTaskDelay(pdMS_TO_TICKS(50));

    esp_lcd_touch_handle_t touch = nullptr;
    esp_err_t terr = touch_init(&touch);
    if (terr != ESP_OK) ESP_LOGE(TAG, "touch (GT911) not found: %s", esp_err_to_name(terr));
    s_touch = touch;

    ESP_RETURN_ON_ERROR(display_init(&s_panel), TAG, "display");

    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_stack = 12 * 1024;
    ESP_RETURN_ON_ERROR(lvgl_port_init(&port_cfg), TAG, "lvgl port");

    // LVGL draws changed areas into a PSRAM buffer of 100 lines; the RGB
    // driver copies them into the panel's frame buffer.
    lvgl_port_display_cfg_t disp_cfg = {};
    disp_cfg.panel_handle = s_panel;
    disp_cfg.buffer_size = BSP_LCD_H_RES * 100;
    disp_cfg.double_buffer = true;
    disp_cfg.hres = BSP_LCD_H_RES;
    disp_cfg.vres = BSP_LCD_V_RES;
    disp_cfg.color_format = LV_COLOR_FORMAT_RGB565;
    disp_cfg.flags.buff_spiram = 1;
    lvgl_port_display_rgb_cfg_t rgb_cfg = {};
    rgb_cfg.flags.bb_mode = 1;
    rgb_cfg.flags.avoid_tearing = 0;
    lv_display_t *disp = lvgl_port_add_disp_rgb(&disp_cfg, &rgb_cfg);
    ESP_RETURN_ON_FALSE(disp, ESP_FAIL, TAG, "add display");

    if (touch) {
        lvgl_port_touch_cfg_t touch_cfg = {};
        touch_cfg.disp = disp;
        touch_cfg.handle = touch;
        lv_indev_t *indev = lvgl_port_add_touch(&touch_cfg);
        ESP_RETURN_ON_FALSE(indev, ESP_FAIL, TAG, "add touch");
        bsp_common_attach_touch(disp, indev);
    }

    bsp_backlight_on(true);
    if (out_display) *out_display = disp;
    ESP_LOGI(TAG, "board ready: %s, %dx%d", BSP_BOARD_NAME, BSP_LCD_H_RES, BSP_LCD_V_RES);
    return ESP_OK;
}

void bsp_display_flip(bool flipped)
{
    // The RGB driver mirrors while copying into the frame buffer.
    if (s_panel) esp_lcd_panel_mirror(s_panel, flipped, flipped);
    if (s_touch) {
        esp_lcd_touch_set_mirror_x(s_touch, flipped);
        esp_lcd_touch_set_mirror_y(s_touch, flipped);
    }
    lv_obj_t *scr = lv_screen_active();
    if (scr) lv_obj_invalidate(scr);
}
