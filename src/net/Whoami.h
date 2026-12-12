#pragma once

#include <atomic>
#include <string>

// «А точно ли работает?» — самый частый вопрос к VPN. Отвечаем честно: спрашиваем
// у внешнего сервиса, с какого адреса и из какой страны нас видно.
// Запрос уходит только по нажатию человека: сами в интернет с его адресом не ходим.
namespace whoami {

struct Where {
    bool ok = false;
    std::string ip;
    std::string country;
    std::string error;
};

Where check(const std::atomic<bool>* cancel = nullptr);

// разбор ответа вынесен отдельно, чтобы проверять его без сети
bool parse(const std::string& body, Where& out);

} // namespace whoami
