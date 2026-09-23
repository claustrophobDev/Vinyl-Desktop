#pragma once

#include <map>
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

struct Server {
    std::string id;
    std::string name;
    Protocol protocol = Protocol::Vless;
    std::string host;
    int port = 0;
    std::string link;
    std::string flag;
    std::string subscriptionId;   // пусто значит добавлен руками
    std::string unsupported;      // не пусто значит ядро такой не умеет (xhttp и подобное)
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
    // в режиме Bypass это сайты мимо VPN, в режиме Only — наоборот, единственные через VPN
    std::vector<std::string> directDomains;
    bool bypassBanks = true;
    bool directRuSites = false;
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
