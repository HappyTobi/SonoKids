#include "sonokids/board.hpp"
#include "sonokids/display_idle.hpp"
#include "sonokids/display_rotation.hpp"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include <cstdio>
#include <initializer_list>
#include <mutex>

namespace sonokids::board {
namespace {
constexpr gpio_num_t clk = GPIO_NUM_48, data = GPIO_NUM_47, cs = GPIO_NUM_39;
constexpr gpio_num_t backlight = GPIO_NUM_38;
esp_lcd_panel_handle_t panel = nullptr;
i2c_master_bus_handle_t bus = nullptr;
i2c_master_dev_handle_t touch = nullptr;
bool ready = false;
bool touch_ok = false;
bool top_left_pressed = false;
lv_point_t last_point{};
bool last_pressed = false;
DisplayIdle idle;
std::mutex backlight_mutex;
unsigned brightness = 0;
unsigned awake_brightness = 100;
bool flash_active = false;
uint8_t* rotated_pixels = nullptr;

void apply_backlight() {
    const unsigned duty = flash_active ? 0 : (8191 * brightness + 50) / 100;
    auto err = ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    if (err == ESP_OK) err = ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
    if (err != ESP_OK) {
        ready = false;
        ESP_LOGE("board", "Backlight update failed: %s", esp_err_to_name(err));
    } else ESP_LOGI("board", "Backlight %u%% (PWM duty %u/8191)", flash_active ? 0 : brightness, duty);
}

void set_brightness(unsigned value) {
    std::lock_guard<std::mutex> lock(backlight_mutex);
    if (brightness == value) return;
    brightness = value;
    apply_backlight();
}

void word(bool parameter, uint8_t value) {
    const unsigned bits = (parameter ? 0x100U : 0U) | value;
    gpio_set_level(cs, 0);
    for (int bit = 8; bit >= 0; --bit) {
        gpio_set_level(clk, 0);
        gpio_set_level(data, (bits >> bit) & 1);
        esp_rom_delay_us(1);
        gpio_set_level(clk, 1);
        esp_rom_delay_us(1);
    }
    gpio_set_level(cs, 1);
}

void command(uint8_t cmd, std::initializer_list<uint8_t> values = {}) {
    word(false, cmd);
    for (auto v : values) word(true, v);
}

void panel_init() {
    command(0x01);
    vTaskDelay(pdMS_TO_TICKS(10));
    command(0xff, {0x77, 1, 0, 0, 0x10});
    command(0xc0, {0x3b, 0});
    command(0xc1, {0x0d, 2});
    command(0xc2, {0x31, 5});
    command(0xcd, {8});
    command(0xb0, {0, 0x11, 0x18, 0x0e, 0x11, 6, 7, 8, 7, 0x22, 4, 0x12, 0x0f, 0xaa, 0x31, 0x18});
    command(0xb1, {0, 0x11, 0x19, 0x0e, 0x12, 7, 8, 8, 8, 0x22, 4, 0x11, 0x11, 0xa9, 0x32, 0x18});
    command(0xff, {0x77, 1, 0, 0, 0x11});
    command(0xb0, {0x60});
    command(0xb1, {0x32});
    command(0xb2, {7});
    command(0xb3, {0x80});
    command(0xb5, {0x49});
    command(0xb7, {0x85});
    command(0xb8, {0x21});
    command(0xc1, {0x78});
    command(0xc2, {0x78});
    command(0xe0, {0, 0x1b, 2});
    command(0xe1, {8, 0xa0, 0, 0, 7, 0xa0, 0, 0, 0, 0x44, 0x44});
    command(0xe2, {0x11, 0x11, 0x44, 0x44, 0xed, 0xa0, 0, 0, 0xec, 0xa0, 0, 0});
    command(0xe3, {0, 0, 0x11, 0x11});
    command(0xe4, {0x44, 0x44});
    command(0xe5, {0x0a, 0xe9, 0xd8, 0xa0, 0x0c, 0xeb, 0xd8, 0xa0, 0x0e, 0xed, 0xd8, 0xa0, 0x10, 0xef, 0xd8, 0xa0});
    command(0xe6, {0, 0, 0x11, 0x11});
    command(0xe7, {0x44, 0x44});
    command(0xe8, {9, 0xe8, 0xd8, 0xa0, 0x0b, 0xea, 0xd8, 0xa0, 0x0d, 0xec, 0xd8, 0xa0, 0x0f, 0xee, 0xd8, 0xa0});
    command(0xeb, {2, 0, 0xe4, 0xe4, 0x88, 0, 0x40});
    command(0xec, {0x3c, 0});
    command(0xed, {0xab, 0x89, 0x76, 0x54, 2, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x20, 0x45, 0x67, 0x98, 0xba});
    command(0xff, {0x77, 1, 0, 0, 0x13});
    command(0xe5, {0xe4});
    command(0xff, {0x77, 1, 0, 0, 0x10});
    command(0xcd, {0}); // Guition panel: disable MDT.
    command(0xc7, {0});
    command(0xff, {0x77, 1, 0, 0, 0}); // Leave Command2 before standard pixel-format commands.
    command(0x36, {0});
    command(0x3a, {0x60}); // Guition wiring needs RGB666 panel input with the RGB565 bus.
    command(0x20);
    command(0x11);
    vTaskDelay(pdMS_TO_TICKS(120));
    command(0x29);
}

esp_err_t read_touch(uint16_t reg, void* bytes, size_t count) {
    const uint8_t address[] = {static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg)};
    return i2c_master_transmit_receive(touch, address, 2, static_cast<uint8_t*>(bytes), count, 30);
}

void touch_read(lv_indev_t*, lv_indev_data_t* out) {
    out->point = last_point;
    out->state = LV_INDEV_STATE_RELEASED;
    uint8_t state = 0;
    if (!touch || read_touch(0x814e, &state, 1) != ESP_OK) {
        out->state = LV_INDEV_STATE_RELEASED;
        last_pressed = top_left_pressed = false;
        idle.touch(false, esp_timer_get_time());
        return;
    }
    if (!(state & 0x80)) {
        const auto now = esp_timer_get_time();
        const bool waking = idle.touch(last_pressed, now);
        out->point = last_point;
        out->state = last_pressed && !waking ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
        set_brightness(idle.brightness(now, awake_brightness));
        return;
    }
    uint8_t point[8] = {};
    const bool pressed = (state & 0x0f) > 0 && (state & 0x0f) <= 5 &&
                         read_touch(0x8150, point, sizeof(point)) == ESP_OK;
    const uint8_t clear[] = {0x81, 0x4e, 0};
    if (i2c_master_transmit(touch, clear, sizeof(clear), 30) != ESP_OK) return;
    last_pressed = top_left_pressed = false;
    out->state = LV_INDEV_STATE_RELEASED;
    if (pressed) {
        const unsigned x = point[0] | (point[1] << 8), y = point[2] | (point[3] << 8);
        if (x < 480 && y < 480) {
            out->point.x = x;
            out->point.y = y;
            out->state = LV_INDEV_STATE_PRESSED;
            last_pressed = true;
            last_point = out->point;
            top_left_pressed = x < 80 && y < 80;
        }
    }
    const auto now = esp_timer_get_time();
    if (idle.touch(last_pressed, now)) out->state = LV_INDEV_STATE_RELEASED;
    set_brightness(idle.brightness(now, awake_brightness));
}
}

esp_err_t init() {
    if (!esp_psram_is_initialized() || esp_psram_get_size() < 8 * 1024 * 1024) return ESP_ERR_NO_MEM;
    gpio_config_t pins{};
    pins.pin_bit_mask = (1ULL << clk) | (1ULL << data) | (1ULL << cs) | (1ULL << backlight);
    pins.mode = GPIO_MODE_OUTPUT;
    ESP_RETURN_ON_ERROR(gpio_config(&pins), "board", "LCD control pins");
    gpio_set_level(backlight, 0);
    ledc_timer_config_t pwm{};
    pwm.speed_mode = LEDC_LOW_SPEED_MODE;
    pwm.duty_resolution = LEDC_TIMER_13_BIT;
    pwm.timer_num = LEDC_TIMER_0;
    pwm.freq_hz = 5000;
    pwm.clk_cfg = LEDC_AUTO_CLK;
    ESP_RETURN_ON_ERROR(ledc_timer_config(&pwm), "board", "Backlight timer");
    ledc_channel_config_t channel{};
    channel.gpio_num = backlight;
    channel.speed_mode = LEDC_LOW_SPEED_MODE;
    channel.channel = LEDC_CHANNEL_0;
    channel.timer_sel = LEDC_TIMER_0;
    channel.duty = 0;
    ESP_RETURN_ON_ERROR(ledc_channel_config(&channel), "board", "Backlight PWM");
    gpio_set_level(cs, 1);
    gpio_set_level(clk, 1);
    panel_init();
    ESP_LOGI("board", "ST7701S init: RGB666 panel input, RGB565 framebuffer, RGB order");
    esp_lcd_rgb_panel_config_t rgb{};
    rgb.clk_src = LCD_CLK_SRC_PLL160M;
    rgb.timings.pclk_hz = 12000000;
    rgb.timings.h_res = rgb.timings.v_res = 480;
    rgb.timings.hsync_pulse_width = 8;
    rgb.timings.hsync_front_porch = 10;
    rgb.timings.hsync_back_porch = 20;
    rgb.timings.vsync_pulse_width = 8;
    rgb.timings.vsync_front_porch = rgb.timings.vsync_back_porch = 10;
    rgb.data_width = 16;
    rgb.num_fbs = 1;
    rgb.bounce_buffer_size_px = 480 * 10;
    rgb.dma_burst_size = 64;
    rgb.hsync_gpio_num = 16;
    rgb.vsync_gpio_num = 17;
    rgb.de_gpio_num = 18;
    rgb.pclk_gpio_num = 21;
    rgb.disp_gpio_num = -1;
    const int data_pins[] = {4, 5, 6, 7, 15, 8, 20, 3, 46, 9, 10, 11, 12, 13, 14, 0};
    for (unsigned i = 0; i < 16; ++i) rgb.data_gpio_nums[i] = data_pins[i];
    rgb.flags.fb_in_psram = true;
    ESP_RETURN_ON_ERROR(esp_lcd_new_rgb_panel(&rgb, &panel), "board", "RGB panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), "board", "RGB reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), "board", "RGB init");

    i2c_master_bus_config_t i2c{};
    i2c.i2c_port = I2C_NUM_0;
    i2c.sda_io_num = GPIO_NUM_19;
    i2c.scl_io_num = GPIO_NUM_45;
    i2c.clk_source = I2C_CLK_SRC_DEFAULT;
    i2c.glitch_ignore_cnt = 7;
    i2c.flags.enable_internal_pullup = true;
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&i2c, &bus), "board", "Touch bus");
    i2c_device_config_t dev{};
    dev.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev.scl_speed_hz = 100000;
    for (uint8_t address : {0x5d, 0x14}) {
        if (i2c_master_probe(bus, address, 50) == ESP_OK) {
            dev.device_address = address;
            ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &dev, &touch), "board", "Touch device");
            break;
        }
    }
    char product[4] = {};
    touch_ok = touch && read_touch(0x8140, product, sizeof(product)) == ESP_OK &&
               product[0] == '9' && product[1] == '1' && product[2] == '1';
    if (!touch_ok) ESP_LOGE("board", "GT911 not detected; rollback health check will fail");
    lv_init();
    auto* display = lv_display_create(480, 480);
    const size_t bytes = 480 * 30 * sizeof(uint16_t);
    void* buffer = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    rotated_pixels = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!display || !buffer || !rotated_pixels) return ESP_ERR_NO_MEM;
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, buffer, nullptr, bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, [](lv_display_t* d, const lv_area_t* area, uint8_t* pixels) {
        lv_area_t physical = *area;
        pixels = rotate_flush(d, physical, pixels, rotated_pixels);
        const auto err = esp_lcd_panel_draw_bitmap(
            panel, physical.x1, physical.y1, physical.x2 + 1, physical.y2 + 1, pixels);
        if (err != ESP_OK) {
            ready = false;
            ESP_LOGE("board", "LCD flush failed: %s", esp_err_to_name(err));
        }
        lv_display_flush_ready(d);
    });
    auto* input = lv_indev_create();
    lv_indev_set_type(input, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(input, touch_read);
    esp_timer_handle_t tick = nullptr;
    esp_timer_create_args_t timer{};
    timer.callback = [](void*) { lv_tick_inc(2); };
    timer.name = "lv_tick";
    ESP_RETURN_ON_ERROR(esp_timer_create(&timer, &tick), "board", "LVGL timer");
    ESP_RETURN_ON_ERROR(esp_timer_start_periodic(tick, 2000), "board", "LVGL tick");
    ready = true;
    idle = DisplayIdle(esp_timer_get_time());
    set_brightness(100);
    ESP_LOGI("board", "%s", diagnostics().c_str());
    return ESP_OK;
}

bool healthy() { return ready && touch_ok; }
bool recovery_touch() { return top_left_pressed; }
void tick() { set_brightness(idle.brightness(esp_timer_get_time(), awake_brightness)); }

void set_awake_brightness(unsigned percent) {
    configASSERT(percent >= 5 && percent <= 100);
    awake_brightness = percent;
}

void set_rotation(unsigned degrees) {
    auto* display = lv_display_get_default();
    configASSERT(display && degrees <= 270 && degrees % 90 == 0);
    const auto rotation = static_cast<lv_display_rotation_t>(degrees / 90);
    if (lv_display_get_rotation(display) == rotation) return;
    lv_indev_reset(nullptr, nullptr);
    // LVGL transforms the raw GT911 coordinates using this same rotation.
    lv_display_set_rotation(display, rotation);
    ESP_LOGI("board", "Display rotation %u degrees", degrees);
}

std::string diagnostics() {
    char text[160];
    snprintf(text, sizeof(text), "RGB 480x480; GT911 %s; PSRAM %u KiB; free internal %u KiB",
             touch_ok ? "OK" : "FAILED", static_cast<unsigned>(esp_psram_get_size() / 1024),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    return text;
}

void flash_mode(bool active) {
    {
        std::lock_guard<std::mutex> lock(backlight_mutex);
        flash_active = active;
        apply_backlight();
    }
    if (!active && panel) {
        const auto err = esp_lcd_rgb_panel_restart(panel);
        if (err != ESP_OK) ESP_LOGE("board", "RGB restart failed: %s", esp_err_to_name(err));
    }
}
}
