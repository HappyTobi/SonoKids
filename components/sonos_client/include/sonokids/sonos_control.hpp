#pragma once

#include "sonokids/sonos_content.hpp"
#include "sonokids/sonos_events.hpp"
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace sonokids::sonos {

// ---- Household topology and selectable outputs ---------------------------

struct Member {
    std::string uuid;
    std::string name;
    std::string host; // speaker address from its device-description Location
    bool visible = true; // false for bonded surrounds/subs and other hidden members
};

struct Group {
    std::string id;
    std::string coordinator; // member UUID
    std::vector<Member> members;
};

struct Topology {
    std::vector<Group> groups;
};

enum class OutputKind { room, group };

// One selectable output: a standalone room, or an existing group. Identities
// are derived from member UUIDs, never from names, IPs or transient group IDs.
struct Output {
    std::string id; // "room:<uuid>" or "group:<sorted visible member uuids>"
    std::string name;
    OutputKind kind = OutputKind::room;
    std::string coordinator;
    std::string host; // current coordinator address
    std::vector<std::string> members; // visible member names
};

bool parse_topology(const std::string& zone_group_state, Topology&, std::string& error);
std::vector<Output> list_outputs(const Topology&);
// Accepts only http://<host>:1400/... device-description locations.
bool location_host(const std::string& location, std::string& host);

// ---- Transport -----------------------------------------------------------

struct SoapRequest {
    std::string host;
    std::string path;
    std::string service;
    std::string action;
    std::string body;
    bool mutation = false;
    size_t response_limit = 16 * 1024;
};

struct HttpReply {
    enum class Kind {
        not_sent,    // nothing reached the speaker; safe to report as not executed
        no_response, // request may have been delivered; outcome unknown
        response,
    } kind = Kind::not_sent;
    int status = 0;
    std::string body;
    std::string error;
};

// Implementations must send each request at most once and never retry.
class SoapTransport {
public:
    virtual ~SoapTransport() = default;
    virtual HttpReply post(const SoapRequest&) = 0;
};

// ---- Playback control ----------------------------------------------------

struct PlayItem {
    std::string uri;      // speaker playback URI resolved from current metadata
    std::string metadata; // matching DIDL-Lite metadata (may be empty for local files)
};

struct PlaybackState {
    std::string output_id;
    bool connected = false;
    bool playing = false;
    bool paused = false;
    bool stopped = false;
    bool queue_source = false; // current source is this coordinator's queue
    int volume = -1;
    bool can_volume = false;
    bool mutation_pending = false;
    bool uncertain = false; // last write may have partly applied; reconcile before trusting idle
    bool known_idle = false;
    std::string error;
    std::string host;        // coordinator address used for the last state read
    std::string coordinator; // coordinator UUID
    bool group = false;
};

class Controller {
public:
    using Clock = std::function<int64_t()>; // monotonic milliseconds

    static constexpr int64_t fresh_ms = 15000;

    Controller(SoapTransport&, Clock);

    // Seed speaker address used for topology reads; clears cached state.
    bool configure(const std::string& seed_host, std::string& error);

    bool outputs(std::vector<Output>&, std::string& error);
    bool refresh(const std::string& output_id, std::string& error);

    // Replaces the output's queue with item, in normal order, and starts playback.
    // Not atomic: stops at the first failed or uncertain step and never replays.
    bool play(const std::string& output_id, const PlayItem&, std::string& error);
    bool pause(const std::string& output_id, std::string& error);
    bool resume(const std::string& output_id, std::string& error);
    bool volume(const std::string& output_id, unsigned level, std::string& error);

    PlaybackState state() const;

    // Read-only household and content-directory access (any household member answers).
    bool household(std::string& id, std::string& error);
    struct BrowseResult {
        std::vector<DidlEntry> entries;
        unsigned total = 0;
    };
    static constexpr size_t browse_limit = 192 * 1024;
    bool browse(const MediaReference&, bool metadata, unsigned offset, unsigned limit,
                BrowseResult&, std::string& error);
    // Seed plus speakers learned from the last topology read.
    std::vector<std::string> hosts() const;
    // Adds verified same-household speakers (e.g. after the seed changed address).
    // Kept in memory only; the saved speaker address is never rewritten.
    void learn_hosts(const std::vector<std::string>& hosts);
    // Applies a validated GENA event for the polled output. Events update state
    // immediately but never extend the poll freshness that known_idle requires.
    bool apply_event(const std::string& output_id, const EventUpdate&);
    void invalidate_idle(const std::string& output_id);

private:
    enum class Step { ok, rejected, uncertain };
    struct Target {
        Output output;
    };

    Step call(const std::string& host, const char* path, const char* service, const char* action,
              const std::vector<std::pair<std::string, std::string>>& arguments, bool mutation,
              std::map<std::string, std::string>& values, std::string& error, size_t limit = 16 * 1024);
    bool read_topology(Topology&, std::string& error);
    bool resolve(const std::string& output_id, Target&, std::string& error);
    bool read_state(const Target&, std::string& error);
    template <class F> bool mutate(const std::string& output_id, std::string& error, F operation);
    void mark(bool uncertain, const std::string& error);

    SoapTransport& transport_;
    Clock clock_;
    std::mutex operation_mutex_;
    mutable std::mutex state_mutex_;
    std::string seed_;
    std::vector<std::string> known_hosts_;
    PlaybackState state_;
    int64_t refreshed_at_ = 0;
    uint64_t event_gap_ = 0, polled_event_gap_ = 0;
    bool have_state_ = false;
    std::string transport_state_;
};

} // namespace sonokids::sonos
