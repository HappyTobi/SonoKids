#pragma once
#include "sonokids/model.hpp"

namespace sonokids {
class Ui {
public:
    void start(App&, const std::string& setup_hint);
    void setup_hint(const std::string&, bool enrollment = false);
    void tick();
};
}
