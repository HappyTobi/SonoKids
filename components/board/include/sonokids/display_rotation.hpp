#pragma once
#include "lvgl.h"

namespace sonokids::board {
inline uint8_t* rotate_flush(lv_display_t* display, lv_area_t& area,
                             uint8_t* pixels, uint8_t* rotated) {
    const auto rotation = lv_display_get_rotation(display);
    if (rotation == LV_DISPLAY_ROTATION_0) return pixels;
    const auto width = lv_area_get_width(&area), height = lv_area_get_height(&area);
    const auto format = lv_display_get_color_format(display);
    const auto source_stride = lv_draw_buf_width_to_stride(width, format);
    const auto target_stride = lv_draw_buf_width_to_stride(
        rotation == LV_DISPLAY_ROTATION_180 ? width : height, format);
    lv_draw_sw_rotate(pixels, rotated, width, height, source_stride, target_stride, rotation, format);
    lv_display_rotate_area(display, &area);
    return rotated;
}
}
