#include "core/ProxyUri.h"

#include "core/Errors.h"
#include "core/Text.h"

std::string Params::q(std::initializer_list<const char*> keys) const {
    for (const char* key : keys) {
        auto it = map.find(text::lower(key));
        if (it == map.end()) continue;
        std::string value = text::trim(it->second);
        // пустое значение считаем что его и нет
        if (!value.empty()) return value;
    }
    return std::string();
}

std::string Params::qOr(std::initializer_list<const char*> keys, const char* fallback) const {
    std::string value = q(keys);
    return value.empty() ? std::string(fallback) : value;
}

bool Params::flag(std::initializer_list<const char*> keys) const {
    std::string value = text::lower(q(keys));
    return value == "1" || value == "true" || value == "yes";
}

ProxyUri ProxyUri::parse(const std::string& link) {
    ProxyUri u;

    // все что после решетки это название сервера, оно может быть любым
    std::string body = link;
    size_t hash = link.find('#');
    if (hash != std::string::npos) {
        u.name = text::trim(text::urlDecode(link.substr(hash + 1)));
        body = link.substr(0, hash);
    }

    size_t schemeEnd = body.find("://");
    if (schemeEnd == std::string::npos || schemeEnd == 0) throw LinkError("Некорректная ссылка");
    u.scheme = text::lower(body.substr(0, schemeEnd));
    std::string rest = body.substr(schemeEnd + 3);

    std::string query;
    size_t questionMark = rest.find('?');
    if (questionMark != std::string::npos) {
        query = rest.substr(questionMark + 1);
        rest = rest.substr(0, questionMark);
    }

    // ищем последнюю собаку, в пароле она тоже может встретиться
    size_t at = rest.rfind('@');
    if (at != std::string::npos) {
        u.userInfo = rest.substr(0, at);
        rest = rest.substr(at + 1);
    }
    splitHostPort(text::before(rest, "/", rest), u.host, u.port);

    for (const std::string& item : text::split(query, '&')) {
        std::string key = text::trim(text::before(item, "=", item));
        if (key.empty()) continue;
        u.map[text::lower(key)] = text::urlDecode(text::after(item, "=", ""));
    }
    return u;
}

void ProxyUri::splitHostPort(const std::string& s, std::string& host, int& port) {
    if (!s.empty() && s[0] == '[') {
        size_t end = s.find(']');
        if (end == std::string::npos) {
            host = s;
            port = -1;
            return;
        }
        host = s.substr(1, end - 1);
        std::string tail = s.substr(end + 1);
        if (!tail.empty() && tail[0] == ':') tail = tail.substr(1);
        port = text::toInt(tail, -1);
        return;
    }

    size_t colons = 0;
    for (char c : s) {
        if (c == ':') colons++;
    }
    if (colons != 1) {
        host = s;
        port = -1;
        return;
    }
    host = text::before(s, ":", s);
    port = text::toInt(text::after(s, ":", ""), -1);
}
