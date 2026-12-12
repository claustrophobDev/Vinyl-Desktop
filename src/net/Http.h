#pragma once

#include <atomic>
#include <functional>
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
    Subscription,
    SubscriptionDesktop,
    SubscriptionLegacy,
    // DoH в JSON: Cloudflare без Accept: application/dns-json не отвечает
    Doh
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
// bearer — секрет локального api ядра. Уходит только на loopback: адрес с перенаправлением
// наружу его не получит.
Response get(const std::string& url, const std::atomic<bool>* cancel = nullptr, int timeoutMs = 20000,
             RequestProfile profile = RequestProfile::General, const std::string& bearer = std::string());

// PUT с JSON-телом: команда локальному api ядра (назначить участника группы). Секрет,
// как и у get, уходит только на loopback. Перенаправления не выполняются.
Response putJson(const std::string& url, const std::string& body, const std::atomic<bool>* cancel = nullptr,
                 int timeoutMs = 5000, const std::string& bearer = std::string());

// Значение для параметра запроса: всё, кроме букв, цифр и -._~, в %XX.
std::string encodeQuery(const std::string& value);

// Большой файл сразу на диск, с теми же правилами перенаправлений, что и get.
// progress(done, total): total 0, если сервер не назвал размер. maxBytes — потолок,
// после которого загрузка обрывается: обновление в сотни мегабайт — признак подмены.
Response download(const std::string& url, const std::wstring& path, const std::atomic<bool>* cancel,
                  int timeoutMs, unsigned long long maxBytes,
                  const std::function<void(unsigned long long, unsigned long long)>& progress = nullptr);

} // namespace http
