#include "core.hpp"
#include "sonokids/diagnostics.hpp"
#include <cassert>
#include <iostream>

using namespace sonokids;
using namespace sonokids::parent_detail;

namespace {
uint8_t sequence = 1;
bool entropy_fails = false;
bool random_bytes(uint8_t* out, size_t size) {
    if (entropy_fails) return false;
    for (size_t i = 0; i < size; ++i) out[i] = sequence++;
    return true;
}
// Tests the authentication state machine, not a substitute for production
// mbedTLS PBKDF2. Salt/password changes deterministically change the test hash.
bool derive(const std::string& password, const Digest& salt, uint32_t rounds, Digest& out) {
    assert(rounds == password_rounds);
    out = salt;
    for (size_t i = 0; i < password.size(); ++i)
        out[i % out.size()] ^= static_cast<uint8_t>(password[i]);
    return true;
}
Credential enroll(Auth& auth, uint64_t now = 100) {
    std::string error;
    Credential c;
    assert(auth.open_enrollment(now));
    const auto code = auth.enrollment_code(now);
    assert(code.size() == 32);
    assert(!auth.prepare_enrollment("", "a-long-parent-password", now, c, error));
    assert(auth.prepare_enrollment(code, "a-long-parent-password", now, c, error));
    assert(!auth.enrolled()); // Persistence must succeed before activation.
    auth.commit_enrollment(c);
    assert(auth.enrolled() && auth.enrollment_code(now).empty());
    assert(!auth.prepare_enrollment(code, "another-long-password", now, c, error));
    return c;
}
}

int main() {
    {
        Diagnostics log;
        Config secrets;
        secrets.wifi_password = "synthetic-wifi-secret";
        secrets.ma_token = "synthetic-ma-secret";
        secrets.ma_ca = "synthetic-ca-secret";
        log.configure(secrets);
        const auto text = secrets.wifi_password + "\n" + secrets.ma_token + " " + secrets.ma_ca;
        log.record("Music Assistant", text, true, 1000);
        log.record("Music Assistant", text, true, 2000);
        auto entries = log.entries();
        assert(entries.size() == 1 && entries[0].count == 2);
        assert(entries[0].time_ms == 1000 && entries[0].last_ms == 2000);
        assert(entries[0].message == "[redacted] [redacted] [redacted]");
        log.record("Music Assistant", "Connected again", false, 3000);
        assert(log.entries().size() == 2 && !log.entries().back().error);
        secrets.ma_token = "replacement-synthetic-token";
        log.configure(secrets);
        log.record("Music Assistant", secrets.ma_token);
        assert(log.entries().back().message == "[redacted]");
        assert(log.entries().front().message.find("synthetic-ma-secret") == std::string::npos);
        log.record("Artwork", std::string(399, 'a') + "\xc3\xa9");
        assert(log.entries().back().message.size() == 399);
        assert(valid_text(log.entries().back().message, 400));
        for (size_t i = 0; i < Diagnostics::capacity + 4; ++i)
            log.record("Display", "Error " + std::to_string(i), true, 4000 + i);
        entries = log.entries();
        assert(entries.size() == Diagnostics::capacity && entries.front().message == "Error 4");
    }
    std::string error, sid, csrf;
    Config config;
    assert(validate_config(config, error));
    config.ma_url = "https://music.local:8095";
    config.wifi_ssid = "A neutral network";
    config.wifi_password = "example-test-password";
    config.release_repo = "example/sonokids";
    config.tiles.push_back({"one", "<script>not executable</script>", "library://track/1", "track", ""});
    assert(validate_config(config, error));
    for (const auto& url : {"ftp://music.local", "https://user:pass@music.local", "https://music.local/../a",
         "https://music.local?token=hidden", "https://music.local#fragment", "https://music.local:0",
         "https://music.local:65536", "https://music.local\\evil", "https://music.local:",
         "https://", "https://music.local%2fother", "https://music.local:abc", "https://bad host"}) {
        config.ma_url = url;
        assert(!validate_config(config, error));
    }
    config.ma_url = "https://[fd00::1]:8095";
    assert(validate_config(config, error));
    for (const auto& url : {"http://music.local:8095", "ws://music.local", "wss://music.local/proxy/ma",
                            "https://music.local/proxy/"}) {
        config.ma_url = url;
        assert(validate_config(config, error));
    }
    config.tiles.push_back(config.tiles[0]);
    assert(!validate_config(config, error));
    config.tiles.pop_back();
    config.wifi_password.assign(64, 'x');
    assert(!validate_config(config, error));
    config.wifi_password.assign(64, 'a');
    assert(validate_config(config, error));
    config.release_repo = "../sonokids";
    assert(!validate_config(config, error));
    assert(valid_text("L’été 🎵", 64));
    assert(!valid_text(std::string("\xc0\x80", 2), 64));
    assert(!valid_text(std::string("\xed\xa0\x80", 3), 64));
    assert(!valid_text(std::string("ok\0hidden", 9), 64));
    assert(valid_host("192.168.4.1", "192.168.4.1"));
    std::array<uint8_t, 16> mapped{};
    mapped[10] = mapped[11] = 0xff;
    mapped[12] = 192; mapped[13] = 168; mapped[14] = 4; mapped[15] = 1;
    assert(mapped_ipv4_host(mapped) == "192.168.4.1");
    assert(valid_host("192.168.4.1", mapped_ipv4_host(mapped)));
    assert(valid_host("192.168.4.1:80", mapped_ipv4_host(mapped)));
    assert(!valid_host("attacker.example", mapped_ipv4_host(mapped)));
    mapped[0] = 0x20;
    assert(mapped_ipv4_host(mapped).empty());
    mapped.fill(0);
    assert(mapped_ipv4_host(mapped).empty());
    assert(valid_host("192.168.4.1:80", "192.168.4.1"));
    assert(!valid_host("192.168.4.1:443", "192.168.4.1"));
    assert(valid_host("sonokids.local", "192.168.4.1"));
    assert(!valid_host("attacker.example", "192.168.4.1"));
    assert(!valid_host("192.168.4.1.attacker.example", "192.168.4.1"));
    assert(valid_origin("192.168.4.1", "http://192.168.4.1"));
    assert(valid_origin("192.168.4.1:80", "http://192.168.4.1"));
    assert(valid_origin("192.168.4.1", "http://192.168.4.1:80"));
    assert(valid_origin("sonokids.local:80", "http://sonokids.local"));
    assert(!valid_origin("192.168.4.1", "http://192.168.4.1:8080"));
    for (const auto& origin : {"https://192.168.4.1", "null", "http://192.168.4.1/",
         "http://192.168.4.1.attacker.example", "http://192.168.4.1@attacker.example"})
        assert(!valid_origin("192.168.4.1", origin));

    Auth auth(random_bytes, derive);
    assert(!auth.login("a-long-parent-password", 1, sid, csrf, error));
    const auto credential = enroll(auth);
    assert(auth.login("a-long-parent-password", 101, sid, csrf, error));
    assert(sid.size() == 64 && csrf.size() == 64 && sid != csrf);
    assert(auth.authenticate(sid, 102));
    assert(!auth.mutate(sid, "", 103));
    auto tampered = csrf;
    tampered[3] = tampered[3] == '0' ? '1' : '0';
    assert(!auth.mutate(sid, tampered, 104));
    assert(auth.mutate(sid, csrf, 105));
    auth.logout(sid);
    assert(!auth.authenticate(sid, 106));
    assert(auth.login("a-long-parent-password", 200, sid, csrf, error));
    assert(!auth.authenticate(sid, 200 + 10 * 60 * 1000)); // Idle bound.
    assert(auth.login("a-long-parent-password", 1000000, sid, csrf, error));
    for (unsigned minute = 1; minute < 30; ++minute)
        assert(auth.authenticate(sid, 1000000 + minute * 60 * 1000));
    assert(!auth.authenticate(sid, 1000000 + 30 * 60 * 1000)); // Absolute bound.
    for (unsigned i = 0; i < 5; ++i)
        assert(!auth.login("wrong-password", 3000000 + i, sid, csrf, error));
    assert(auth.limited(3000005));
    assert(!auth.login("a-long-parent-password", 3000005, sid, csrf, error));
    assert(auth.login("a-long-parent-password", 3300005, sid, csrf, error));
    auto old_sid = sid;
    assert(auth.open_enrollment(3300010)); // Physical recovery, old account still works.
    assert(auth.authenticate(old_sid, 3300011));
    Credential replacement;
    assert(auth.prepare_enrollment(auth.enrollment_code(3300012), "replacement-long-password",
                                   3300012, replacement, error));
    auth.commit_enrollment(replacement);
    assert(!auth.authenticate(old_sid, 3300013));
    assert(!auth.login("a-long-parent-password", 3300014, sid, csrf, error));
    assert(auth.login("replacement-long-password", 3300015, sid, csrf, error));
    auth.restore(credential); // A reboot restores only persisted credentials.
    assert(!auth.authenticate(sid, 3300016));
    assert(auth.login("a-long-parent-password", 3300017, sid, csrf, error));
    assert(auth.open_enrollment(4000000));
    assert(auth.enrollment_code(4600000).empty());
    entropy_fails = true;
    assert(!auth.open_enrollment(5000000));
    assert(!auth.login("a-long-parent-password", 5000000, sid, csrf, error));
    entropy_fails = false;
    Auth defaults(random_bytes, derive);
    Credential initial, changed;
    assert(defaults.prepare_initial_password(initial, error));
    assert(!defaults.enrolled());
    defaults.commit_enrollment(initial);
    assert(defaults.login("0000", 1, sid, csrf, error));
    const auto initial_sid = sid;
    assert(!defaults.prepare_initial_password(changed, error));
    assert(!defaults.prepare_password_change("incorrect", "private-parent-password", 2, changed, error));
    assert(!defaults.prepare_password_change("0000", "1234", 3, changed, error));
    assert(defaults.prepare_password_change("0000", "private-parent-password", 4, changed, error));
    assert(defaults.authenticate(initial_sid, 5)); // A failed storage write must leave access intact.
    defaults.commit_enrollment(changed);
    assert(!defaults.authenticate(initial_sid, 6));
    assert(!defaults.login("0000", 7, sid, csrf, error));
    assert(defaults.login("private-parent-password", 8, sid, csrf, error));
    defaults.restore(changed); // Restart never restores the shared default over a saved password.
    assert(!defaults.prepare_initial_password(initial, error));
    assert(defaults.login("private-parent-password", 9, sid, csrf, error));
    for (unsigned i = 0; i < 5; ++i)
        assert(!defaults.prepare_password_change("wrong", "another-private-password", 10 + i, initial, error));
    assert(defaults.limited(15));
    assert(!defaults.prepare_password_change("private-parent-password", "another-private-password", 15, initial, error));
    Auth limited_setup(random_bytes, derive);
    assert(limited_setup.open_enrollment(100));
    for (unsigned i = 0; i < 5; ++i)
        assert(!limited_setup.prepare_enrollment(std::string(32, 'f'), "a-long-parent-password", 100 + i, replacement, error));
    assert(limited_setup.limited(106));
    std::cout << "parent core: configuration, origin, enrollment, recovery, rate-limit and session tests passed\n";
}
