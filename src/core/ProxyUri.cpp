#include "core/ProxyUri.h"

#include "core/Errors.h"
#include "core/Text.h"

#include <algorithm>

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

bool HttpsEndpoint::parse(const std::string& value, HttpsEndpoint& out) {
    const std::string url = text::trim(value);
    if (url.size() > 2048 || text::lower(url.substr(0, 8)) != "https://") return false;
    // Query нельзя без потерь положить в поле path ядра. Профиль DoH можно указать
    // частью пути; логин, фрагмент, управляющие символы и неэкранированный Unicode запрещены.
    for (unsigned char c : url) if (c <= 32 || c >= 127 || c == '\\' || c == '#' || c == '?') return false;
    const size_t slash = url.find('/', 8);
    const std::string authority = url.substr(8, slash == std::string::npos ? slash : slash - 8);
    if (authority.empty() || authority.find('@') != std::string::npos) return false;
    HttpsEndpoint parsed;
    std::string port;
    bool ipv6 = authority.front() == '[';
    if (ipv6) {
        const size_t end = authority.find(']');
        if (end == std::string::npos) return false;
        parsed.host = text::lower(authority.substr(1, end - 1));
        if (end + 1 < authority.size()) {
            if (authority[end + 1] != ':') return false;
            port = authority.substr(end + 2);
            if (port.empty()) return false;
        }
        const size_t compressed = parsed.host.find("::");
        if (parsed.host.empty() || parsed.host.find(":::") != std::string::npos ||
            (parsed.host.front() == ':' && parsed.host.rfind("::", 0) != 0) ||
            (parsed.host.back() == ':' && (parsed.host.size() < 2 || parsed.host.substr(parsed.host.size() - 2) != "::")) ||
            (compressed != std::string::npos && parsed.host.find("::", compressed + 2) != std::string::npos)) return false;
        int groups = 0;
        for (const auto& group : text::split(parsed.host, ':')) {
            if (group.empty()) continue;
            if (group.size() > 4 || !std::all_of(group.begin(), group.end(), [](char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            })) return false;
            ++groups;
        }
        if (compressed == std::string::npos) {
            if (groups != 8 || parsed.host.front() == ':' || parsed.host.back() == ':') return false;
        } else if (groups >= 8) return false;
        parsed.ipLiteral = true;
    } else {
        const size_t colon = authority.find(':');
        parsed.host = text::lower(authority.substr(0, colon));
        if (colon != std::string::npos) {
            port = authority.substr(colon + 1);
            if (port.empty()) return false;
        }
        if (parsed.host.empty() || parsed.host.size() > 253) return false;
        const auto alphaNumeric = [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        };
        for (const auto& label : text::split(parsed.host, '.')) {
            if (label.empty() || label.size() > 63 || !alphaNumeric(label.front()) || !alphaNumeric(label.back())) return false;
            for (char c : label) if (!alphaNumeric(c) && c != '-') return false;
        }
        if (parsed.host.front() == '.' || parsed.host.back() == '.' || parsed.host.find("..") != std::string::npos) return false;
        const bool numeric = std::all_of(parsed.host.begin(), parsed.host.end(), [](char c) {
            return (c >= '0' && c <= '9') || c == '.';
        });
        if (numeric) {
            const auto octets = text::split(parsed.host, '.');
            if (octets.size() != 4) return false;
            for (const auto& octet : octets) if (text::toInt(octet, 256) > 255 ||
                (octet.size() > 1 && octet.front() == '0')) return false;
            parsed.ipLiteral = true;
        }
    }
    if (!port.empty()) {
        if (!std::all_of(port.begin(), port.end(), [](char c) { return c >= '0' && c <= '9'; })) return false;
        parsed.port = text::toInt(port, -1);
        if (parsed.port < 1 || parsed.port > 65535) return false;
    }
    if (slash != std::string::npos) parsed.path = url.substr(slash);
    auto hex = [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); };
    for (size_t i = 0; i < parsed.path.size(); ++i) if (parsed.path[i] == '%') {
        if (i + 2 >= parsed.path.size() || !hex(parsed.path[i + 1]) || !hex(parsed.path[i + 2])) return false;
        i += 2;
    }
    parsed.url = "https://" + (ipv6 ? "[" + parsed.host + "]" : parsed.host) +
        (parsed.port == 443 ? "" : ":" + std::to_string(parsed.port)) + parsed.path;
    out = std::move(parsed);
    return true;
}
