#pragma once

#include "sonokids/model.hpp"
#include <memory>
#include <string>

namespace sonokids {

// Also used by App::configure before saving a candidate configuration.
bool validate_config(const Config&, std::string& error);

class Settings {
public:
    // Missing configuration returns false with error == "Not configured".
    // Never erases NVS on initialization errors.
    bool load(Config&, std::string& error);
    bool save(const Config&, std::string& error);
};

class ParentServer {
public:
    ParentServer();
    ~ParentServer();
    ParentServer(const ParentServer&) = delete;
    ParentServer& operator=(const ParentServer&) = delete;
    bool start(App&, std::string& error);
    void stop();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace sonokids
