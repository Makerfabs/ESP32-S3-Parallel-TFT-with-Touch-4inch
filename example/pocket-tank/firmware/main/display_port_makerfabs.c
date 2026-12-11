/* Makerfabs ESP32-S3 4.0in ST7701 RGB panel.
 *
 * The RGB data bus runs continuously from two PSRAM framebuffers owned by
 * esp_lcd. Pocket Tank renders into its normal pair of PSRAM buffers; flush
 * copies a finished frame into the inactive scan buffer, then hands that
 * buffer to the RGB driver. The ST7701's 3-wire command bus is the board's
 * 9-bit CS/SCLK/MOSI interface (D/C is the ninth bit).
 *
 * Pin map and ST7701 values follow the Makerfabs reference project and its
 * LovyanGFX Panel_ST7701 configuration. */
#include "display_port.h"
#include "board_pins.h"
#include "board_probe.h"
#include "i2c_guard.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "esp_err.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_lcd_types.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <string.h>

static const char *TAG = "makerfabs";

#define MF_FB_BYTES ((size_t)MF_PANEL_W * MF_PANEL_H * sizeof(uint16_t))
/* Leave PSRAM bandwidth for the renderer and inference. At these porches
 * 10 MHz is about 35 panel scans/s. Each bounce buffer covers 30 lines,
 * giving its refill ISR more time under load; 30 divides the 480-line frame. */
#define MF_RGB_PCLK_HZ 8000000
#define MF_BOUNCE_ROWS 24
#define MF_BL_FREQ_HZ 50000
#define MF_BL_TIMER LEDC_TIMER_0
#define MF_BL_CHANNEL LEDC_CHANNEL_0
#define MF_BL_BITS LEDC_TIMER_8_BIT

static esp_lcd_panel_handle_t s_panel;
static i2c_master_bus_handle_t s_i2c;
static uint16_t *s_scan_fb[2];
static int s_front;
static SemaphoreHandle_t s_frame_done;
static volatile uint32_t s_frame_generation;
static int64_t s_flush_us;
static TaskHandle_t s_flush_task;
static SemaphoreHandle_t s_flush_req, s_flush_idle;
static const uint16_t *volatile s_flush_fb;
static void (*s_flush_cb)(const uint16_t *, void *);
static void *s_flush_arg;
static int64_t s_async_us, s_async_copy_us;
static int64_t s_async_wait_us, s_async_send_us;
static int s_async_frames;
static uint8_t s_brightness = 0xFF;
static bool s_backlight_ready;
/* The Makerfabs reference configures the ST7701 in BGR order. */
static uint8_t s_madctl = 0x08;

/* In bounce mode IDF switches its source framebuffer at this event.
 * Do not recycle the previous source until that boundary has passed. */
static bool IRAM_ATTR frame_complete(esp_lcd_panel_handle_t panel,
                                    const esp_lcd_rgb_panel_event_data_t *event,
                                    void *ctx)
{
    (void)panel;
    (void)event;
    BaseType_t wake = pdFALSE;
    __atomic_add_fetch(&s_frame_generation, 1, __ATOMIC_RELEASE);
    xSemaphoreGiveFromISR((SemaphoreHandle_t)ctx, &wake);
    return wake == pdTRUE;
}

static void makerfabs_flush_task(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(s_flush_req, portMAX_DELAY);
        const uint16_t *fb = s_flush_fb;
        const int64_t started = esp_timer_get_time();
        const int next = s_front ^ 1;

        const int64_t copy_started = esp_timer_get_time();
        memcpy(s_scan_fb[next], fb, MF_FB_BYTES);
        s_async_copy_us += esp_timer_get_time() - copy_started;
        const int64_t send_started = esp_timer_get_time();
        ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(s_panel, 0, 0, MF_PANEL_W, MF_PANEL_H,
                                                  s_scan_fb[next]));
        s_async_send_us += esp_timer_get_time() - send_started;

        /* The RGB driver has accepted the new source, but the previous source
         * remains protected until the bounce ISR reports a complete frame. */
        const int64_t wait_started = esp_timer_get_time();
        const uint32_t submitted = __atomic_load_n(&s_frame_generation, __ATOMIC_ACQUIRE);
        while (__atomic_load_n(&s_frame_generation, __ATOMIC_ACQUIRE) == submitted) {
            ESP_ERROR_CHECK(xSemaphoreTake(s_frame_done, pdMS_TO_TICKS(500)) == pdTRUE
                            ? ESP_OK : ESP_ERR_TIMEOUT);
        }
        s_async_wait_us += esp_timer_get_time() - wait_started;
        s_front = next;
        if (s_flush_cb) s_flush_cb(fb, s_flush_arg);
        s_async_us += esp_timer_get_time() - started;
        s_async_frames++;
        s_flush_fb = NULL;
        s_flush_cb = NULL;
        s_flush_arg = NULL;
        xSemaphoreGive(s_flush_idle);
    }
}

typedef struct {
    uint8_t command;
    uint8_t length;
    uint8_t data[16];
    uint16_t delay_ms;
} st7701_cmd_t;

/* Makerfabs/LovyanGFX ST7701 type-1 setup. */
static const st7701_cmd_t s_st7701_init[] = {
    {0xFF, 5, {0x77,0x01,0x00,0x00,0x10}},
    {0xC1, 2, {0x0D,0x02}}, {0xC2, 2, {0x31,0x05}}, {0xCD, 1, {0x08}},
    {0xB0,16, {0x00,0x11,0x18,0x0E,0x11,0x06,0x07,0x08,0x07,0x22,0x04,0x12,0x0F,0xAA,0x31,0x18}},
    {0xB1,16, {0x00,0x11,0x19,0x0E,0x12,0x07,0x08,0x08,0x08,0x22,0x04,0x11,0x11,0xA9,0x32,0x18}},
    {0xFF, 5, {0x77,0x01,0x00,0x00,0x11}},
    {0xB0, 1, {0x60}}, {0xB1, 1, {0x32}}, {0xB2, 1, {0x07}}, {0xB3, 1, {0x80}},
    {0xB5, 1, {0x49}}, {0xB7, 1, {0x85}}, {0xB8, 1, {0x21}},
    {0xC1, 1, {0x78}}, {0xC2, 1, {0x78}},
    {0xE0, 3, {0x00,0x1B,0x02}},
    {0xE1,11, {0x08,0xA0,0x00,0x00,0x07,0xA0,0x00,0x00,0x00,0x44,0x44}},
    {0xE2,12, {0x11,0x11,0x44,0x44,0xED,0xA0,0x00,0x00,0xEC,0xA0,0x00,0x00}},
    {0xE3, 4, {0x00,0x00,0x11,0x11}}, {0xE4, 2, {0x44,0x44}},
    {0xE5,16, {0x0A,0xE9,0xD8,0xA0,0x0C,0xEB,0xD8,0xA0,0x0E,0xED,0xD8,0xA0,0x10,0xEF,0xD8,0xA0}},
    {0xE6, 4, {0x00,0x00,0x11,0x11}}, {0xE7, 2, {0x44,0x44}},
    {0xE8,16, {0x09,0xE8,0xD8,0xA0,0x0B,0xEA,0xD8,0xA0,0x0D,0xEC,0xD8,0xA0,0x0F,0xEE,0xD8,0xA0}},
    {0xEB, 7, {0x02,0x00,0xE4,0xE4,0x88,0x00,0x40}}, {0xEC,2,{0x3C,0x00}},
    {0xED,16, {0xAB,0x89,0x76,0x54,0x02,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x20,0x45,0x67,0x98,0xBA}},
    {0xFF, 5, {0x77,0x01,0x00,0x00,0x13}}, {0xE5,1,{0xE4}},
    {0xFF, 5, {0x77,0x01,0x00,0x00,0x00}},
    {0x21, 0, {0}},
    {0x36, 1, {0x08}},               /* BGR order, matching the Makerfabs reference */
    {0x3A, 1, {0x60}},               /* RGB input mode from the Makerfabs reference */
    {0x11, 0, {0}, 120}, {0x29,0,{0}},
};

static void st7701_write9(uint16_t value)
{
    for (int bit = 8; bit >= 0; --bit) {
        gpio_set_level((gpio_num_t)MF_PIN_LCD_SCLK, 0);
        gpio_set_level((gpio_num_t)MF_PIN_LCD_MOSI, (value >> bit) & 1);
        gpio_set_level((gpio_num_t)MF_PIN_LCD_SCLK, 1);
    }
}

static void st7701_command(uint8_t command)
{
    st7701_write9(command);
}

static void st7701_data(uint8_t data)
{
    st7701_write9(0x100u | data);
}

static void st7701_init(void)
{
    gpio_set_level((gpio_num_t)MF_PIN_LCD_CS, 0);

    /* ST7701 RGB line configuration. The RGBCTRL values mirror the
       Makerfabs/LovyanGFX timing setup: DE idle high, PCLK idle low. */
    st7701_command(0xFF);
    st7701_data(0x77); st7701_data(0x01); st7701_data(0x00); st7701_data(0x00); st7701_data(0x10);
    st7701_command(0xC0); st7701_data((MF_PANEL_H >> 3) + 1); st7701_data((MF_PANEL_H >> 1) & 3);
    st7701_command(0xC3); st7701_data(0x0D); st7701_data(0x10); st7701_data(0x08);

    for (size_t i = 0; i < sizeof(s_st7701_init) / sizeof(s_st7701_init[0]); ++i) {
        const st7701_cmd_t *c = &s_st7701_init[i];
        st7701_command(c->command);
        for (int j = 0; j < c->length; ++j) st7701_data(c->data[j]);
        if (c->delay_ms) vTaskDelay(pdMS_TO_TICKS(c->delay_ms));
    }
    gpio_set_level((gpio_num_t)MF_PIN_LCD_CS, 1);
}

static bool init_i2c_and_touch_reset(void)
{
    i2c_guard_boot_clear(MF_PIN_TP_SDA, MF_PIN_TP_SCL);
    i2c_master_bus_config_t cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = MF_PIN_TP_SDA,
        .scl_io_num = MF_PIN_TP_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&cfg, &s_i2c);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2C bus init: %s", esp_err_to_name(err));
        return false;
    }

    gpio_config_t rst = {
        .pin_bit_mask = 1ULL << MF_PIN_TP_RST,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&rst));
    gpio_set_level((gpio_num_t)MF_PIN_TP_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level((gpio_num_t)MF_PIN_TP_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(120));
    return true;
}

bool display_port_init(void)
{
    if (!init_i2c_and_touch_reset()) return false;

    /* Match Makerfabs' brightness example: GPIO44, 50 kHz, 8-bit PWM.
     * Its backlight is active-low: duty 0 is brightest, increasing duty dims. */
    const ledc_timer_config_t bl_timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = MF_BL_BITS,
        .timer_num = MF_BL_TIMER,
        .freq_hz = MF_BL_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t bl_channel = {
        .gpio_num = MF_PIN_BACKLIGHT,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = MF_BL_CHANNEL,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = MF_BL_TIMER,
        .duty = 0,
        .hpoint = 0,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&bl_timer));
    ESP_ERROR_CHECK(ledc_channel_config(&bl_channel));
    s_backlight_ready = true;
    display_port_set_brightness(s_brightness);

    gpio_config_t cmd_pins = {
        .pin_bit_mask = (1ULL << MF_PIN_LCD_CS) | (1ULL << MF_PIN_LCD_SCLK) | (1ULL << MF_PIN_LCD_MOSI),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&cmd_pins));
    gpio_set_level((gpio_num_t)MF_PIN_LCD_CS, 1);
    gpio_set_level((gpio_num_t)MF_PIN_LCD_SCLK, 0);
    gpio_set_level((gpio_num_t)MF_PIN_LCD_MOSI, 0);
    st7701_init();

    const esp_lcd_rgb_panel_config_t rgb = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .timings = {
            .pclk_hz = MF_RGB_PCLK_HZ,
            .h_res = MF_PANEL_W,
            .v_res = MF_PANEL_H,
            .hsync_pulse_width = 8,
            .hsync_back_porch = 50,
            .hsync_front_porch = 10,
            .vsync_pulse_width = 8,
            .vsync_back_porch = 20,
            .vsync_front_porch = 10,
            .flags = {
                .hsync_idle_low = 1,
                .vsync_idle_low = 1,
                .de_idle_high = 1,
                .pclk_active_neg = 0,
                .pclk_idle_high = 0,
            },
        },
        .data_width = 16,
        .bits_per_pixel = 16,
        .num_fbs = 2,
        .bounce_buffer_size_px = MF_PANEL_W * MF_BOUNCE_ROWS,
        .dma_burst_size = 64,
        .hsync_gpio_num = MF_PIN_LCD_HSYNC,
        .vsync_gpio_num = MF_PIN_LCD_VSYNC,
        .de_gpio_num = MF_PIN_LCD_DE,
        .pclk_gpio_num = MF_PIN_LCD_PCLK,
        .disp_gpio_num = -1,
        .data_gpio_nums = {
            MF_PIN_LCD_B0, MF_PIN_LCD_B1, MF_PIN_LCD_B2, MF_PIN_LCD_B3, MF_PIN_LCD_B4,
            MF_PIN_LCD_G0, MF_PIN_LCD_G1, MF_PIN_LCD_G2, MF_PIN_LCD_G3, MF_PIN_LCD_G4, MF_PIN_LCD_G5,
            MF_PIN_LCD_R0, MF_PIN_LCD_R1, MF_PIN_LCD_R2, MF_PIN_LCD_R3, MF_PIN_LCD_R4,
        },
        .flags = {
            .fb_in_psram = 1,
            .double_fb = 1,
        },
    };
    esp_err_t err = esp_lcd_new_rgb_panel(&rgb, &s_panel);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "RGB panel create: %s", esp_err_to_name(err));
        return false;
    }
    ESP_ERROR_CHECK(esp_lcd_rgb_panel_get_frame_buffer(s_panel, 2, (void **)&s_scan_fb[0], (void **)&s_scan_fb[1]));
    memset(s_scan_fb[0], 0, MF_FB_BYTES);
    memset(s_scan_fb[1], 0, MF_FB_BYTES);
    s_front = 0;
    s_frame_generation = 0;
    s_frame_done = xSemaphoreCreateBinary();
    if (!s_frame_done) {
        ESP_LOGE(TAG, "no frame synchronization semaphore");
        return false;
    }
    const esp_lcd_rgb_panel_event_callbacks_t callbacks = {
        .on_frame_buf_complete = frame_complete,
    };
    ESP_ERROR_CHECK(esp_lcd_rgb_panel_register_event_callbacks(s_panel, &callbacks, s_frame_done));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    ESP_LOGI(TAG, "Makerfabs ST7701 RGB ready: %dx%d, %u Hz PCLK, two PSRAM scan buffers",
             MF_PANEL_W, MF_PANEL_H, (unsigned)MF_RGB_PCLK_HZ);
    return true;
}

void display_port_flush(const uint16_t *fb)
{
    if (!s_panel || !fb) return;
    display_port_flush_wait(NULL);
    const int64_t start = esp_timer_get_time();
    const int next = s_front ^ 1;
    memcpy(s_scan_fb[next], fb, MF_FB_BYTES);
    ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(s_panel, 0, 0, MF_PANEL_W, MF_PANEL_H, s_scan_fb[next]));
    /* draw_bitmap changes the driver's current source synchronously. Snapshot
     * the completion generation only after it returns: any callback before
     * that point may belong to the old source. Wait until a later callback
     * proves the bounce ISR has copied a full frame and adopted this source.
     * A stale binary-semaphore token is harmless; the generation check keeps
     * it from being mistaken for the required post-submit completion. */
    const uint32_t submitted_generation = __atomic_load_n(&s_frame_generation, __ATOMIC_ACQUIRE);
    while (__atomic_load_n(&s_frame_generation, __ATOMIC_ACQUIRE) == submitted_generation) {
        ESP_ERROR_CHECK(xSemaphoreTake(s_frame_done, pdMS_TO_TICKS(500)) == pdTRUE
                        ? ESP_OK : ESP_ERR_TIMEOUT);
    }
    s_front = next;
    s_flush_us = esp_timer_get_time() - start;
}

void display_port_flush_prof(int64_t *wait_us, int64_t *send_us)
{
    *wait_us = s_async_wait_us;
    *send_us = s_async_send_us + s_flush_us;
    s_async_wait_us = s_async_send_us = s_flush_us = 0;
}
bool display_port_flush_async(const uint16_t *fb, void (*done)(const uint16_t *, void *), void *arg)
{
    if (!s_panel || !fb) return false;
    if (!s_flush_task) {
        s_flush_req = xSemaphoreCreateBinary();
        s_flush_idle = xSemaphoreCreateBinary();
        if (!s_flush_req || !s_flush_idle) {
            if (s_flush_req) vSemaphoreDelete(s_flush_req);
            if (s_flush_idle) vSemaphoreDelete(s_flush_idle);
            s_flush_req = s_flush_idle = NULL;
            ESP_LOGW(TAG, "no async flush semaphores: using synchronous flush");
            return false;
        }
        xSemaphoreGive(s_flush_idle);
        if (xTaskCreatePinnedToCore(makerfabs_flush_task, "mf_flush", 4096, NULL, 3,
                                    &s_flush_task, 0) != pdPASS) {
            s_flush_task = NULL;
            vSemaphoreDelete(s_flush_req);
            vSemaphoreDelete(s_flush_idle);
            s_flush_req = s_flush_idle = NULL;
            ESP_LOGW(TAG, "no async flush task: using synchronous flush");
            return false;
        }
        ESP_LOGI(TAG, "asynchronous RGB flush task ready");
    }
    if (xSemaphoreTake(s_flush_idle, 0) != pdTRUE) return false;
    s_flush_fb = fb;
    s_flush_cb = done;
    s_flush_arg = arg;
    xSemaphoreGive(s_flush_req);
    return true;
}

void display_port_flush_wait(const uint16_t *fb)
{
    if (!s_flush_task) return;
    const uint16_t *active = s_flush_fb;
    if (!active || (fb && active != fb)) return;
    xSemaphoreTake(s_flush_idle, portMAX_DELAY);
    xSemaphoreGive(s_flush_idle);
}

void display_port_flush_async_prof(int64_t *task_us, int *frames, int64_t *copy_us)
{
    *task_us = s_async_us;
    *frames = s_async_frames;
    *copy_us = s_async_copy_us;
    s_async_us = s_async_copy_us = 0;
    s_async_frames = 0;
}

void display_port_sleep(void)
{
    if (!s_panel) return;
    display_port_flush_wait(NULL);
    gpio_set_level((gpio_num_t)MF_PIN_LCD_CS, 0);
    st7701_command(0x28); st7701_command(0x10);
    gpio_set_level((gpio_num_t)MF_PIN_LCD_CS, 1);
}

void display_port_wake(void)
{
    if (!s_panel) return;
    gpio_set_level((gpio_num_t)MF_PIN_LCD_CS, 0);
    st7701_command(0x11); vTaskDelay(pdMS_TO_TICKS(120)); st7701_command(0x29);
    gpio_set_level((gpio_num_t)MF_PIN_LCD_CS, 1);
    display_port_set_brightness(s_brightness);
}

bool display_port_panel_power_check(void) { return false; }
uint32_t display_port_panel_heals(void) { return 0; }
int display_port_boot_reg90(void) { return -1; }
bool display_port_panel_up(void) { return s_panel != NULL; }
bool display_port_board_back(void) { return false; }
void display_port_panel_rail_test_off(void) {}
void display_port_set_inverted(bool inverted) { if (s_panel) esp_lcd_panel_mirror(s_panel, inverted, inverted); }
void display_port_set_quarter(int q)
{
    q = ((q % 4) + 4) % 4;
    if (!s_panel) return;
    const bool swap = (q & 1) != 0;
    const bool mirror_x = q == 1 || q == 2;
    const bool mirror_y = q == 2 || q == 3;
    esp_lcd_panel_swap_xy(s_panel, swap);
    esp_lcd_panel_mirror(s_panel, mirror_x, mirror_y);
}
bool display_port_quarters(void) { return true; }
void display_port_side_tune(int madctl, int gx, int gy) { (void)madctl; (void)gx; (void)gy; }
void display_port_side_info(int *madctl, int *gx, int *gy, bool *on) { *madctl = 0; *gx = *gy = 0; *on = false; }
void display_port_probe(bool on) { (void)on; }
void display_port_set_brightness(uint8_t level)
{
    s_brightness = level;
    if (!s_backlight_ready) return;
    /* Brightness uses the board's backlight PWM input, not ST7701 DCS 0x51. */
    const uint32_t duty = 255u - level;
    ESP_ERROR_CHECK(ledc_set_duty(LEDC_LOW_SPEED_MODE, MF_BL_CHANNEL, duty));
    ESP_ERROR_CHECK(ledc_update_duty(LEDC_LOW_SPEED_MODE, MF_BL_CHANNEL));
}
uint8_t display_port_brightness(void) { return s_brightness; }
bool board_is_round(void) { return false; }
bool board_is_175(void) { return false; }
bool board_is_watch(void) { return false; }
bool board_is_square(void) { return false; }
bool board_is_makerfabs(void) { return true; }
bool board_port_probed(void) { return true; }
const char *board_port_hw(void) { return "makerfabs4"; }
uint8_t board_es7210_addr(void) { return 0; }
int board_pwr_sense_pin(void) { return -1; }
bool board_has_expander(void) { return false; }
bool board_is_v2(void) { return false; }
i2c_master_bus_handle_t board_i2c_bus(void) { return s_i2c; }
void board_sd_select(bool on) { (void)on; }
void display_port_set_madctl(uint8_t value)
{
    s_madctl = value;
    if (!s_panel) return;
    gpio_set_level((gpio_num_t)MF_PIN_LCD_CS, 0);
    st7701_command(0x36);
    st7701_data(value);
    gpio_set_level((gpio_num_t)MF_PIN_LCD_CS, 1);
}
uint8_t display_port_madctl(void) { return s_madctl; }
void display_port_frame_origin(int *px, int *py) { *px = 0; *py = 0; }
void display_port_set_view(int view) { (void)view; }
int display_port_view(void) { return DISPLAY_VIEW_FULL; }
void display_port_panel_to_tank(int px, int py, float *tx, float *ty) { *tx = (float)px; *ty = (float)py; }
void display_port_deep_sleep_pins(bool tp_awake_high) { (void)tp_awake_high; }
void display_port_deep_sleep_bus(void) {}
void display_port_deep_standby(void) {}
