#include "app/Report.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>

#include "core/RoutingProfile.h"
#include "core/Text.h"

namespace report {
namespace {

bool isHex(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

bool looksUuid(const std::string& t) {
    if (t.size() != 36) return false;
    for (size_t i = 0; i < t.size(); ++i) {
        const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? t[i] != '-' : !isHex(t[i])) return false;
    }
    return true;
}

std::string withoutPort(std::string t) {
    if (!t.empty() && t.front() == '[') {
        const size_t close = t.find(']');
        return close == std::string::npos ? t.substr(1) : t.substr(1, close - 1);
    }
    if (std::count(t.begin(), t.end(), ':') == 1) t = t.substr(0, t.find(':'));
    return t;
}

bool looksIpv4(const std::string& token) {
    const std::string t = withoutPort(token);
    const auto parts = text::split(t, '.');
    if (parts.size() != 4) return false;
    for (const std::string& part : parts) {
        if (part.empty() || part.size() > 3) return false;
        for (char c : part) if (c < '0' || c > '9') return false;
    }
    return true;
}

bool looksIpv6(const std::string& token) {
    const std::string t = withoutPort(token);
    if (std::count(t.begin(), t.end(), ':') < 2) return false;
    return std::all_of(t.begin(), t.end(), [](char c) { return isHex(c) || c == ':' || c == '.' || c == '%'; });
}

bool looksDomain(const std::string& token) {
    const std::string t = withoutPort(token);
    if (t.find('.') == std::string::npos || t.front() == '.' || t.back() == '.') return false;
    for (char c : t) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '.' && c != '_') return false;
    }
    const std::string last = text::lower(t.substr(t.rfind('.') + 1));
    if (last.size() < 2 || last.size() > 24) return false;
    for (char c : last) if (c < 'a' || c > 'z') return false;
    // имена наших файлов и расширения — не сайты, их видеть полезно
    static const char* files[] = { "exe", "dll", "log", "json", "srs", "txt", "db", "ini", "bak", "tmp", "lnk", "go", "cpp", "h" };
    for (const char* ext : files) if (last == ext) return false;
    return true;
}

bool isDelimiter(char c) {
    return c == ' ' || c == '\t' || c == '"' || c == '\'' || c == '(' || c == ')' || c == ',' || c == ';' ||
           c == '<' || c == '>' || c == '=' || c == '{' || c == '}' || c == '|';
}

std::string classify(const std::string& token) {
    if (token.find("://") != std::string::npos) return "<ссылка>";
    // знаки препинания по краям не часть адреса: "dial 1.2.3.4:443:" и "сайт example.com."
    size_t end = token.size();
    while (end > 0 && (token[end - 1] == ':' || token[end - 1] == '.' || token[end - 1] == '!')) --end;
    const std::string core = token.substr(0, end);
    const std::string tailPunct = token.substr(end);
    if (core.empty()) return token;
    if (looksUuid(core)) return "<uuid>" + tailPunct;
    if (looksIpv4(core) || looksIpv6(core)) return "<адрес>" + tailPunct;
    if (looksDomain(core)) return "<сайт>" + tailPunct;
    return token;
}

std::string onOff(bool value) { return value ? "вкл" : "выкл"; }

} // namespace

std::string scrub(const std::string& line) {
    std::string out;
    out.reserve(line.size());
    size_t i = 0;
    while (i < line.size()) {
        if (isDelimiter(line[i])) {
            out.push_back(line[i++]);
            continue;
        }
        size_t j = i;
        while (j < line.size() && !isDelimiter(line[j])) ++j;
        out += classify(line.substr(i, j - i));
        i = j;
    }
    return out;
}

std::vector<std::string> tail(const std::wstring& path, size_t count) {
    std::vector<std::string> lines;
    std::ifstream in(path.c_str(), std::ios::binary | std::ios::ate);
    if (!in) return lines;
    const std::streamoff size = in.tellg();
    const std::streamoff start = std::max<std::streamoff>(0, size - 96 * 1024);
    in.seekg(start);
    std::string line;
    if (start > 0) std::getline(in, line);
    while (std::getline(in, line)) {
        std::string clean;
        for (size_t i = 0; i < line.size(); ++i) {
            if (line[i] == '\x1b') {
                while (i < line.size() && line[i] != 'm') ++i;
                continue;
            }
            if (line[i] != '\r') clean.push_back(line[i]);
        }
        if (!clean.empty()) lines.push_back(clean);
    }
    if (lines.size() > count) lines.erase(lines.begin(), lines.end() - static_cast<std::ptrdiff_t>(count));
    return lines;
}

std::string build(const Input& input) {
    std::string out;
    auto add = [&out](const std::string& line) { out += line + "\r\n"; };
    SYSTEMTIME now = {};
    GetLocalTime(&now);
    char stamp[40] = {};
    sprintf_s(stamp, "%04d-%02d-%02d %02d:%02d", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute);

    add("Отчёт Vinyl " + input.version + " для поддержки");
    add(std::string("Создан: ") + stamp);
    add("Ключи, ссылки подписок, адреса и сайты заменены метками.");
    add("");
    std::string connection = "Подключение: " + input.connection;
    if (input.unreachable) connection += ", через сервер ничего не проходит";
    else if (input.latency > 0) connection += ", задержка через сервер " + std::to_string(input.latency) + " мс";
    add(connection);
    if (!input.lastError.empty()) add("Последняя ошибка: " + scrub(input.lastError));
    if (!input.checks.empty()) {
        add("Проверка перед подключением:");
        for (const env::Check& check : input.checks) {
            add("  [" + std::string(check.severity == env::Severity::Error ? "ошибка" : "предупреждение") + "] " +
                check.code + ": " + scrub(text::narrow(check.title)));
        }
    }

    const Settings& s = input.state.settings;
    const Routing& r = input.state.routing;
    add("");
    add("Режим: " + std::string(s.transport == Transport::Tunnel ? "туннель" : "системный прокси") +
        ", блокировка при обрыве " + onOff(s.killSwitch) + ", страховка " + onOff(s.failover) + ", IPv6 " + onOff(s.ipv6) +
        ", DNS " + (s.dns == RemoteDns::Custom ? std::string("свой") : dnsTitle(s.dns)) +
        ", адаптер " + (s.outboundInterface.empty() ? "авто" : "выбран вручную") +
        ", автоподключение " + onOff(s.autoConnect));
    const char* appMode = r.appMode == AppMode::All ? "все программы" : r.appMode == AppMode::Only ? "только выбранные" : "кроме выбранных";
    add("Маршруты: " + std::string(appMode) + " (" + std::to_string(r.apps.size()) + " в списке), сайты " +
        (r.siteMode == SiteMode::Only ? "только выбранные через VPN" : "все через VPN") +
        ", мимо VPN " + std::to_string(r.directDomains.size()) + ", через VPN " + std::to_string(r.proxyDomains.size()) +
        ", банки " + onOff(r.bypassBanks) + ", российские сайты " + onOff(r.directRuSites) +
        ", yamiko.ru через VPN " + onOff(r.yamikoViaVpn));
    if (const RoutingProfile* profile = r.active()) {
        // имя профиля пишет провайдер, его не показываем — только что он делает
        add("Профиль маршрутов провайдера включён: " + routing::summary(*profile) + ", профилей всего " +
            std::to_string(r.profiles.size()));
    } else if (!r.profiles.empty()) {
        add("Профилей маршрутов: " + std::to_string(r.profiles.size()) + ", ни один не включён");
    }

    std::map<std::string, int> protocols;
    int unsupported = 0, manual = 0, viaXray = 0;
    for (const Server& server : input.state.servers) {
        protocols[protocolLabel(server.protocol)]++;
        if (!server.unsupported.empty()) ++unsupported;
        else if (!server.xray.empty()) ++viaXray;
        if (server.subscriptionId.empty()) ++manual;
    }
    std::string list;
    for (const auto& [name, count] : protocols) list += (list.empty() ? "" : ", ") + name + " " + std::to_string(count);
    add("Серверы: " + std::to_string(input.state.servers.size()) + " (подписок " +
        std::to_string(input.state.subscriptions.size()) + ", вручную " + std::to_string(manual) +
        ", через Xray " + std::to_string(viaXray) +
        ", не поддерживаются " + std::to_string(unsupported) + ")" + (list.empty() ? "" : "; " + list));
    add("Выбран: " + std::string(input.state.selectedId == kAutoServerId ? "автовыбор" : "конкретный сервер"));

    add("");
    add("Машина:");
    for (const std::string& line : input.machine) add("  " + scrub(line));
    add("");
    add("Журнал программы:");
    for (const std::string& line : input.appLog) add("  " + scrub(line));
    add("");
    add("Журнал ядра:");
    for (const std::string& line : input.coreLog) add("  " + scrub(line));
    if (!input.xrayLog.empty()) {
        add("");
        add("Журнал Xray:");
        for (const std::string& line : input.xrayLog) add("  " + scrub(line));
    }
    return out;
}

} // namespace report
