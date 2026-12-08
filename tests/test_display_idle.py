import pathlib
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]


class DisplayIdleTests(unittest.TestCase):
    def test_thresholds_activity_and_wake_gesture(self):
        source = r'''
#include "sonokids/display_idle.hpp"
#include <cassert>
using sonokids::board::DisplayIdle;
int main() {
    DisplayIdle screen(1000000);
    assert(screen.brightness(60999999) == 100);
    assert(screen.brightness(61000000) == 5);
    assert(screen.brightness(120999999) == 5);
    assert(screen.brightness(121000000) == 0);
    assert(screen.touch(true, 122000000)); // Wake must not play a tile.
    assert(screen.brightness(122000000) == 100);
    assert(screen.touch(true, 123000000)); // Consume the entire wake gesture.
    assert(!screen.touch(false, 124000000));
    assert(!screen.touch(true, 125000000)); // Next independent tap is normal.
    assert(!screen.touch(false, 126000000));
    assert(screen.brightness(184999999) == 100);
    assert(screen.brightness(185000000) == 5);
    assert(screen.touch(true, 185000000)); // A dim screen also uses a wake-only tap.
    assert(screen.brightness(185000000) == 100);
    assert(screen.touch(true, 245000000)); // Held touch resets inactivity.
    assert(screen.brightness(245000000) == 100);
    assert(!screen.touch(false, 245000001));
    assert(screen.brightness(305000000) == 5);
    assert(screen.brightness(365000000) == 0);
    DisplayIdle dimmer;
    assert(dimmer.brightness(1000000, 40) == 40);
    assert(!dimmer.touch(true, 1000000)); // Lower awake brightness must not consume normal taps.
    assert(!dimmer.touch(false, 1000001));
    assert(dimmer.brightness(61000000, 40) == 5);
    assert(dimmer.brightness(121000000, 40) == 0);
    assert(dimmer.touch(true, 122000000));
    assert(dimmer.brightness(122000000, 40) == 40);
    assert(dimmer.touch(true, 122000001)); // Still consume the whole wake gesture.
    assert(!dimmer.touch(false, 122000002));
    assert(!dimmer.touch(true, 123000000));
    assert(dimmer.brightness(123000000, 5) == 5);
}
'''
        with tempfile.TemporaryDirectory() as temp:
            path = pathlib.Path(temp)
            (path / "test.cpp").write_text(source)
            subprocess.run(
                ["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 "-fsanitize=address,undefined",
                 "-I" + str(ROOT / "components/board/include"),
                 str(path / "test.cpp"), "-o", str(path / "test")],
                check=True, capture_output=True)
            subprocess.run([str(path / "test")], check=True, capture_output=True)


if __name__ == "__main__":
    unittest.main()
