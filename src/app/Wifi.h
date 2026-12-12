#pragma once

#include <string>
#include <vector>

namespace wifi {
struct Network {
    std::string ssid;
    bool unavailable = false;
};

Network current();

class Arrival {
public:
    bool observe(const Network& network, const std::vector<std::string>& saved);
    void reset() { seen_.clear(); }

private:
    std::string seen_;
};
} // namespace wifi
