#pragma once

#include <initializer_list>
#include <map>
#include <string>

// параметры из строки запроса, регистр ключа не важен
struct Params {
    std::map<std::string, std::string> map;

    // первое непустое значение по списку ключей, пусто если ничего не нашлось
    std::string q(std::initializer_list<const char*> keys) const;
    std::string q(const char* key) const { return q({key}); }
    std::string qOr(std::initializer_list<const char*> keys, const char* fallback) const;
    bool flag(std::initializer_list<const char*> keys) const;
};

// java-шный разбор ссылок падал на пробелах и эмодзи в названии сервера, поэтому свой
struct ProxyUri : Params {
    std::string scheme;
    std::string userInfo;
    std::string host;
    int port = -1;
    std::string name;

    static ProxyUri parse(const std::string& link);
    // ipv6 приходит в квадратных скобках: [::1]:443
    static void splitHostPort(const std::string& s, std::string& host, int& port);
};

// Адрес своего DoH: отдельный строгий разбор, чтобы пользовательский URL не
// превращался в неверный server/path или неявно незашифрованный DNS.
struct HttpsEndpoint {
    std::string host;
    int port = 443;
    std::string path = "/dns-query";
    std::string url;
    bool ipLiteral = false;
    static bool parse(const std::string& value, HttpsEndpoint& out);
};
