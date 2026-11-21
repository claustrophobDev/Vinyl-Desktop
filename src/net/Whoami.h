#pragma once

#include <atomic>
#include <string>

namespace whoami {

struct Where {
    bool ok = false;
    std::string ip;
    std::string country;
    std::string error;
};

// Запрос внешнего IP-адреса по команде пользователя.
Where check(const std::atomic<bool>* cancel = nullptr);
bool parse(const std::string& body, Where& out);

} // namespace whoami
