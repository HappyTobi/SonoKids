import pathlib
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]


class PanelInitializationTests(unittest.TestCase):
    def test_guition_panel_mode_matches_rgb565_bus_wiring(self):
        board = (ROOT / "components/board/board.cpp").read_text()
        start = board.index("void panel_init() {")
        sequence = board[start:board.index("\nesp_err_t read_touch(", start)]
        source = r'''
#include <cassert>
#include <cstdint>
#include <initializer_list>

static bool extended = false, mdt = true, asleep = true, display_on = false;
static unsigned bank = 0, rgb_bits = 24, elapsed = 0, woke_at = 0;
static unsigned pixel_format_writes = 0, orientation_writes = 0;
#define pdMS_TO_TICKS(ms) (ms)
static void vTaskDelay(unsigned ms) { elapsed += ms; }

static void command(uint8_t cmd, std::initializer_list<uint8_t> data = {}) {
    if (cmd == 0x01) {
        extended = false; bank = 0; rgb_bits = 24; asleep = true; display_on = false;
    } else if (cmd == 0xff) {
        assert(data.size() == 5);
        const auto select = *(data.end() - 1);
        extended = select & 0x10;
        bank = select & 0x0f;
    } else if (cmd == 0xcd && extended && bank == 0) {
        assert(data.size() == 1);
        mdt = *data.begin() & 0x08;
    } else if (cmd == 0x36 || cmd == 0x3a) {
        // Standard colour/orientation commands must use Command1, as in the
        // Espressif ST7701 driver, not the extended gamma/power register bank.
        assert(!extended && data.size() == 1);
        if (cmd == 0x36) {
            ++orientation_writes;
            assert((*data.begin() & 0x08) == 0); // Native RGB pin order.
        } else {
            ++pixel_format_writes;
            switch ((*data.begin() >> 4) & 7) {
                case 5: rgb_bits = 16; break;
                case 6: rgb_bits = 18; break;
                case 7: rgb_bits = 24; break;
                default: assert(false);
            }
        }
    } else if (cmd == 0x11) {
        assert(!extended && rgb_bits == 18);
        asleep = false; woke_at = elapsed;
    } else if (cmd == 0x29) {
        assert(!asleep && elapsed - woke_at >= 120);
        display_on = true;
    }
}
''' + sequence + r'''
static unsigned difference(unsigned a, unsigned b) { return a > b ? a - b : b - a; }
static void check_wired_pixel(uint16_t pixel) {
    // On this panel's MDT=0 wiring, the RGB565 bus drives the high five
    // red/blue bits and all six green bits of RGB666. RGB565 panel mode
    // interprets those same pins differently, causing purple greys/fringes.
    const unsigned pads = ((pixel & 31U) << 1) |
                          (((pixel >> 5) & 63U) << 8) |
                          (((pixel >> 11) & 31U) << 17);
    const unsigned red_bits = rgb_bits == 18 ? 6 : 5;
    const unsigned red = (pads >> 16) & ((1U << red_bits) - 1);
    const unsigned green = (pads >> 8) & 63;
    const unsigned blue = pads & ((1U << red_bits) - 1);
    const unsigned actual_r = red * 255 / ((1U << red_bits) - 1);
    const unsigned actual_g = green * 255 / 63;
    const unsigned actual_b = blue * 255 / ((1U << red_bits) - 1);
    assert(difference(actual_r, ((pixel >> 11) & 31U) * 255 / 31) <= 5);
    assert(difference(actual_g, ((pixel >> 5) & 63U) * 255 / 63) <= 5);
    assert(difference(actual_b, (pixel & 31U) * 255 / 31) <= 5);
}
int main() {
    panel_init();
    assert(!extended && !mdt && !asleep && display_on);
    assert(rgb_bits == 18 && pixel_format_writes == 1 && orientation_writes == 1);
    for (uint16_t pixel : {0x0000, 0xffff, 0x10a2, 0x2124, 0xf79d, 0xfb87, 0xf800, 0x07e0, 0x001f})
        check_wired_pixel(pixel);
}
'''
        with tempfile.TemporaryDirectory() as temp:
            path = pathlib.Path(temp)
            (path / "test.cpp").write_text(source)
            subprocess.run(
                ["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 "-fsanitize=address,undefined", str(path / "test.cpp"),
                 "-o", str(path / "test")],
                check=True, capture_output=True)
            result = subprocess.run([str(path / "test")], text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
