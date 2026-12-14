#include "core.hpp"
#include <algorithm>
#include <cctype>
#include <set>

namespace sonokids::parent_detail {

bool valid_text(const std::string& s, size_t max, bool empty) {
    if (s.size() > max || (!empty && s.empty())) return false;
    for (size_t i = 0; i < s.size(); ++i) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c < 0x20 || c == 0x7f) return false;
        if (c < 0x80) continue;
        unsigned extra;
        uint32_t code;
        if (c >= 0xc2 && c <= 0xdf) { extra = 1; code = c & 0x1f; }
        else if (c >= 0xe0 && c <= 0xef) { extra = 2; code = c & 0x0f; }
        else if (c >= 0xf0 && c <= 0xf4) { extra = 3; code = c & 7; }
        else return false;
        if (i + extra >= s.size()) return false;
        for (unsigned n = 0; n < extra; ++n) {
            const auto part = static_cast<unsigned char>(s[++i]);
            if ((part & 0xc0) != 0x80) return false;
            code = (code << 6) | (part & 0x3f);
        }
        if ((extra == 1 && code < 0x80) || (extra == 2 && code < 0x800) ||
            (extra == 3 && code < 0x10000) || code > 0x10ffff ||
            (code >= 0xd800 && code <= 0xdfff)) return false;
    }
    return true;
}

bool constant_equal(const std::string& a, const std::string& b) {
    // Length is public for fixed-size cookies, CSRF, codes and hashes.
    if (a.size() != b.size()) return false;
    volatile unsigned diff = 0;
    for (size_t i = 0; i < a.size(); ++i)
        diff = diff | (static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]));
    return diff == 0;
}

bool constant_equal(const Digest& a, const Digest& b) {
    volatile unsigned diff = 0;
    for (size_t i = 0; i < a.size(); ++i) diff = diff | (a[i] ^ b[i]);
    return diff == 0;
}

std::string hex(const uint8_t* bytes, size_t n) {
    const char* digits = "0123456789abcdef";
    std::string out(n * 2, '0');
    for (size_t i = 0; i < n; ++i) {
        out[i * 2] = digits[bytes[i] >> 4];
        out[i * 2 + 1] = digits[bytes[i] & 15];
    }
    return out;
}

bool valid_password(const std::string& s) {
    return valid_text(s, 128, false) && s.size() >= 12;
}

bool valid_library_type(const std::string& s) {
    return s == "track" || s == "album" || s == "playlist";
}

bool valid_backend_id(const std::string& s) {
    return !s.empty() && s.size() <= 32 &&
           std::all_of(s.begin(), s.end(), [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_'; });
}

bool valid_speaker_host(const std::string& s) {
    if (s.empty()) return true;
    if (s.size() > 253 || s.front() == '-' || s.front() == '.' || s.back() == '-' || s.find("..") != std::string::npos)
        return false;
    return std::all_of(s.begin(), s.end(), [](char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '-';
    });
}

void switch_backend(Config& config, const std::string& backend) {
    if (backend == config.backend) return;
    Profile current{std::move(config.output_id), std::move(config.tiles)};
    if (!current.output_id.empty() || !current.tiles.empty()) config.profiles[config.backend] = std::move(current);
    else config.profiles.erase(config.backend);
    const auto target = config.profiles.find(backend);
    config.output_id.clear();
    config.tiles.clear();
    if (target != config.profiles.end()) {
        config.output_id = std::move(target->second.output_id);
        config.tiles = std::move(target->second.tiles);
        config.profiles.erase(target);
    }
    config.backend = backend;
}

bool valid_origin(const std::string& host, const std::string& origin) {
    auto authority = [](const std::string& value) {
        return value.size() > 3 && value.compare(value.size() - 3, 3, ":80") == 0 ?
            value.substr(0, value.size() - 3) : value;
    };
    return origin.rfind("http://", 0) == 0 &&
           authority(origin.substr(7)) == authority(host);
}

bool valid_host(const std::string& host, const std::string& socket_address) {
    if (!valid_text(host, 80, false)) return false;
    return host == "sonokids.local" || host == "sonokids.local:80" ||
           (!socket_address.empty() && (host == socket_address || host == socket_address + ":80"));
}

std::string mapped_ipv4_host(const std::array<uint8_t, 16>& address) {
    if (!std::all_of(address.begin(), address.begin() + 10, [](uint8_t byte) { return byte == 0; }) ||
        address[10] != 0xff || address[11] != 0xff) return {};
    return std::to_string(address[12]) + "." + std::to_string(address[13]) + "." +
           std::to_string(address[14]) + "." + std::to_string(address[15]);
}

static bool server_url(const std::string& url) {
    if (!valid_text(url, 512, false)) return false;
    size_t start;
    if (url.compare(0, 8, "https://") == 0) start = 8;
    else if (url.compare(0, 7, "http://") == 0) start = 7;
    else if (url.compare(0, 6, "wss://") == 0) start = 6;
    else if (url.compare(0, 5, "ws://") == 0) start = 5;
    else return false;
    if (url.find_first_of("?#@\\%") != std::string::npos) return false;
    const auto path_start = url.find('/', start);
    const std::string authority = url.substr(start, path_start == std::string::npos ? std::string::npos : path_start - start);
    if (authority.empty()) return false;
    if (path_start != std::string::npos) {
        const auto path = url.substr(path_start);
        for (unsigned char ch : path)
            if (!std::isalnum(ch) && ch != '/' && ch != '-' && ch != '_' && ch != '.' && ch != '~') return false;
        size_t pos = 1;
        while (pos < path.size()) {
            auto end = path.find('/', pos);
            if (end == std::string::npos) end = path.size();
            const auto part = path.substr(pos, end - pos);
            if (part.empty() || part == "." || part == "..") return false;
            pos = end + 1;
        }
    }
    std::string host = authority;
    std::string port;
    if (host.front() == '[') {
        const auto end = host.find(']');
        if (end == std::string::npos || end < 3) return false;
        if (end + 1 < host.size()) {
            if (host[end + 1] != ':') return false;
            port = host.substr(end + 2);
            if (port.empty()) return false;
        }
        host = host.substr(1, end - 1);
        for (unsigned char c : host)
            if (!std::isxdigit(c) && c != ':' && c != '.') return false;
        if (host.find(':') == std::string::npos) return false;
    } else {
        auto colon = host.find(':');
        if (colon != std::string::npos) {
            port = host.substr(colon + 1);
            host.resize(colon);
            if (port.empty()) return false;
        }
        if (host.empty() || host.front() == '.' || host.back() == '.' ||
            host.front() == '-' || host.back() == '-' || host.find("..") != std::string::npos)
            return false;
        for (unsigned char c : host)
            if (!std::isalnum(c) && c != '-' && c != '.') return false;
    }
    if (!port.empty()) {
        if (port.size() > 5) return false;
        unsigned value = 0;
        for (unsigned char c : port) {
            if (!std::isdigit(c)) return false;
            value = value * 10 + c - '0';
        }
        if (value == 0 || value > 65535) return false;
    }
    return true;
}

void Auth::restore(const Credential& c) {
    credential_ = c;
    enrolled_ = true;
    code_.clear();
    sessions_ = {};
}

bool Auth::prepare_credential(const std::string& password, Credential& result, std::string& error) {
    result = {};
    if (!random_(result.salt.data(), result.salt.size()) ||
        !derive_(password, result.salt, result.rounds, result.hash)) {
        error = "Password derivation failed";
        return false;
    }
    error.clear();
    return true;
}

bool Auth::prepare_initial_password(Credential& result, std::string& error) {
    if (enrolled_) { error = "Parent password is already configured"; return false; }
    return prepare_credential(initial_password, result, error);
}

bool Auth::prepare_password_change(const std::string& current, const std::string& replacement,
                                  uint64_t now, Credential& result, std::string& error) {
    if (limited(now)) { error = "Too many attempts; wait five minutes"; return false; }
    Digest check{};
    if (!enrolled_ || current.size() > 128 ||
        !derive_(current, credential_.salt, credential_.rounds, check) ||
        !constant_equal(check, credential_.hash)) {
        failed(now);
        error = "Current password is incorrect";
        return false;
    }
    if (!valid_password(replacement)) {
        error = "New password must be 12–128 bytes without control characters";
        return false;
    }
    return prepare_credential(replacement, result, error);
}

bool Auth::open_enrollment(uint64_t now) {
    std::array<uint8_t, 16> random{};
    if (!random_(random.data(), random.size())) return false;
    code_ = hex(random.data(), random.size());
    code_until_ = now + 10 * 60 * 1000;
    failures_ = 0;
    blocked_until_ = 0;
    return true;
}

std::string Auth::enrollment_code(uint64_t now) const {
    return now < code_until_ ? code_ : "";
}

void Auth::failed(uint64_t now) {
    if (++failures_ >= 5) {
        blocked_until_ = now + 5 * 60 * 1000;
        failures_ = 0;
    }
}

bool Auth::prepare_enrollment(const std::string& code, const std::string& password,
                             uint64_t now, Credential& result, std::string& error) {
    if (limited(now)) { error = "Too many attempts; wait five minutes"; return false; }
    if (code_.empty() || now >= code_until_ || !constant_equal(code_, code)) {
        failed(now);
        error = "Invalid or expired local setup code";
        return false;
    }
    if (!valid_password(password)) { error = "Password must be 12–128 bytes without control characters"; return false; }
    return prepare_credential(password, result, error);
}

void Auth::commit_enrollment(const Credential& c) {
    restore(c);
    code_until_ = 0;
    failures_ = 0;
    blocked_until_ = 0;
}

bool Auth::login(const std::string& password, uint64_t now, std::string& cookie,
                 std::string& csrf, std::string& error) {
    if (limited(now)) { error = "Too many attempts; wait five minutes"; return false; }
    Digest check{};
    if (!enrolled_ || password.size() > 128 ||
        !derive_(password, credential_.salt, credential_.rounds, check) ||
        !constant_equal(check, credential_.hash)) {
        failed(now);
        error = "Invalid credentials";
        return false;
    }
    std::array<uint8_t, 64> random{};
    if (!random_(random.data(), random.size())) { error = "Random generation failed"; return false; }
    auto* target = &sessions_[0];
    for (auto& s : sessions_)
        if (s.id.empty() || s.created < target->created) { target = &s; if (s.id.empty()) break; }
    target->id = hex(random.data(), 32);
    target->csrf = hex(random.data() + 32, 32);
    target->created = target->touched = now;
    cookie = target->id;
    csrf = target->csrf;
    failures_ = 0;
    error.clear();
    return true;
}

bool Auth::authenticate(const std::string& cookie, uint64_t now, std::string* csrf) {
    if (cookie.size() != 64) return false;
    for (auto& s : sessions_) {
        if (!s.id.empty() && constant_equal(s.id, cookie)) {
            if (now < s.created || now - s.created >= 30 * 60 * 1000 ||
                now - s.touched >= 10 * 60 * 1000) { s = {}; return false; }
            s.touched = now;
            if (csrf) *csrf = s.csrf;
            return true;
        }
    }
    return false;
}

bool Auth::mutate(const std::string& cookie, const std::string& csrf, uint64_t now) {
    std::string expected;
    return authenticate(cookie, now, &expected) && constant_equal(expected, csrf);
}

void Auth::logout(const std::string& cookie) {
    for (auto& s : sessions_) if (constant_equal(s.id, cookie)) s = {};
}

} // namespace sonokids::parent_detail

namespace sonokids {

bool validate_config(const Config& c, std::string& error) {
    using namespace parent_detail;
    auto fail = [&](const char* text) { error = text; return false; };
    if (c.version != config_version) return fail("Unsupported configuration version");
    if (c.display_rotation > 270 || c.display_rotation % 90 != 0)
        return fail("Display rotation must be 0, 90, 180 or 270 degrees");
    if (c.max_volume > 100) return fail("Maximum child speaker volume must be between 0 and 100");
    if (c.display_brightness < 5 || c.display_brightness > 100)
        return fail("Display brightness must be between 5 and 100");
    if (!valid_text(c.wifi_ssid, 32) || c.wifi_password.size() > 64 ||
        (!c.wifi_password.empty() && c.wifi_password.size() < 8))
        return fail("Wi-Fi SSID or password length is invalid");
    if (c.wifi_password.find('\0') != std::string::npos)
        return fail("Wi-Fi password contains NUL");
    if (c.wifi_password.size() == 64 &&
        !std::all_of(c.wifi_password.begin(), c.wifi_password.end(),
                     [](unsigned char ch) { return std::isxdigit(ch); }))
        return fail("A 64-byte Wi-Fi password must be a hexadecimal PSK");
    if (!c.ma_url.empty() && !server_url(c.ma_url))
        return fail("Music Assistant URL needs http/https/ws/wss and a safe host/prefix, without credentials or query");
    if (!valid_text(c.ma_token, 4096) || c.ma_ca.size() > 8192 ||
        c.ma_ca.find('\0') != std::string::npos)
        return fail("Music Assistant token or CA is invalid or too large");
    if (!c.ma_ca.empty() && (c.ma_ca.find("-----BEGIN CERTIFICATE-----") != 0 ||
        c.ma_ca.find("-----END CERTIFICATE-----") == std::string::npos))
        return fail("Custom CA must be a PEM certificate");
    if (!valid_backend_id(c.backend)) return fail("Music backend is invalid");
    if (!valid_speaker_host(c.sonos_host)) return fail("Sonos speaker address must be an IP address or host name");
    if (!valid_text(c.output_id, 256)) return fail("Output ID is invalid");
    if (c.profiles.size() > 8) return fail("Too many backend profiles");
    for (const auto& profile : c.profiles)
        if (!valid_backend_id(profile.first) || profile.first == c.backend ||
            !valid_text(profile.second.output_id, 256))
            return fail("Backend profile is invalid");
    if (!c.release_repo.empty()) {
        const auto slash = c.release_repo.find('/');
        if (c.release_repo.size() > 200 || slash == std::string::npos || slash == 0 ||
            slash + 1 == c.release_repo.size() || c.release_repo.find('/', slash + 1) != std::string::npos)
            return fail("Release repository must be owner/repository");
        for (unsigned char ch : c.release_repo)
            if (!std::isalnum(ch) && ch != '/' && ch != '-' && ch != '_' && ch != '.')
                return fail("Release repository contains invalid characters");
        if (c.release_repo.find("..") != std::string::npos)
            return fail("Release repository contains invalid components");
    }
    auto valid_tiles = [](const std::vector<Tile>& tiles) {
        if (tiles.size() > max_tiles) return false;
        std::set<std::string> ids;
        for (const auto& t : tiles) {
            if (!valid_text(t.id, 128, false) || !valid_text(t.title, 256, false) ||
                !valid_text(t.custom_title, 128) ||
                !valid_text(t.uri, 2048, false) || !valid_library_type(t.media_type) ||
                !valid_text(t.image, 2048) || !ids.insert(t.id).second)
                return false;
        }
        return true;
    };
    if (c.tiles.size() > max_tiles) return fail("Too many curated tiles (maximum 48)");
    if (!valid_tiles(c.tiles)) return fail("Curated tile is invalid or has a duplicate ID");
    for (const auto& profile : c.profiles)
        if (!valid_tiles(profile.second.tiles)) return fail("Backend profile tile is invalid");
    error.clear();
    return true;
}

} // namespace sonokids
