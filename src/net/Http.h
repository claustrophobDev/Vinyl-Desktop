#pragma once

#include <atomic>
#include <map>
#include <string>

// снаружи обычный GET, зовем его только из рабочего потока
namespace http {

struct Response {
    bool ok = false;
    int status = 0;
    std::string body;
    std::string error;
    // заголовки которые просили, ключи в нижнем регистре
    std::map<std::string, std::string> headers;
};

enum class RequestProfile {
    General,
    Subscription
};

inline constexpr int kMaxRedirects = 10;

struct Redirect {
    bool allowed = false;
    std::string url;
    RequestProfile profile = RequestProfile::General;
    std::string error;
};

// Чистая политика перехода, без сети: относительный Location разрешается от
// текущего URL. После смены origin профиль остаётся General до конца цепочки.
Redirect resolveRedirect(const std::string& currentUrl, const std::string& location, RequestProfile profile);

// timeoutMs ограничивает весь запрос, включая загрузку тела и редиректы.
// Данные устройства нужны только панели подписки: обычные запросы, включая
// обновления и проверку внешнего адреса, не должны раскрывать HWID и имя компьютера.
// Переход с HTTPS на HTTP запрещён независимо от профиля.
Response get(const std::string& url, const std::atomic<bool>* cancel = nullptr, int timeoutMs = 20000,
             RequestProfile profile = RequestProfile::General);

} // namespace http
