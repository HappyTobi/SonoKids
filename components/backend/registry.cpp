#include "adapters.hpp"

namespace sonokids {

const std::vector<BackendInfo>& backend_registry() {
    // Order is the parent dropdown order; the first entry is the default.
    static const std::vector<BackendInfo> registry{
        backend_detail::music_assistant_info(),
        backend_detail::sonos_info(),
    };
    return registry;
}

const BackendInfo* find_backend(const std::string& id) {
    for (const auto& info : backend_registry())
        if (info.option.id == id) return &info;
    return nullptr;
}

} // namespace sonokids
