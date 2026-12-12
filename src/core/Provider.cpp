#include "core/Provider.h"

#include <algorithm>

#include "core/Text.h"
#include "data/Models.h"

namespace provider {
namespace {

// Имя параметра: латиница, цифры и дефис. Всё прочее после решётки — просто комментарий.
bool validName(const std::string& name) {
    if (name.empty() || name.size() > 64) return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
    });
}

void scanLines(const std::string& content, std::map<std::string, std::string>& out) {
    for (const std::string& raw : text::split(content, '\n')) {
        const std::string line = text::trim(raw);
        if (line.size() < 3 || line[0] != '#') continue;
        const size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        const std::string name = text::lower(text::trim(line.substr(1, colon - 1)));
        if (!validName(name)) continue;
        // первое значение главнее: так же, как с повторёнными заголовками
        out.emplace(name, text::trim(line.substr(colon + 1)));
    }
}

std::string cut(const std::string& value, size_t limit) {
    if (value.size() <= limit) return value;
    return text::sanitizeUtf8(value.substr(0, limit)) + "…";
}

bool controlFree(const std::string& value) {
    return std::none_of(value.begin(), value.end(), [](char c) {
        const unsigned char u = static_cast<unsigned char>(c);
        return u < 0x20 || u == 0x7F || c == ' ';
    });
}

// Схема и хост адреса; false — это не http(s)-адрес с хостом.
bool splitUrl(const std::string& url, std::string& scheme, std::string& authority, std::string& rest) {
    const size_t mark = url.find("://");
    if (mark == std::string::npos) return false;
    scheme = text::lower(url.substr(0, mark));
    if (scheme != "http" && scheme != "https") return false;
    const size_t start = mark + 3;
    const size_t end = url.find_first_of("/?#", start);
    authority = url.substr(start, end == std::string::npos ? std::string::npos : end - start);
    rest = end == std::string::npos ? std::string() : url.substr(end);
    return !authority.empty() && authority.find('@') == std::string::npos;
}

// new-domain: тот же адрес, другой домен. Домен может быть с портом.
std::string withDomain(const std::string& currentUrl, const std::string& domain) {
    std::string scheme, authority, rest;
    if (!splitUrl(currentUrl, scheme, authority, rest)) return std::string();
    std::string host = text::lower(text::trim(domain));
    host = text::after(host, "://", host);
    host = text::before(host, "/", host);
    const bool ok = !host.empty() && std::all_of(host.begin(), host.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == ':';
    });
    return ok ? scheme + "://" + host + rest : std::string();
}

void parseUsage(const std::string& header, Info& out) {
    for (const std::string& part : text::split(header, ';')) {
        const std::string key = text::lower(text::trim(text::before(part, "=", part)));
        const long long value = std::max(0ll, text::toLong(text::trim(text::after(part, "=", "")), 0));
        if (key == "upload") out.upload = value;
        else if (key == "download") out.download = value;
        else if (key == "total") out.total = value;
        else if (key == "expire") out.expireAt = value;
    }
}

} // namespace

std::map<std::string, std::string> bodyParams(const std::string& body) {
    std::map<std::string, std::string> out;
    std::string raw = text::trim(body);
    const std::string bom = "\xEF\xBB\xBF";
    if (text::startsWith(raw, bom)) raw = raw.substr(bom.size());
    scanLines(raw, out);
    if (out.empty()) {
        std::string decoded;
        if (text::fromBase64(raw, decoded)) scanLines(decoded, out);
    }
    return out;
}

std::string decodeText(const std::string& value) {
    const std::string clean = text::trim(value);
    if (clean.empty()) return std::string();
    if (text::startsWith(text::lower(clean), "base64:")) {
        std::string decoded;
        if (text::fromBase64(clean.substr(7), decoded)) return text::trim(text::sanitizeUtf8(decoded));
    }
    return text::sanitizeUtf8(clean);
}

std::string safeUrl(const std::string& candidate, const std::string& currentUrl) {
    const std::string url = text::trim(candidate);
    if (url.empty() || url.size() > 2048 || !controlFree(url) || !text::isValidUtf8(url)) return std::string();
    std::string scheme, authority, rest;
    if (!splitUrl(url, scheme, authority, rest)) return std::string();
    // С защищённого адреса на открытый не уходим: подписку по дороге могли бы подменить.
    std::string currentScheme, currentAuthority, currentRest;
    if (splitUrl(currentUrl, currentScheme, currentAuthority, currentRest) && currentScheme == "https" && scheme != "https") {
        return std::string();
    }
    return url;
}

Info parse(const std::map<std::string, std::string>& headers, const std::string& body, const std::string& currentUrl) {
    const std::map<std::string, std::string> fromBody = bodyParams(body);
    auto get = [&](const char* name) {
        auto header = headers.find(name);
        if (header != headers.end() && !text::trim(header->second).empty()) return text::trim(header->second);
        auto line = fromBody.find(name);
        return line != fromBody.end() ? line->second : std::string();
    };
    auto link = [&](const char* name) {
        const std::string value = text::trim(get(name));
        return isOpenableLink(value) ? value : std::string();
    };

    Info out;
    out.title = decodeText(get("profile-title"));
    out.announce = cut(decodeText(get("announce")), 300);
    out.supportUrl = link("support-url");
    out.webPageUrl = link("profile-web-page-url");
    out.updateHours = static_cast<int>(std::clamp(text::toLong(get("profile-update-interval"), 0), 0ll, 24ll * 30));
    parseUsage(get("subscription-userinfo"), out);

    out.fallbackUrl = safeUrl(get("fallback-url"), currentUrl);
    if (out.fallbackUrl == currentUrl) out.fallbackUrl.clear();
    const std::string moved = get("new-url");
    out.newUrl = !moved.empty() ? safeUrl(moved, currentUrl) : safeUrl(withDomain(currentUrl, get("new-domain")), currentUrl);
    if (out.newUrl == currentUrl) out.newUrl.clear();
    out.renewUrl = link("sub-expire-button-link");

    const std::string infoText = decodeText(get("sub-info-text"));
    if (!infoText.empty() && infoText != "0") {
        out.info.text = cut(infoText, 300);
        const std::string color = text::lower(get("sub-info-color"));
        out.info.color = (color == "red" || color == "green") ? color : "blue";
        out.info.buttonLink = link("sub-info-button-link");
        if (!out.info.buttonLink.empty()) {
            out.info.buttonText = cut(decodeText(get("sub-info-button-text")), 40);
            if (out.info.buttonText.empty()) out.info.buttonText = "Открыть";
        }
    }
    return out;
}

} // namespace provider
