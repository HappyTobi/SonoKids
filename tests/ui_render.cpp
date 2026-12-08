#include "sonokids/artwork.hpp"
#include "sonokids/display_rotation.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

static std::array<uint16_t, 480 * 480> screen;
static std::array<uint16_t, 480 * 30> draw_buffer, rotation_buffer;
static lv_point_t touch_point;
static bool pressed;
static unsigned clicks;
static lv_point_t physical_point(unsigned rotation, int x, int y) {
    switch (rotation) {
        case 1: return {y, 479 - x};
        case 2: return {479 - x, 479 - y};
        case 3: return {479 - y, x};
        default: return {x, y};
    }
}
static void flush(lv_display_t* display, const lv_area_t* logical, uint8_t* pixels) {
    auto physical = *logical;
    pixels = sonokids::board::rotate_flush(
        display, physical, pixels, reinterpret_cast<uint8_t*>(rotation_buffer.data()));
    const auto* source = reinterpret_cast<const uint16_t*>(pixels);
    for (int y = physical.y1; y <= physical.y2; ++y)
        for (int x = physical.x1; x <= physical.x2; ++x)
            screen[y * 480 + x] = *source++;
    lv_display_flush_ready(display);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    std::ifstream input(argv[1], std::ios::binary);
    std::vector<uint8_t> jpeg{std::istreambuf_iterator<char>(input), {}};
    unsigned width, height;
    assert(sonokids::jpeg_dimensions(jpeg.data(), jpeg.size(), width, height));
    std::vector<uint8_t> rgb;
    std::string error;
    assert(sonokids::decode_artwork(jpeg, rgb, width, height, error));
    assert(rgb.size() == width * height * 3);
    lv_init();
    auto* display = lv_display_create(480, 480);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, draw_buffer.data(), nullptr, sizeof(draw_buffer),
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
    auto* root = lv_screen_active();
    lv_obj_remove_style_all(root);
    lv_obj_set_style_bg_color(root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_image_dsc_t descriptor{};
    descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
    descriptor.header.cf = LV_COLOR_FORMAT_RGB888;
    descriptor.header.w = width;
    descriptor.header.h = height;
    descriptor.header.stride = width * 3;
    descriptor.data = rgb.data();
    descriptor.data_size = rgb.size();
    auto* image = lv_image_create(root);
    lv_image_set_src(image, &descriptor);
    lv_image_set_scale(image, 128 * 256 / std::max(width, height));
    lv_image_set_pivot(image, 0, 0);
    lv_obj_set_pos(image, 32, 32);
    auto* touch = lv_indev_create();
    lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(touch, [](lv_indev_t*, lv_indev_data_t* data) {
        data->point = touch_point;
        data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    });
    auto* button = lv_obj_create(root);
    lv_obj_remove_style_all(button);
    lv_obj_set_pos(button, 240, 260);
    lv_obj_set_size(button, 40, 40);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(button, [](lv_event_t*) { ++clicks; }, LV_EVENT_CLICKED, nullptr);
    // The synthetic JPEG has red, green, blue and yellow quadrants.
    const std::array<uint16_t, 4> expected{0xf800, 0x07e0, 0x001f, 0xffe0};
    for (unsigned rotation = 0; rotation < 4; ++rotation) {
        lv_display_set_rotation(display, static_cast<lv_display_rotation_t>(rotation));
        lv_refr_now(display);
        unsigned matches = 0;
        for (unsigned y = 16; y < 112; y += 16)
            for (unsigned x = 16; x < 112; x += 16) {
                const auto point = physical_point(rotation, 32 + x, 32 + y);
                const auto actual = screen[point.y * 480 + point.x];
                const auto wanted = expected[(y >= 64 ? 2 : 0) + (x >= 64 ? 1 : 0)];
                if ((actual & 0xe71c) == (wanted & 0xe71c)) ++matches;
            }
        std::cout << "Scaled JPEG quadrant samples: " << matches << "/36\n";
        assert(matches >= 30);
        touch_point = physical_point(rotation, 250, 270);
        pressed = true;
        lv_indev_read(touch);
        pressed = false;
        lv_indev_read(touch);
        assert(clicks == rotation + 1);
    }
    auto truncated = jpeg;
    truncated.resize(40);
    assert(!sonokids::decode_artwork(truncated, rgb, width, height, error) && rgb.empty());
    lv_deinit();
}
