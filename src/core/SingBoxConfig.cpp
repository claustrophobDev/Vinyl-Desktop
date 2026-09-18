#include "core/SingBoxConfig.h"

#include <algorithm>
#include <set>

#include "core/Text.h"

namespace SingBoxConfig {
namespace {

const char* kDirect = "direct";
const char* kDnsRemote = "dns-remote";
const char* kDnsLocal = "dns-local";

Json tun(const Settings& settings) {
    // Адрес намеренно не стандартный. 172.19.0.1/30 прошит по умолчанию во всех клиентах
    // на sing-box, и если рядом стоит такой же (Throne, Hiddify), ядро падает с
    // "set ipv4 address: The object already exists" и туннель не поднимается.
    Json address = Json::array();
    address.push_back("172.31.203.1/30");
    if (settings.ipv6) address.push_back("fd6a:7b3c:91de::1/126");

    Json out = Json::object();
    out["type"] = "tun";
    out["tag"] = "vinyl-tun";
    out["address"] = address;
    out["mtu"] = 9000;
    out["auto_route"] = true;
    // винда без этого продолжает утекать мимо туннеля через старый маршрут
    out["strict_route"] = true;
    out["stack"] = "mixed";
    return out;
}

Json domainRule(const std::vector<std::string>& domains, const char* outbound) {
    Json rule = Json::object();
    rule["domain_suffix"] = domains;
    rule["outbound"] = outbound;
    return rule;
}

Json processRule(const std::vector<std::string>& names, const char* outbound) {
    Json rule = Json::object();
    rule["process_name"] = names;
    rule["outbound"] = outbound;
    return rule;
}

} // namespace

const std::vector<std::string>& ruDomains() {
    static const std::vector<std::string> list = {
        "ru", "su", "xn--p1ai", "yandex.net", "yandex.com", "yastatic.net", "vk.com", "vk.me", "userapi.com",
        "vkuser.net", "mycdn.me", "ok.ru", "mail.ru", "dzen.ru", "rutube.ru", "avito.st", "2gis.com"
    };
    return list;
}

// на телефоне мимо впн пускали банковские приложения, на пк у них только сайты
const std::vector<std::string>& bankDomains() {
    static const std::vector<std::string> list = {
        "sberbank.ru", "sber.ru", "tinkoff.ru", "tbank.ru", "alfabank.ru", "vtb.ru",
        "gazprombank.ru", "raiffeisen.ru", "psbank.ru", "open.ru", "sovcombank.ru",
        "mkb.ru", "rshb.ru", "nspk.ru", "mirconnect.ru", "gosuslugi.ru"
    };
    return list;
}

bool cleanDomain(const std::string& input, std::string& out) {
    std::string domain = text::lower(text::trim(input));
    domain = text::after(domain, "://", domain);
    domain = text::before(domain, "/", domain);
    domain = text::before(domain, ":", domain);
    if (text::startsWith(domain, "*.")) domain = domain.substr(2);
    while (!domain.empty() && domain.front() == '.') domain.erase(domain.begin());
    while (!domain.empty() && domain.back() == '.') domain.pop_back();

    if (domain.empty()) return false;
    for (char c : domain) {
        if (c == ' ' || c == '\t') return false;
    }
    out = domain;
    return true;
}

void splitByProcess(const Routing& routing, std::vector<std::string>& viaProxy, std::vector<std::string>& viaDirect) {
    viaProxy.clear();
    viaDirect.clear();

    std::vector<std::string> apps;
    for (const std::string& app : routing.apps) {
        std::string name = text::lower(text::trim(app));
        if (!name.empty()) apps.push_back(name);
    }
    std::sort(apps.begin(), apps.end());
    apps.erase(std::unique(apps.begin(), apps.end()), apps.end());

    switch (routing.appMode) {
    case AppMode::Only:
        viaProxy = apps;
        break;
    case AppMode::Except:
        viaDirect = apps;
        break;
    case AppMode::All:
        break;
    }
}

std::string build(const Proxy& proxy, const Routing& routing, const Settings& settings) {
    std::vector<std::string> directDomains;
    std::set<std::string> seen;
    auto addDomain = [&](const std::string& raw) {
        std::string domain;
        if (!cleanDomain(raw, domain)) return;
        if (seen.insert(domain).second) directDomains.push_back(domain);
    };

    for (const std::string& d : routing.directDomains) addDomain(d);
    if (routing.directRuSites) {
        for (const std::string& d : ruDomains()) addDomain(d);
    }
    if (routing.bypassBanks) {
        for (const std::string& d : bankDomains()) addDomain(d);
    }

    // dns
    Json remote = Json::object();
    remote["type"] = "https";
    remote["tag"] = kDnsRemote;
    remote["server"] = dnsAddress(settings.dns);
    remote["detour"] = LinkParser::kProxyTag;

    Json local = Json::object();
    local["type"] = "local";
    local["tag"] = kDnsLocal;

    Json dnsServers = Json::array();
    dnsServers.push_back(remote);
    dnsServers.push_back(local);

    Json dns = Json::object();
    dns["servers"] = dnsServers;
    if (!directDomains.empty()) {
        Json rule = Json::object();
        rule["domain_suffix"] = directDomains;
        rule["server"] = kDnsLocal;
        Json dnsRules = Json::array();
        dnsRules.push_back(rule);
        dns["rules"] = dnsRules;
    }
    dns["final"] = kDnsRemote;
    const char* strategy = settings.ipv6 ? "prefer_ipv4" : "ipv4_only";
    dns["strategy"] = strategy;

    // маршруты
    std::vector<std::string> viaProxy;
    std::vector<std::string> viaDirect;
    splitByProcess(routing, viaProxy, viaDirect);

    Json rules = Json::array();

    Json sniff = Json::object();
    sniff["action"] = "sniff";
    rules.push_back(sniff);

    Json dnsProtocol = Json::object();
    dnsProtocol["protocol"] = "dns";
    Json dnsPort = Json::object();
    dnsPort["port"] = 53;
    Json dnsAny = Json::array();
    dnsAny.push_back(dnsProtocol);
    dnsAny.push_back(dnsPort);

    Json hijack = Json::object();
    hijack["type"] = "logical";
    hijack["mode"] = "or";
    hijack["rules"] = dnsAny;
    hijack["action"] = "hijack-dns";
    rules.push_back(hijack);

    Json privateIp = Json::object();
    privateIp["ip_is_private"] = true;
    privateIp["outbound"] = kDirect;
    rules.push_back(privateIp);

    // Прямые маршруты идут до отсечки ipv6, иначе рф-сайт с AAAA-записью попадал под
    // reject и браузер показывал обрыв соединения вместо страницы.
    if (!directDomains.empty()) rules.push_back(domainRule(directDomains, kDirect));
    if (!viaDirect.empty()) rules.push_back(processRule(viaDirect, kDirect));
    if (!viaProxy.empty()) rules.push_back(processRule(viaProxy, LinkParser::kProxyTag));

    if (!settings.ipv6) {
        // остаток ipv6 режем сразу: иначе браузер долго ждет таймаута, прежде чем пойти по ipv4
        Json noIpv6 = Json::object();
        noIpv6["ip_version"] = 6;
        noIpv6["action"] = "reject";
        rules.push_back(noIpv6);
    }

    Json route = Json::object();
    route["rules"] = rules;
    // в режиме "только выбранные" все остальное идет мимо впн, поэтому финал другой
    route["final"] = viaProxy.empty() ? LinkParser::kProxyTag : kDirect;
    // ядро само находит настоящий сетевой интерфейс, иначе его собственный трафик уйдет в свой же туннель
    route["auto_detect_interface"] = true;
    // strategy тут повторяет dns.strategy: в 1.14 старое поле еще читается, но именно этим
    // ядро решает какие адреса брать при разборе доменов в правилах
    Json resolver = Json::object();
    resolver["server"] = kDnsLocal;
    resolver["strategy"] = strategy;
    route["default_domain_resolver"] = resolver;

    Json log = Json::object();
    log["level"] = "warn";
    log["timestamp"] = false;

    Json directOut = Json::object();
    directOut["type"] = "direct";
    directOut["tag"] = kDirect;

    Json inbounds = Json::array();
    inbounds.push_back(tun(settings));

    Json config = Json::object();
    config["log"] = log;
    config["dns"] = dns;
    config["inbounds"] = inbounds;

    Json outbounds = Json::array();
    if (proxy.isEndpoint) {
        // wireguard идет в endpoints, тег все тот же proxy, так что маршруты не меняются
        Json endpoints = Json::array();
        endpoints.push_back(proxy.json);
        config["endpoints"] = endpoints;
        outbounds.push_back(directOut);
    } else {
        outbounds.push_back(proxy.json);
        outbounds.push_back(directOut);
    }
    config["outbounds"] = outbounds;
    config["route"] = route;

    // через этот api потом читаем скорость и трафик
    Json clash = Json::object();
    clash["external_controller"] = "127.0.0.1:" + std::to_string(kClashApiPort);
    Json experimental = Json::object();
    experimental["clash_api"] = clash;
    config["experimental"] = experimental;

    return config.dump();
}

} // namespace SingBoxConfig
