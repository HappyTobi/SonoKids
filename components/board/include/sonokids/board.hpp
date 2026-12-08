#pragma once
#include "esp_err.h"
#include <string>

namespace sonokids::board {
esp_err_t init();
bool healthy();
bool recovery_touch();
void tick();
void set_rotation(unsigned degrees);
void set_awake_brightness(unsigned percent);
std::string diagnostics();
void flash_mode(bool active);
}
