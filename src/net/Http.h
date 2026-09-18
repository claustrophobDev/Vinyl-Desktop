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

// timeoutMs ограничивает весь запрос, включая загрузку тела и редиректы.
Response get(const std::string& url, const std::atomic<bool>* cancel = nullptr, int timeoutMs = 20000);

} // namespace http
