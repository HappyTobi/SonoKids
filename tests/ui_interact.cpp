#include "sonokids/ui.hpp"
#include "sonokids/artwork.hpp"
#include "sonokids/board.hpp"
#include "sonokids/display_rotation.hpp"
#include "sonokids/diagnostics.hpp"
#include "sonokids/fonts.hpp"
#include "sonokids/volume.hpp"
#include "freertos/queue.h"
#include <array>
#include <cassert>
#include <cstring>
#include <deque>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>

using namespace sonokids;

struct TestQueue {
    unsigned capacity, size;
    std::deque<std::vector<uint8_t>> values;
};
struct Yield {};
static std::unique_ptr<TestQueue> queue;
static std::map<std::string, void (*)(void*)> workers;
static int64_t now = 1000000;
static std::vector<uint8_t> jpeg;
static std::map<std::string, std::vector<uint8_t>> demo_artwork;
static bool artwork_fails = false;
static unsigned awake_brightness = 100;
int64_t esp_timer_get_time() { return now; }
QueueHandle_t xQueueCreate(unsigned capacity, unsigned size) {
    queue = std::make_unique<TestQueue>(TestQueue{capacity, size, {}});
    return queue.get();
}
int xQueueSend(QueueHandle_t q, const void* value, TickType_t) {
    if (q->values.size() == q->capacity) return 0;
    const auto* bytes = static_cast<const uint8_t*>(value);
    q->values.emplace_back(bytes, bytes + q->size);
    return pdTRUE;
}
int xQueueReceive(QueueHandle_t q, void* value, TickType_t) {
    if (q->values.empty()) throw Yield{};
    std::memcpy(value, q->values.front().data(), q->size);
    q->values.pop_front();
    return pdTRUE;
}
int xTaskCreate(void (*worker)(void*), const char* name, unsigned, void*, unsigned, void*) {
    assert(workers.emplace(name, worker).second);
    return pdPASS;
}
int xTaskCreatePinnedToCore(void (*worker)(void*), const char* name, unsigned stack, void* arg, unsigned priority,
                            void* handle, int core) {
    assert(core == 0 || core == 1);
    return xTaskCreate(worker, name, stack, arg, priority, handle);
}
void vTaskDelay(TickType_t) { throw Yield{}; }
static void run(const char* name) {
    try { workers.at(name)(nullptr); }
    catch (const Yield&) {}
}
static unsigned artwork_calls = 0;
static bool fake_artwork(const std::string& image, std::vector<uint8_t>& bytes, std::string& error) {
    ++artwork_calls;
    if (artwork_fails) { error = "Synthetic unavailable cover"; return false; }
    if (demo_artwork.empty()) bytes = jpeg;
    else bytes = demo_artwork.at(image);
    return true;
}
void sonokids::board::set_awake_brightness(unsigned percent) {
    assert(percent >= 5 && percent <= 100);
    awake_brightness = percent;
}
void sonokids::board::set_rotation(unsigned degrees) {
    const auto rotation = static_cast<lv_display_rotation_t>(degrees / 90);
    if (lv_display_get_rotation(lv_display_get_default()) != rotation) {
        lv_indev_reset(nullptr, nullptr);
        lv_display_set_rotation(lv_display_get_default(), rotation);
    }
}

struct FakeApp final : App {
    Config cfg;
    Status state;
    std::vector<std::string> calls;
    unsigned requested_volume = 0, parent_volume_calls = 0;
    bool reject_play = false;
    FakeApp() {
        cfg.output_id = "output-one";
        cfg.max_volume = 30;
        for (unsigned i = 0; i < 6; ++i) {
            const auto id = std::to_string(i + 1);
            cfg.tiles.push_back({id, "Favourite " + id, "library://track/" + id, "track", "mock://cover"});
        }
        state.connected = state.known_idle = state.can_volume = true;
        state.volume = 15;
    }
    Config configuration() override { return cfg; }
    bool configure(const Config& value, std::string&) override { cfg = value; return true; }
    Status status() override { return state; }
    bool players(std::vector<Player>&, std::string&) override { assert(false); return false; }
    bool browse(const std::string&, const std::string&, unsigned, unsigned, LibraryPage&,
                std::string&) override { assert(false); return false; }
    bool test_connection(std::string&) override { assert(false); return false; }
    bool play_tile(const std::string& id, std::string& error) override {
        calls.push_back("play:" + id);
        if (reject_play) { error = "Playback timed out; outcome uncertain, command will not be replayed"; return false; }
        state.playing = true; state.paused = state.known_idle = false; return true;
    }
    bool pause(std::string&) override {
        calls.push_back("pause"); state.playing = false; state.paused = true; return true;
    }
    bool resume(std::string&) override {
        calls.push_back("resume"); state.playing = true; state.paused = false; return true;
    }
    bool volume(unsigned, std::string&, const std::string&) override { ++parent_volume_calls; return false; }
    bool child_volume(unsigned percent, std::string& error, const std::string& expected_output) override {
        if (expected_output != cfg.output_id) { error = "Selected output changed; volume not sent"; return false; }
        calls.push_back("child_volume");
        requested_volume = percent;
        state.volume = speaker_volume(percent, cfg.max_volume);
        return true;
    }
    bool scan_wifi(std::vector<WifiNetwork>&, std::string&) override { assert(false); return false; }
    bool artwork(const Tile& tile, std::vector<uint8_t>& bytes, std::string& error) override {
        return fake_artwork(tile.image, bytes, error);
    }
};

static std::array<uint16_t, 480 * 480> screen;
alignas(LV_DRAW_BUF_ALIGN) static std::array<uint16_t, 480 * 30> draw_buffer, rotation_buffer;
static lv_point_t point;
static bool pressed;
static lv_indev_t* pointer;
static Ui ui;
static lv_point_t physical(int x, int y) {
    switch (lv_display_get_rotation(lv_display_get_default())) {
        case LV_DISPLAY_ROTATION_90: return {y, 479 - x};
        case LV_DISPLAY_ROTATION_180: return {479 - x, 479 - y};
        case LV_DISPLAY_ROTATION_270: return {479 - y, x};
        default: return {x, y};
    }
}
static void elapse(unsigned ms) {
    now += int64_t(ms) * 1000;
    lv_tick_inc(ms);
    ui.tick();
    lv_refr_now(nullptr);
}
static void pump() { elapse(600); }
static void click(int x, int y) {
    point = physical(x, y);
    pressed = true; lv_indev_read(pointer);
    pressed = false; lv_indev_read(pointer);
    lv_refr_now(nullptr);
}
static bool visible_text(lv_obj_t* object, const std::string& text) {
    if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN)) return false;
    if (lv_obj_check_type(object, &lv_label_class) && text == lv_label_get_text(object)) return true;
    for (unsigned i = 0; i < lv_obj_get_child_count(object); ++i)
        if (visible_text(lv_obj_get_child(object, i), text)) return true;
    return false;
}
static bool visible(const std::string& text) { return visible_text(lv_screen_active(), text); }
static lv_obj_t* label_starting(lv_obj_t* object, const std::string& prefix) {
    if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN)) return nullptr;
    if (lv_obj_check_type(object, &lv_label_class) &&
        std::string(lv_label_get_text(object)).find(prefix) == 0) return object;
    for (unsigned i = 0; i < lv_obj_get_child_count(object); ++i)
        if (auto* found = label_starting(lv_obj_get_child(object, i), prefix)) return found;
    return nullptr;
}
static const void* first_cover_pixels(lv_obj_t* object) {
    if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN)) return nullptr;
    if (lv_obj_check_type(object, &lv_image_class)) {
        const auto* src = lv_image_get_src(object);
        if (lv_image_src_get_type(src) == LV_IMAGE_SRC_VARIABLE)
            return static_cast<const lv_image_dsc_t*>(src)->data;
    }
    for (unsigned i = 0; i < lv_obj_get_child_count(object); ++i)
        if (auto* pixels = first_cover_pixels(lv_obj_get_child(object, i))) return pixels;
    return nullptr;
}
static void color(int x, int y, uint16_t expected) {
    const auto p = physical(x, y);
    assert((screen[p.y * 480 + p.x] & 0xe71c) == (expected & 0xe71c));
}
static void solid_color(int x, int y, uint16_t expected) {
    const auto p = physical(x, y);
    assert(screen[p.y * 480 + p.x] == expected);
}
static unsigned label_ink(lv_obj_t* label) {
    lv_area_t area; lv_obj_get_coords(label, &area);
    unsigned count = 0;
    for (int y = area.y1; y <= area.y2; ++y) {
        for (int x = area.x1; x <= area.x2; ++x) {
            const auto p = physical(x, y);
            const auto pixel = screen[p.y * 480 + p.x];
            if (((pixel >> 11) & 31) > 24 && ((pixel >> 5) & 63) > 48 &&
                (pixel & 31) > 24) ++count;
        }
    }
    return count;
}

static void unicode_fonts() {
    for (const auto* font : {&sonokids_text_14, &sonokids_text_16, &sonokids_text_18,
                             &sonokids_text_20, &sonokids_text_24}) {
        for (uint32_t character : {0x00c4, 0x00d6, 0x00dc, 0x00df, 0x00e4, 0x00e9,
                0x00f6, 0x00fc, 0x0107, 0x010d, 0x0142, 0x0151, 0x015f, 0x0219,
                0x043f, 0x044f, 0x0457, 0x1e9e, 0x2013, 0x2014, 0x2019, 0x2026, 0x20ac}) {
            lv_font_glyph_dsc_t glyph{};
            assert(lv_font_get_glyph_dsc(font, &glyph, character, 0));
            assert(!glyph.is_placeholder && glyph.resolved_font == font);
            const int top = font->line_height - font->base_line - glyph.box_h - glyph.ofs_y;
            assert(top >= 0 && top + glyph.box_h <= font->line_height);
        }
        lv_font_glyph_dsc_t symbol{};
        assert(lv_font_get_glyph_dsc(font, &symbol, 0xf04b, 0));
        assert(!symbol.is_placeholder); // Existing control symbols use the original fallback.
    }
}
static void centered_transport_icon() {
    int min_x = 480, min_y = 480, max_x = 0, max_y = 0;
    int count = 0, sum_x = 0, sum_y = 0;
    for (int y = 363; y < 405; ++y) {
        for (int x = 414; x < 456; ++x) {
            const auto p = physical(x, y);
            const auto pixel = screen[p.y * 480 + p.x];
            const int red = ((pixel >> 11) & 31) * 255 / 31;
            const int green = ((pixel >> 5) & 63) * 255 / 63;
            const int blue = (pixel & 31) * 255 / 31;
            if (red <= 200 || green <= 60 || green >= 170 || blue >= 130) continue;
            ++count; sum_x += x; sum_y += y;
            min_x = std::min(min_x, x); max_x = std::max(max_x, x);
            min_y = std::min(min_y, y); max_y = std::max(max_y, y);
        }
    }
    assert(min_x < max_x && min_y < max_y);
    if (std::abs(2 * sum_x - 869 * count) > 2 * count ||
        std::abs(2 * sum_y - 767 * count) > 2 * count) {
        std::cerr << "Transport ink bounds: " << min_x << "," << min_y << " to " << max_x << "," << max_y << "\n";
        for (auto symbol : {LV_SYMBOL_PLAY, LV_SYMBOL_PAUSE}) {
            if (auto* caption = label_starting(lv_screen_active(), symbol)) {
                lv_area_t area; lv_obj_get_coords(caption, &area);
                std::cerr << "Caption bounds: " << area.x1 << "," << area.y1 << " to " << area.x2 << "," << area.y2 << "\n";
            }
        }
    }
    assert(std::abs(2 * sum_x - 869 * count) <= 2 * count);
    assert(std::abs(2 * sum_y - 767 * count) <= 2 * count);
}
static void capture(const std::string& path) {
    std::ofstream file(path, std::ios::binary);
    assert(file);
    file << "P6\n480 480\n255\n";
    for (auto pixel : screen) {
        const char rgb[]{static_cast<char>(((pixel >> 11) & 31) * 255 / 31),
                         static_cast<char>(((pixel >> 5) & 63) * 255 / 63),
                         static_cast<char>((pixel & 31) * 255 / 31)};
        file.write(rgb, 3);
    }
}

int main(int argc, char** argv) {
    const bool demo = argc == 4 && std::string(argv[3]) == "--demo";
    assert(argc == 3 || demo);
    auto read_image = [](const std::string& path) {
        std::ifstream input(path, std::ios::binary);
        std::vector<uint8_t> bytes(std::istreambuf_iterator<char>(input), {});
        assert(!bytes.empty());
        return bytes;
    };
    if (!demo) jpeg = read_image(argv[1]);
    lv_init();
    auto* display = lv_display_create(480, 480);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, draw_buffer.data(), nullptr, sizeof(draw_buffer),
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, [](lv_display_t* d, const lv_area_t* logical, uint8_t* pixels) {
        auto area = *logical;
        pixels = board::rotate_flush(d, area, pixels, reinterpret_cast<uint8_t*>(rotation_buffer.data()));
        auto* source = reinterpret_cast<uint16_t*>(pixels);
        for (int y = area.y1; y <= area.y2; ++y)
            for (int x = area.x1; x <= area.x2; ++x) screen[y * 480 + x] = *source++;
        lv_display_flush_ready(d);
    });
    pointer = lv_indev_create();
    lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(pointer, [](lv_indev_t*, lv_indev_data_t* data) {
        data->point = point;
        data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    });
    FakeApp app;
    if (demo) {
        app.cfg.tiles.clear();
        app.state.volume = 12;
        for (const auto& item : {
                std::pair<const char*, const char*>{"forest", "Forest friends"},
                {"space", "Rocket picnic"}, {"moon", "Sleepy moon"}, {"ocean", "Ocean songs"}}) {
            const auto image = std::string("mock://") + item.first;
            demo_artwork[image] = read_image(std::string(argv[1]) + "/" + item.first + ".jpg");
            app.cfg.tiles.push_back({item.first, item.second,
                std::string("library://playlist/") + item.first, "playlist", image});
        }
    }
    unicode_fonts();
    ui.start(app, "Configure music in the parent website");
    pump();
    run("cover_fetch"); pump();
    if (demo) {
        assert(visible("Forest friends") && visible("Rocket picnic") &&
               visible("Sleepy moon") && visible("Ocean songs") && visible("40%"));
        capture(std::string(argv[2]) + "/shelf.ppm");
        click(120, 110); run("child_control"); pump();
        assert(visible("Playing") && visible("Forest friends") && app.calls.back() == "play:forest");
        capture(std::string(argv[2]) + "/player.ppm");
        std::cout << "Captured real LVGL shelf/player with original illustrated demo covers\n";
        return 0;
    }
    assert(visible("Sonokids") && visible("Favourite 1") && visible("Favourite 4") && visible("50%"));
    assert(!visible("Favourite 5") && !visible("My music"));
    app.cfg.display_brightness = 40; pump();
    assert(awake_brightness == 40);
    app.cfg.display_brightness = 100; pump();
    assert(awake_brightness == 100);
    color(105, 95, 0xf800); color(145, 95, 0x07e0);
    color(105, 135, 0x001f); color(145, 135, 0xffe0);
    capture(std::string(argv[2]) + "/shelf.ppm");
    for (const auto& pair : {std::pair<const char*, const char*>{"e", u8"é"}, {"o", u8"ö"}}) {
        app.cfg.tiles[0].custom_title = pair.first; pump();
        const auto plain = label_ink(label_starting(lv_screen_active(), pair.first));
        app.cfg.tiles[0].custom_title = pair.second; pump();
        assert(visible(pair.second));
        assert(label_ink(label_starting(lv_screen_active(), pair.second)) > plain);
    }
    app.cfg.tiles[0].custom_title = u8"Fröhliche Grüße · Café"; pump();
    assert(visible(u8"Fröhliche Grüße · Café"));
    capture(std::string(argv[2]) + "/unicode-shelf.ppm");
    app.cfg.tiles[0].custom_title.clear(); pump();
    app.cfg.tiles[1].custom_title = "An especially long favourite name that must fit on one line";
    pump();
    auto* long_title = label_starting(lv_screen_active(), "An especially");
    assert(long_title && lv_obj_get_height(long_title) == sonokids_text_18.line_height);
    assert(lv_label_get_long_mode(long_title) == LV_LABEL_LONG_DOT);
    run("cover_fetch"); pump();
    for (unsigned rotation : {0, 90, 180, 270}) {
        app.cfg.display_rotation = rotation; pump();
        solid_color(0, 0, 0x10a2);      // Neutral charcoal, not byte-swapped purple.
        solid_color(435, 369, 0xf79d);  // Off-white play circle.
        solid_color(16, 130, 0xfb87);   // Orange selection border.
        centered_transport_icon();
        click(120, 110);
        assert(!visible("Sonokids") && visible(LV_SYMBOL_LEFT " My music") &&
               app.calls.empty());
        const auto count = app.calls.size();
        click(330, 110);
        assert(app.calls.size() == count); // Hidden shelf cannot queue another action.
        run("child_control"); pump();
        assert(app.calls.back() == "play:1" && visible("Playing") && visible("A favourite from your music shelf"));
        centered_transport_icon();
        color(165, 95, 0xf800); color(310, 95, 0x07e0);
        color(165, 240, 0x001f); color(310, 240, 0xffe0);
        if (rotation == 0) capture(std::string(argv[2]) + "/player.ppm");
        click(430, 384); run("child_control"); pump();
        assert(app.calls.back() == "pause" && visible("Paused"));
        centered_transport_icon();
        click(430, 384); run("child_control"); pump();
        assert(app.calls.back() == "resume");
        click(80, 34); pump();
        assert(visible("Sonokids") && !visible("A favourite from your music shelf"));
        app.calls.clear();
    }
    app.cfg.display_rotation = 0; pump();
    click(440, 444); run("child_control"); pump();
    assert(app.requested_volume == 55 && app.state.volume == 17 && visible("57%"));
    const auto volume_calls = app.calls.size();
    click(200, 443); elapse(500); // Preview only.
    click(341, 443); run("child_control");
    assert(app.calls.size() == volume_calls && visible("Volume pending..."));
    elapse(500); elapse(500); elapse(499); run("child_control");
    assert(app.calls.size() == volume_calls && visible("100%"));
    elapse(1); run("child_control"); pump();
    assert(app.requested_volume >= 99 && app.state.volume == 30 && visible("100%"));
    assert(app.calls.size() == volume_calls + 1);
    for (unsigned mode : {0, 1, 2, 3}) {
        const auto count = app.calls.size();
        click(200, 443);
        if (mode == 0) app.cfg.output_id = "another-output";
        else if (mode == 1) app.state.connected = false;
        else if (mode == 2) app.cfg.max_volume = 25;
        else app.state.mutation_pending = true;
        pump(); elapse(1500); run("child_control");
        assert(app.calls.size() == count);
        app.cfg.output_id = "output-one"; app.state.connected = true; app.cfg.max_volume = 30;
        app.state.mutation_pending = false;
        pump(); elapse(1500); run("child_control");
        assert(app.calls.size() == count); // Cancelled values cannot reappear after recovery.
    }
    click(200, 443); elapse(1500); // Already queued, but not yet executed.
    app.cfg.output_id = "another-output";
    const auto count = app.calls.size();
    run("child_control"); pump();
    assert(app.calls.size() == count);
    app.cfg.output_id = "output-one"; pump();
    click(40, 444); run("child_control"); pump();
    assert(app.requested_volume == 95 && app.state.volume <= 30 && app.parent_volume_calls == 0);
    app.cfg.max_volume = 0; pump();
    assert(visible("Volume locked by parents"));
    const auto before = app.calls.size();
    click(440, 444); run("child_control");
    assert(app.calls.size() == before);
    app.cfg.max_volume = 30; app.state.can_volume = false; pump();
    assert(visible("Volume unavailable for this output"));
    click(440, 444); run("child_control");
    assert(app.calls.size() == before);
    app.state.can_volume = true; pump();
    click(446, 34); pump();
    assert(visible("2 / 2") && visible("Favourite 5") && !visible("Favourite 4"));
    artwork_fails = true; run("cover_fetch"); pump();
    assert(visible("Some covers unavailable; retrying"));
    click(125, 110); run("child_control"); pump();
    assert(app.calls.back() == "play:5" && visible("Cover unavailable; retrying"));
    artwork_fails = false; run("cover_fetch"); pump();
    color(165, 95, 0xf800);
    {
        // Larger native covers (1536 px) are sampled down; a context change re-fetches covers.
        const auto small = jpeg;
        std::string large = argv[1];
        large = large.substr(0, large.rfind('/') + 1) + "sonos-cover-large.jpg";
        jpeg = read_image(large);
        app.state.context = 7; pump(); run("cover_fetch"); pump();
        assert(!visible("Some covers unavailable; retrying"));
        jpeg = small;
        app.state.context = 8; pump(); run("cover_fetch"); pump();
        color(165, 95, 0xf800);
    }
    app.cfg.tiles[4].custom_title = "My story"; pump();
    assert(visible("My story"));
    run("cover_fetch"); pump();
    click(446, 34); // Disabled last-page arrow.
    assert(visible("My story"));
    click(357, 34); pump(); // Pager leaves the large player view safely.
    assert(visible("1 / 2") && visible("Sonokids"));
    run("cover_fetch"); pump();
    {
        // Returning to already shown pages uses decoded covers instead of fetching again.
        const auto fetched = artwork_calls;
        const auto p = physical(165, 95);
        const auto shown = screen[p.y * 480 + p.x];
        const auto pixels = first_cover_pixels(lv_screen_active());
        assert(pixels);
        click(446, 34); pump(); run("cover_fetch"); pump();
        const auto next_pixels = first_cover_pixels(lv_screen_active());
        assert(next_pixels && next_pixels != pixels);
        click(357, 34); pump(); // Cached covers are drawn without waiting for the cover task.
        assert(visible("1 / 2") && screen[p.y * 480 + p.x] == shown);
        assert(first_cover_pixels(lv_screen_active()) == pixels);
        run("cover_fetch"); pump();
        assert(artwork_calls == fetched && screen[p.y * 480 + p.x] == shown);
    }
    app.reject_play = true; app.state.playing = false; app.state.known_idle = true;
    click(125, 110); run("child_control"); pump();
    assert(visible("Playback timed out; outcome uncertain, command will not be replayed") && !visible("Playing"));
    const auto failed = app.calls.size();
    pump(); pump(); assert(app.calls.size() == failed);
    click(80, 34); pump();
    app.state.connected = false;
    click(125, 110); pump();
    assert(visible("Music Assistant is offline") && visible("Sonokids"));
    assert(queue->values.empty());
    app.state.connected = true; app.reject_play = false;
    click(125, 110);
    now += 500001; run("child_control"); pump();
    assert(visible("Action expired; please tap again") && app.calls.size() == failed);
    app.cfg.tiles.clear(); pump();
    assert(visible("Configure music in the parent website"));
    lv_deinit();
    std::cout << "Production UI: shelf/player, scaled covers, four touch rotations, playback state, "
                 "child-only capped volume, pagination and explicit failure/no-replay passed\n";
}
