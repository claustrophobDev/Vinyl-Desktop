// гоняет ссылки через парсер и складывает конфиги в файлы, дальше их жует sing-box check

#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <windows.h>

#include "app/Env.h"
#include "app/Log.h"
#include "app/Paths.h"
#include "core/Errors.h"
#include "core/LinkParser.h"
#include "core/SingBoxConfig.h"
#include "core/Text.h"
#include "data/Models.h"
#include "net/Http.h"
#include "net/Ping.h"
#include "net/Update.h"
#include "net/Host.h"
#include "vpn/Tunnel.h"
#include "vpn/Stats.h"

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
    stats.start(core.apiPort());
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

int main(int argc, char** argv) {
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
    bad += dump(dir, "split-only", kSamples[0].link, routingFor(AppMode::Only), settings);
    bad += dump(dir, "split-except", kSamples[0].link, routingFor(AppMode::Except), settings);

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
        bad += dump(dir, "only-sites", kSamples[0].link, onlySites, settings);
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
    bad += dump(dir, "system-proxy", kSamples[0].link, routingFor(AppMode::All), viaProxy);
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
    bad += dump(dir, "ipv6", kSamples[0].link, routingFor(AppMode::All), withIpv6);

    Settings ownDns;
    ownDns.dns = RemoteDns::Custom;
    ownDns.customDnsUrl = "https://dns.example:8443/profile";
    bad += dump(dir, "custom-doh", kSamples[0].link, routingFor(AppMode::All), ownDns);
    ownDns.customDnsUrl = "https://[2606:4700:4700::1111]/dns-query";
    bad += dump(dir, "custom-doh-ipv6", kSamples[0].link, routingFor(AppMode::All), ownDns);

    Settings guarded;
    guarded.killSwitch = true;
    bad += dump(dir, "guard-bootstrap", kSamples[0].link, routingFor(AppMode::All), guarded);
    ownDns.killSwitch = true;
    bad += dump(dir, "guard-custom-doh", kSamples[0].link, routingFor(AppMode::All), ownDns);
    Settings bound;
    bound.outboundInterface = "Ethernet";
    bad += dump(dir, "explicit-interface", kSamples[0].link, routingFor(AppMode::All), bound);

    printf("\nне разобралось: %d\n", bad);
    return bad == 0 ? 0 : 1;
}
