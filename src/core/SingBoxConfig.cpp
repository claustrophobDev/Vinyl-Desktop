#include "core/SingBoxConfig.h"

#include <algorithm>
#include <set>

#include "core/Text.h"
#include "core/ProxyUri.h"
#include "core/Errors.h"

namespace SingBoxConfig {
namespace {

const char* kDirect = "direct";
// Пустой ответ 204 и ничего лишнего: этим адресом меряют задержку все клиенты на sing-box.
// Запрос идет через туннель, так что блокировки у провайдера значения не имеют.
const char* kProbeUrl = "https://www.gstatic.com/generate_204";
const char* kDnsRemote = "dns-remote";
const char* kDnsLocal = "dns-local";

Json tun(const Settings& settings, const Ports& ports) {
    // Адрес намеренно не стандартный. 172.19.0.1/30 прошит по умолчанию во всех клиентах
    // на sing-box, и если рядом стоит такой же (Throne, Hiddify), ядро падает с
    // "set ipv4 address: The object already exists" и туннель не поднимается.
    Json address = Json::array();
    address.push_back("172.31.203.1/30");
    if (settings.ipv6) address.push_back("fd6a:7b3c:91de::1/126");

    Json out = Json::object();
    out["type"] = "tun";
    out["tag"] = "vinyl-tun";
    if (!ports.tunName.empty()) out["interface_name"] = ports.tunName;
    out["address"] = address;
    out["mtu"] = 9000;
    out["auto_route"] = true;
    // винда без этого продолжает утекать мимо туннеля через старый маршрут
    out["strict_route"] = true;
    out["stack"] = "mixed";
    return out;
}

// Windows меняет Vinyl после готовности API. Само ядро при закрытии безусловно
// выключало даже чужой прокси, назначенный пользователем уже после подключения.
Json systemProxy(const Ports& ports) {
    Json out = Json::object();
    out["type"] = "mixed";
    out["tag"] = "vinyl-proxy";
    out["listen"] = "127.0.0.1";
    out["listen_port"] = ports.proxy;
    out["set_system_proxy"] = false;
    return out;
}

// чем ловим трафик, решает настройка
Json entryPoint(const Settings& settings, const Ports& ports) {
    return settings.transport == Transport::Proxy ? systemProxy(ports) : tun(settings, ports);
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

// Готовые списки от sing-box. Руками в коде лежит три десятка доменов — этого хватает
// на яндекс с вк, но не на весь рунет. Наборы качаются через прокси (raw.githubusercontent
// из россии не открывается), ложатся в кеш рядом с программой и обновляются раз в неделю.
// domains: набор доменов, такой можно ставить и в dns-правила. Списки подсетей — только в маршруты.
struct GeoSet {
    const char* tag;
    const char* url;
    bool domains;
};

const char* kGeositeBase = "https://raw.githubusercontent.com/SagerNet/sing-geosite/rule-set/";
const char* kGeoipBase = "https://raw.githubusercontent.com/SagerNet/sing-geoip/rule-set/";

const GeoSet kRuSites[] = {
    { "geosite-ru", "geosite-category-ru.srs", true },
    // рф-сайт может лежать на адресе, про который список доменов ничего не знает
    { "geoip-ru", "geoip-ru.srs", false },
};

const GeoSet kRuBanks[] = {
    { "geosite-bank-ru", "geosite-category-bank-ru.srs", true },
    { "geosite-gov-ru", "geosite-category-gov-ru.srs", true },
};

Json geoSetSource(const GeoSet& set, const std::string& geoDir) {
    Json source = Json::object();
    source["type"] = "remote";
    source["tag"] = set.tag;
    source["format"] = "binary";
    source["url"] = std::string(set.domains ? kGeositeBase : kGeoipBase) + set.url;
    // Главное здесь. Без локальной копии ядро на старте лезет в сеть за каждым набором
    // и, если не дотянулось, падает целиком — человек остается вообще без VPN.
    if (!geoDir.empty()) source["initial_path"] = geoDir + "\\" + set.url;
    // Сами мы до гитхаба не дотянемся, он из россии не открывается, поэтому качаем
    // через туннель. Раньше это был download_detour, но в 1.14 его объявили устаревшим.
    Json client = Json::object();
    client["detour"] = LinkParser::kProxyTag;
    source["http_client"] = client;
    source["update_interval"] = "7d";
    return source;
}

Json ruleSetRule(const std::vector<std::string>& tags, const char* outbound) {
    Json rule = Json::object();
    rule["rule_set"] = tags;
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

std::string buildBlocking(const Settings& settings, const Ports& ports) {
    // Правило без условий ловит вообще все, включая перехваченный dns: ядро отвечает
    // отказом сразу, поэтому браузер не висит в ожидании, а честно пишет об ошибке.
    Json rejectAll = Json::object();
    rejectAll["action"] = "reject";
    Json rules = Json::array();
    rules.push_back(rejectAll);

    Json local = Json::object();
    local["type"] = "local";
    local["tag"] = kDnsLocal;
    Json dnsServers = Json::array();
    dnsServers.push_back(local);

    Json dns = Json::object();
    dns["servers"] = dnsServers;
    dns["final"] = kDnsLocal;
    dns["strategy"] = "ipv4_only";

    Json resolver = Json::object();
    resolver["server"] = kDnsLocal;
    resolver["strategy"] = "ipv4_only";

    Json route = Json::object();
    route["rules"] = rules;
    route["final"] = kDirect;
    if (settings.outboundInterface.empty()) route["auto_detect_interface"] = true;
    else route["default_interface"] = settings.outboundInterface;
    route["default_domain_resolver"] = resolver;

    Json directOut = Json::object();
    directOut["type"] = "direct";
    directOut["tag"] = kDirect;
    Json outbounds = Json::array();
    outbounds.push_back(directOut);

    Json inbounds = Json::array();
    inbounds.push_back(entryPoint(settings, ports));

    Json log = Json::object();
    log["level"] = "warn";
    log["timestamp"] = false;

    Json config = Json::object();
    config["log"] = log;
    config["dns"] = dns;
    config["inbounds"] = inbounds;
    config["outbounds"] = outbounds;
    config["route"] = route;
    if (settings.transport == Transport::Proxy) {
        // Даже глухой localhost-прокси назначаем Windows только после готовности API.
        config["experimental"]["clash_api"]["external_controller"] =
            "127.0.0.1:" + std::to_string(ports.clashApi);
    }
    return config.dump();
}

const std::vector<std::string>& geoFileNames() {
    static const std::vector<std::string> names = [] {
        std::vector<std::string> out;
        for (const GeoSet& set : kRuSites) out.push_back(set.url);
        for (const GeoSet& set : kRuBanks) out.push_back(set.url);
        return out;
    }();
    return names;
}

std::string build(const Proxy& proxy, const Routing& routing, const Settings& settings, const Ports& ports,
                  const std::string& geoDir) {
    Target target;
    target.single = proxy;
    return build(target, routing, settings, ports, geoDir);
}

std::string build(const Target& target, const Routing& routing, const Settings& settings, const Ports& ports,
                  const std::string& geoDir) {
    const Proxy& proxy = target.single;
    std::vector<std::string> directDomains;
    std::set<std::string> seen;
    auto addDomain = [&](const std::string& raw) {
        std::string domain;
        if (!cleanDomain(raw, domain)) return;
        if (seen.insert(domain).second) directDomains.push_back(domain);
    };

    // В режиме Only список значит обратное: это единственные сайты, которые идут через
    // туннель. Готовые наборы рф-сайтов там не нужны — напрямую и так идет все остальное.
    const bool onlyListed = routing.siteMode == SiteMode::Only;

    for (const std::string& d : routing.directDomains) addDomain(d);
    if (!onlyListed && routing.directRuSites) {
        for (const std::string& d : ruDomains()) addDomain(d);
    }
    if (!onlyListed && routing.bypassBanks) {
        for (const std::string& d : bankDomains()) addDomain(d);
    }

    // Списки доменов выше остаются как быстрая основа: если гитхаб недоступен и набор
    // не скачался, яндекс с госуслугами все равно пойдут напрямую.
    // без готовых файлов наборы не подключаем: связь дороже точности маршрутов
    const bool useGeo = !geoDir.empty();
    Json geoSources = Json::array();
    std::vector<std::string> geoTags;       // все наборы, для маршрутов
    std::vector<std::string> geoDomainTags; // только домены, их можно и в dns
    auto addGeoSet = [&](const GeoSet& set) {
        if (!useGeo) return;
        geoSources.push_back(geoSetSource(set, geoDir));
        geoTags.push_back(set.tag);
        if (set.domains) geoDomainTags.push_back(set.tag);
    };
    if (!onlyListed && routing.directRuSites) {
        for (const GeoSet& set : kRuSites) addGeoSet(set);
    }
    if (!onlyListed && routing.bypassBanks) {
        for (const GeoSet& set : kRuBanks) addGeoSet(set);
    }

    // dns
    Json remote = Json::object();
    remote["type"] = "https";
    remote["tag"] = kDnsRemote;
    remote["server"] = dnsAddress(settings.dns);
    remote["detour"] = LinkParser::kProxyTag;
    if (settings.dns == RemoteDns::Custom) {
        HttpsEndpoint endpoint;
        if (!HttpsEndpoint::parse(settings.customDnsUrl, endpoint)) {
            throw LinkError("Некорректный адрес своего DNS. Укажите HTTPS-адрес DoH в настройках");
        }
        remote["server"] = endpoint.host;
        remote["server_port"] = endpoint.port;
        remote["path"] = endpoint.path;
        if (!endpoint.ipLiteral) remote["domain_resolver"] = kDnsLocal;
    }

    Json local = Json::object();
    local["type"] = "local";
    local["tag"] = kDnsLocal;

    if (settings.killSwitch && settings.transport == Transport::Tunnel) {
        // WFP не разрешает свchost обходить защиту. Bootstrap и намеренно прямые
        // DNS-запросы делает само ядро через DoH к числовому адресу.
        local["type"] = "https";
        local["server"] = settings.dns == RemoteDns::Custom ? "1.1.1.1" : dnsAddress(settings.dns);
        local["detour"] = kDirect;
    }

    Json dnsServers = Json::array();
    dnsServers.push_back(remote);
    dnsServers.push_back(local);

    Json dns = Json::object();
    dns["servers"] = dnsServers;
    if (!directDomains.empty()) {
        Json dnsRules = Json::array();

        if (onlyListed) {
            // Список идет через туннель, значит и адреса ему надо спрашивать там же:
            // местный резолвер на заблокированные сайты отвечает чем попало.
            Json rule = Json::object();
            rule["domain_suffix"] = directDomains;
            rule["server"] = kDnsRemote;
            dnsRules.push_back(rule);
        } else {
            // AAAA для прямых доменов не отдаем вообще. Наружу такой трафик идет мимо
            // туннеля, через физический интерфейс, а дома ipv6 обычно нет: dial на
            // адрес вида 2a02:6b8::... падает с unreachable network, и рф-сайт просто
            // не открывается. Пустой ответ с кодом NOERROR клиент понимает как
            // "у домена только ipv4" и спокойно идет по A-записи.
            Json noAaaa = Json::object();
            noAaaa["domain_suffix"] = directDomains;
            Json aaaaOnly = Json::array();
            aaaaOnly.push_back("AAAA");
            noAaaa["query_type"] = aaaaOnly;
            noAaaa["action"] = "predefined";
            noAaaa["rcode"] = "NOERROR";
            dnsRules.push_back(noAaaa);

            Json rule = Json::object();
            rule["domain_suffix"] = directDomains;
            rule["server"] = kDnsLocal;
            dnsRules.push_back(rule);
        }

        dns["rules"] = dnsRules;
    }
    if (!geoDomainTags.empty()) {
        Json noAaaa = Json::object();
        noAaaa["rule_set"] = geoDomainTags;
        Json aaaaOnly = Json::array();
        aaaaOnly.push_back("AAAA");
        noAaaa["query_type"] = aaaaOnly;
        noAaaa["action"] = "predefined";
        noAaaa["rcode"] = "NOERROR";

        Json rule = Json::object();
        rule["rule_set"] = geoDomainTags;
        rule["server"] = kDnsLocal;

        if (dns.find("rules") == dns.end()) dns["rules"] = Json::array();
        dns["rules"].push_back(noAaaa);
        dns["rules"].push_back(rule);
    }
    // В обычном режиме весь трафик идет в туннель, значит и dns по умолчанию туда же.
    // В режиме "только выбранные" наоборот: по умолчанию все напрямую, и адреса спрашиваем
    // у системы, иначе каждый запрос гонялся бы через сервер впустую.
    dns["final"] = onlyListed ? kDnsLocal : kDnsRemote;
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
    if (!directDomains.empty()) {
        rules.push_back(domainRule(directDomains, onlyListed ? LinkParser::kProxyTag : kDirect));
    }
    if (!geoTags.empty()) rules.push_back(ruleSetRule(geoTags, kDirect));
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
    if (!geoSources.empty()) route["rule_set"] = geoSources;
    // Мимо туннеля все идет в двух случаях: когда выбраны отдельные программы и когда
    // выбраны отдельные сайты. В обоих финал направляем напрямую.
    route["final"] = (viaProxy.empty() && !onlyListed) ? LinkParser::kProxyTag : kDirect;
    // ядро само находит настоящий сетевой интерфейс, иначе его собственный трафик уйдет в свой же туннель
    if (settings.outboundInterface.empty()) route["auto_detect_interface"] = true;
    else route["default_interface"] = settings.outboundInterface;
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
    inbounds.push_back(entryPoint(settings, ports));

    Json config = Json::object();
    config["log"] = log;
    config["dns"] = dns;
    config["inbounds"] = inbounds;

    Json outbounds = Json::array();
    if (!target.group.empty()) {
        // Группа автовыбора. Ядро само меряет задержку до каждого участника через туннель
        // и держит лучшего. Это честнее tcp-пинга, который проверяет только доступность
        // порта, и главное — если сервер отвалится, переключение произойдет само.
        Json tags = Json::array();
        for (const GroupMember& member : target.group) tags.push_back(member.tag);

        Json urltest = Json::object();
        urltest["type"] = "urltest";
        urltest["tag"] = LinkParser::kProxyTag;
        urltest["outbounds"] = tags;
        urltest["url"] = kProbeUrl;
        // Первый замер ядро делает не на старте, а через интервал: до этого оно держит
        // первого в списке. Поэтому минута, а не три — иначе мертвый сервер в голове
        // группы оставил бы человека без связи на все три.
        urltest["interval"] = "1m";
        // разница меньше этого ядро считает шумом и сервер не меняет
        urltest["tolerance"] = 50;
        // живые соединения не рвем, иначе переключение ощущается как обрыв
        urltest["interrupt_exist_connections"] = false;
        outbounds.push_back(urltest);

        for (const GroupMember& member : target.group) outbounds.push_back(member.proxy.json);
        outbounds.push_back(directOut);
    } else if (proxy.isEndpoint) {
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
    clash["external_controller"] = "127.0.0.1:" + std::to_string(ports.clashApi);
    Json experimental = Json::object();
    experimental["clash_api"] = clash;
    if (!geoSources.empty()) {
        // без файла кеша наборы качались бы заново на каждый запуск, а update_interval
        // ядро вообще не принимает
        Json cache = Json::object();
        cache["enabled"] = true;
        experimental["cache_file"] = cache;
    }
    config["experimental"] = experimental;

    return config.dump();
}

} // namespace SingBoxConfig
