import pathlib
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]


class ArtworkBounds(unittest.TestCase):
    def test_production_header_parser(self):
        source = r'''
#include "sonokids/artwork.hpp"
#include <cassert>
#include <vector>
int main() {
    const std::string proxy = "/imageproxy/" + std::string(64, 'a') + "?size=160&fmt=jpeg";
    assert(sonokids::valid_artwork_path(proxy));
    assert(sonokids::valid_artwork_path("/imageproxy?path=synthetic&size=160&fmt=jpeg"));
    assert(!sonokids::valid_artwork_path("https://elsewhere.test" + proxy));
    assert(!sonokids::valid_artwork_path("/imageproxy/../../settings?size=160&fmt=jpeg"));
    assert(!sonokids::valid_artwork_path("/imageproxy/" + std::string(64, 'z') + "?size=160&fmt=jpeg"));
    assert(!sonokids::valid_artwork_path(proxy + "#fragment"));
    assert(!sonokids::valid_artwork_path("/imageproxy?path=bad\r\nHeader:bad"));
    unsigned w = 0, h = 0;
    std::vector<uint8_t> jpg = {
        0xff,0xd8,0xff,0xe0,0,16,'J','F','I','F',0,1,1,0,0,1,0,1,0,0,
        0xff,0xc0,0,11,8,0,180,0,160,1,1,0x11,0,0xff,0xd9
    };
    assert(sonokids::jpeg_dimensions(jpg.data(), jpg.size(), w, h));
    assert(w == 160 && h == 180);
    auto bad = jpg;
    bad[26] = 193;
    assert(!sonokids::jpeg_dimensions(bad.data(), bad.size(), w, h));
    bad = jpg; bad[21] = 0xc2;
    assert(!sonokids::jpeg_dimensions(bad.data(), bad.size(), w, h));
    bad = jpg; bad[5] = 0xff;
    assert(!sonokids::jpeg_dimensions(bad.data(), bad.size(), w, h));
    bad = jpg; bad[27] = 0; bad[28] = 0;
    assert(!sonokids::jpeg_dimensions(bad.data(), bad.size(), w, h));
    for (size_t i = 0; i < 31; ++i)
        assert(!sonokids::jpeg_dimensions(jpg.data(), i, w, h));
    bad = jpg; bad.resize(65537);
    assert(!sonokids::jpeg_dimensions(bad.data(), bad.size(), w, h));
}
'''
        with tempfile.TemporaryDirectory() as temp:
            path = pathlib.Path(temp)
            (path / "test.cpp").write_text(source)
            subprocess.run(
                ["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 "-fsanitize=address,undefined",
                 "-I" + str(ROOT / "components/model/include"),
                 "-I" + str(ROOT / "components/artwork/include"),
                 str(ROOT / "components/artwork/jpeg.cpp"), str(path / "test.cpp"),
                 "-o", str(path / "test")], check=True, capture_output=True)
            subprocess.run([str(path / "test")], check=True, capture_output=True)


if __name__ == "__main__":
    unittest.main()
