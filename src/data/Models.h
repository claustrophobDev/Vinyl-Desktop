#pragma once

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

struct Routing {
    AppMode appMode = AppMode::All;
    // на телефоне тут были имена пакетов, тут имена процессов: telegram.exe и так далее
    std::vector<std::string> apps;
    std::vector<std::string> directDomains;
    bool bypassBanks = true;
    bool directRuSites = false;
};

enum class RemoteDns { Cloudflare, Google, Quad9 };

const char* dnsTitle(RemoteDns d);
const char* dnsAddress(RemoteDns d);
const char* dnsKey(RemoteDns d);
bool dnsFromKey(const std::string& key, RemoteDns& out);

struct Settings {
    bool ipv6 = false;
    RemoteDns dns = RemoteDns::Cloudflare;
    bool autoConnect = false;
};

// сервер который выбирается сам по лучшему пингу
inline const char* kAutoServerId = "auto";

struct AppState {
    std::vector<Server> servers;
    std::vector<Subscription> subscriptions;
    std::string selectedId = kAutoServerId;
    Routing routing;
    Settings settings;
};
