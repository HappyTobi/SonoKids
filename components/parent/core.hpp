#pragma once

#include "sonokids/parent.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace sonokids::parent_detail {

constexpr size_t max_body = 49152;
constexpr uint32_t password_rounds = 120000;
constexpr const char* initial_password = "0000";
using Digest = std::array<uint8_t, 32>;
using Random = bool (*)(uint8_t*, size_t);
using Derive = bool (*)(const std::string&, const Digest&, uint32_t, Digest&);

bool constant_equal(const std::string&, const std::string&);
bool constant_equal(const Digest&, const Digest&);
std::string hex(const uint8_t*, size_t);
bool valid_password(const std::string&);
bool valid_origin(const std::string& host, const std::string& origin);
std::string mapped_ipv4_host(const std::array<uint8_t, 16>& address);
bool valid_host(const std::string& host, const std::string& socket_address);
bool valid_library_type(const std::string&);
bool valid_text(const std::string&, size_t maximum, bool empty = true);
bool valid_backend_id(const std::string&);
bool valid_speaker_host(const std::string&);
// Moves the active output/shelf into profiles and restores the target backend's profile.
void switch_backend(Config&, const std::string& backend);

struct Credential {
    uint32_t version = 1;
    uint32_t rounds = password_rounds;
    Digest salt{};
    Digest hash{};
};

// Monotonic milliseconds, supplied by the platform; no wall-clock dependency.
class Auth {
public:
    Auth(Random random, Derive derive) : random_(random), derive_(derive) {}
    void restore(const Credential& credential);
    bool prepare_initial_password(Credential&, std::string& error);
    bool prepare_password_change(const std::string& current, const std::string& replacement,
                                 uint64_t now, Credential&, std::string& error);
    bool open_enrollment(uint64_t now);
    std::string enrollment_code(uint64_t now) const;
    bool prepare_enrollment(const std::string& code, const std::string& password,
                            uint64_t now, Credential&, std::string& error);
    void commit_enrollment(const Credential&);
    bool login(const std::string& password, uint64_t now, std::string& cookie,
               std::string& csrf, std::string& error);
    bool authenticate(const std::string& cookie, uint64_t now, std::string* csrf = nullptr);
    bool mutate(const std::string& cookie, const std::string& csrf, uint64_t now);
    void logout(const std::string& cookie);
    bool enrolled() const { return enrolled_; }
    bool limited(uint64_t now) const { return now < blocked_until_; }

private:
    bool prepare_credential(const std::string&, Credential&, std::string& error);
    void failed(uint64_t now);
    struct Session {
        std::string id;
        std::string csrf;
        uint64_t created = 0;
        uint64_t touched = 0;
    };
    Random random_;
    Derive derive_;
    Credential credential_;
    bool enrolled_ = false;
    std::string code_;
    uint64_t code_until_ = 0;
    unsigned failures_ = 0;
    uint64_t blocked_until_ = 0;
    std::array<Session, 4> sessions_{};
};

} // namespace sonokids::parent_detail
