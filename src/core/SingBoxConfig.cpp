#include "core/SingBoxConfig.h"

#include <algorithm>
#include <cstring>
#include <set>

#include "core/Text.h"
#include "core/ProxyUri.h"
#include "core/Errors.h"
#include "core/GeoDat.h"
#include "core/RoutingProfile.h"
#include "core/XrayConfig.h"

namespace SingBoxConfig {
namespace {

const char* kDirect = "direct";
const char* kDnsRemote = "dns-remote";
const char* kDnsLocal = "dns-local";
const char* kDnsHosts = "dns-hosts";
// заранее найденные адреса самих VPN-серверов, см. pinServerAddresses
const char* kDnsServers = "dns-servers";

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
    // винда без этого продолжает утекать мимо туннеля через старый маршрут;
    // заодно ядро закрывает DNS мимо туннеля — запросы к роутеру не утекают
    out["strict_route"] = true;
    out["stack"] = "mixed";
    // Локальная сеть мимо туннеля, как без VPN: принтеры, NAS, игры по локалке, WSL
    // и докер ходят напрямую, а ядро не тратит силы на соседей, которых нет. Служба
    // доставки обновлений Windows стучится на порт 7680 к «соседям» из чужих сетей, и
    // раньше каждый стук оседал в журнале ядра ошибкой таймаута — тысячи строк в день.
    // С блокировкой при обрыве — нет: фильтры Windows выпускают в сеть только туннель
    // и ядро, и локалка мимо туннеля оказалась бы отрезана.
    if (!settings.killSwitch) {
        Json exclude = Json::array();
        for (const char* range : { "10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16", "169.254.0.0/16" }) {
            exclude.push_back(range);
        }
        if (settings.ipv6) {
            for (const char* range : { "fc00::/7", "fe80::/10" }) exclude.push_back(range);
        }
        out["route_exclude_address"] = exclude;
    }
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

// process_name в sing-box сравнивает имя файла точно, с учётом регистра: «valorant-win64-
// shipping.exe» не ловит VALORANT-Win64-Shipping.exe, и игра уходила через VPN. Windows
// к регистру имён равнодушна, поэтому сверяем полный путь без учёта регистра.
Json processRule(const std::vector<std::string>& names, const char* outbound) {
    std::string any;
    for (const std::string& name : names) {
        if (!any.empty()) any += '|';
        for (char ch : name) {
            if (std::strchr("\\.+*?()|[]{}^$", ch) && ch != '\0') any += '\\';
            any += ch;
        }
    }
    Json rule = Json::object();
    rule["process_path_regex"] = Json::array({ "(?i)(?:^|[\\\\/])(?:" + any + ")$" });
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

// Правила включённого профиля маршрутов в терминах sing-box.
struct ProfileRules {
    Json domainRules = Json::array();   // по именам сайтов, в порядке профиля
    Json ipRules = Json::array();       // по адресам, после всех правил по именам
    Json dnsRules = Json::array();
    Json sources = Json::array();       // наборы правил из баз провайдера
};

// Адрес или подсеть из списка профиля; пусто — запись не адрес.
std::string cidrOf(const std::string& entry) {
    const std::string value = text::trim(entry);
    if (value.empty() || value.find_first_not_of("0123456789abcdefABCDEF.:/") != std::string::npos) return std::string();
    const size_t slash = value.find('/');
    if (slash == std::string::npos) {
        if (!text::isIp(value)) return std::string();
        return value + (value.find(':') != std::string::npos ? "/128" : "/32");
    }
    const std::string address = value.substr(0, slash);
    const int prefix = text::toInt(value.substr(slash + 1), -1);
    const int limit = address.find(':') != std::string::npos ? 128 : 32;
    if (!text::isIp(address) || prefix < 0 || prefix > limit) return std::string();
    return value;
}

// Как в Xray: IPIfNonMatch и IPOnDemand сначала ищут по имени, потом по адресу, поэтому все
// правила по именам идут раньше правил по адресам, каждая группа в порядке RouteOrder.
ProfileRules profileRules(const RoutingProfile& profile, const ProfileFiles& files) {
    ProfileRules out;
    std::set<std::string> tags;
    auto source = [&](const std::string& kind, const std::string& name) -> std::string {
        if (!files.ready.count(kind + ":" + name)) return std::string();
        const std::string tag = "profile-" + kind + "-" + name;
        if (tags.insert(tag).second) {
            Json item = Json::object();
            item["type"] = "local";
            item["tag"] = tag;
            item["format"] = "source";
            item["path"] = files.dir + "\\" + geodat::fileName(kind, name);
            out.sources.push_back(item);
        }
        return tag;
    };
    for (const std::string& kind : routing::order(profile)) {
        const bool block = kind == "block";
        const bool viaProxy = kind == "proxy";
        const auto& sites = block ? profile.blockSites : viaProxy ? profile.proxySites : profile.directSites;
        const auto& ips = block ? profile.blockIp : viaProxy ? profile.proxyIp : profile.directIp;
        auto decide = [&](Json rule) {
            if (block) rule["action"] = "reject";
            else rule["outbound"] = viaProxy ? LinkParser::kProxyTag : kDirect;
            return rule;
        };
        auto resolver = [&](const Json& match) {
            if (block) {
                Json rule = match;
                rule["action"] = "reject";
                out.dnsRules.push_back(rule);
                return;
            }
            if (!viaProxy) {
                // как и у своих прямых списков: AAAA не отдаём, дома ipv6 обычно нет
                Json noAaaa = match;
                noAaaa["query_type"] = Json::array({ "AAAA" });
                noAaaa["action"] = "predefined";
                noAaaa["rcode"] = "NOERROR";
                out.dnsRules.push_back(noAaaa);
            }
            Json rule = match;
            rule["server"] = viaProxy ? kDnsRemote : kDnsLocal;
            out.dnsRules.push_back(rule);
        };

        // Синтаксис Xray: geosite:, domain:, full:, regexp:, keyword:, без приставки — подстрока.
        std::vector<std::string> full, suffix, keyword, regex, sets;
        for (const std::string& entry : sites) {
            const std::string lower = text::lower(text::trim(entry));
            auto after = [&](const char* prefix) { return text::trim(text::trim(entry).substr(std::string(prefix).size())); };
            if (text::startsWith(lower, "geosite:")) {
                const std::string tag = source("geosite", text::trim(lower.substr(8)));
                if (!tag.empty()) sets.push_back(tag);
            } else if (text::startsWith(lower, "domain:")) {
                suffix.push_back(text::lower(after("domain:")));
            } else if (text::startsWith(lower, "full:")) {
                full.push_back(text::lower(after("full:")));
            } else if (text::startsWith(lower, "regexp:")) {
                regex.push_back(after("regexp:"));
            } else if (text::startsWith(lower, "keyword:")) {
                keyword.push_back(text::lower(after("keyword:")));
            } else if (lower.find(':') == std::string::npos && !lower.empty()) {
                keyword.push_back(lower);
            }
            // ext:файл:категория и прочее, чего sing-box не выразит, пропускаем
        }
        Json match = Json::object();
        if (!full.empty()) match["domain"] = full;
        if (!suffix.empty()) match["domain_suffix"] = suffix;
        if (!keyword.empty()) match["domain_keyword"] = keyword;
        if (!regex.empty()) match["domain_regex"] = regex;
        if (!match.empty()) {
            out.domainRules.push_back(decide(match));
            resolver(match);
        }
        if (!sets.empty()) {
            Json bySets = Json::object();
            bySets["rule_set"] = sets;
            out.domainRules.push_back(decide(bySets));
            resolver(bySets);
        }

        std::vector<std::string> cidrs, ipSets;
        bool privateNets = false;
        for (const std::string& entry : ips) {
            const std::string lower = text::lower(text::trim(entry));
            if (text::startsWith(lower, "geoip:")) {
                const std::string code = text::trim(lower.substr(6));
                if (code == "private") {
                    privateNets = true;
                } else {
                    const std::string tag = source("geoip", code);
                    if (!tag.empty()) ipSets.push_back(tag);
                }
                continue;
            }
            const std::string value = cidrOf(entry);
            if (!value.empty()) cidrs.push_back(value);
        }
        if (!cidrs.empty()) {
            Json rule = Json::object();
            rule["ip_cidr"] = cidrs;
            out.ipRules.push_back(decide(rule));
        }
        if (!ipSets.empty()) {
            Json rule = Json::object();
            rule["rule_set"] = ipSets;
            out.ipRules.push_back(decide(rule));
        }
        if (privateNets) {
            Json rule = Json::object();
            rule["ip_is_private"] = true;
            out.ipRules.push_back(decide(rule));
        }
    }
    return out;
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

const std::vector<std::string>& yamikoDomains() {
    static const std::vector<std::string> list = { "yamiko.ru" };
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

std::string siteOf(const std::string& host) {
    std::string clean;
    if (!cleanDomain(host, clean)) return std::string();
    // адреса — не сайты: ни ipv4 из одних цифр и точек, ни ipv6 с двоеточиями
    if (clean.find(':') != std::string::npos || clean.find('[') != std::string::npos) return std::string();
    if (clean.find_first_not_of("0123456789.") == std::string::npos) return std::string();
    std::vector<std::string> labels = text::split(clean, '.');
    if (labels.size() < 2 || labels.back().empty()) return std::string();
    size_t keep = 2;
    // Домены второго уровня у национальных зон: bbc.co.uk, site.com.ru, school.msk.ru.
    static const std::set<std::string> secondLevel = { "co", "com", "net", "org", "gov", "edu", "ac",
                                                       "msk", "spb", "or", "ne", "go" };
    if (labels.size() >= 3 && labels.back().size() == 2 && secondLevel.count(labels[labels.size() - 2])) keep = 3;
    if (labels.size() <= keep) return clean;
    std::string out;
    for (size_t i = labels.size() - keep; i < labels.size(); ++i) {
        if (!out.empty()) out.push_back('.');
        out += labels[i];
    }
    return out;
}

bool coveredBy(const std::string& host, const std::string& rule) {
    std::string h, r;
    if (!cleanDomain(host, h) || !cleanDomain(rule, r)) return false;
    return h == r || (h.size() > r.size() && h.compare(h.size() - r.size(), r.size(), r) == 0 &&
                      h[h.size() - r.size() - 1] == '.');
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
        if (!ports.apiSecret.empty()) config["experimental"]["clash_api"]["secret"] = ports.apiSecret;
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

void pinServerAddresses(Json& config, const std::map<std::string, std::vector<std::string>>& addresses) {
    if (addresses.empty()) return;
    auto outbounds = config.find("outbounds");
    if (outbounds == config.end() || !outbounds->is_array()) return;
    // Имя сервера раньше разрешал DNS провайдера связи, а он для доменов VPN-провайдеров
    // молчит или подсовывает заглушку: сервер выглядел мёртвым, хотя был жив. Свой
    // hosts-сервер отвечает адресами, найденными через DoH; имя в SNI и Host не меняется.
    Json predefined = Json::object();
    for (Json& out : *outbounds) {
        if (!out.is_object()) continue;
        auto server = out.find("server");
        if (server == out.end() || !server->is_string()) continue;
        const std::string host = text::lower(server->get<std::string>());
        auto found = addresses.find(host);
        if (found == addresses.end() || found->second.empty()) continue;
        predefined[host] = found->second;
        out["domain_resolver"] = kDnsServers;
    }
    const auto inbounds = config.find("inbounds");
    const bool hasXrayEgress = inbounds != config.end() && inbounds->is_array() &&
        std::any_of(inbounds->begin(), inbounds->end(), [](const Json& inbound) {
            return inbound.value("tag", "") == XrayConfig::kEgressTag;
        });
    if (hasXrayEgress) {
        Json domains = Json::array();
        for (const auto& [host, ips] : addresses) {
            if (ips.size() < 2) continue;
            predefined[host] = ips;
            domains.push_back(host);
        }
        if (!domains.empty()) {
            const char* xrayDirect = "xray-direct";
            Json direct = { { "type", "direct" }, { "tag", xrayDirect }, { "connect_timeout", "1800ms" } };
            direct["domain_resolver"] = { { "server", kDnsServers }, { "strategy", "ipv4_only" } };
            outbounds->push_back(direct);

            // Правило Xray «напрямую» стоит раньше пользовательских маршрутов.
            Json route = { { "inbound", XrayConfig::kEgressTag }, { "network", "tcp" },
                           { "domain", domains }, { "action", "route" }, { "outbound", xrayDirect } };
            Json& rules = config["route"]["rules"];
            if (!rules.is_array()) rules = Json::array();
            rules.insert(rules.begin(), route);
        }
    }

    if (predefined.empty()) return;
    Json hosts = Json::object();
    hosts["type"] = "hosts";
    hosts["tag"] = kDnsServers;
    hosts["predefined"] = predefined;
    Json& dns = config["dns"];
    if (!dns.is_object()) dns = Json::object();
    if (!dns["servers"].is_array()) dns["servers"] = Json::array();
    dns["servers"].push_back(hosts);
}

std::string build(const Proxy& proxy, const Routing& routing, const Settings& settings, const Ports& ports,
                  const std::string& geoDir, const ProfileFiles& profileFiles) {
    Target target;
    target.single = proxy;
    return build(target, routing, settings, ports, geoDir, profileFiles);
}

std::string build(const Target& target, const Routing& routing, const Settings& settings, const Ports& ports,
                  const std::string& geoDir, const ProfileFiles& profileFiles) {
    const Proxy& proxy = target.single;
    // Сервер для Xray без моста: выхода у sing-box для него нет, и молча собирать
    // конфиг без прокси нельзя.
    if (target.group.empty() && proxy.json.is_null()) {
        throw NotSupportedError(proxy.xray.is_null() ? "Сервер не поддерживается" : "Этому серверу нужен Xray");
    }
    // Включён профиль провайдера — сайты и адреса решает он, свои списки сайтов и наборы
    // отдыхают. Правила по программам и yamiko.ru остаются.
    const RoutingProfile* profile = routing.active();
    const ProfileRules fromProfile = profile ? profileRules(*profile, profileFiles) : ProfileRules();

    std::vector<std::string> directDomains;
    std::set<std::string> seen;
    auto addDomain = [&](const std::string& raw) {
        std::string domain;
        if (!cleanDomain(raw, domain)) return;
        if (seen.insert(domain).second) directDomains.push_back(domain);
    };

    // В режиме Only список значит обратное: это единственные сайты, которые идут через
    // туннель. Готовые наборы рф-сайтов там не нужны — напрямую и так идет все остальное.
    // У профиля то же самое значит GlobalProxy=false: всё напрямую, кроме его списков.
    const bool onlyListed = profile ? !profile->globalProxy : routing.siteMode == SiteMode::Only;

    // у каждого режима свой список: в Only это сайты через VPN, в Bypass — мимо
    if (!profile) {
        for (const std::string& d : routing.sites()) addDomain(d);
        if (!onlyListed && routing.directRuSites) {
            for (const std::string& d : ruDomains()) addDomain(d);
        }
        if (!onlyListed && routing.bypassBanks) {
            for (const std::string& d : bankDomains()) addDomain(d);
        }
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
    if (!profile && !onlyListed && routing.directRuSites) {
        for (const GeoSet& set : kRuSites) addGeoSet(set);
    }
    if (!profile && !onlyListed && routing.bypassBanks) {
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
    // Свои адреса имён от провайдера (DnsHosts): мимо любого DNS.
    if (profile && !profile->dnsHosts.empty()) {
        Json predefined = Json::object();
        for (const auto& [name, address] : profile->dnsHosts) predefined[name] = Json::array({ address });
        Json hosts = Json::object();
        hosts["type"] = "hosts";
        hosts["tag"] = kDnsHosts;
        hosts["predefined"] = predefined;
        dnsServers.push_back(hosts);
    }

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
    if (!fromProfile.dnsRules.empty()) {
        if (dns.find("rules") == dns.end()) dns["rules"] = Json::array();
        for (const Json& rule : fromProfile.dnsRules) dns["rules"].push_back(rule);
    }
    if (routing.yamikoViaVpn) {
        // Сайт идёт через туннель, значит и адрес спрашиваем там же, и раньше прямых
        // списков: иначе правило "ru — у местного резолвера" забрало бы его первым.
        Json rule = Json::object();
        rule["domain_suffix"] = yamikoDomains();
        rule["server"] = kDnsRemote;
        if (dns.find("rules") == dns.end()) dns["rules"] = Json::array();
        dns["rules"].insert(dns["rules"].begin(), rule);
    }
    if (profile && !profile->dnsHosts.empty()) {
        Json names = Json::array();
        for (const auto& [name, address] : profile->dnsHosts) names.push_back(name);
        Json rule = Json::object();
        rule["domain"] = names;
        rule["server"] = kDnsHosts;
        if (dns.find("rules") == dns.end()) dns["rules"] = Json::array();
        dns["rules"].insert(dns["rules"].begin(), rule);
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

    // Xray ходит к своим серверам через нас, и раньше всех остальных правил: иначе его
    // соединение к серверу ушло бы в тот же прокси, то есть в сам Xray.
    if (!target.xrayEgress.is_null()) rules.push_back(XrayConfig::egressRule());
    if (!target.xrayRelayEgress.is_null()) {
        rules.push_back(Json{
            { "inbound", XrayConfig::kRelayEgressTag }, { "action", "route" }, { "outbound", kRelayTag }
        });
    }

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

    // Правила программ должны применяться до доменных и IP-списков. Иначе соединение
    // игры к уже известному IP (типичный UDP-трафик CS2/FACEIT) могло сначала попасть
    // под профиль провайдера и уйти в proxy, хотя приложение находится в EXCEPT.
    // Правило не ограничено network, поэтому sing-box применяет его и к TCP, и к UDP.
    // DNS оставляем раньше: его надо перехватить независимо от породившего процесса.
    if (!viaDirect.empty()) rules.push_back(processRule(viaDirect, kDirect));
    if (!viaProxy.empty()) rules.push_back(processRule(viaProxy, LinkParser::kProxyTag));

    // Раньше списков сайтов: этот сайт через VPN в любом режиме. Правила программ
    // намеренно стоят выше: EXCEPT означает полный обход VPN для процесса, включая
    // соединения по IP без доменного имени.
    if (routing.yamikoViaVpn) rules.push_back(domainRule(yamikoDomains(), LinkParser::kProxyTag));

    // Прямые маршруты идут до отсечки ipv6, иначе рф-сайт с AAAA-записью попадал под
    // reject и браузер показывал обрыв соединения вместо страницы.
    if (!directDomains.empty()) {
        rules.push_back(domainRule(directDomains, onlyListed ? LinkParser::kProxyTag : kDirect));
    }
    if (!geoTags.empty()) rules.push_back(ruleSetRule(geoTags, kDirect));
    // Профиль: сначала все правила по именам, потом по адресам — как IPIfNonMatch у Xray.
    for (const Json& rule : fromProfile.domainRules) rules.push_back(rule);
    if (profile && !fromProfile.ipRules.empty() && profile->domainStrategy != "AsIs" &&
        settings.transport == Transport::Proxy) {
        // Через системный прокси приходит имя, а не адрес: чтобы сработали правила по
        // адресам, имя разрешаем — через туннельный DNS, чтобы не светить сайты провайдеру связи.
        Json resolve = Json::object();
        resolve["action"] = "resolve";
        resolve["server"] = kDnsRemote;
        rules.push_back(resolve);
    }
    for (const Json& rule : fromProfile.ipRules) rules.push_back(rule);

    if (!settings.ipv6) {
        // остаток ipv6 режем сразу: иначе браузер долго ждет таймаута, прежде чем пойти по ipv4
        Json noIpv6 = Json::object();
        noIpv6["ip_version"] = 6;
        noIpv6["action"] = "reject";
        rules.push_back(noIpv6);
    }

    Json route = Json::object();
    route["rules"] = rules;
    Json ruleSets = geoSources;
    for (const Json& item : fromProfile.sources) ruleSets.push_back(item);
    if (!ruleSets.empty()) route["rule_set"] = ruleSets;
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
    if (!target.xrayEgress.is_null()) inbounds.push_back(target.xrayEgress);
    if (!target.xrayRelayEgress.is_null()) inbounds.push_back(target.xrayRelayEgress);

    Json config = Json::object();
    config["log"] = log;
    config["dns"] = dns;
    config["inbounds"] = inbounds;

    Json outbounds = Json::array();
    if (!target.group.empty()) {
        // Группа автовыбора. Ядро само меряет задержку до каждого участника через туннель
        // и держит лучшего. Это честнее tcp-пинга, который проверяет только доступность
        // порта, и главное — если сервер отвалится, переключение произойдет само.
        // Участник для Xray, которому не досталось места в мосту, выхода у sing-box не
        // имеет: его пропускаем, а не роняем всю группу пустым выходом.
        std::vector<const GroupMember*> members;
        for (const GroupMember& member : target.group) {
            if (member.proxy.json.is_object()) members.push_back(&member);
        }
        if (members.empty()) throw NotSupportedError("Ни один сервер группы не готов к запуску");
        Json tags = Json::array();
        for (const GroupMember* member : members) tags.push_back(member->tag);

        if (target.failover) {
            // Страховка: выбранный сервер и запасные. Ядро держит того, кого назначили;
            // переключает Vinyl через api, когда проверка связи через сервер не проходит
            // (vpn/Stats). Соединения через замолчавший сервер рвём сразу: они всё равно
            // мертвы, а программы без этого ждали бы свои таймауты.
            Json selector = Json::object();
            selector["type"] = "selector";
            selector["tag"] = LinkParser::kProxyTag;
            selector["outbounds"] = tags;
            selector["default"] = members.front()->tag;
            selector["interrupt_exist_connections"] = true;
            outbounds.push_back(selector);
        } else {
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
        }

        for (const GroupMember* member : members) outbounds.push_back(member->proxy.json);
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
    if (target.relay.json.is_object()) {
        if (target.relay.isEndpoint) {
            auto& endpoints = config["endpoints"];
            if (endpoints.is_null()) endpoints = Json::array();
            endpoints.push_back(target.relay.json);
        } else {
            outbounds.push_back(target.relay.json);
        }
    }
    config["outbounds"] = outbounds;
    config["route"] = route;
    pinServerAddresses(config, ports.serverAddresses);

    // через этот api потом читаем скорость и трафик
    Json clash = Json::object();
    clash["external_controller"] = "127.0.0.1:" + std::to_string(ports.clashApi);
    // Без секрета любая программа на машине читала бы список посещаемых сайтов
    // и могла закрывать соединения. Секрет новый на каждый запуск.
    if (!ports.apiSecret.empty()) clash["secret"] = ports.apiSecret;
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
