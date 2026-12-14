#include "sonokids/ui.hpp"
#include "sonokids/fonts.hpp"
#include "sonokids/artwork.hpp"
#include "sonokids/artwork_scaled.hpp"
#include "sonokids/diagnostics.hpp"
#include "sonokids/board.hpp"
#include "sonokids/volume.hpp"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lvgl.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>

namespace sonokids {
namespace {
App* app;
lv_obj_t *cards[4], *images[4], *titles[4], *message, *notice_box, *brand, *back_button,
    *page_text, *previous_button, *next_button, *slider, *volume_text, *volume_hint,
    *quieter_button, *louder_button, *play_button, *play_symbol, *selection_text,
    *play_status, *setup_text, *hero, *hero_image, *hero_title, *hero_note;
unsigned page = 0, generation = 0;
std::vector<Tile> tiles;
std::string fingerprint, hint, action_error;
std::string selected_id, confirmed_id;
std::string last_notice_error;
int64_t last_refresh = 0;
bool action_busy = false;
bool enrolling = false;
bool player_view = false;
unsigned child_level = 0;
bool volume_pending = false;
unsigned pending_level = 0, pending_cap = 0;
std::string pending_output;
int64_t volume_due = 0;
constexpr uint32_t background = 0x141414, surface = 0x252525, ink = 0xf4f3ef,
                   muted = 0xa5a5a5, accent = 0xff713c;
enum class Kind { play, pause, resume, volume };
struct Action { Kind kind; char id[129]; unsigned value; int64_t accepted; char output[257]; };
QueueHandle_t actions;
std::mutex state_mutex;
struct Cover {
    std::vector<uint8_t> bytes;
    lv_image_dsc_t descriptor{};
};
std::array<Cover, 4> covers;
struct ArtResult {
    unsigned generation, slot, width = 0, height = 0;
    std::vector<uint8_t> bytes;
    std::string error;
};
std::array<std::string, 4> cover_errors;
std::vector<ArtResult> art_results;
std::vector<Tile> art_requests;
uint32_t art_context = 0;
std::string art_backend;
unsigned art_generation = 0;

std::string service_name(const Status& status) {
    return status.service.empty() ? "Music Assistant" : status.service;
}

bool submit(Kind kind, const std::string& id = "", unsigned value = 0,
            const std::string& expected_output = "") {
    volume_pending = false;
    const auto status = app->status();
    const auto output = kind == Kind::volume ?
        (expected_output.empty() ? app->configuration().output_id : expected_output) : "";
    std::lock_guard<std::mutex> lock(state_mutex);
    if (!status.connected) { action_error = service_name(status) + " is offline"; return false; }
    if (action_busy || status.mutation_pending) { action_error = "Please wait for the current action"; return false; }
    Action command{kind, {}, value, esp_timer_get_time(), {}};
    if (output.size() >= sizeof(command.output)) { action_error = "Output identifier is too long"; return false; }
    memcpy(command.output, output.c_str(), output.size() + 1);
    if (id.size() >= sizeof(command.id)) { action_error = "Tile identifier is too long"; return false; }
    memcpy(command.id, id.c_str(), id.size() + 1);
    if (xQueueSend(actions, &command, 0) != pdTRUE) { action_error = "Player is busy"; return false; }
    action_busy = true;
    action_error.clear();
    return true;
}

void schedule_volume() {
    const auto status = app->status();
    const auto config = app->configuration();
    std::lock_guard<std::mutex> lock(state_mutex);
    if (!status.connected || !status.can_volume || action_busy || status.mutation_pending) {
        volume_pending = false;
        action_error = "Volume not sent; output is offline or busy";
        return;
    }
    pending_level = lv_slider_get_value(slider);
    pending_output = config.output_id;
    pending_cap = config.max_volume;
    volume_due = esp_timer_get_time() + 1500000;
    volume_pending = true;
    action_error.clear();
}

void action_worker(void*) {
    Action command;
    while (true) {
        if (xQueueReceive(actions, &command, portMAX_DELAY) != pdTRUE) continue;
        std::string error;
        bool ok = false;
        const int64_t started = esp_timer_get_time();
        if (esp_timer_get_time() - command.accepted > 500000) error = "Action expired; please tap again";
        else switch (command.kind) {
            case Kind::play: ok = app->play_tile(command.id, error); break;
            case Kind::pause: ok = app->pause(error); break;
            case Kind::resume: ok = app->resume(error); break;
            case Kind::volume: ok = app->child_volume(command.value, error, command.output); break;
        }
#if CONFIG_SONOKIDS_MEASURE
        ESP_LOGI("measure", "action %d %s in %lld ms (queued %lld ms)", static_cast<int>(command.kind),
                 ok ? "ok" : "failed", (esp_timer_get_time() - started) / 1000, (started - command.accepted) / 1000);
#else
        (void)started;
#endif
        std::lock_guard<std::mutex> lock(state_mutex);
        action_error = ok ? "" : (error.empty() ? "Action failed" : error);
        if (ok && command.kind == Kind::play) confirmed_id = command.id;
        action_busy = false;
    }
}

// Decoded covers of recently shown tiles, so changing pages redraws them at once
// instead of fetching and decoding again. Guarded by state_mutex.
struct CachedCover {
    std::string key;
    unsigned width = 0, height = 0;
    std::vector<uint8_t> bytes;
};
constexpr size_t cover_cache_limit = 12; // <=12 x 192x192 RGB888 (~1.3 MiB, PSRAM).
std::vector<CachedCover> cover_cache;    // Most recently used last.
std::string cover_cache_scope;           // Backend and connection context of the cached covers.

std::string cover_key(const Tile& tile) { return tile.id + '\n' + tile.image; }

void art_worker(void*) {
    unsigned seen = 0;
    int64_t retry_at = 0;
    std::vector<Tile> requests;
    std::vector<bool> complete;
    while (true) {
        unsigned current;
        {
            std::lock_guard<std::mutex> lock(state_mutex);
            current = art_generation;
            if (seen != current) {
                requests = art_requests;
                complete.assign(requests.size(), false);
                retry_at = 0;
                seen = current;
            }
        }
        if (esp_timer_get_time() >= retry_at) {
            for (unsigned i = 0; i < requests.size(); ++i) {
                if (complete[i] || requests[i].image.empty()) continue;
                {
                    std::lock_guard<std::mutex> lock(state_mutex);
                    if (art_generation != current) break;
                }
                std::vector<uint8_t> jpeg;
                ArtResult result{current, i, 0, 0, {}, {}};
                const int64_t fetch_start = esp_timer_get_time();
                bool ok = app->artwork(requests[i], jpeg, result.error);
                const int64_t decode_start = esp_timer_get_time();
                if (ok && !decode_artwork(jpeg, result.bytes, result.width, result.height, result.error)) {
                    // Larger covers (e.g. native Sonos art) are sampled down to the tile size.
                    cover::ArtworkInfo info;
                    ok = cover::decode_artwork(jpeg, result.bytes, info, result.error);
                    result.width = info.width;
                    result.height = info.height;
                }
                if (!ok) {
                    diagnostics().record("Artwork", result.error);
                    ESP_LOGW("ui", "Cover slot %u: %s; retrying", i, result.error.c_str());
                } else {
                    ESP_LOGI("ui", "Cover slot %u decoded: %ux%u RGB888", i, result.width, result.height);
#if CONFIG_SONOKIDS_MEASURE
                    ESP_LOGI("measure", "cover %u: %u bytes fetched in %lld ms, decoded in %lld ms", i,
                             static_cast<unsigned>(jpeg.size()), (decode_start - fetch_start) / 1000,
                             (esp_timer_get_time() - decode_start) / 1000);
#endif
                    complete[i] = true;
                }
                std::lock_guard<std::mutex> lock(state_mutex);
                if (art_generation != current) break;
                if (result.error.empty()) {
                    if (cover_cache.size() == cover_cache_limit) cover_cache.erase(cover_cache.begin());
                    cover_cache.push_back({cover_key(requests[i]), result.width, result.height, result.bytes});
                }
                art_results.push_back(std::move(result));
            }
            retry_at = esp_timer_get_time() + 15000000;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

lv_obj_t* label(lv_obj_t* parent, const char* text, int x, int y, int width,
                const lv_font_t* font = &sonokids_text_16, uint32_t color = ink) {
    auto* object = lv_label_create(parent);
    lv_obj_remove_style_all(object);
    lv_label_set_text(object, text);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_width(object, width);
    lv_obj_set_height(object, font->line_height);
    lv_obj_set_style_text_font(object, font, 0);
    lv_obj_set_style_text_color(object, lv_color_hex(color), 0);
    lv_label_set_long_mode(object, LV_LABEL_LONG_DOT);
    return object;
}

lv_obj_t* box(lv_obj_t* parent, int x, int y, int width, int height,
              uint32_t color, int radius) {
    auto* object = lv_obj_create(parent);
    lv_obj_remove_style_all(object);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_size(object, width, height);
    lv_obj_set_style_bg_color(object, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(object, radius, 0);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_CLICKABLE);
    return object;
}

lv_obj_t* button(lv_obj_t* root, const char* text, int x, int y, int width, int height,
                 lv_event_cb_t callback, void* context = nullptr, uint32_t color = surface) {
    auto* object = lv_button_create(root);
    lv_obj_remove_style_all(object);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_size(object, width, height);
    lv_obj_set_style_bg_color(object, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(object, height / 2, 0);
    lv_obj_set_style_opa(object, LV_OPA_40, LV_STATE_DISABLED);
    lv_obj_set_style_bg_color(object, lv_color_hex(0x444444), LV_STATE_PRESSED);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
    auto* caption = label(object, text, 0, 0, width, &sonokids_text_20,
                          color == ink ? accent : ink);
    lv_obj_set_style_text_align(caption, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(caption);
    lv_obj_add_event_cb(object, callback, LV_EVENT_CLICKED, context);
    return object;
}

void set_play_symbol(bool playing) {
    const char* text = playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY;
    lv_label_set_text(play_symbol, text);
    const auto* font = &sonokids_text_20;
    lv_font_glyph_dsc_t glyph{};
    configASSERT(lv_font_get_glyph_dsc(font, &glyph, playing ? 0xf04c : 0xf04b, 0));
    lv_obj_set_width(play_symbol, glyph.adv_w);
    lv_obj_set_style_text_align(play_symbol, LV_TEXT_ALIGN_LEFT, 0);
    // Centre the visible glyph, not the font's baseline/advance box.
    const int top = font->line_height - font->base_line - glyph.box_h - glyph.ofs_y;
    const int optical_x = playing ? 0 : glyph.box_w / 6; // A triangle's ink is heavier on the left.
    lv_obj_align(play_symbol, LV_ALIGN_CENTER,
                 (int(glyph.adv_w) - glyph.box_w) / 2 - glyph.ofs_x + optical_x,
                 (font->line_height - glyph.box_h) / 2 - top);
}

void hidden(lv_obj_t* object, bool value) {
    if (value) lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(object, LV_OBJ_FLAG_HIDDEN);
}
void enabled(lv_obj_t* object, bool value) {
    if (value) lv_obj_remove_state(object, LV_STATE_DISABLED);
    else lv_obj_add_state(object, LV_STATE_DISABLED);
}
void ring(lv_obj_t* parent, int x, int y, int size, uint32_t color, uint32_t border = 0) {
    auto* part = box(parent, x, y, size, size, color, LV_RADIUS_CIRCLE);
    if (border) {
        lv_obj_set_style_border_width(part, 1, 0);
        lv_obj_set_style_border_color(part, lv_color_hex(border), 0);
    }
}
void record_bear(lv_obj_t* parent) {
    ring(parent, 2, 0, 11, surface, ink);
    ring(parent, 24, 0, 11, surface, ink);
    ring(parent, 6, 4, 3, accent);
    ring(parent, 28, 4, 3, accent);
    ring(parent, 5, 7, 27, surface, ink);
    ring(parent, 8, 10, 21, surface, 0x777777);
    ring(parent, 11, 13, 15, surface, 0x555555);
    ring(parent, 14, 16, 9, accent);
    ring(parent, 17, 19, 3, background);
    ring(parent, 12, 15, 2, ink);
    ring(parent, 23, 15, 2, ink);
}

const Tile* selected_tile() {
    const auto found = std::find_if(tiles.begin(), tiles.end(),
                                   [](const Tile& tile) { return tile.id == selected_id; });
    return found == tiles.end() ? nullptr : &*found;
}

void show_cover(lv_obj_t* image, const lv_image_dsc_t* source, unsigned size) {
    lv_image_set_inner_align(image, LV_IMAGE_ALIGN_CENTER);
    if (source) {
        lv_image_set_src(image, source);
        const unsigned width = source->header.w, height = source->header.h;
        const auto longest = std::max(width, height);
        lv_obj_set_size(image, std::max(1U, width * size / longest),
                       std::max(1U, height * size / longest));
        lv_image_set_inner_align(image, LV_IMAGE_ALIGN_STRETCH);
    } else {
        lv_image_set_src(image, LV_SYMBOL_AUDIO);
        lv_obj_set_size(image, size, size);
    }
    lv_obj_center(image);
}

void render_selection() {
    const auto* selected = selected_tile();
    lv_label_set_text(selection_text, selected ? selected->display_title().c_str() : "Choose a favourite");
    lv_label_set_text(hero_title, selected ? selected->display_title().c_str() : "");
    lv_label_set_text(hero_note, "A favourite from your music shelf");
    show_cover(hero_image, nullptr, 210);
    for (unsigned i = 0; i < 4; ++i) {
        const auto index = page * 4 + i;
        const bool chosen = index < tiles.size() && tiles[index].id == selected_id;
        lv_obj_set_style_border_color(cards[i], lv_color_hex(chosen ? accent : surface), 0);
        lv_obj_set_style_bg_color(cards[i], lv_color_hex(chosen ? 0x30251f : surface), 0);
        if (chosen && !covers[i].bytes.empty()) show_cover(hero_image, &covers[i].descriptor, 210);
        if (chosen && !cover_errors[i].empty())
            lv_label_set_text(hero_note, "Cover unavailable; retrying");
    }
    hidden(brand, player_view);
    hidden(back_button, !player_view);
    hidden(hero, !player_view || !selected || enrolling);
    hidden(setup_text, !tiles.empty() && !enrolling);
    for (unsigned i = 0; i < 4; ++i)
        hidden(cards[i], player_view || enrolling || page * 4 + i >= tiles.size());
}

void render_page() {
    const size_t pages = std::max<size_t>(1, (tiles.size() + 3) / 4);
    page = std::min<unsigned>(page, pages - 1);
    if (!selected_tile()) {
        selected_id = tiles.empty() ? "" : tiles.front().id;
        player_view = false;
    }
    ++generation;
    cover_errors = {};
    std::vector<Tile> requests;
    const auto context = app->status().context;
    const auto backend = app->configuration().backend;
    show_cover(hero_image, nullptr, 210);
    std::unique_lock<std::mutex> cache_lock(state_mutex);
    const auto scope = backend + '\n' + std::to_string(context);
    if (scope != cover_cache_scope) cover_cache.clear();
    cover_cache_scope = scope;
    for (unsigned i = 0; i < 4; ++i) {
        lv_image_cache_drop(&covers[i].descriptor);
        covers[i].bytes.clear();
        const auto index = page * 4 + i;
        const auto found = index < tiles.size() && !tiles[index].image.empty() ?
            std::find_if(cover_cache.begin(), cover_cache.end(),
                         [&](const CachedCover& entry) { return entry.key == cover_key(tiles[index]); }) :
            cover_cache.end();
        if (found != cover_cache.end() && !enrolling) {
            std::rotate(found, found + 1, cover_cache.end());
            const auto& cached = cover_cache.back();
            auto& cover = covers[i];
            cover.bytes = cached.bytes;
            cover.descriptor = {};
            cover.descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
            cover.descriptor.header.cf = LV_COLOR_FORMAT_RGB888;
            cover.descriptor.header.w = cached.width;
            cover.descriptor.header.h = cached.height;
            cover.descriptor.header.stride = cached.width * 3;
            cover.descriptor.data_size = cover.bytes.size();
            cover.descriptor.data = cover.bytes.data();
            show_cover(images[i], &cover.descriptor, 84);
        } else {
            show_cover(images[i], nullptr, 84);
        }
        if (index < tiles.size() && !enrolling) {
            lv_label_set_text(titles[i], tiles[index].display_title().c_str());
            requests.push_back(tiles[index]);
            // Already drawn from the cache; the cover task skips tiles without an image.
            if (found != cover_cache.end()) requests.back().image.clear();
        }
    }
    cache_lock.unlock();
    char text[32];
    snprintf(text, sizeof(text), "%u / %u", page + 1, static_cast<unsigned>(pages));
    lv_label_set_text(page_text, text);
    enabled(previous_button, page > 0);
    enabled(next_button, page + 1 < pages);
    render_selection();
    std::lock_guard<std::mutex> lock(state_mutex);
    art_requests = std::move(requests);
    art_context = context;
    art_backend = backend;
    art_generation = generation;
    art_results.clear();
}

void activate_selected() {
    const auto status = app->status();
    if (status.playing) submit(Kind::pause);
    else if (status.paused) submit(Kind::resume);
    else if (status.known_idle && selected_tile()) submit(Kind::play, selected_id);
    else {
        std::lock_guard<std::mutex> lock(state_mutex);
        action_error = status.connected ? "Waiting for " + service_name(status) + " playback state" :
                                          service_name(status) + " is offline";
    }
}
}

void Ui::start(App& application, const std::string& setup) {
    app = &application;
    const auto config = app->configuration();
    board::set_rotation(config.display_rotation);
    board::set_awake_brightness(config.display_brightness);
    tiles = config.tiles;
    hint = setup;
    actions = xQueueCreate(1, sizeof(Action));
    configASSERT(actions);
    auto* root = lv_screen_active();
    lv_obj_remove_style_all(root);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(root, lv_color_hex(background), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(root, lv_color_hex(ink), 0);
    brand = box(root, 16, 16, 240, 36, background, 0);
    record_bear(brand);
    label(brand, "Sonokids", 44, 6, 180, &sonokids_text_20);
    back_button = button(root, LV_SYMBOL_LEFT " My music", 16, 16, 144, 36, [](lv_event_t*) {
        player_view = false;
        render_selection();
    });
    previous_button = button(root, LV_SYMBOL_LEFT, 340, 16, 36, 36, [](lv_event_t*) {
        if (page) { --page; player_view = false; render_page(); }
    });
    page_text = label(root, "1 / 1", 378, 27, 48, &sonokids_text_14, muted);
    lv_obj_set_style_text_align(page_text, LV_TEXT_ALIGN_CENTER, 0);
    next_button = button(root, LV_SYMBOL_RIGHT, 428, 16, 36, 36, [](lv_event_t*) {
        if ((page + 1) * 4 < tiles.size()) { ++page; player_view = false; render_page(); }
    });
    for (unsigned i = 0; i < 4; ++i) {
        cards[i] = lv_button_create(root);
        lv_obj_remove_style_all(cards[i]);
        lv_obj_remove_flag(cards[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_pos(cards[i], 16 + (i % 2) * 229, 64 + (i / 2) * 146);
        lv_obj_set_size(cards[i], 219, 136);
        lv_obj_set_style_radius(cards[i], 18, 0);
        lv_obj_set_style_bg_opa(cards[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(cards[i], 2, 0);
        auto* frame = box(cards[i], 0, 8, 84, 84, surface, 11);
        lv_obj_align(frame, LV_ALIGN_TOP_MID, 0, 8);
        lv_obj_set_style_clip_corner(frame, true, 0);
        images[i] = lv_image_create(frame);
        show_cover(images[i], nullptr, 84);
        titles[i] = label(cards[i], "", 8, 104, 199, &sonokids_text_18);
        lv_obj_set_style_text_align(titles[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_add_event_cb(cards[i], [](lv_event_t* event) {
            const auto slot = reinterpret_cast<uintptr_t>(lv_event_get_user_data(event));
            const auto index = page * 4 + slot;
            if (index < tiles.size() && submit(Kind::play, tiles[index].id)) {
                selected_id = tiles[index].id;
                player_view = true;
                render_selection();
            }
        }, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<uintptr_t>(i)));
    }
    hero = box(root, 16, 64, 448, 282, background, 0);
    auto* hero_frame = box(hero, 119, 0, 210, 210, surface, 24);
    lv_obj_set_style_clip_corner(hero_frame, true, 0);
    hero_image = lv_image_create(hero_frame);
    show_cover(hero_image, nullptr, 210);
    hero_title = label(hero, "", 0, 224, 448, &sonokids_text_24);
    lv_obj_set_style_text_align(hero_title, LV_TEXT_ALIGN_CENTER, 0);
    hero_note = label(hero, "A favourite from your music shelf", 0, 260, 448,
                          &sonokids_text_14, muted);
    lv_obj_set_style_text_align(hero_note, LV_TEXT_ALIGN_CENTER, 0);
    auto* transport = box(root, 16, 358, 448, 52, surface, 17);
    play_status = label(transport, "Selected favourite", 14, 6, 360, &sonokids_text_14, muted);
    selection_text = label(transport, "Choose a favourite", 14, 26, 366, &sonokids_text_18);
    play_button = button(transport, LV_SYMBOL_PLAY, 398, 5, 42, 42,
                         [](lv_event_t*) { activate_selected(); }, nullptr, ink);
    play_symbol = lv_obj_get_child(play_button, 0);
    set_play_symbol(false);
    quieter_button = button(root, "-", 16, 421, 46, 46, [](lv_event_t*) {
        if (child_level > 0) submit(Kind::volume, "", child_level > 5 ? child_level - 5 : 0);
    });
    louder_button = button(root, "+", 418, 421, 46, 46, [](lv_event_t*) {
        if (child_level < 100) submit(Kind::volume, "", std::min(100U, child_level + 5));
    });
    slider = lv_slider_create(root);
    lv_obj_remove_style_all(slider);
    lv_obj_set_pos(slider, 74, 441);
    lv_obj_set_size(slider, 268, 5);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x555555), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(accent), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(accent), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 9, LV_PART_KNOB);
    lv_obj_set_ext_click_area(slider, 18);
    lv_slider_set_range(slider, 0, 100);
    lv_obj_add_event_cb(slider, [](lv_event_t* event) {
        if (lv_event_get_code(event) == LV_EVENT_PRESSED) volume_pending = false;
        else if (lv_event_get_code(event) == LV_EVENT_VALUE_CHANGED) {
            child_level = lv_slider_get_value(slider);
            char text[16];
            snprintf(text, sizeof(text), "%u%%", child_level);
            lv_label_set_text(volume_text, text);
        } else if (lv_event_get_code(event) == LV_EVENT_RELEASED) schedule_volume();
    }, LV_EVENT_ALL, nullptr);
    volume_text = label(root, "0%", 350, 433, 52, &sonokids_text_16);
    lv_obj_set_style_text_align(volume_text, LV_TEXT_ALIGN_RIGHT, 0);
    volume_hint = label(root, "", 16, 434, 448, &sonokids_text_14, muted);
    lv_obj_set_style_text_align(volume_hint, LV_TEXT_ALIGN_CENTER, 0);
    setup_text = label(root, hint.c_str(), 32, 110, 416, &sonokids_text_18);
    lv_obj_set_style_text_align(setup_text, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_height(setup_text, 220);
    lv_label_set_long_mode(setup_text, LV_LABEL_LONG_WRAP);
    notice_box = box(root, 16, 270, 448, 76, 0x572c26, 14);
    message = label(notice_box, "", 12, 8, 424, &sonokids_text_14);
    lv_label_set_long_mode(message, LV_LABEL_LONG_WRAP);
    lv_obj_set_height(message, 60);
    hidden(notice_box, true);
    render_page();
    last_refresh = 0;
    // Native Sonos playback parses SOAP/DIDL on this task; 8 KiB left under 1 KiB unused on hardware.
    configASSERT(xTaskCreate(action_worker, "child_control", 12288, nullptr, 4, nullptr) == pdPASS);
    // Pinned away from the LVGL loop (core 0): large covers take up to ~2 s to decode.
    configASSERT(xTaskCreatePinnedToCore(art_worker, "cover_fetch", 8192, nullptr, 2, nullptr, 1) == pdPASS);
}

void Ui::setup_hint(const std::string& text, bool enrollment) {
    hint = text;
    if (setup_text) lv_label_set_text(setup_text, hint.c_str());
    if (enrollment != enrolling) { enrolling = enrollment; render_page(); }
}

void Ui::tick() {
    if (esp_timer_get_time() - last_refresh < 500000) return;
    last_refresh = esp_timer_get_time();
    auto config = app->configuration();
    board::set_rotation(config.display_rotation);
    board::set_awake_brightness(config.display_brightness);
    const auto status = app->status();
    bool artwork_connection_changed;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        // Backend switch or reconnect: covers and queued volume belong to the old context.
        artwork_connection_changed = art_context != status.context || art_backend != config.backend;
    }
    std::string current;
    for (const auto& t : config.tiles) current += t.id + "\n" + t.uri + "\n" + t.display_title() + "\n" + t.image + "\n";
    if (current != fingerprint || artwork_connection_changed) {
        fingerprint = current;
        tiles = config.tiles;
        render_page();
    }
    if (volume_pending && (!status.connected || !status.can_volume || status.mutation_pending ||
        config.output_id != pending_output || config.max_volume != pending_cap ||
        artwork_connection_changed)) {
        volume_pending = false;
        std::lock_guard<std::mutex> lock(state_mutex);
        action_error = "Volume cancelled: output or settings changed; please adjust again";
    }
    if (volume_pending && esp_timer_get_time() >= volume_due &&
        !lv_obj_has_state(slider, LV_STATE_PRESSED))
        submit(Kind::volume, "", pending_level, pending_output);
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        const auto& error = !action_error.empty() ? action_error : status.error;
        if (error != last_notice_error) {
            diagnostics().record("Display", error.empty() ? "Previous warning cleared" : error, !error.empty());
            last_notice_error = error;
        }
        hidden(notice_box, error.empty());
        lv_label_set_text(message, error.c_str());
        const bool volume_available = status.connected && status.can_volume && status.volume >= 0 &&
                                      config.max_volume > 0;
        hidden(slider, !volume_available);
        hidden(volume_text, !volume_available);
        hidden(quieter_button, !volume_available);
        hidden(louder_button, !volume_available);
        hidden(volume_hint, volume_available);
        lv_label_set_text(volume_hint, !status.connected ? (service_name(status) + " offline").c_str() :
            config.max_volume == 0 ? "Volume locked by parents" : "Volume unavailable for this output");
        if (volume_available) {
            if (!lv_obj_has_state(slider, LV_STATE_PRESSED) && !volume_pending &&
                !action_busy && !status.mutation_pending)
                lv_slider_set_value(slider, child_volume_percent(status.volume, config.max_volume), LV_ANIM_OFF);
            child_level = lv_slider_get_value(slider);
            char text[16];
            snprintf(text, sizeof(text), "%u%%", child_level);
            lv_label_set_text(volume_text, text);
            enabled(slider, !action_busy && !status.mutation_pending);
            enabled(quieter_button, !action_busy && !status.mutation_pending && child_level > 0);
            enabled(louder_button, !action_busy && !status.mutation_pending && child_level < 100);
        }
        enabled(play_button, status.connected && !action_busy && !status.mutation_pending &&
                (status.playing || status.paused || (status.known_idle && selected_tile())));
        set_play_symbol(status.playing);
        bool artwork_changed = false;
        for (auto& result : art_results) {
            if (result.generation != generation || result.slot >= 4) continue;
            cover_errors[result.slot] = result.error.empty() ? "" : "Cover unavailable; retrying";
            artwork_changed = true;
            if (!result.error.empty()) continue;
            auto& cover = covers[result.slot];
            cover.bytes = std::move(result.bytes);
            cover.descriptor = {};
            cover.descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
            cover.descriptor.header.cf = LV_COLOR_FORMAT_RGB888;
            cover.descriptor.header.w = result.width;
            cover.descriptor.header.h = result.height;
            cover.descriptor.header.stride = result.width * 3;
            cover.descriptor.data_size = cover.bytes.size();
            cover.descriptor.data = cover.bytes.data();
            show_cover(images[result.slot], &cover.descriptor, 84);
        }
        art_results.clear();
        if (artwork_changed) render_selection();
        const bool cover_failed = std::any_of(cover_errors.begin(), cover_errors.end(),
                                              [](const std::string& value) { return !value.empty(); });
        const char* caption = action_busy ? "Working..." : volume_pending ? "Volume pending..." : !status.connected ? "Offline" :
            cover_failed ? "Some covers unavailable; retrying" :
            status.playing && confirmed_id == selected_id ? "Playing" :
            status.paused ? "Paused" : "Selected favourite";
        lv_label_set_text(play_status, caption);
    }
}
}
