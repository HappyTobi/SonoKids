import pathlib
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]


class WifiScanTests(unittest.TestCase):
    def test_bounded_scan_deduplication_recovery_mode_and_errors(self):
        source = (ROOT / "components/network/network.cpp").read_text()
        scan = source[source.index("bool Network::scan("):source.rfind("\n}")]
        program = r'''
#include "sonokids/model.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <mutex>
using namespace sonokids;
using wifi_mode_t = int;
constexpr int ESP_OK = 0, WIFI_MODE_AP = 1, WIFI_MODE_STA = 2, WIFI_MODE_APSTA = 3;
constexpr int WIFI_AUTH_OPEN = 0;
struct wifi_ap_record_t { unsigned char ssid[33]{}; int rssi = -100, authmode = 1; };
struct wifi_scan_config_t { struct { struct { unsigned max = 0; } active; } scan_time; };
static int mode = WIFI_MODE_STA, failure = 0, clear_count = 0, starts = 0;
static int64_t now = 10000000;
static std::vector<wifi_ap_record_t> results;
int64_t esp_timer_get_time() { return now; }
const char* esp_err_to_name(int) { return "TEST_WIFI_ERROR"; }
int esp_wifi_get_mode(int* out) { *out = mode; return 0; }
int esp_wifi_set_mode(int value) { mode = value; return 0; }
int esp_wifi_scan_start(wifi_scan_config_t* config, bool block) {
    assert(mode != WIFI_MODE_AP && block && config->scan_time.active.max == 120);
    ++starts; return failure == 1 ? -1 : 0;
}
int esp_wifi_scan_get_ap_records(uint16_t* count, wifi_ap_record_t* out) {
    assert(*count == 32);
    if (failure == 2) return -1;
    *count = std::min<size_t>(*count, results.size());
    std::copy_n(results.begin(), *count, out); return 0;
}
int esp_wifi_clear_ap_list() { ++clear_count; return 0; }
struct Network {
    bool started_ = true;
    int64_t last_scan_ = -10000000;
    std::recursive_mutex mutex_;
    bool scan(std::vector<WifiNetwork>&, std::string&);
};
''' + scan + r'''
static wifi_ap_record_t record(const char* name, int strength, bool secured = true) {
    wifi_ap_record_t value;
    std::memcpy(value.ssid, name, std::min<size_t>(32, std::strlen(name)));
    value.rssi = strength; value.authmode = secured ? 1 : WIFI_AUTH_OPEN;
    return value;
}
int main() {
    Network wifi;
    std::vector<WifiNetwork> found;
    std::string error;
    results = {record("same", -80), record("stronger", -40, false),
               record("same", -55), record("", -30)};
    assert(wifi.scan(found, error) && found.size() == 2);
    assert(found[0].ssid == "stronger" && found[0].rssi == -40 && !found[0].secured);
    assert(found[1].ssid == "same" && found[1].rssi == -55 && found[1].secured);
    assert(mode == WIFI_MODE_STA);
    assert(!wifi.scan(found, error) && found.empty() && starts == 1 && !error.empty());
    now += 10000000; mode = WIFI_MODE_AP;
    assert(wifi.scan(found, error) && mode == WIFI_MODE_AP);
    for (int failed : {1, 2}) {
        now += 10000000; failure = failed;
        assert(!wifi.scan(found, error) && found.empty() && mode == WIFI_MODE_AP);
        assert(!error.empty());
    }
    assert(clear_count == 2);
    now += 10000000; failure = 0; mode = WIFI_MODE_APSTA;
    results.clear();
    for (int i = 0; i < 40; ++i) results.push_back(record(("net" + std::to_string(i)).c_str(), -50));
    assert(wifi.scan(found, error) && found.size() == 32 && mode == WIFI_MODE_APSTA);
    now += 10000000;
    results = {record("12345678901234567890123456789012", -30)};
    assert(wifi.scan(found, error) && found[0].ssid.size() == 32);
    now += 10000000; wifi.started_ = false;
    assert(!wifi.scan(found, error) && !error.empty());
}
'''
        with tempfile.TemporaryDirectory() as temp:
            path = pathlib.Path(temp)
            (path / "scan.cpp").write_text(program)
            subprocess.run(
                ["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 "-fsanitize=address,undefined",
                 "-I" + str(ROOT / "components/model/include"),
                 str(path / "scan.cpp"), "-o", str(path / "scan")],
                check=True, capture_output=True)
            subprocess.run([str(path / "scan")], check=True, capture_output=True)


if __name__ == "__main__":
    unittest.main()
