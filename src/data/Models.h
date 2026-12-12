#pragma once

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

// внутри везде utf-8, в wstring переводим только на границе с winapi

enum class Protocol { Vless, Vmess, Trojan, Shadowsocks, Hysteria2, Tuic, WireGuard, AnyTls, Hysteria };

const char* protocolLabel(Protocol p);
// имя для json, чтобы файл состояния читался так же как на телефоне
const char* protocolKey(Protocol p);
bool protocolFromKey(const std::string& key, Protocol& out);
// эти по udp, обычным tcp пингом до них не достучаться
bool protocolIsUdp(Protocol p);

struct Proxy;

struct Server {
    std::string id;
    std::string name;
    Protocol protocol = Protocol::Vless;
    std::string host;
    int port = 0;
    std::string link;
    std::string flag;
    std::string subscriptionId;   // пусто значит добавлен руками
    std::string unsupported;      // не пусто значит ядро такой не умеет
    // Не пусто — сервер поднимает Xray рядом с sing-box (REALITY, XHTTP, mKCP и подобное).
    // Значение — подпись транспорта для списка.
    std::string xray;
    // Подпись от провайдера под названием (serverDescription в ссылке): "без рекламы",
    // "для игр" и подобное. Пусто — показываем адрес.
    std::string description;
    // Только для запуска: проверенный транспорт с закреплённым адресом узла.
    std::shared_ptr<const Proxy> directTransport;
};

struct Subscription {
    std::string id;
    std::string name;
    std::string url;
    long long updatedAt = 0;
    long long uploadBytes = 0;
    long long downloadBytes = 0;
    long long totalBytes = 0;
    long long expireAt = 0;
    // Человек переименовал подписку сам: название из ответа панели его больше не затирает.
    bool customName = false;
    // Что панель сообщает о себе в заголовках. Провайдеру это канал к пользователю,
    // а пользователю — понятно, куда идти, когда "не работает".
    int updateHours = 0;          // profile-update-interval, 0 — панель не указала
    std::string supportUrl;       // support-url
    std::string webPageUrl;       // profile-web-page-url
    std::string announce;         // announce: короткое объявление панели
    // Запасной адрес (fallback-url): если основной не ответил. Основной не меняет.
    std::string fallbackUrl;
    // Куда вести по кнопке "Продлить" (sub-expire-button-link).
    std::string renewUrl;
    // Инфоблок провайдера (sub-info-*): цвет red/green/blue, текст и кнопка.
    std::string infoColor;
    std::string infoText;
    std::string infoButtonText;
    std::string infoButtonLink;
};

// Ссылка из ответа панели, которую можно открыть щелчком. Только веб и Telegram:
// произвольная схема из чужого заголовка могла бы запустить что угодно на машине.
bool isOpenableLink(const std::string& url);

// Профиль маршрутов в формате Happ: провайдер присылает его ссылкой happ://routing/...,
// заголовком routing или строкой в подписке. Пока он включён, сайты и адреса решает он,
// а свои списки сайтов Vinyl отдыхают. Правила по программам остаются за человеком.
struct RoutingProfile {
    std::string name;
    // true — всё через VPN, кроме прямых списков; false — всё напрямую, кроме списков через VPN
    bool globalProxy = true;
    // порядок правил: блокировка, прокси, напрямую — в любой перестановке
    std::string routeOrder = "block-proxy-direct";
    // IPIfNonMatch, AsIs или IPOnDemand: по каким правилам смотреть адрес, а не имя
    std::string domainStrategy = "IPIfNonMatch";
    std::string geositeUrl;
    std::string geoipUrl;
    // Записи в синтаксисе Xray: geosite:категория, domain:, full:, regexp:, keyword:,
    // просто имя; в списках адресов — CIDR и geoip:код.
    std::vector<std::string> directSites, directIp, proxySites, proxyIp, blockSites, blockIp;
    std::map<std::string, std::string> dnsHosts;   // имя → адрес, мимо любого DNS
    long long lastUpdated = 0;
    // Подписка, из которой пришёл. Пусто — добавлен руками. Профиль подписки уходит вместе с ней.
    std::string subscriptionId;
};

enum class AppMode { All, Only, Except };

const char* appModeKey(AppMode m);
bool appModeFromKey(const std::string& key, AppMode& out);

// Что делать со списком сайтов. Bypass — обычный режим: всё через VPN, а эти мимо.
// Only — наоборот: всё напрямую, через VPN только они. Для России второе ходовее:
// быстрее и заметно меньше трафика гоняется через сервер.
enum class SiteMode { Bypass, Only };

const char* siteModeKey(SiteMode m);
bool siteModeFromKey(const std::string& key, SiteMode& out);

struct Routing {
    AppMode appMode = AppMode::All;
    SiteMode siteMode = SiteMode::Bypass;
    // на телефоне тут были имена пакетов, тут имена процессов: telegram.exe и так далее
    std::vector<std::string> apps;
    // Списков два, у каждого режима свой. Раньше список был один и при смене режима
    // менял смысл: сайт, который человек пустил мимо VPN, вдруг начинал идти через него.
    // Bypass: эти сайты мимо VPN.
    std::vector<std::string> directDomains;
    // Only: только эти сайты через VPN.
    std::vector<std::string> proxyDomains;
    bool bypassBanks = true;
    bool directRuSites = false;
    // yamiko.ru и все его поддомены (staff.yamiko.ru и так далее) всегда через VPN, в любом
    // режиме: и когда российские сайты напрямую, и когда через VPN только список.
    bool yamikoViaVpn = true;
    // Профили маршрутов от провайдеров и какой из них включён (по имени; пусто — ни один).
    std::vector<RoutingProfile> profiles;
    std::string activeProfile;

    // включённый профиль или nullptr
    const RoutingProfile* active() const {
        for (const RoutingProfile& profile : profiles) {
            if (!activeProfile.empty() && profile.name == activeProfile) return &profile;
        }
        return nullptr;
    }

    // список, который действует в текущем режиме сайтов
    std::vector<std::string>& sites() { return siteMode == SiteMode::Only ? proxyDomains : directDomains; }
    const std::vector<std::string>& sites() const { return siteMode == SiteMode::Only ? proxyDomains : directDomains; }
};

// Чем ловим трафик. Туннель заворачивает вообще все, но для своего сетевого адаптера
// нужны права администратора. Системный прокси работает без прав, зато его видят
// только те программы, которые уважают настройки прокси винды.
enum class Transport { Tunnel, Proxy };

const char* transportKey(Transport t);
bool transportFromKey(const std::string& key, Transport& out);

// Чем сортируем список серверов. Default — как прислала панель: там свой порядок,
// и людям, которые к нему привыкли, ломать его не надо.
enum class ServerSort { Default, Ping, Name, Country };

const char* serverSortKey(ServerSort s);
bool serverSortFromKey(const std::string& key, ServerSort& out);

// Порядок строк: избранные всегда сверху, остальные по выбранному признаку.
// pings: id -> миллисекунды, ноль и отрицательные значения означают "не ответил".
void sortServers(const std::vector<Server>& servers, std::vector<size_t>& indexes, ServerSort mode,
                 const std::map<std::string, int>& pings, const std::set<std::string>& favorites);

// Сколько запасных серверов держим за выбранным (страховка).
inline constexpr size_t kFailoverBackups = 4;

// Имя узла без транспорта: «Japan #3 XHTTP», «Japan #3» и «Japan #3 🛟 Резерв» — один
// узел. По нему находим соседей, на которые стоит уйти первыми.
std::string serverBaseName(const std::string& name);

using ServerAddresses = std::map<std::string, std::vector<std::string>>;

// Сначала запасные с другими адресами, затем варианты на уже выбранных адресах.
std::vector<size_t> failoverOrder(const std::vector<Server>& servers, const Server& primary,
                                  const std::map<std::string, int>& pings, size_t limit,
                                  const ServerAddresses& addresses = {});

enum class RemoteDns { Cloudflare, Google, Quad9, Custom };

const char* dnsTitle(RemoteDns d);
const char* dnsAddress(RemoteDns d);
const char* dnsKey(RemoteDns d);
bool dnsFromKey(const std::string& key, RemoteDns& out);

struct Settings {
    Transport transport = Transport::Tunnel;
    ServerSort sort = ServerSort::Default;
    bool ipv6 = false;
    RemoteDns dns = RemoteDns::Cloudflare;
    std::string customDnsUrl;
    // Пусто — выбор ядра; иначе точное имя интерфейса Windows, выбранное человеком.
    std::string outboundInterface;
    bool autoConnect = false;
    // пока туннель поднимается заново, не выпускать трафик мимо него
    bool killSwitch = false;
    // Страховка: выбранный сервер перестал пропускать трафик — уходим на запасной без
    // переподключения и возвращаемся, когда основной оживёт. Блокировки сейчас «мигают»:
    // сервер то отвечает, то нет, и ждать его или переключаться руками незачем.
    bool failover = true;
    std::map<std::string, std::string> relays;
    // "original" — Фиалка, "sakura" — Сакура. Остальные ключи открываются как Фиалка.
    std::string theme = "original";
    // Движение лепестков и бликов в «Сакуре».
    bool themeMotion = true;
};

// сервер который выбирается сам по лучшему пингу
inline const char* kAutoServerId = "auto";

struct AppState {
    std::vector<Server> servers;
    std::vector<Subscription> subscriptions;
    std::string selectedId = kAutoServerId;
    // последний сервер, на котором туннель реально поднялся. на холодном старте
    // автовыбор берет его: пингов еще нет, а первый в списке бывает и самый медленный
    std::string lastConnectedId;
    // id серверов, которые человек пометил звездочкой. живут отдельно от самих серверов,
    // потому что список при обновлении подписки пересобирается заново
    std::set<std::string> favorites;
    Routing routing;
    Settings settings;
};
