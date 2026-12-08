#pragma once
#include <algorithm>

namespace sonokids {
// Callers validate both percentages before dispatching a command.
constexpr unsigned speaker_volume(unsigned child, unsigned maximum) {
    return (child * maximum + 50) / 100;
}
constexpr unsigned child_volume_percent(unsigned actual, unsigned maximum) {
    return maximum == 0 ? 0 : std::min(100U, (actual * 100 + maximum / 2) / maximum);
}
}
