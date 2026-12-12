// гоняет ссылки через парсер и складывает конфиги в файлы, дальше их жует sing-box check

#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>

#include "app/Env.h"
#include "app/GeoFiles.h"
#include "app/Log.h"
#include "app/Paths.h"
#include "core/Errors.h"
#include "core/GeoDat.h"
#include "core/LinkParser.h"
#include "core/Qr.h"
#include "core/RoutingProfile.h"
#include "core/SingBoxConfig.h"
#include "core/Text.h"
#include "core/XrayConfig.h"
#include "data/Models.h"
#include "data/Storage.h"
#include "net/Http.h"
#include "net/Ping.h"
#include "net/Update.h"
#include "net/Host.h"
#include "vpn/DelayTest.h"
#include "vpn/ServerAddresses.h"
#include "vpn/Tunnel.h"
#include "vpn/Stats.h"
#include "vpn/XraySidecar.h"

namespace {

struct Sample {
    const char* file;
    const char* link;
};

// ссылки выдуманные, важен только формат
// но ключи подделать нельзя: ядро декодирует их из base64 и требует ровно 32 байта,
// иначе ловим invalid public_key еще на проверке конфига
const Sample kSamples[] = {
    { "vless-reality",
      "vless://11111111-2222-3333-4444-555555555555@example.com:443"
      "?type=tcp&security=reality&flow=xtls-rprx-vision&fp=chrome"
      "&pbk=0123456789abcdefghijklmnopqrstuvwxyzABCDEFG&sid=abcd1234&sni=www.microsoft.com#%F0%9F%87%A9%F0%9F%87%AA%20Germany" },

    { "vless-ws-tls",
      "vless://11111111-2222-3333-4444-555555555555@example.com:443"
      "?type=ws&security=tls&path=%2Fvinyl%3Fed%3D2048&host=cdn.example.com&sni=cdn.example.com#Netherlands%20NL" },

    { "vless-grpc",
      "vless://11111111-2222-3333-4444-555555555555@example.com:443"
      "?type=grpc&security=tls&serviceName=grpcvinyl&fp=firefox#Finland" },

    // у vmess внутри base64 лежит обычный json
    { "vmess-ws",
      "vmess://eyJ2IjoiMiIsInBzIjoiVG9reW8iLCJhZGQiOiJleGFtcGxlLmNvbSIsInBvcnQiOiI0NDMiLCJpZCI6IjExMTExMTExLTIyMjItMzMzMy00NDQ0LTU1NTU1NTU1NTU1NSIsImFpZCI6IjAiLCJuZXQiOiJ3cyIsImhvc3QiOiJjZG4uZXhhbXBsZS5jb20iLCJwYXRoIjoiL3ZtIiwidGxzIjoidGxzIn0=" },

    { "trojan",
      "trojan://secret-password@example.com:443?sni=example.com&type=tcp#Paris%20FR" },

    // ss://base64(aes-256-gcm:password)@host:port
    { "shadowsocks",
      "ss://YWVzLTI1Ni1nY206c2VjcmV0LXBhc3N3b3Jk@example.com:8388#Singapore" },

    { "hysteria2",
      "hysteria2://secret-password@example.com:443?sni=example.com&obfs=salamander&obfs-password=qwerty&mport=20000-30000#Istanbul%20TR" },

    { "tuic",
      "tuic://11111111-2222-3333-4444-555555555555:secret@example.com:443?congestion_control=bbr&udp_relay_mode=native&sni=example.com#Seoul" },

    { "wireguard",
      "wireguard://aGVsbG8td29ybGQtcHJpdmF0ZS1rZXktc3RyaW5nMTI%3D@example.com:51820"
      "?publickey=aGVsbG8td29ybGQtcHVibGljLWtleS1zdHJpbmcxMjM%3D&address=10.7.0.2%2F32&reserved=1,2,3&mtu=1408#Amsterdam" },

    { "anytls",
      "anytls://secret-password@example.com:443?sni=example.com&insecure=1#Oslo%20NO" },

    { "hysteria1",
      "hysteria://example.com:443?auth=secret-password&peer=example.com&upmbps=50&downmbps=200&obfs=qwerty#Madrid%20ES" },
};

// Варианты маршрутов и настроек проверяем на сервере самого sing-box: REALITY теперь
// уходит в Xray, и без моста его конфиг не собрать.
const char* const kRoutingSample = kSamples[1].link;

bool writeFile(const std::string& path, const std::string& text) {
    std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << text;
    return (bool)out;
}

Routing routingFor(AppMode mode) {
    Routing routing;
    routing.appMode = mode;
    routing.apps = { "telegram.exe", "chrome.exe" };
    routing.directDomains = { "https://Gosuslugi.RU/path", "*.sber.ru" };
    routing.bypassBanks = true;
    routing.directRuSites = true;
    return routing;
}

int dump(const std::string& dir, const std::string& name, const std::string& link,
         const Routing& routing, const Settings& settings) {
    Server server;
    if (!LinkParser::toServer(link, "", server)) {
        printf("  %-22s ССЫЛКА НЕ РАЗОБРАНА\n", name.c_str());
        return 1;
    }
    try {
        Proxy proxy = LinkParser::toProxy(link);
        // геопапку подставляем настоящую: так в конфиге появляется initial_path,
        // без которого ядро не стартует, когда наборы не скачались
        std::string config = SingBoxConfig::build(proxy, routing, settings, SingBoxConfig::Ports(),
                                                  text::narrow(paths::geoDir()));
        std::string path = dir + "\\" + name + ".json";
        if (!writeFile(path, config)) {
            printf("  %-22s НЕ ЗАПИСАЛСЯ ФАЙЛ\n", name.c_str());
            return 1;
        }
        printf("  %-22s %s:%d  флаг %s  ->  %s.json\n", name.c_str(),
               server.host.c_str(), server.port, server.flag.c_str(), name.c_str());
        return 0;
    } catch (const NotSupportedError& e) {
        printf("  %-22s не поддерживается: %s\n", name.c_str(), e.what());
        return 0;
    } catch (const std::exception& e) {
        printf("  %-22s ОШИБКА: %s\n", name.c_str(), e.what());
        return 1;
    }
}

} // namespace

// проверка подписки живьем: что ответил сервер и сколько серверов удалось разобрать
static int checkSubscription(const std::string& url) {
    printf("тянем подписку...\n");
    http::Response response = http::get(url, nullptr, 20000, http::RequestProfile::Subscription);
    printf("  код ответа:   %d\n", response.status);
    if (!response.error.empty()) printf("  ошибка:       %s\n", response.error.c_str());
    printf("  тело:         %zu байт\n", response.body.size());

    std::string head = response.body.substr(0, 90);
    for (char& c : head) {
        if (c == '\r' || c == '\n') c = ' ';
    }
    printf("  начало тела:  %s\n", head.c_str());

    const std::string& title = response.headers["profile-title"];
    const std::string& info = response.headers["subscription-userinfo"];
    if (!title.empty()) printf("  profile-title: %s\n", title.c_str());
    if (!info.empty()) printf("  трафик:        %s\n", info.c_str());

    if (!response.ok) return 1;

    // тело кладем рядом, чтобы можно было посмотреть глазами что прислала панель
    if (writeFile("sub-body.txt", response.body)) printf("  тело сохранено: sub-body.txt\n");

    std::vector<Server> servers = LinkParser::parseSubscription(response.body, "test");
    printf("  разобрано серверов: %zu\n", servers.size());
    if (servers.empty()) return 1;

    size_t bad = 0;
    for (const Server& s : servers) {
        if (!s.unsupported.empty()) bad++;
    }
    printf("  из них ядру не по зубам: %zu\n", bad);

    // первый рабочий сервер сразу превращаем в конфиг, чтобы было что скормить sing-box check
    for (const Server& s : servers) {
        if (!s.unsupported.empty()) continue;
        try {
            std::string config = SingBoxConfig::build(LinkParser::toProxy(s.link), Routing(), Settings());
            if (writeFile("sub-first.json", config)) printf("  конфиг первого сервера: sub-first.json\n");
        } catch (const std::exception& e) {
            printf("  конфиг не собрался: %s\n", e.what());
        }
        break;
    }

    // пингуем первые несколько, заодно проверяем что сам пинг работает
    size_t show = servers.size() < 8 ? servers.size() : 8;
    std::vector<Server> sample(servers.begin(), servers.begin() + show);

    std::mutex guard;
    std::map<std::string, int> results;
    printf("\n  пинг первых %zu:\n", show);
    ping::all(sample, [&](std::string id, int ms) {
        std::lock_guard<std::mutex> lock(guard);
        results[id] = ms;
    });

    for (const Server& s : sample) {
        std::string ms = "нет ответа";
        auto it = results.find(s.id);
        if (it != results.end()) {
            if (it->second == ping::kUdp) ms = "udp";
            else if (it->second > 0) ms = std::to_string(it->second) + " мс";
        }
        printf("    %s %-30s %-12s %-24s %s\n", s.flag.c_str(), s.name.c_str(),
               protocolLabel(s.protocol), (s.host + ":" + std::to_string(s.port)).c_str(), ms.c_str());
    }
    return 0;
}

// поднимает настоящий туннель и гасит его. нужны права администратора
static int checkVpn(const std::string& link, int seconds) {
    paths::ensureDataDir();
    applog::open();

    Server server;
    if (!LinkParser::toServer(link, "", server)) {
        printf("ссылку не разобрать\n");
        return 2;
    }
    if (!server.unsupported.empty()) {
        printf("такой сервер ядро не умеет: %s\n", server.unsupported.c_str());
        return 2;
    }
    printf("сервер: %s  %s:%d\n", server.name.c_str(), server.host.c_str(), server.port);

    Tunnel core;
    Routing routing;
    Settings settings;

    if (!core.start(server, routing, settings)) {
        printf("не поднялось: %s\n", core.message().c_str());
        return 1;
    }
    printf("ядро запущено, держим %d секунд\n", seconds);

    TrafficStats stats;
    stats.start(core.apiPort(), core.apiSecret());
    for (int i = 0; i < seconds; i++) {
        Sleep(1000);
        if (core.state() != VpnState::Running) {
            printf("ядро отвалилось на %d секунде: %s\n", i + 1, core.message().c_str());
            stats.stop();
            core.stop();
            return 1;
        }
    }
    printf("прокачано: вниз %lld, вверх %lld\n", stats.downTotal(), stats.upTotal());
    // та же проверка связи, что видит человек на главном экране
    if (stats.latency() > 0) printf("связь через сервер: %d мс\n", stats.latency());
    else printf("связь через сервер не подтверждена (%d неудачных проверок)\n", stats.failures());
    stats.stop();

    printf("останавливаем...\n");
    ULONGLONG started = GetTickCount64();
    core.stop();
    printf("остановилось за %llu мс\n", GetTickCount64() - started);

    applog::close();
    return 0;
}

// проверяет только запуск и остановку ядра. tun не поднимается, маршруты системы не трогаются,
// поэтому и права администратора не нужны
static int checkStop() {
    paths::ensureDataDir();

    // в свежем клоне ядра рядом нет, тогда просто пропускаем тест
    if (GetFileAttributesW(paths::coreExe().c_str()) == INVALID_FILE_ATTRIBUTES) {
        printf("рядом нет core/sing-box.exe, пропускаем\n");
        return 2;
    }
    applog::open();

    // Порты подбираем: рядом может работать настоящий Vinyl или чужой клиент.
    const int apiPort = net::freePort(SingBoxConfig::kClashApiPort, SingBoxConfig::kPortRange);
    const int inPort = net::freePort(18080, 20);
    if (apiPort == 0 || inPort == 0) {
        printf("не нашлось свободных портов, пропускаем\n");
        return 2;
    }

    std::string config =
        R"({"log":{"level":"warn","timestamp":false},)"
        R"("dns":{"servers":[{"type":"local","tag":"local"}],"final":"local"},)"
        R"("inbounds":[{"type":"mixed","tag":"in","listen":"127.0.0.1","listen_port":)" +
        std::to_string(inPort) + R"(}],)"
        R"("outbounds":[{"type":"direct","tag":"direct"}],)"
        R"("route":{"final":"direct","default_domain_resolver":"local"},)"
        R"("experimental":{"clash_api":{"external_controller":"127.0.0.1:)" +
        std::to_string(apiPort) + R"("}}})";

    Tunnel core;
    if (!core.startWithConfig(config, true, apiPort)) {
        printf("ядро не запустилось: %s\n", core.message().c_str());
        return 1;
    }
    printf("ядро работает, порты %d и %d\n", inPort, apiPort);

    // Запуск обязан возвращаться только когда ядро действительно готово: раз start
    // отдал управление, его api должен отвечать прямо сейчас, без всякого ожидания.
    const std::string probe = "http://127.0.0.1:" + std::to_string(apiPort) + "/version";
    if (!http::get(probe, nullptr, 1000).ok) {
        printf("ядро сказало что поднялось, но api молчит\n");
        core.stop();
        return 1;
    }
    printf("api ответил сразу после запуска\n");
    Sleep(2000);
    if (core.state() != VpnState::Running) {
        printf("ядро умерло само: %s\n", core.message().c_str());
        core.stop();
        return 1;
    }

    ULONGLONG started = GetTickCount64();
    core.stop();
    ULONGLONG spent = GetTickCount64() - started;

    bool graceful = core.stoppedGracefully();
    std::string verdict = "остановка заняла " + std::to_string(spent) + " мс: " +
                          (graceful ? "закрылось само по ctrl+break" : "пришлось прибивать");
    printf("%s\n", verdict.c_str());

    // на время ctrl+break консоль отцепляется, поэтому дублируем вывод в файл
    std::ofstream out(paths::dataDir() + L"\\stoptest.txt", std::ios::binary | std::ios::trunc);
    out << verdict << "\n";

    applog::close();
    return graceful ? 0 : 1;
}

// Живое ядро без API не должно становиться «подключённым». Конфиг слушает только
// localhost: системный прокси, адаптеры и маршруты рабочей машины не меняются.
static int checkReadiness() {
    paths::ensureDataDir();
    if (GetFileAttributesW(paths::coreExe().c_str()) == INVALID_FILE_ATTRIBUTES) {
        printf("рядом нет core/sing-box.exe, пропускаем\n");
        return 2;
    }
    const int apiPort = net::freePort(SingBoxConfig::kClashApiPort, SingBoxConfig::kPortRange);
    const int inPort = net::freePort(18080, 20);
    if (apiPort == 0 || inPort == 0) {
        printf("не нашлось свободных портов, пропускаем\n");
        return 2;
    }
    applog::open();

    const std::string common =
        R"({"log":{"level":"warn","timestamp":false},)"
        R"("inbounds":[{"type":"mixed","listen":"127.0.0.1","listen_port":)" +
        std::to_string(inPort) + R"(}],"outbounds":[{"type":"direct","tag":"direct"}],)"
        R"("route":{"final":"direct"})";
    const std::string silent = common + "}";
    const std::string ready = common +
        R"(,"experimental":{"clash_api":{"external_controller":"127.0.0.1:)" +
        std::to_string(apiPort) + R"("}}})";

    Tunnel core;
    int runningEvents = 0;
    core.onState([&](VpnState state, const std::string&) {
        if (state == VpnState::Running) ++runningEvents;
    });
    bool ok = true;
    DWORD handlesBefore = 0;
    DWORD handlesAfter = 0;
    // Первый круг прогревает WinHTTP, второй проверяет повторный отказ того же
    // объекта. Между отказами успешный старт доказывает, что ресурсы освобождены.
    for (int cycle = 0; cycle < 2 && ok; ++cycle) {
        runningEvents = 0;
        const ULONGLONG started = GetTickCount64();
        const bool connected = core.startWithConfig(silent, true, apiPort);
        const ULONGLONG spent = GetTickCount64() - started;
        const bool timedOut = spent >= 8000 && spent < 20000;
        const bool truthful = !connected && core.state() == VpnState::Error &&
                              runningEvents == 0 && !core.message().empty();
        const bool cleaned = core.stoppedGracefully() && net::freePort(inPort, 1) == inPort;
        if (!timedOut || !truthful || !cleaned) {
            printf("ошибка readiness: круг %d, %llu мс, truthful=%d, cleaned=%d\n",
                   cycle + 1, spent, truthful, cleaned);
            ok = false;
            break;
        }
        if (!core.startWithConfig(ready, true, apiPort) || core.state() != VpnState::Running) {
            printf("после таймаута ядро не удалось запустить повторно: %s\n", core.message().c_str());
            ok = false;
            break;
        }
        core.stop();
        if (!core.stoppedGracefully() || net::freePort(inPort, 1) != inPort) {
            printf("повторный запуск оставил занятый порт или не закрылся сам\n");
            ok = false;
            break;
        }
        // Закрытие асинхронных запросов завершается последними callbacks WinHTTP.
        Sleep(100);
        if (cycle == 0) GetProcessHandleCount(GetCurrentProcess(), &handlesBefore);
        else GetProcessHandleCount(GetCurrentProcess(), &handlesAfter);
    }
    core.stop();
    if (handlesBefore && handlesAfter > handlesBefore + 2) {
        printf("после повторного таймаута выросло число хендлов: %lu -> %lu\n",
               static_cast<unsigned long>(handlesBefore), static_cast<unsigned long>(handlesAfter));
        ok = false;
    }
    const std::string verdict = ok ? "readiness: таймаут не выдаётся за подключение, повторный запуск работает"
                                   : "readiness: проверка не прошла";
    printf("%s\n", verdict.c_str());
    std::ofstream out(paths::dataDir() + L"\\readiness-test.txt", std::ios::binary | std::ios::trunc);
    out << verdict << "\nхендлы: " << handlesBefore << " -> " << handlesAfter << "\n";
    applog::close();
    return ok ? 0 : 1;
}

// Api ядра закрыт секретом: без него не отвечает, с ним отвечает, и проверка связи
// через туннель (тот же код, что у главного экрана) получает задержку. С флагом
// internet задержка обязательна; без него сеть машины на результат не влияет.
static int checkApiSecret(bool internet) {
    paths::ensureDataDir();
    if (GetFileAttributesW(paths::coreExe().c_str()) == INVALID_FILE_ATTRIBUTES) {
        printf("рядом нет core/sing-box.exe, пропускаем\n");
        return 2;
    }
    const int apiPort = net::freePort(SingBoxConfig::kClashApiPort, SingBoxConfig::kPortRange);
    if (apiPort == 0) {
        printf("не нашлось свободного порта, пропускаем\n");
        return 2;
    }
    applog::open();
    const std::string secret = "test-secret-0123456789abcdef";
    // Выход наружу напрямую, но с тегом proxy: проверка связи стучится именно в него.
    const std::string config =
        R"({"log":{"level":"warn","timestamp":false},)"
        R"("dns":{"servers":[{"type":"local","tag":"local"}],"final":"local"},)"
        R"("outbounds":[{"type":"direct","tag":"proxy"}],)"
        R"("route":{"final":"proxy","default_domain_resolver":"local"},)"
        R"("experimental":{"clash_api":{"external_controller":"127.0.0.1:)" +
        std::to_string(apiPort) + R"(","secret":")" + secret + R"("}}})";

    Tunnel core;
    bool ok = core.startWithConfig(config, true, apiPort, secret);
    if (!ok) printf("ядро с секретом не подтвердило готовность: %s\n", core.message().c_str());
    const std::string version = "http://127.0.0.1:" + std::to_string(apiPort) + "/version";
    if (ok && http::get(version, nullptr, 2000).ok) {
        printf("api отвечает без секрета\n");
        ok = false;
    }
    if (ok && http::get(version, nullptr, 2000, http::RequestProfile::General, "wrong").ok) {
        printf("api отвечает с чужим секретом\n");
        ok = false;
    }
    if (ok && !http::get(version, nullptr, 2000, http::RequestProfile::General, secret).ok) {
        printf("api не отвечает с верным секретом\n");
        ok = false;
    }
    if (ok) {
        TrafficStats stats;
        stats.start(apiPort, secret);
        const ULONGLONG deadline = GetTickCount64() + 15000;
        while (GetTickCount64() < deadline && stats.latency() == 0 && stats.failures() == 0) Sleep(100);
        if (stats.latency() > 0) printf("проверка связи: %d мс\n", stats.latency());
        else printf("проверка связи не прошла (%d), сеть машины недоступна?\n", stats.failures());
        if (internet && stats.latency() <= 0) ok = false;
        stats.stop();
    }
    core.stop();
    applog::close();
    printf("%s\n", ok ? "секрет api: работает" : "секрет api: проверка не прошла");
    return ok ? 0 : 1;
}

// Проверка серверов отдельным ядром. Без аргументов — на заведомо мёртвых адресах:
// конфиг принят, ответы пришли, ядро-проверялка не осталось висеть. Со ссылками —
// живой замер, как в программе.
static int checkDelay(const std::vector<std::string>& links) {
    paths::ensureDataDir();
    if (GetFileAttributesW(paths::coreExe().c_str()) == INVALID_FILE_ATTRIBUTES) {
        printf("рядом нет core/sing-box.exe, пропускаем\n");
        return 2;
    }
    applog::open();
    std::vector<Server> servers;
    const bool live = !links.empty();
    std::vector<std::string> source = links;
    if (!live) {
        // порт 9 на loopback никто не слушает: ответа быть не может, и сеть машины не нужна
        source = { "trojan://password@127.0.0.1:9#dead-trojan", "ss://YWVzLTI1Ni1nY206cGFzcw@127.0.0.1:9#dead-ss",
                   "hysteria2://password@127.0.0.1:9?sni=example.com#dead-hy2" };
    }
    for (const std::string& link : source) {
        Server server;
        if (LinkParser::toServer(link, "", server)) servers.push_back(server);
    }
    std::mutex mutex;
    std::map<std::string, int> results;
    std::vector<std::string> fallback;
    const ULONGLONG started = GetTickCount64();
    delaytest::Options options;
    options.timeoutMs = live ? 5000 : 1500;
    delaytest::run(servers, [&](const std::string& id, int ms) {
        std::lock_guard<std::mutex> lock(mutex);
        results[id] = ms;
    }, [&](const std::vector<Server>& rest) {
        std::lock_guard<std::mutex> lock(mutex);
        for (const Server& server : rest) fallback.push_back(server.id);
    }, nullptr, options);
    const ULONGLONG spent = GetTickCount64() - started;
    for (const Server& server : servers) {
        auto it = results.find(server.id);
        printf("  %-20s %s\n", server.name.c_str(),
               it == results.end() ? "без ответа ядра" : it->second > 0 ? (std::to_string(it->second) + " мс").c_str() : "не прошёл");
    }
    printf("замер занял %llu мс, по TCP пришлось проверить: %zu\n", spent, fallback.size());
    applog::close();
    if (live) return results.size() + fallback.size() == servers.size() ? 0 : 1;
    // мёртвые адреса: каждый получил ответ "не прошёл", никого не пришлось отдавать TCP-пингу
    bool ok = servers.size() == source.size() && fallback.empty() && results.size() == servers.size();
    for (const auto& [id, ms] : results) ok = ok && ms == delaytest::kDead;
    ok = ok && spent < 20000;
    printf("%s\n", ok ? "проверка серверов: работает" : "проверка серверов: не прошла");
    return ok ? 0 : 1;
}

// Много кругов подряд: человек щёлкает переподключением, программа сама поднимает
// туннель после обрывов и после сна. Ищем залипания и утечку хендлов на ядре.
static int checkStress(int cycles) {
    paths::ensureDataDir();
    if (GetFileAttributesW(paths::coreExe().c_str()) == INVALID_FILE_ATTRIBUTES) {
        printf("рядом нет core/sing-box.exe, пропускаем\n");
        return 2;
    }
    applog::open();

    const int apiPort = net::freePort(SingBoxConfig::kClashApiPort, SingBoxConfig::kPortRange);
    const int inPort = net::freePort(18080, 20);
    if (apiPort == 0 || inPort == 0) {
        printf("не нашлось свободных портов, пропускаем\n");
        return 2;
    }

    const std::string config =
        R"({"log":{"level":"warn","timestamp":false},)"
        R"("dns":{"servers":[{"type":"local","tag":"local"}],"final":"local"},)"
        R"("inbounds":[{"type":"mixed","tag":"in","listen":"127.0.0.1","listen_port":)" +
        std::to_string(inPort) + R"(}],)"
        R"("outbounds":[{"type":"direct","tag":"direct"}],)"
        R"("route":{"final":"direct","default_domain_resolver":"local"},)"
        R"("experimental":{"clash_api":{"external_controller":"127.0.0.1:)" +
        std::to_string(apiPort) + R"("}}})";

    // Первый круг прогревает пулы winhttp и подтягивает драйверы, поэтому точку отсчета
    // берем после него: иначе за утечку примешь обычный разогрев.
    DWORD handlesBefore = 0;

    Tunnel core;
    int killed = 0;
    ULONGLONG slowest = 0;
    for (int i = 1; i <= cycles; i++) {
        if (!core.startWithConfig(config, true, apiPort)) {
            printf("круг %d: ядро не поднялось: %s\n", i, core.message().c_str());
            applog::close();
            return 1;
        }
        const ULONGLONG started = GetTickCount64();
        core.stop();
        const ULONGLONG spent = GetTickCount64() - started;
        if (spent > slowest) slowest = spent;
        if (!core.stoppedGracefully()) killed++;
        if (core.state() != VpnState::Stopped) {
            printf("круг %d: после остановки состояние не Stopped\n", i);
            applog::close();
            return 1;
        }
        if (i == 1) GetProcessHandleCount(GetCurrentProcess(), &handlesBefore);
    }

    DWORD handlesAfter = 0;
    GetProcessHandleCount(GetCurrentProcess(), &handlesAfter);
    const long long leaked = (long long)handlesAfter - (long long)handlesBefore;

    printf("кругов %d, самая долгая остановка %llu мс, прибивать пришлось %d раз\n",
           cycles, slowest, killed);
    printf("хендлов после первого круга %lu, в конце %lu\n", (unsigned long)handlesBefore, (unsigned long)handlesAfter);
    applog::close();

    // пара хендлов туда-сюда это нормально, а вот рост почти на каждом круге — уже течь
    if (leaked > cycles / 2) {
        printf("похоже на утечку хендлов\n");
        return 1;
    }
    return killed == 0 ? 0 : 1;
}

// --- Xray рядом с sing-box ---

namespace {

const char* kXrayUuid = "0f1e2d3c-4b5a-6978-8796-a5b4c3d2e1f0";
// Ключи настоящие по формату: Xray проверяет их уже при разборе конфига.
// Сгенерированы самим Xray: xray x25519 и xray vlessenc.
const char* kRealityPassword = "9qL4gG6hiIvyM0EXhbYXaf8pf5t8eYNIC9pFVovbTWs";
// Пара для живого сервера REALITY на loopback.
const char* kRealityLivePrivateKey = "KKLd9rnTsnQ7DstGgHTcBf9wPDnhFbDdwavNXG7YJGk";
const char* kRealityLivePassword = "QgNvL1CAS1RKA3EXs3jbD0t4r2p_mzggzq6oxvdGp2w";
const char* kVlessEncryption = "mlkem768x25519plus.native.0rtt.zNJsEUf0AkzkTc0BC9DIFkCNEBDyOK9bm7EsOSm0njI";
const char* kVlessDecryption = "mlkem768x25519plus.native.600s.aJxa0LD_8yt7piycA7hbk8m9vzqc0YxopKSivkpSQH8";

std::string vmessLink(const std::string& host, int port, const std::string& net, const std::string& path,
                      const std::string& mode, const std::string& tls) {
    Json v = Json::object();
    v["v"] = "2";
    v["ps"] = "vmess-" + net;
    v["add"] = host;
    v["port"] = std::to_string(port);
    v["id"] = kXrayUuid;
    v["aid"] = "0";
    v["net"] = net;
    v["path"] = path;
    v["mode"] = mode;
    v["tls"] = tls;
    return "vmess://" + text::toBase64(v.dump());
}

// Запуск утилиты с выводом в файл: так видно, что ответил настоящий Xray или sing-box.
int runTool(const std::wstring& exe, const std::wstring& args, const std::wstring& logPath, std::string& output) {
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    HANDLE log = CreateFileW(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) return -1;
    std::wstring line = L"\"" + exe + L"\" " + args;
    std::vector<wchar_t> mutableLine(line.begin(), line.end());
    mutableLine.push_back(L'\0');
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = log;
    si.hStdError = log;
    PROCESS_INFORMATION pi = {};
    DWORD code = static_cast<DWORD>(-1);
    if (CreateProcessW(exe.c_str(), mutableLine.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                       paths::coreDir().c_str(), &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 30000);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    CloseHandle(log);
    std::ifstream in(logPath.c_str(), std::ios::binary);
    output.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return static_cast<int>(code);
}

std::vector<std::pair<std::string, std::string>> xraySamples() {
    const std::string id = kXrayUuid;
    const std::string extra = text::urlEncode(
        R"({"xPaddingBytes":"100-1000","sessionIDPlacement":"query","downloadSettings":{"address":"dl.example.com","port":443,)"
        R"("network":"xhttp","security":"tls","tlsSettings":{"serverName":"dl.example.com"},"xhttpSettings":{"path":"/dl"}}})");
    const std::string legacyFm = text::urlEncode(
        R"({"udp":[{"type":"mkcp-legacy","settings":{"header":"","value":"vinyl"}},{"type":"mkcp-legacy","settings":{"header":"dns","value":"a.example.com"}}]})");
    const std::string sudoku = text::urlEncode(R"({"tcp":[{"type":"sudoku","settings":{"password":"vinyl"}}]})");
    return {
        { "xhttp-reality", "vless://" + id + "@example.com:443?type=xhttp&security=reality&pbk=" + kRealityPassword +
                           "&sid=6ba85179e30d4fc2&sni=www.microsoft.com&fp=chrome&path=%2Fxh&mode=auto&extra=" + extra + "#xhttp-reality" },
        { "xhttp-tls", "vless://" + id + "@cdn.example.com:443?type=xhttp&security=tls&sni=cdn.example.com&alpn=h2,http/1.1"
                       "&pcs=e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855&vcn=cdn.example.com"
                       "&allowInsecure=1&mode=packet-up&path=%2Fup#xhttp-tls" },
        // VLESS без TLS к публичному адресу Xray 26.10 не пускает: у mKCP — TLS или шифрование VLESS
        { "kcp-legacy", "vless://" + id + "@example.com:9000?type=kcp&security=tls&sni=example.com&headerType=wechat-video&seed=vinyl"
                        "&mtu=1350&tti=20#kcp-legacy" },
        { "kcp-fm", "vless://" + id + "@example.com:9000?type=kcp&encryption=" + kVlessEncryption + "&fm=" + legacyFm + "#kcp-fm" },
        { "vmess-xhttp", vmessLink("example.com", 443, "xhttp", "/vm", "stream-up", "tls") },
        { "trojan-kcp", "trojan://secret@example.com:9001?type=kcp&security=tls&sni=example.com&seed=x&headerType=dtls#trojan-kcp" },
        { "vless-encryption", "vless://" + id + "@example.com:443?type=tcp&security=none&flow=xtls-rprx-vision&encryption=" +
                              kVlessEncryption + "#vless-encryption" },
        { "raw-sudoku", "vless://" + id + "@example.com:443?type=tcp&security=tls&sni=example.com&fm=" + sudoku + "#raw-sudoku" },
        { "raw-reality", "vless://" + id + "@example.com:443?type=tcp&security=reality&flow=xtls-rprx-vision&pbk=" + kRealityPassword +
                         "&sid=6ba85179e30d4fc2&sni=www.microsoft.com&fp=edge&spx=%2F#raw-reality" },
    };
}

} // namespace

// Конфиги моста проверяет сам Xray (run -test) и сам sing-box (check): разбор ссылок
// и сборка — наши, а принять их должны настоящие ядра нужных версий.
static int checkXrayConfigs() {
    paths::ensureDataDir();
    if (!XraySidecar::available() || GetFileAttributesW(paths::coreExe().c_str()) == INVALID_FILE_ATTRIBUTES) {
        printf("рядом нет core/xray.exe или core/sing-box.exe, пропускаем\n");
        return 2;
    }
    XrayConfig::Bridge bridge;
    bridge.password = "check-password";
    bridge.egressPort = 40000;
    const auto samples = xraySamples();
    for (size_t i = 0; i < samples.size(); ++i) bridge.spare.push_back(40001 + static_cast<int>(i));

    int bad = 0;
    SingBoxConfig::Target target;
    for (size_t i = 0; i < samples.size(); ++i) {
        const auto& [name, link] = samples[i];
        Server server;
        if (!LinkParser::toServer(link, "", server) || server.xray.empty() || !server.unsupported.empty()) {
            printf("  %-18s не ушёл в Xray: %s\n", name.c_str(), server.unsupported.c_str());
            bad++;
            continue;
        }
        Proxy proxy = LinkParser::toProxy(link, name);
        if (!bridge.attach(proxy, name)) {
            printf("  %-18s не встал в мост\n", name.c_str());
            bad++;
            continue;
        }
        target.group.push_back({ name, proxy });
        printf("  %-18s %s %s\n", name.c_str(), protocolLabel(server.protocol), server.xray.c_str());
    }
    target.xrayEgress = XrayConfig::egressInbound(bridge);
    // Рядом участники самого sing-box с заранее найденными адресами: hosts-сервер с ними
    // и domain_resolver у выходов тоже должен принять настоящий sing-box.
    SingBoxConfig::Ports ports;
    for (const char* own : { "trojan://secret@trojan.example.com:443?sni=trojan.example.com#own-trojan",
                             "hysteria2://secret@hy2.example.com:443?sni=hy2.example.com#own-hy2" }) {
        Proxy proxy = LinkParser::toProxy(own, std::string("own-") + std::to_string(target.group.size()));
        target.group.push_back({ std::string("own-") + std::to_string(target.group.size()), proxy });
    }
    ports.serverAddresses["trojan.example.com"] = { "93.184.216.34", "93.184.216.35" };
    ports.serverAddresses["hy2.example.com"] = { "93.184.216.36" };
    const std::string boxConfig = SingBoxConfig::build(target, Routing(), Settings(), ports);
    if (boxConfig.find("\"dns-servers\"") == std::string::npos) {
        printf("  адреса серверов не попали в конфиг sing-box\n");
        bad++;
    }

    const std::wstring xrayPath = paths::dataDir() + L"\\check-xray.json";
    const std::wstring boxPath = paths::dataDir() + L"\\check-singbox.json";
    writeFile(text::narrow(xrayPath), XrayConfig::build(bridge));
    writeFile(text::narrow(boxPath), boxConfig);

    std::string output;
    const int xrayCode = runTool(paths::xrayExe(), L"run -test -c \"" + xrayPath + L"\"",
                                 paths::dataDir() + L"\\check-xray.log", output);
    const bool xrayOk = xrayCode == 0 && output.find("Configuration OK") != std::string::npos;
    printf("xray run -test: %s\n", xrayOk ? "принял" : "ОТКАЗ");
    if (!xrayOk) printf("%s\n", output.c_str());
    const int boxCode = runTool(paths::coreExe(), L"check -c \"" + boxPath + L"\"",
                                paths::dataDir() + L"\\check-singbox.log", output);
    printf("sing-box check: %s\n", boxCode == 0 ? "принял" : "ОТКАЗ");
    if (boxCode != 0) printf("%s\n", output.c_str());

    const bool ok = bad == 0 && xrayOk && boxCode == 0;
    printf("%s\n", ok ? "конфиги моста: работают" : "конфиги моста: не прошли");
    return ok ? 0 : 1;
}

namespace {

// Крошечный сайт-пробник на loopback: на любой запрос отвечает пустым 204.
class ProbeSite {
public:
    bool start(int port, std::function<std::string(const std::string&)> respond = {}) {
        WSADATA data;
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return false;
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in address = {};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(static_cast<u_short>(port));
        if (listener_ == INVALID_SOCKET || bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
            listen(listener_, 64) != 0) return false;
        // На том же порту UDP-эхо: так проверяем дорогу для игр, звонков и QUIC.
        echo_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (echo_ == INVALID_SOCKET || bind(echo_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) return false;
        echoThread_ = std::thread([this] {
            char buffer[2048];
            for (;;) {
                sockaddr_in from = {};
                int fromSize = sizeof(from);
                const int got = recvfrom(echo_, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &fromSize);
                if (got < 0) {
                    // на винде ICMP "порт закрыт" прилетает ошибкой чтения; закрытый сокет — выход
                    if (WSAGetLastError() == WSAECONNRESET) continue;
                    return;
                }
                echoes_++;
                sendto(echo_, buffer, got, 0, reinterpret_cast<sockaddr*>(&from), fromSize);
            }
        });
        thread_ = std::thread([this, respond] {
            for (;;) {
                SOCKET client = accept(listener_, nullptr, nullptr);
                if (client == INVALID_SOCKET) return;
                // считаем само соединение: проверка https-пробником доходит сюда, но
                // разговаривать по TLS этот сайт не умеет
                hits_++;
                char buffer[2048];
                const int size = recv(client, buffer, sizeof(buffer), 0);
                if (size > 0) {
                    const std::string body = respond ? respond(std::string(buffer, size)) : std::string();
                    std::string reply = body.empty() ? "HTTP/1.1 204 No Content" : "HTTP/1.1 200 OK";
                    reply += "\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
                    send(client, reply.data(), static_cast<int>(reply.size()), 0);
                }
                shutdown(client, SD_SEND);
                closesocket(client);
            }
        });
        return true;
    }
    ~ProbeSite() {
        if (listener_ != INVALID_SOCKET) closesocket(listener_);
        if (echo_ != INVALID_SOCKET) closesocket(echo_);
        if (thread_.joinable()) thread_.join();
        if (echoThread_.joinable()) echoThread_.join();
        WSACleanup();
    }
    int hits() const { return hits_.load(); }
    int echoes() const { return echoes_.load(); }

private:
    SOCKET listener_ = INVALID_SOCKET;
    SOCKET echo_ = INVALID_SOCKET;
    std::thread thread_;
    std::thread echoThread_;
    std::atomic<int> hits_{ 0 };
    std::atomic<int> echoes_{ 0 };
};

int checkTrafficHealth() {
    const int port = net::freePort(31000, 256);
    int download = 0;
    std::atomic<bool> useProxy{true};
    ProbeSite api;
    if (!port || !api.start(port, [&](const std::string& request) -> std::string {
        if (!request.starts_with("GET /connections ")) return "{}";
        download += 1024;
        Json entry = {{"id", "download"}, {"metadata", {{"host", "example.test"}, {"type", "mixed/vinyl-proxy"}}},
                      {"chains", Json::array({useProxy.load() ? "proxy" : "direct"})}, {"download", download}};
        return Json{{"downloadTotal", download}, {"uploadTotal", 0}, {"connections", Json::array({entry})}}.dump();
    })) return 1;

    TrafficStats stats;
    stats.start(port);
    const auto deadline = GetTickCount64() + 15000;
    while (stats.lastProbe().sequence < 2 && GetTickCount64() < deadline) Sleep(50);
    const bool preserved = stats.lastProbe().sequence >= 2 && stats.lastProbe().delay == 0 &&
                           stats.failures() == 0 && !stats.unreachable();
    useProxy.store(false);
    const auto expires = GetTickCount64() + 20000;
    while (!stats.unreachable() && GetTickCount64() < expires) Sleep(50);
    const bool detected = stats.unreachable();
    stats.stop();
    printf("active VPN download: %d, direct download after VPN loss: %d\n", preserved, detected);
    return preserved && detected ? 0 : 1;
}

// "Сервер провайдера": настоящий Xray на loopback с теми же транспортами.
class XrayServer {
public:
    bool start(const std::string& config) {
        const std::wstring path = paths::dataDir() + L"\\check-xray-server.json";
        writeFile(text::narrow(path), config);
        job_ = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
        SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
        log_ = CreateFileW((paths::dataDir() + L"\\check-xray-server.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        std::wstring line = L"\"" + paths::xrayExe() + L"\" run -c \"" + path + L"\"";
        std::vector<wchar_t> mutableLine(line.begin(), line.end());
        mutableLine.push_back(L'\0');
        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = log_;
        si.hStdError = log_;
        PROCESS_INFORMATION pi = {};
        if (!CreateProcessW(paths::xrayExe().c_str(), mutableLine.data(), nullptr, nullptr, TRUE,
                            CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, paths::coreDir().c_str(), &si, &pi)) return false;
        process_ = pi.hProcess;
        AssignProcessToJobObject(job_, process_);
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        return true;
    }
    bool alive() const { return process_ && WaitForSingleObject(process_, 0) == WAIT_TIMEOUT; }
    ~XrayServer() {
        if (process_) {
            TerminateProcess(process_, 0);
            WaitForSingleObject(process_, 3000);
            CloseHandle(process_);
        }
        if (job_) CloseHandle(job_);
        if (log_ && log_ != INVALID_HANDLE_VALUE) CloseHandle(log_);
    }

private:
    HANDLE process_ = nullptr;
    HANDLE job_ = nullptr;
    HANDLE log_ = nullptr;
};

Json serverInbound(const std::string& tag, int port, const std::string& protocol, const Json& stream,
                   const std::string& decryption = "none") {
    Json client = Json::object();
    client["id"] = kXrayUuid;
    Json settings = Json::object();
    settings["clients"] = Json::array({ client });
    if (protocol == "vless") settings["decryption"] = decryption;
    Json inbound = Json::object();
    inbound["tag"] = tag;
    inbound["listen"] = "127.0.0.1";
    inbound["port"] = port;
    inbound["protocol"] = protocol;
    inbound["settings"] = settings;
    inbound["streamSettings"] = stream;
    return inbound;
}

// Запрос через HTTP-вход ядра, как его шлёт браузер при системном прокси.
std::string throughProxy(int port, const std::string& url, const std::string& host) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return {};
    DWORD timeout = 8000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<u_short>(port));
    std::string out;
    if (connect(s, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) {
        const std::string request = "GET " + url + " HTTP/1.1\r\nHost: " + host + "\r\nConnection: close\r\n\r\n";
        send(s, request.data(), static_cast<int>(request.size()), 0);
        char buffer[1024];
        int got = 0;
        while ((got = recv(s, buffer, sizeof(buffer), 0)) > 0) out.append(buffer, static_cast<size_t>(got));
    }
    closesocket(s);
    return out;
}

// UDP через SOCKS5-вход ядра (UDP ASSOCIATE) на IPv4-адрес, как его шлют приложения
// через туннель. Пусто — ответ не пришёл.
std::string udpThroughProxy(int port, const std::string& ip, int targetPort, const std::string& payload) {
    SOCKET control = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    SOCKET udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    std::string out;
    auto finish = [&] {
        if (udp != INVALID_SOCKET) closesocket(udp);
        if (control != INVALID_SOCKET) closesocket(control);
        return out;
    };
    if (control == INVALID_SOCKET || udp == INVALID_SOCKET) return finish();
    DWORD timeout = 6000;
    setsockopt(control, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    setsockopt(udp, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<u_short>(port));
    if (connect(control, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) return finish();

    unsigned char reply[32] = {};
    const unsigned char hello[] = { 5, 1, 0 };
    if (send(control, reinterpret_cast<const char*>(hello), sizeof(hello), 0) != sizeof(hello) ||
        recv(control, reinterpret_cast<char*>(reply), 2, 0) != 2 || reply[0] != 5 || reply[1] != 0) return finish();
    const unsigned char associate[] = { 5, 3, 0, 1, 0, 0, 0, 0, 0, 0 };
    if (send(control, reinterpret_cast<const char*>(associate), sizeof(associate), 0) != sizeof(associate) ||
        recv(control, reinterpret_cast<char*>(reply), 10, 0) != 10 || reply[1] != 0 || reply[3] != 1) return finish();
    sockaddr_in relay = {};
    relay.sin_family = AF_INET;
    memcpy(&relay.sin_addr, reply + 4, 4);
    memcpy(&relay.sin_port, reply + 8, 2);
    if (relay.sin_addr.s_addr == 0) relay.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    in_addr target = {};
    if (inet_pton(AF_INET, ip.c_str(), &target) != 1) return finish();
    std::string packet = { 0, 0, 0, 1 };
    packet.append(reinterpret_cast<const char*>(&target), 4);
    packet.push_back(static_cast<char>((targetPort >> 8) & 0xFF));
    packet.push_back(static_cast<char>(targetPort & 0xFF));
    packet += payload;
    if (sendto(udp, packet.data(), static_cast<int>(packet.size()), 0, reinterpret_cast<sockaddr*>(&relay), sizeof(relay)) < 0) {
        return finish();
    }
    char buffer[2048];
    const int got = recvfrom(udp, buffer, sizeof(buffer), 0, nullptr, nullptr);
    if (got < 4) return finish();
    // заголовок ответа: RSV RSV FRAG ATYP адрес порт
    size_t skip = 0;
    const unsigned char type = static_cast<unsigned char>(buffer[3]);
    if (type == 1) skip = 4 + 4 + 2;
    else if (type == 4) skip = 4 + 16 + 2;
    else if (type == 3 && got > 4) skip = 4 + 1 + static_cast<unsigned char>(buffer[4]) + 2;
    if (skip == 0 || static_cast<size_t>(got) < skip) return finish();
    out.assign(buffer + skip, static_cast<size_t>(got) - skip);
    return finish();
}

} // namespace

// Сквозная проверка: настоящий Xray-"сервер" на loopback с XHTTP, mKCP (старыми
// параметрами и через fm) и VLESS Encryption. Сначала проверка серверов, как в списке
// программы, потом полный конфиг туннеля в режиме прокси с группой автовыбора —
// системный прокси при этом не включается.
// Без интернета "сервер" заворачивает всё на свои сайты-пробники: пробник sing-box
// всегда https, поэтому замер там не сложится, но каждое соединение до сайта видно.
// С internet — честный замер через сервер до www.gstatic.com.
static int checkXrayLive(bool internet) {
    paths::ensureDataDir();
    if (!XraySidecar::available() || GetFileAttributesW(paths::coreExe().c_str()) == INVALID_FILE_ATTRIBUTES) {
        printf("рядом нет core/xray.exe или core/sing-box.exe, пропускаем\n");
        return 2;
    }
    constexpr size_t kLive = 7;
    const std::vector<int> ports = net::freePorts(31180, 2000, kLive * 2 + 2);
    if (ports.empty()) {
        printf("не нашлось свободных портов, пропускаем\n");
        return 2;
    }
    applog::open();
    // по сайту на каждый сервер: так видно, что дошёл именно он
    ProbeSite sites[kLive];
    for (size_t i = 0; i < kLive; ++i) {
        if (!sites[i].start(ports[i])) {
            printf("сайт-пробник не поднялся\n");
            applog::close();
            return 1;
        }
    }
    const int xhttpPort = ports[kLive + 0];
    const int kcpPort = ports[kLive + 1];
    const int vmessPort = ports[kLive + 2];
    const int kcpFmPort = ports[kLive + 3];
    const int encPort = ports[kLive + 4];
    const int realityPort = ports[kLive + 5];
    const int sessionPort = ports[kLive + 6];
    const int deadPort = ports[kLive * 2];  // его никто не слушает
    const int tlsSitePort = ports[kLive * 2 + 1];

    // Цель для REALITY — свой TLS-сайт с сертификатом от самого Xray: сервер REALITY
    // показывает его всем, кто не прошёл проверку, а свой клиент его видеть не должен.
    std::string certOutput;
    runTool(paths::xrayExe(), L"tls cert --domain=vinyl.test --expire=24h --json", paths::dataDir() + L"\\check-xray-cert.log",
            certOutput);
    const Json cert = Json::parse(certOutput, nullptr, false);
    if (!cert.is_object() || !cert.contains("certificate") || !cert.contains("key")) {
        printf("xray не выдал сертификат для сайта-цели REALITY\n");
        applog::close();
        return 1;
    }

    Json xhttpStream = Json::parse(R"({"network":"xhttp","xhttpSettings":{"path":"/vinyl","mode":"auto"}})");
    Json kcpStream = Json::parse(R"({"network":"kcp","finalmask":{"udp":[{"type":"mkcp-legacy","settings":{"value":"vinyl-seed"}},{"type":"mkcp-legacy","settings":{"header":"wechat"}}]}})");
    Json vmessStream = Json::parse(R"({"network":"xhttp","xhttpSettings":{"path":"/vm","mode":"packet-up"}})");
    Json kcpFmStream = Json::parse(R"({"network":"kcp","finalmask":{"udp":[{"type":"mkcp-legacy","settings":{}},{"type":"mkcp-legacy","settings":{"header":"dtls"}}]}})");
    Json rawStream = Json::parse(R"({"network":"raw"})");
    // REALITY на Xray 26.10: новая библиотека reality, ради которой всё это и затевалось
    Json realityStream = Json::parse(R"({"network":"raw","security":"reality"})");
    realityStream["realitySettings"]["target"] = "127.0.0.1:" + std::to_string(tlsSitePort);
    realityStream["realitySettings"]["serverNames"] = Json::array({ "vinyl.test" });
    realityStream["realitySettings"]["privateKey"] = kRealityLivePrivateKey;
    realityStream["realitySettings"]["shortIds"] = Json::array({ "6ba85179e30d4fc2" });
    Json realityInbound = serverInbound("in-5", realityPort, "vless", realityStream);
    realityInbound["settings"]["clients"][0]["flow"] = "xtls-rprx-vision";
    // номер сессии XHTTP в query: клиент с прежним именем ключа сюда не попадёт
    Json sessionStream = Json::parse(R"({"network":"xhttp","xhttpSettings":{"path":"/session","mode":"packet-up",)"
                                     R"("sessionIDPlacement":"query","sessionIDKey":"vs"}})");
    Json siteStream = Json::parse(R"({"network":"raw","security":"tls"})");
    siteStream["tlsSettings"]["certificates"] = Json::array({ cert });
    Json serverConfig = Json::object();
    serverConfig["log"] = Json::parse(R"({"loglevel":"warning"})");
    serverConfig["inbounds"] = Json::array({
        serverInbound("in-0", xhttpPort, "vless", xhttpStream),
        serverInbound("in-1", kcpPort, "vless", kcpStream),
        serverInbound("in-2", vmessPort, "vmess", vmessStream),
        serverInbound("in-3", kcpFmPort, "vless", kcpFmStream),
        serverInbound("in-4", encPort, "vless", rawStream, kVlessDecryption),
        realityInbound,
        serverInbound("in-6", sessionPort, "vless", sessionStream),
        serverInbound("site", tlsSitePort, "vless", siteStream),
    });
    Json outbounds = Json::array();
    Json rules = Json::array();
    for (size_t i = 0; i < kLive; ++i) {
        Json freedom = Json::object();
        freedom["tag"] = "to-" + std::to_string(i);
        freedom["protocol"] = "freedom";
        if (!internet) {
            freedom["settings"]["redirect"] = "127.0.0.1:" + std::to_string(ports[i]);
            // Xray 26.10 по умолчанию не выпускает трафик серверов к частным адресам,
            // а сайты-пробники живут на loopback
            freedom["settings"]["finalRules"] = Json::parse(R"([{"action":"allow","ip":["127.0.0.0/8"]}])");
        }
        outbounds.push_back(freedom);
        Json rule = Json::object();
        rule["type"] = "field";
        rule["inboundTag"] = Json::array({ "in-" + std::to_string(i) });
        rule["outboundTag"] = "to-" + std::to_string(i);
        rules.push_back(rule);
    }
    serverConfig["outbounds"] = outbounds;
    serverConfig["routing"]["rules"] = rules;
    XrayServer remote;
    if (!remote.start(serverConfig.dump(2))) {
        printf("xray-сервер не запустился\n");
        applog::close();
        return 1;
    }
    for (int i = 0; i < 100 && !(net::listening(xhttpPort) && net::listening(vmessPort) && net::listening(encPort) &&
                                 net::listening(realityPort) && net::listening(sessionPort) && net::listening(tlsSitePort)); ++i) {
        Sleep(50);
    }
    Sleep(300);  // UDP-входы mKCP проверить подключением нельзя, даём им чуть времени
    if (!remote.alive()) {
        printf("xray-сервер сразу вышел, смотри data\\check-xray-server.log\n");
        applog::close();
        return 1;
    }

    const std::string id = kXrayUuid;
    const std::string fm = text::urlEncode(R"({"udp":[{"type":"mkcp-legacy","settings":{"header":"","value":""}},{"type":"mkcp-legacy","settings":{"header":"dtls"}}]})");
    const std::vector<std::pair<std::string, std::string>> links = {
        { "xhttp", "vless://" + id + "@127.0.0.1:" + std::to_string(xhttpPort) + "?type=xhttp&path=%2Fvinyl&mode=auto&security=none#xhttp" },
        { "kcp-legacy", "vless://" + id + "@127.0.0.1:" + std::to_string(kcpPort) + "?type=kcp&headerType=wechat-video&seed=vinyl-seed&security=none#kcp-legacy" },
        { "vmess-xhttp", vmessLink("127.0.0.1", vmessPort, "xhttp", "/vm", "packet-up", "") },
        { "kcp-fm", "vless://" + id + "@127.0.0.1:" + std::to_string(kcpFmPort) + "?type=kcp&security=none&fm=" + fm + "#kcp-fm" },
        { "vless-encryption", "vless://" + id + "@127.0.0.1:" + std::to_string(encPort) + "?type=tcp&security=none&encryption=" +
                              kVlessEncryption + "#vless-encryption" },
        // fp=edge: без гибридного ключа новый сервер показал бы сайт-цель, Vinyl ставит chrome
        { "reality", "vless://" + id + "@127.0.0.1:" + std::to_string(realityPort) +
                     "?type=tcp&security=reality&flow=xtls-rprx-vision&fp=edge&sni=vinyl.test&sid=6ba85179e30d4fc2&pbk=" +
                     kRealityLivePassword + "#reality" },
        // прежние имена ключей из панели под старый Xray
        { "xhttp-session", "vless://" + id + "@127.0.0.1:" + std::to_string(sessionPort) +
                           "?type=xhttp&path=%2Fsession&mode=packet-up&security=none&extra=" +
                           text::urlEncode(R"({"sessionPlacement":"query","sessionKey":"vs"})") + "#xhttp-session" },
        { "dead","vless://" + id + "@127.0.0.1:" + std::to_string(deadPort) + "?type=xhttp&path=%2Fvinyl&security=none#dead" },
    };
    std::vector<Server> servers;
    std::map<std::string, std::string> names;
    for (const auto& [name, link] : links) {
        Server server;
        if (!LinkParser::toServer(link, "", server) || server.xray.empty()) {
            printf("  %-18s ссылка не ушла в Xray\n", name.c_str());
            applog::close();
            return 1;
        }
        names[server.id] = name;
        servers.push_back(server);
    }

    std::mutex mutex;
    std::map<std::string, int> results;
    std::vector<std::string> fallback;
    delaytest::Options options;
    options.timeoutMs = internet ? 6000 : 3000;
    delaytest::run(servers, [&](const std::string& serverId, int ms) {
        std::lock_guard<std::mutex> lock(mutex);
        results[serverId] = ms;
    }, [&](const std::vector<Server>& rest) {
        std::lock_guard<std::mutex> lock(mutex);
        for (const Server& server : rest) fallback.push_back(server.id);
    }, nullptr, options);

    bool ok = fallback.empty() && results.size() == servers.size();
    printf("проверка серверов через мост:\n");
    for (size_t i = 0; i < servers.size(); ++i) {
        const Server& server = servers[i];
        const std::string& name = names[server.id];
        auto it = results.find(server.id);
        const int ms = it == results.end() ? 0 : it->second;
        const bool dead = name == "dead";
        const int reached = dead ? 0 : sites[i].hits();
        // Без интернета замер не сложится и у живых: важно, что запрос дошёл до сайта.
        const bool expected = dead ? ms == delaytest::kDead : internet ? ms > 0 : reached > 0;
        ok = ok && expected;
        printf("  %-18s %-6s %-12s %s\n", name.c_str(), server.xray.c_str(),
               ms > 0 ? (std::to_string(ms) + " мс").c_str() : ms == delaytest::kDead ? "не прошёл" : "без ответа",
               dead ? "" : ("до сайта: " + std::to_string(reached)).c_str());
    }

    // Полный конфиг туннеля в режиме прокси: группа из двух серверов через Xray, вход
    // для Xray и правило "напрямую" в самом начале. Системный прокси не трогаем:
    // startWithConfig его не включает.
    SingBoxConfig::Ports singPorts;
    singPorts.clashApi = net::freePort(SingBoxConfig::kClashApiPort, SingBoxConfig::kPortRange);
    singPorts.proxy = net::freePort(SingBoxConfig::kProxyPort, SingBoxConfig::kPortRange);
    singPorts.apiSecret = "xray-live-secret";
    const std::vector<int> bridgePorts = net::freePorts(33180, 2000, 3);
    if (singPorts.clashApi == 0 || singPorts.proxy == 0 || bridgePorts.empty()) {
        printf("не нашлось свободных портов для туннеля\n");
        applog::close();
        return 1;
    }
    XrayConfig::Bridge bridge;
    bridge.password = "live-password";
    bridge.egressPort = bridgePorts[0];
    bridge.spare.assign(bridgePorts.begin() + 1, bridgePorts.end());
    SingBoxConfig::Target target;
    // mKCP первым: до первого замера группа держит первого, и весь трафик теста, вместе
    // с UDP, идёт самой сложной дорогой — UDP Xray выходит через socks-UDP ядра.
    for (size_t i : { size_t(1), size_t(0) }) {
        Proxy proxy = LinkParser::toProxy(servers[i].link, servers[i].id);
        bridge.attach(proxy, servers[i].id);
        target.group.push_back({ servers[i].id, proxy });
    }
    target.xrayEgress = XrayConfig::egressInbound(bridge);
    Settings proxyMode;
    proxyMode.transport = Transport::Proxy;
    const std::string config = SingBoxConfig::build(target, Routing(), proxyMode, singPorts);

    XraySidecar sidecar;
    std::string error;
    bool chain = sidecar.start(bridge, paths::dataDir() + L"\\check-xray-bridge.json",
                               paths::dataDir() + L"\\check-xray-bridge.log", nullptr, error);
    if (!chain) printf("мост не поднялся: %s\n", error.c_str());
    Tunnel core;
    if (chain && !core.startWithConfig(config, true, singPorts.clashApi, singPorts.apiSecret)) {
        printf("ядро не поднялось: %s\n", core.message().c_str());
        chain = false;
    }
    bool through = false;
    if (chain && internet) {
        // как проверка связи на главном экране: замер группы через api ядра
        const std::string url = "http://127.0.0.1:" + std::to_string(singPorts.clashApi) + "/proxies/" + LinkParser::kProxyTag +
                                "/delay?timeout=6000";
        const http::Response response = http::get(url, nullptr, 9000, http::RequestProfile::General, singPorts.apiSecret);
        int delay = 0;
        if (response.ok) {
            try {
                delay = Json::parse(response.body).value("delay", 0);
            } catch (const std::exception&) {
                delay = 0;
            }
        }
        through = delay > 0;
        printf("туннель с группой через Xray: %s\n", through ? (std::to_string(delay) + " мс").c_str() : "не прошёл");
    } else if (chain) {
        // Как браузер с системным прокси: сайт по имени, через HTTP-вход ядра. Имя
        // выдуманное — "сервер" всё равно заворачивает соединение на свой сайт.
        const int before = sites[0].hits() + sites[1].hits();
        const std::string reply = throughProxy(singPorts.proxy, "http://probe.vinyl.test/generate_204", "probe.vinyl.test");
        through = reply.rfind("HTTP/1.1 204", 0) == 0 && sites[0].hits() + sites[1].hits() > before;
        printf("туннель с группой через Xray: %s\n", through ? "сайт ответил 204" : "не прошёл");

        // UDP: игры, звонки и QUIC. Адрес из TEST-NET-2: снаружи его нет, "сервер" всё
        // равно заворачивает пакет на свой сайт. Порт не 53, иначе ядро заберёт его как DNS.
        // По имени не шлём: для UDP через группу sing-box сперва резолвит имя сам.
        const int echoesBefore = sites[0].echoes() + sites[1].echoes();
        const std::string echo = udpThroughProxy(singPorts.proxy, "198.51.100.1", 9999, "vinyl-udp-ping");
        const bool udpOk = echo == "vinyl-udp-ping" && sites[0].echoes() + sites[1].echoes() > echoesBefore;
        printf("UDP через группу: %s\n", udpOk ? "эхо вернулось" : "не прошёл");
        through = through && udpOk;
    }
    core.stop();
    sidecar.stop();

    if (!internet) {
        const char* domain = "fallback.vinyl.test";
        singPorts.serverAddresses[domain] = { "127.0.0.2", "127.0.0.1" };
        SingBoxConfig::Target single;
        single.single = LinkParser::toProxy(vmessLink(domain, vmessPort, "xhttp", "/vm", "packet-up", ""));
        XrayConfig::pinAddress(single.single.xray, singPorts.serverAddresses);
        XrayConfig::Bridge retry;
        retry.password = bridge.password;
        retry.egressPort = bridgePorts[0];
        retry.spare = { bridgePorts[1] };
        retry.attach(single.single, LinkParser::kProxyTag);
        single.xrayEgress = XrayConfig::egressInbound(retry);
        const std::string retryConfig = SingBoxConfig::build(single, Routing(), proxyMode, singPorts);
        bool retried = sidecar.start(retry, paths::dataDir() + L"\\check-xray-bridge.json",
                                    paths::dataDir() + L"\\check-xray-bridge.log", nullptr, error);
        retried = retried && core.startWithConfig(retryConfig, true, singPorts.clashApi, singPorts.apiSecret);
        const int hits = sites[2].hits();
        if (retried) {
            const auto reply = throughProxy(singPorts.proxy, "http://probe.vinyl.test/generate_204", "probe.vinyl.test");
            retried = reply.rfind("HTTP/1.1 204", 0) == 0 && sites[2].hits() > hits;
        }
        printf("XHTTP через второй IP того же домена: %s\n", retried ? "сайт ответил 204" : "не прошёл");
        core.stop();
        sidecar.stop();
        ok = ok && retried;
    }

    printf("без замера: %zu\n", fallback.size());
    ok = ok && chain && through;
    applog::close();
    printf("%s\n", ok ? "xray: работает" : "xray: проверка не прошла");
    return ok ? 0 : 1;
}

// Сохранённое тело подписки (ссылки, base64 или JSON-конфиги Xray): что из него вышло и,
// если задан фильтр по имени, настоящая проверка подходящих серверов. Ключи не печатаем.
static int checkSubscriptionFile(const std::string& path, const std::string& filter) {
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in) {
        printf("файл не открылся\n");
        return 2;
    }
    const std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::vector<Server> servers = LinkParser::parseSubscription(body, "file");
    std::map<std::string, int> kinds;
    std::map<std::string, int> reasons;
    for (const Server& server : servers) {
        kinds[std::string(protocolLabel(server.protocol)) + (server.xray.empty() ? "" : " " + server.xray)]++;
        if (!server.unsupported.empty()) reasons[server.unsupported]++;
    }
    printf("серверов: %zu\n", servers.size());
    for (const auto& [kind, count] : kinds) printf("  %-22s %d\n", kind.c_str(), count);
    for (const auto& [reason, count] : reasons) printf("  не поддерживается (%d): %s\n", count, reason.c_str());
    if (filter.empty()) return servers.empty() ? 1 : 0;

    paths::ensureDataDir();
    applog::open();
    std::vector<Server> picked;
    const auto terms = text::split(filter, '|');
    for (const Server& server : servers) {
        const bool matches = std::any_of(terms.begin(), terms.end(), [&](const std::string& term) {
            return !term.empty() && server.name.find(term) != std::string::npos;
        });
        if (matches && server.unsupported.empty()) picked.push_back(server);
    }
    std::mutex mutex;
    std::map<std::string, int> results;
    delaytest::Options options;
    options.timeoutMs = 8000;
    options.parallel = 4;
    delaytest::run(picked, [&](const std::string& id, int ms) {
        std::lock_guard<std::mutex> lock(mutex);
        results[id] = ms;
    }, [](const std::vector<Server>&) {}, nullptr, options);
    for (const Server& server : picked) {
        auto it = results.find(server.id);
        printf("  %-40s %-14s %s\n", server.name.c_str(),
               (std::string(protocolLabel(server.protocol)) + (server.xray.empty() ? "" : " " + server.xray)).c_str(),
               it != results.end() && it->second > 0 ? (std::to_string(it->second) + " мс").c_str() : "не прошёл");
    }
    DeleteFileW((paths::dataDir() + L"\\tester-xray.json").c_str());
    applog::close();
    return 0;
}

// Страховка на настоящих серверах: первый — выбранный, остальные — запасные. Ядро в режиме
// прокси (системный прокси не включается), проверка связи сама уходит с молчащего сервера
// на первый живой запасной. Имена и адреса не печатаем: только номера по порядку.
static int checkConnection(const std::vector<std::string>& links, const std::string& relayLink = {}, int tracePort = 0) {
    paths::ensureDataDir();
    if (!XraySidecar::available() || GetFileAttributesW(paths::coreExe().c_str()) == INVALID_FILE_ATTRIBUTES) {
        printf("рядом нет core/xray.exe или core/sing-box.exe, пропускаем\n");
        return 2;
    }
    applog::open();
    SingBoxConfig::Target target;
    target.failover = links.size() > 1;
    std::vector<std::string> tags;
    for (size_t i = 0; i < links.size(); ++i) {
        const std::string tag = "srv-" + std::to_string(i);
        try {
            if (target.failover) {
                target.group.push_back({ tag, LinkParser::toProxy(links[i], tag) });
                tags.push_back(tag);
            } else {
                target.single = LinkParser::toProxy(links[i]);
            }
        } catch (const std::exception& e) {
            printf("  сервер %zu не разобран: %s\n", i, e.what());
            applog::close();
            return 1;
        }
    }
    SingBoxConfig::Ports ports;
    ports.clashApi = net::freePort(SingBoxConfig::kClashApiPort + 40, SingBoxConfig::kPortRange);
    ports.proxy = net::freePort(SingBoxConfig::kProxyPort + 40, SingBoxConfig::kPortRange);
    ports.apiSecret = "failover-check-secret";
    if (!relayLink.empty()) target.relay = LinkParser::toProxy(relayLink, SingBoxConfig::kRelayTag);
    const bool traceFinal = !target.single.xray.is_null();
    const bool relayThroughXray = !relayLink.empty() && traceFinal;
    const size_t egressPorts = relayThroughXray ? 2 : 1;
    const size_t relayPorts = target.relay.xray.is_null() ? 0 : 1;
    const std::vector<int> bridgePorts = net::freePorts(35180, 2000, links.size() + egressPorts + relayPorts);
    if (ports.clashApi == 0 || ports.proxy == 0 || bridgePorts.empty()) {
        printf("не нашлось свободных портов\n");
        applog::close();
        return 1;
    }

    std::vector<const Proxy*> proxies;
    if (!target.failover) proxies.push_back(&target.single);
    for (const SingBoxConfig::GroupMember& member : target.group) proxies.push_back(&member.proxy);
    if (!relayLink.empty()) proxies.push_back(&target.relay);
    ports.serverAddresses = serveraddr::resolve(proxies, 3000);
    XrayConfig::Bridge bridge;
    bridge.password = "failover-check";
    bridge.egressPort = bridgePorts.front();
    if (relayThroughXray) bridge.relayEgressPort = bridgePorts[1];
    bridge.spare.assign(bridgePorts.begin() + static_cast<std::ptrdiff_t>(egressPorts), bridgePorts.end());
    auto attach = [&](Proxy& proxy, const std::string& tag, bool viaRelay = false) {
        if (proxy.xray.is_null()) return;
        XrayConfig::pinAddress(proxy.xray, ports.serverAddresses);
        bridge.attach(proxy, tag, viaRelay);
    };
    attach(target.single, LinkParser::kProxyTag, relayThroughXray);
    for (SingBoxConfig::GroupMember& member : target.group) attach(member.proxy, member.tag);
    attach(target.relay, SingBoxConfig::kRelayTag);
    if (!relayLink.empty() && !relayThroughXray) target.single.json["detour"] = SingBoxConfig::kRelayTag;
    if (!bridge.empty()) target.xrayEgress = XrayConfig::egressInbound(bridge);
    if (relayThroughXray) target.xrayRelayEgress = XrayConfig::egressInbound(bridge, true);
    if (tracePort > 0) {
        if (!traceFinal) {
            printf("трассировка поддерживает профили Xray\n");
            applog::close();
            return 2;
        }
        int& egress = relayThroughXray ? bridge.relayEgressPort : bridge.egressPort;
        printf("trace-egress-port %d\n", egress);
        std::fflush(stdout);
        egress = tracePort;
    }
    Settings proxyMode;
    proxyMode.transport = Transport::Proxy;
    const std::string config = SingBoxConfig::build(target, Routing(), proxyMode, ports);

    XraySidecar sidecar;
    std::string error;
    if (!bridge.empty() && !sidecar.start(bridge, paths::dataDir() + L"\\check-failover-xray.json",
                                          paths::dataDir() + L"\\check-failover-xray.log", nullptr, error)) {
        printf("мост не поднялся: %s\n", error.c_str());
        applog::close();
        return 1;
    }
    Tunnel core;
    if (!core.startWithConfig(config, true, ports.clashApi, ports.apiSecret)) {
        printf("ядро не поднялось: %s\n", core.message().c_str());
        sidecar.stop();
        applog::close();
        return 1;
    }
    TrafficStats stats;
    stats.start(ports.clashApi, ports.apiSecret, tags);
    if (target.failover) printf("страховка: выбранный сервер и запасных %zu, ждём проверку связи\n", tags.size() - 1);
    else printf("один сервер без страховки, ждём проверку связи\n");
    const ULONGLONG started = GetTickCount64();
    std::string held;
    bool working = false;
    const ULONGLONG deadline = tracePort > 0 ? 24000 : relayLink.empty() ? 60000 : 38000;
    while (GetTickCount64() - started < deadline) {
        Sleep(500);
        held = stats.activeMember();
        if (stats.latency() > 0 && !stats.unreachable()) {
            working = true;
            break;
        }
    }
    const ULONGLONG took = GetTickCount64() - started;
    if (working) {
        printf("связь есть через %s за %llu мс, задержка %d мс, на запасном: %s\n", held.empty() ? "srv-0" : held.c_str(), took,
               stats.latency(), stats.onBackup() ? "да" : "нет");
        // запрос как от браузера через вход ядра: трафик действительно идёт
        const std::string reply = throughProxy(ports.proxy, "http://www.gstatic.com/generate_204", "www.gstatic.com");
        working = reply.rfind("HTTP/1.1 204", 0) == 0;
        printf("запрос через ядро: %s\n", working ? "204" : "не прошёл");
    } else {
        printf("связь не появилась за %llu мс\n", took);
    }
    stats.stop();
    core.stop();
    sidecar.stop();
    DeleteFileW((paths::dataDir() + L"\\check-failover-xray.json").c_str());
    applog::close();
    return working ? 0 : 1;
}

// Проверяем, не сменил ли провайдер адрес или параметры. Файл профилей только читаем.
static int checkRefreshedServer(const std::wstring& statePath, const std::string& name) {
    AppState state;
    if (!Storage::loadFrom(statePath, state)) return 2;
    const auto saved = std::find_if(state.servers.begin(), state.servers.end(), [&](const Server& server) {
        return server.name == name;
    });
    if (saved == state.servers.end() || saved->subscriptionId.empty()) return 2;
    const auto panel = std::find_if(state.subscriptions.begin(), state.subscriptions.end(), [&](const Subscription& sub) {
        return sub.id == saved->subscriptionId;
    });
    if (panel == state.subscriptions.end() || panel->url.empty()) return 2;

    auto response = http::get(panel->url, nullptr, 12000, http::RequestProfile::Subscription);
    if (!response.ok && !panel->fallbackUrl.empty() && panel->fallbackUrl != panel->url) {
        response = http::get(panel->fallbackUrl, nullptr, 12000, http::RequestProfile::Subscription);
    }
    printf("панель подписки: HTTP %d\n", response.status);
    if (!response.ok) return 1;

    const auto servers = LinkParser::parseSubscription(response.body, panel->id);
    const auto fresh = std::find_if(servers.begin(), servers.end(), [&](const Server& server) {
        return server.name == name;
    });
    if (fresh == servers.end()) {
        printf("профиля с таким именем в свежей подписке нет (серверов %zu)\n", servers.size());
        return 1;
    }
    if (saved->link == fresh->link) {
        printf("ссылка профиля совпадает с сохранённой\n");
        return 0;
    }

    printf("панель обновила профиль, проверяем HTTPS\n");
    return checkConnection({ fresh->link });
}

// --- профиль маршрутов провайдера ---

namespace {

std::string pbVarint(uint64_t value) {
    std::string out;
    do {
        unsigned char byte = static_cast<unsigned char>(value & 0x7F);
        value >>= 7;
        if (value) byte |= 0x80;
        out.push_back(static_cast<char>(byte));
    } while (value);
    return out;
}
std::string pbBytes(uint32_t number, const std::string& bytes) {
    return pbVarint((static_cast<uint64_t>(number) << 3) | 2) + pbVarint(bytes.size()) + bytes;
}
std::string pbNumber(uint32_t number, uint64_t value) { return pbVarint(static_cast<uint64_t>(number) << 3) + pbVarint(value); }

} // namespace

// Ядро с профилем провайдера: наборы из баз Xray должен принять настоящий sing-box —
// и в маршрутах, и в DNS-правилах. Без интернета базы собираем сами; с internet — качаем
// настоящие базы Loyalsoldier, как это сделал бы типичный российский профиль.
static int checkProfile(bool internet, bool runet) {
    paths::ensureDataDir();
    if (GetFileAttributesW(paths::coreExe().c_str()) == INVALID_FILE_ATTRIBUTES) {
        printf("рядом нет core/sing-box.exe, пропускаем\n");
        return 2;
    }
    applog::open();
    RoutingProfile profile;
    profile.name = runet ? "Проверка runetfreedom" : internet ? "Проверка Loyalsoldier" : "Проверка";
    profile.globalProxy = true;
    if (runet) {
        // базы runetfreedom: на них собраны многие российские профили для Happ
        internet = true;
        profile.globalProxy = false;
        profile.geositeUrl = "https://github.com/runetfreedom/russia-v2ray-rules-dat/releases/latest/download/geosite.dat";
        profile.geoipUrl = "https://github.com/runetfreedom/russia-v2ray-rules-dat/releases/latest/download/geoip.dat";
        profile.proxySites = { "geosite:ru-blocked", "geosite:youtube", "geosite:telegram" };
        profile.directSites = { "geosite:ru-available-only-inside", "geosite:private" };
        profile.proxyIp = { "geoip:ru-blocked", "geoip:telegram" };
        profile.directIp = { "geoip:private" };
    }
    if (internet) {
        if (!runet) {
            profile.geositeUrl = routing::kDefaultGeosite;
            profile.geoipUrl = routing::kDefaultGeoip;
            profile.directSites = { "geosite:category-ru", "geosite:private", "domain:gosuslugi.ru" };
            profile.proxySites = { "geosite:youtube", "geosite:telegram", "geosite:google@cn" };
            profile.blockSites = { "geosite:category-ads-all" };
            profile.directIp = { "geoip:ru", "geoip:private" };
            profile.proxyIp = { "geoip:telegram" };
        }
        const ULONGLONG started = GetTickCount64();
        const geofiles::Result result = geofiles::prepare(profile, false, nullptr);
        printf("базы: %s за %llu мс", result.ok ? "собраны" : result.error.c_str(), GetTickCount64() - started);
        for (const std::string& name : result.missing) printf(", нет %s", name.c_str());
        printf("\n");
        if (!result.ok) {
            applog::close();
            return 1;
        }
    } else {
        profile.directSites = { "geosite:ru", "full:direct.example" };
        profile.proxySites = { "domain:proxy.example", "keyword:tg", "regexp:^a.*\\.example$" };
        profile.blockSites = { "geosite:ads" };
        profile.directIp = { "geoip:ru", "10.0.0.0/8" };
        profile.proxyIp = { "91.108.4.0/22" };
        profile.dnsHosts = { { "dns.google", "8.8.8.8" } };
        const std::string geosite =
            pbBytes(1, pbBytes(1, "RU") + pbBytes(2, pbNumber(1, 2) + pbBytes(2, "yandex.ru")) +
                           pbBytes(2, pbNumber(1, 3) + pbBytes(2, "full.example.ru")) +
                           pbBytes(2, pbNumber(1, 1) + pbBytes(2, "^re.*\\.ru$"))) +
            pbBytes(1, pbBytes(1, "ADS") + pbBytes(2, pbNumber(1, 0) + pbBytes(2, "adserver")));
        const std::string geoip = pbBytes(1, pbBytes(1, "RU") + pbBytes(2, pbBytes(1, std::string("\x05\x03\x00\x00", 4)) + pbNumber(2, 16)));
        std::map<std::string, geodat::Domains> sites;
        std::map<std::string, std::vector<std::string>> ips;
        geodat::sites(geosite, { "ru", "ads" }, sites);
        geodat::ips(geoip, { "ru" }, ips);
        const std::wstring dir = paths::routingProfileDir(profile.name);
        std::error_code ignored;
        std::filesystem::create_directories(dir, ignored);
        writeFile(text::narrow(dir + L"\\" + text::wide(geodat::fileName("geosite", "ru"))), geodat::ruleSet(sites["ru"]));
        writeFile(text::narrow(dir + L"\\" + text::wide(geodat::fileName("geosite", "ads"))), geodat::ruleSet(sites["ads"]));
        writeFile(text::narrow(dir + L"\\" + text::wide(geodat::fileName("geoip", "ru"))), geodat::ruleSet(ips["ru"]));
    }

    Routing routingState;
    routingState.profiles = { profile };
    routingState.activeProfile = profile.name;
    SingBoxConfig::ProfileFiles files;
    files.dir = text::narrow(paths::routingProfileDir(profile.name));
    for (const std::string& name : routing::geositeCategories(profile)) {
        if (GetFileAttributesW((paths::routingProfileDir(profile.name) + L"\\" + text::wide(geodat::fileName("geosite", name))).c_str()) !=
            INVALID_FILE_ATTRIBUTES) files.ready.insert("geosite:" + name);
    }
    for (const std::string& code : routing::geoipCodes(profile)) {
        if (GetFileAttributesW((paths::routingProfileDir(profile.name) + L"\\" + text::wide(geodat::fileName("geoip", code))).c_str()) !=
            INVALID_FILE_ATTRIBUTES) files.ready.insert("geoip:" + code);
    }
    printf("наборов готово: %zu\n", files.ready.size());

    // Выход "proxy" — socks на закрытый порт loopback: сеть не нужна, проверяем, что ядро
    // приняло наборы и правила профиля.
    Settings proxyMode;
    proxyMode.transport = Transport::Proxy;
    SingBoxConfig::Ports ports;
    ports.clashApi = net::freePort(SingBoxConfig::kClashApiPort, SingBoxConfig::kPortRange);
    ports.proxy = net::freePort(SingBoxConfig::kProxyPort, SingBoxConfig::kPortRange);
    ports.apiSecret = "profile-check";
    Proxy proxy;
    proxy.json = Json::parse(R"({"type":"socks","tag":"proxy","server":"127.0.0.1","server_port":9})");
    const std::string config = SingBoxConfig::build(proxy, routingState, proxyMode, ports, "", files);
    writeFile(text::narrow(paths::dataDir() + L"\\check-profile.json"), config);
    Tunnel core;
    const ULONGLONG started = GetTickCount64();
    const bool ok = core.startWithConfig(config, true, ports.clashApi, ports.apiSecret);
    const ULONGLONG spent = GetTickCount64() - started;
    if (!ok) printf("ядро не приняло профиль: %s\n", core.message().c_str());
    else printf("ядро поднялось с профилем за %llu мс\n", spent);
    // правила видно через api ядра: сколько их и есть ли среди них наборы профиля
    bool rulesSeen = false;
    if (ok) {
        const http::Response rules = http::get("http://127.0.0.1:" + std::to_string(ports.clashApi) + "/rules", nullptr, 3000,
                                               http::RequestProfile::General, ports.apiSecret);
        rulesSeen = rules.ok && rules.body.find("profile-geosite-") != std::string::npos &&
                    rules.body.find("profile-geoip-") != std::string::npos;
        printf("правила в ядре: %s\n", rulesSeen ? "наборы профиля на месте" : "наборов профиля не видно");
    }
    core.stop();
    applog::close();
    const bool passed = ok && (internet || files.ready.size() == 3) && rulesSeen;
    printf("%s\n", passed ? "профиль маршрутов: работает" : "профиль маршрутов: проверка не прошла");
    return passed ? 0 : 1;
}

int main(int argc, char** argv) {
    if (argc >= 2 && std::string(argv[1]) == "--profile") {
        const std::string mode = argc >= 3 ? argv[2] : "";
        return checkProfile(mode == "internet", mode == "runet");
    }
    if (argc >= 2 && std::string(argv[1]) == "--xray") {
        return checkXrayConfigs();
    }
    if (argc >= 2 && std::string(argv[1]) == "--xraylive") {
        return checkXrayLive(argc >= 3 && std::string(argv[2]) == "internet");
    }
    if (argc >= 3 && std::string(argv[1]) == "--subfile") {
        return checkSubscriptionFile(argv[2], argc >= 4 ? argv[3] : "");
    }
    if (argc == 4 && std::string(argv[1]) == "--refresh-check") {
        return checkRefreshedServer(text::wide(argv[2]), argv[3]);
    }
    const bool relayCheck = argc == 5 && std::string(argv[1]) == "--relay-check";
    const bool traceCheck = (argc == 5 || argc == 6) && std::string(argv[1]) == "--path-check";
    if (relayCheck || traceCheck) {
        const int tracePort = traceCheck ? text::toInt(argv[4], 0) : 0;
        if (traceCheck && (tracePort <= 0 || tracePort > 65535)) return 2;

        AppState state;
        if (!Storage::loadFrom(text::wide(argv[2]), state)) {
            printf("файл профилей не удалось прочитать\n");
            return 2;
        }
        const auto find = [&](const std::string& name) {
            return std::find_if(state.servers.begin(), state.servers.end(), [&](const Server& server) {
                return server.unsupported.empty() && server.name.find(name) != std::string::npos;
            });
        };
        const char* relayName = relayCheck ? argv[4] : argc == 6 ? argv[5] : nullptr;
        const auto entry = find(argv[3]);
        const auto relay = relayName ? find(relayName) : state.servers.end();
        if (entry == state.servers.end() || (relayName && (relay == state.servers.end() || entry == relay))) {
            printf("не нашлось указанных профилей\n");
            return 2;
        }
        try {
            return checkConnection({ entry->link }, relayName ? relay->link : std::string(), tracePort);
        } catch (const std::exception&) {
            printf("не удалось собрать конфиг для проверки маршрута\n");
            return 2;
        }
    }
    if (argc == 3 && std::string(argv[1]) == "--single") {
        return checkConnection({ argv[2] });
    }
    if (argc >= 4 && std::string(argv[1]) == "--failover") {
        // Ссылка или «файл-подписки|часть имени»: тогда берём первый подходящий сервер
        // из сохранённой подписки (так удобно проверять JSON-конфиги провайдера).
        std::vector<std::string> links;
        for (int i = 2; i < argc; ++i) {
            const std::string arg = argv[i];
            const size_t bar = arg.find('|');
            if (arg.find("://") != std::string::npos || bar == std::string::npos) {
                links.push_back(arg);
                continue;
            }
            std::ifstream in(arg.substr(0, bar).c_str(), std::ios::binary);
            const std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            // части имени через «+»: должны найтись все (эмодзи в аргументах не доезжают)
            const std::string filter = arg.substr(bar + 1);
            std::vector<std::string> parts;
            for (size_t from = 0; from <= filter.size();) {
                const size_t plus = std::min(filter.find('+', from), filter.size());
                parts.push_back(filter.substr(from, plus - from));
                from = plus + 1;
            }
            auto matches = [&](const std::string& name) {
                for (const std::string& part : parts) {
                    if (name.find(part) == std::string::npos) return false;
                }
                return true;
            };
            std::string found;
            for (const Server& server : LinkParser::parseSubscription(body, "file")) {
                if (server.unsupported.empty() && matches(server.name)) {
                    found = server.link;
                    break;
                }
            }
            if (found.empty()) {
                printf("в подписке нет сервера с именем «%s»\n", filter.c_str());
                return 2;
            }
            links.push_back(found);
        }
        return checkConnection(links);
    }
    if (argc >= 2 && std::string(argv[1]) == "--env") {
        // тот же снимок, что уходит в журнал при запуске: удобно спросить у человека,
        // не заставляя его искать файл журнала
        for (const std::string& line : env::describe(env::take())) printf("%s\n", line.c_str());
        return 0;
    }
    if (argc >= 3 && std::string(argv[1]) == "--update") {
        // тот же путь, что у программы: живой ответ github и строгий разбор выпуска
        const update::Info info = update::check(argv[2], nullptr);
        if (!info.found) {
            printf("для %s обновления нет\n", argv[2]);
            return 1;
        }
        printf("для %s есть %s\n%s\n", argv[2], info.version.c_str(), info.url.c_str());
        return 0;
    }
    if (argc >= 2 && std::string(argv[1]) == "--stoptest") {
        return checkStop();
    }
    if (argc >= 2 && std::string(argv[1]) == "--readiness") {
        return checkReadiness();
    }
    if (argc >= 3 && std::string(argv[1]) == "--qr") {
        // Матрица QR строками из 0 и 1: так её можно проверить сторонним декодером.
        const qr::Code code = qr::encode(argv[2]);
        if (code.size == 0) {
            printf("не помещается в QR\n");
            return 1;
        }
        printf("version %d mask %d size %d\n", code.version, code.mask, code.size);
        for (int y = 0; y < code.size; ++y) {
            std::string row;
            for (int x = 0; x < code.size; ++x) row.push_back(code.dark(x, y) ? '1' : '0');
            printf("%s\n", row.c_str());
        }
        return 0;
    }
    if (argc >= 2 && std::string(argv[1]) == "--delay") {
        std::vector<std::string> links;
        for (int i = 2; i < argc; ++i) links.push_back(argv[i]);
        return checkDelay(links);
    }
    if (argc == 2 && std::string(argv[1]) == "--traffic-health") return checkTrafficHealth();
    if (argc >= 2 && std::string(argv[1]) == "--apisecret") {
        return checkApiSecret(argc >= 3 && std::string(argv[2]) == "internet");
    }
    if (argc >= 2 && std::string(argv[1]) == "--stress") {
        return checkStress(argc >= 3 ? atoi(argv[2]) : 20);
    }
    if (argc >= 3 && std::string(argv[1]) == "--sub") {
        return checkSubscription(argv[2]);
    }
    if (argc >= 3 && std::string(argv[1]) == "--vpn") {
        return checkVpn(argv[2], argc >= 4 ? atoi(argv[3]) : 8);
    }
    if (argc < 2) {
        printf("укажи папку куда складывать конфиги, --sub <подписка> или --vpn <ссылка> [секунды]\n");
        return 2;
    }
    std::string dir = argv[1];
    Settings settings;
    int bad = 0;

    printf("все протоколы, режим \"все через впн\":\n");
    for (const Sample& s : kSamples) {
        bad += dump(dir, s.file, s.link, routingFor(AppMode::All), settings);
    }

    printf("\nразделение трафика по процессам:\n");
    bad += dump(dir, "split-only", kRoutingSample, routingFor(AppMode::Only), settings);
    bad += dump(dir, "split-except", kRoutingSample, routingFor(AppMode::Except), settings);

    printf("\nглухой туннель, он же защита при обрыве:\n");
    {
        std::string path = dir + "/blocking.json";
        if (writeFile(path, SingBoxConfig::buildBlocking(settings))) {
            printf("  %-22s ->  blocking.json\n", "kill switch");
        } else {
            printf("  %-22s НЕ ЗАПИСАЛСЯ ФАЙЛ\n", "kill switch");
            bad++;
        }
    }

    printf("\nтолько выбранные сайты через впн:\n");
    {
        Routing onlySites = routingFor(AppMode::All);
        onlySites.siteMode = SiteMode::Only;
        bad += dump(dir, "only-sites", kRoutingSample, onlySites, settings);
    }

    printf("\nгруппа автовыбора:\n");
    {
        // Собираем группу из всех протоколов сразу: так проверяется, что ядро принимает
        // urltest с любым участником, а не только с vless.
        SingBoxConfig::Target target;
        for (const Sample& sample : kSamples) {
            try {
                const std::string tag = std::string("srv-") + sample.file;
                Proxy member = LinkParser::toProxy(sample.link, tag);
                // wireguard живет в отдельной секции и участником группы быть не может
                if (member.isEndpoint) continue;
                target.group.push_back({ tag, member });
            } catch (const std::exception&) {
                continue;
            }
        }
        std::string path = dir + "/auto-group.json";
        if (writeFile(path, SingBoxConfig::build(target, routingFor(AppMode::All), settings,
                                                SingBoxConfig::Ports(), text::narrow(paths::geoDir())))) {
            printf("  %-22s участников %zu  ->  auto-group.json\n", "автовыбор", target.group.size());
        } else {
            printf("  %-22s НЕ ЗАПИСАЛСЯ ФАЙЛ\n", "автовыбор");
            bad++;
        }
    }

    printf("\nрежим без прав администратора:\n");
    Settings viaProxy;
    viaProxy.transport = Transport::Proxy;
    bad += dump(dir, "system-proxy", kRoutingSample, routingFor(AppMode::All), viaProxy);
    {
        std::string path = dir + "/system-proxy-blocking.json";
        if (writeFile(path, SingBoxConfig::buildBlocking(viaProxy))) {
            printf("  %-22s ->  system-proxy-blocking.json\n", "kill switch");
        } else {
            printf("  %-22s НЕ ЗАПИСАЛСЯ ФАЙЛ\n", "kill switch");
            bad++;
        }
    }

    printf("\nвключенный ipv6:\n");
    Settings withIpv6;
    withIpv6.ipv6 = true;
    bad += dump(dir, "ipv6", kRoutingSample, routingFor(AppMode::All), withIpv6);

    Settings ownDns;
    ownDns.dns = RemoteDns::Custom;
    ownDns.customDnsUrl = "https://dns.example:8443/profile";
    bad += dump(dir, "custom-doh", kRoutingSample, routingFor(AppMode::All), ownDns);
    ownDns.customDnsUrl = "https://[2606:4700:4700::1111]/dns-query";
    bad += dump(dir, "custom-doh-ipv6", kRoutingSample, routingFor(AppMode::All), ownDns);

    Settings guarded;
    guarded.killSwitch = true;
    bad += dump(dir, "guard-bootstrap", kRoutingSample, routingFor(AppMode::All), guarded);
    ownDns.killSwitch = true;
    bad += dump(dir, "guard-custom-doh", kRoutingSample, routingFor(AppMode::All), ownDns);
    Settings bound;
    bound.outboundInterface = "Ethernet";
    bad += dump(dir, "explicit-interface", kRoutingSample, routingFor(AppMode::All), bound);

    printf("\nне разобралось: %d\n", bad);
    return bad == 0 ? 0 : 1;
}
