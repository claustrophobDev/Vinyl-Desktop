#include <winsock2.h>
#include <ws2tcpip.h>

#include "vpn/Tunnel.h"

#include <wininet.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <bcrypt.h>

#include <fstream>

#include "app/Log.h"
#include "app/Paths.h"
#include "core/Errors.h"
#include "core/GeoDat.h"
#include "core/LinkParser.h"
#include "core/RoutingProfile.h"
#include "core/SingBoxConfig.h"
#include "core/Text.h"
#include "net/Http.h"
#include "net/Host.h"
#include "vpn/ServerAddresses.h"
#include "vpn/SystemProxy.h"

namespace {

// Входы моста к Xray. Свой диапазон, подальше от api и прокси, и отдельный от
// проверки серверов: та может работать одновременно с туннелем.
constexpr int kXrayPort = 23180;
constexpr int kXrayPortSpan = 2000;

// пока шлем ctrl+break, это событие прилетает и нам. обработчик, который вернул TRUE,
// считается отработавшим, и винда нас не закрывает
BOOL WINAPI swallowCtrl(DWORD) {
    return TRUE;
}

// ядро красит вывод, в логе остаются управляющие последовательности вида ESC[31m
std::string stripAnsi(const std::string& line) {
    std::string out;
    out.reserve(line.size());
    for (size_t i = 0; i < line.size(); i++) {
        if (line[i] == '\x1b') {
            while (i < line.size() && line[i] != 'm') i++;
            continue;
        }
        if (line[i] != '\r') out.push_back(line[i]);
    }
    return out;
}

// последняя строка с ошибкой из лога ядра
std::string lastCoreError() {
    std::ifstream in(paths::coreLogFile().c_str(), std::ios::binary | std::ios::ate);
    if (!in) return std::string();
    const std::streamoff size = in.tellg();
    in.seekg(size > 8192 ? size - 8192 : 0);

    std::string line;
    std::string last;
    while (std::getline(in, line)) {
        std::string clean = stripAnsi(line);
        if (clean.find("FATAL") != std::string::npos || clean.find("ERROR") != std::string::npos) {
            last = clean;
        }
    }
    return last;
}

// переводим ошибку ядра на понятный язык, иначе человеку не за что зацепиться
std::string explainCoreError() {
    const std::string raw = lastCoreError();
    if (raw.find("Access is denied") != std::string::npos ||
        raw.find("access is denied") != std::string::npos) {
        return "Нет прав администратора. Запустите Vinyl от имени администратора";
    }
    if (raw.find("wintun") != std::string::npos || raw.find("Wintun") != std::string::npos) {
        return "Рядом с программой нет wintun.dll в папке core";
    }
    if (raw.find("Only one usage") != std::string::npos ||
        raw.find("address already in use") != std::string::npos) {
        return "Порт занят другой программой, возможно уже запущен другой VPN";
    }
    if (raw.find("already exists") != std::string::npos) {
        return "Адрес туннеля занят другим VPN-клиентом. Отключите его и попробуйте снова";
    }
    // Ошибки разбора выхода почти всегда значат битый или устаревший ключ сервера.
    const std::string lower = text::lower(raw);
    if (lower.find("uuid") != std::string::npos) {
        return "У сервера неверный ключ доступа (UUID). Обновите подписку или выберите другой сервер";
    }
    if (lower.find("public_key") != std::string::npos || lower.find("public key") != std::string::npos ||
        lower.find("short_id") != std::string::npos) {
        return "У сервера неверные параметры Reality. Обновите подписку или выберите другой сервер";
    }
    if (lower.find("unknown transport") != std::string::npos || lower.find("unsupported transport") != std::string::npos ||
        lower.find("unknown outbound type") != std::string::npos) {
        return "Ядро не поддерживает протокол этого сервера. Выберите другой сервер";
    }
    if (lower.find("rule-set") != std::string::npos || lower.find("rule_set") != std::string::npos) {
        return "Не загрузились готовые списки сайтов из папки geo. Переустановите Vinyl или выключите наборы в маршрутах";
    }
    if (lower.find("decode config") != std::string::npos || lower.find("unknown field") != std::string::npos) {
        return "Ядро не приняло настройки этого сервера. Обновите подписку; если не поможет — пришлите отчёт из диагностики";
    }
    if (raw.empty()) return "Ядро не запустилось, подробности в data\\core.log";

    // оставляем только текст после метки уровня
    const size_t mark = raw.find("FATAL");
    std::string tail = mark == std::string::npos ? raw : raw.substr(mark + 5);
    tail = text::trim(tail);
    // отрезаем счетчик времени вида [0000]
    if (!tail.empty() && tail[0] == '[') {
        const size_t close = tail.find(']');
        if (close != std::string::npos) tail = text::trim(tail.substr(close + 1));
    }
    if (tail.size() > 160) tail = tail.substr(0, 160) + "…";
    return tail.empty() ? "Ядро не запустилось, подробности в data\\core.log" : tail;
}

// 128 бит из системного генератора, в hex: такой секрет не подобрать перебором
// за время одного сеанса, а в заголовок он ложится без экранирования.
std::string randomSecret() {
    unsigned char bytes[16] = {};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) return {};
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (unsigned char b : bytes) {
        out.push_back(hex[b >> 4]);
        out.push_back(hex[b & 15]);
    }
    return out;
}

bool writeConfig(const std::string& config, std::string& error) {
    std::ofstream out(paths::configFile().c_str(), std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "Не удалось записать конфиг рядом с программой";
        return false;
    }
    out << config;
    out.close();
    if (!out) {
        error = "Конфиг записался не полностью";
        return false;
    }
    return true;
}

} // namespace

Tunnel::~Tunnel() {
    stop();
}

void Tunnel::onState(std::function<void(VpnState, const std::string&)> callback) {
    std::lock_guard<std::mutex> lock(mutex_);
    callback_ = std::move(callback);
}

std::string Tunnel::message() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return message_;
}

std::string Tunnel::apiSecret() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return apiSecret_;
}

void Tunnel::setState(VpnState state, const std::string& message) {
    std::function<void(VpnState, const std::string&)> callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        message_ = message;
        state_.store(state);
        callback = callback_;
    }
    if (callback) callback(state, message);
}

namespace {

// Наборы правил подключаем только если их файлы лежат рядом. Иначе ядро полезет за ними
// в сеть прямо на старте и, не дотянувшись, откажется запускаться целиком.
std::string readyGeoDir() {
    const std::wstring dir = paths::geoDir();
    for (const std::string& name : SingBoxConfig::geoFileNames()) {
        const std::wstring file = dir + L"\\" + text::wide(name);
        if (GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES) {
            applog::line("нет файла набора " + name + ", маршруты по спискам отключены");
            return std::string();
        }
    }
    return text::narrow(dir);
}

// Наборы включённого профиля маршрутов, которые уже собраны. Чего нет — профиль пока
// обходится без этого: подключиться важнее, чем дождаться базы провайдера.
SingBoxConfig::ProfileFiles readyProfileFiles(const Routing& routing) {
    SingBoxConfig::ProfileFiles files;
    const RoutingProfile* profile = routing.active();
    if (!profile) return files;
    const std::wstring dir = paths::routingProfileDir(profile->name);
    files.dir = text::narrow(dir);
    std::vector<std::string> missing;
    auto look = [&](const char* kind, const std::set<std::string>& names) {
        for (const std::string& name : names) {
            const std::wstring path = dir + L"\\" + text::wide(geodat::fileName(kind, name));
            WIN32_FILE_ATTRIBUTE_DATA info{};
            if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info) && (info.nFileSizeLow > 0 || info.nFileSizeHigh > 0)) {
                files.ready.insert(std::string(kind) + ":" + name);
            } else {
                missing.push_back(std::string(kind) + ":" + name);
            }
        }
    };
    look("geosite", routing::geositeCategories(*profile));
    look("geoip", routing::geoipCodes(*profile));
    if (!missing.empty()) {
        applog::line("профиль маршрутов «" + profile->name + "»: пока без " + std::to_string(missing.size()) +
                     " списков, базы ещё не собраны");
    }
    return files;
}

} // namespace

bool Tunnel::start(const std::vector<Server>& servers, const Routing& routing, const Settings& settings,
                   bool failover, const Server* relay) {
    if (servers.empty()) {
        stop(false);
        setState(VpnState::Error, "Сервер не выбран");
        return false;
    }
    const Server& server = servers.front();
    if (!server.unsupported.empty()) {
        stop(false);
        setState(VpnState::Error, server.unsupported);
        return false;
    }

    // Галка ipv6 включает адрес ipv6 на туннеле, и винда начинает считать, что ipv6 в
    // системе есть. Если провайдер его не раздает, все что идет напрямую (рф-сайты,
    // выбранные приложения) упирается в unreachable network и просто не открывается.
    // Поэтому спрашиваем систему, а не только настройку.
    Settings actual = settings;
    if (actual.ipv6 && !net::hasGlobalIpv6()) {
        actual.ipv6 = false;
        applog::line("ipv6 выключен: у машины нет своего ipv6-адреса");
    }

    // Порты выбираем перед каждым запуском: рядом мог появиться другой клиент,
    // а ядро на занятом порту просто падает и человек видит невнятную ошибку.
    SingBoxConfig::Ports ports;
    const bool protect = actual.transport == Transport::Tunnel && actual.killSwitch;
    if (protect) ports.tunName = "Vinyl-" + std::to_string(GetCurrentProcessId());
    // При смене сервера старое ядро ещё живо и держит свои порты: «занят» про них —
    // не новость, а шум в журнале при каждом переключении.
    const bool ownCoreAlive = process_ && WaitForSingleObject(process_, 0) != WAIT_OBJECT_0;
    const int previousApi = apiPort_.load();
    ports.clashApi = net::freePort(SingBoxConfig::kClashApiPort, SingBoxConfig::kPortRange);
    if (actual.transport == Transport::Proxy) {
        ports.proxy = net::freePort(SingBoxConfig::kProxyPort, SingBoxConfig::kPortRange);
    }
    if (ports.clashApi == 0 || ports.proxy == 0) {
        stop(false);
        setState(VpnState::Error, "Все порты заняты другими программами");
        return false;
    }
    if (ports.clashApi != SingBoxConfig::kClashApiPort && !(ownCoreAlive && previousApi == SingBoxConfig::kClashApiPort)) {
        applog::line("порт api занят, берем " + std::to_string(ports.clashApi));
    }
    if (ports.proxy != SingBoxConfig::kProxyPort && !ownCoreAlive) {
        applog::line("порт прокси занят, берем " + std::to_string(ports.proxy));
    }
    apiPort_.store(ports.clashApi);
    ports.apiSecret = randomSecret();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        apiSecret_ = ports.apiSecret;
    }

    // Собираем группу автовыбора. Участником может стать не каждый: wireguard в sing-box
    // живет отдельной секцией и в группу не умеет, а часть ссылок ядро просто не понимает.
    // Серверы через Xray участвуют на общих правах, если xray.exe на месте.
    const bool haveXray = XraySidecar::available();
    SingBoxConfig::Target target;
    if (servers.size() > 1 && !relay) {
        for (const Server& item : servers) {
            if (!item.unsupported.empty()) continue;
            if (!item.xray.empty() && !haveXray) continue;
            try {
                Proxy member = LinkParser::toProxy(item.link, item.id);
                if (member.isEndpoint) continue;
                target.group.push_back({ item.id, member });
            } catch (const std::exception&) {
                continue;
            }
        }
        // один участник — это уже не группа, смысла в замерах нет
        if (target.group.size() < 2) target.group.clear();
        // Страховка держится за выбранный сервер: если он сам в группу не годится
        // (wireguard, нет Xray), подключаем его одного, как раньше.
        if (failover && (target.group.empty() || target.group.front().tag != server.id)) target.group.clear();
        target.failover = failover && !target.group.empty();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        failoverTags_.clear();
        if (target.failover) {
            for (const SingBoxConfig::GroupMember& member : target.group) failoverTags_.push_back(member.tag);
        }
    }

    std::string config;
    XrayConfig::Bridge bridge;
    try {
        if (target.group.empty()) {
            target.single = server.directTransport ? *server.directTransport : LinkParser::toProxy(server.link);
            if (server.directTransport) applog::line("Подключаемся через XHTTP на том же IP выбранного сервера");
        }
        if (relay) {
            if (relay->id == server.id || relay->link == server.link || !relay->unsupported.empty()) {
                throw NotSupportedError("Выберите другой промежуточный сервер");
            }
            target.relay = LinkParser::toProxy(relay->link, SingBoxConfig::kRelayTag);
        }

        std::vector<Proxy*> proxies;
        if (target.group.empty()) proxies.push_back(&target.single);
        for (SingBoxConfig::GroupMember& member : target.group) proxies.push_back(&member.proxy);
        if (relay) proxies.push_back(&target.relay);
        // Адреса серверов узнаём сами, а не через DNS провайдера связи: см. net/Resolve.h.
        ports.serverAddresses = serveraddr::resolve(std::vector<const Proxy*>(proxies.begin(), proxies.end()), 2500);

        // Каждому серверу через Xray — свой socks-вход, и ещё один вход у sing-box,
        // через который Xray сам выходит в сеть.
        std::vector<Proxy*> viaXray;
        for (Proxy* proxy : proxies) {
            if (proxy->xray.is_null()) continue;
            XrayConfig::pinAddress(proxy->xray, ports.serverAddresses);
            viaXray.push_back(proxy);
        }
        const bool relayThroughXray = relay && !target.single.xray.is_null();
        if (relay && !relayThroughXray) target.single.json["detour"] = SingBoxConfig::kRelayTag;
        if (!viaXray.empty()) {
            if (!haveXray) throw NotSupportedError("Рядом с программой нет core\\xray.exe: без него серверы REALITY, XHTTP и mKCP не работают");
            const size_t egressPorts = relayThroughXray ? 2 : 1;
            const std::vector<int> xrayPorts = net::freePorts(kXrayPort, kXrayPortSpan, viaXray.size() + egressPorts);
            if (xrayPorts.empty()) throw NotSupportedError("Все порты для Xray заняты другими программами");
            bridge.password = randomSecret();
            bridge.egressPort = xrayPorts.front();
            if (relayThroughXray) bridge.relayEgressPort = xrayPorts[1];
            bridge.spare.assign(xrayPorts.begin() + static_cast<std::ptrdiff_t>(egressPorts), xrayPorts.end());
            for (Proxy* proxy : viaXray) {
                const bool final = proxy == &target.single;
                bridge.attach(*proxy, final ? LinkParser::kProxyTag : proxy->xray.value("tag", ""),
                              final && relayThroughXray);
            }
            target.xrayEgress = XrayConfig::egressInbound(bridge);
            if (relayThroughXray) target.xrayRelayEgress = XrayConfig::egressInbound(bridge, true);
        }
        config = SingBoxConfig::build(target, routing, actual, ports, readyGeoDir(), readyProfileFiles(routing));
    } catch (const std::exception& e) {
        stop(false);
        setState(VpnState::Error, e.what());
        return false;
    }

    if (protect) {
        std::string error;
        if (!guard_.arm(paths::coreExe(), error)) {
            guardHeld_.store(guard_.ownsSession());
            guardHealthy_.store(guard_.active());
            setState(VpnState::Error, "Не удалось включить защиту трафика. " + error);
            return false;
        }
        guardHeld_.store(true);
        guardHealthy_.store(true);
    }
    if (!startConfig(config, true, ports.clashApi,
                     actual.transport == Transport::Proxy ? ports.proxy : 0,
                     protect ? text::wide(ports.tunName) : std::wstring(),
                     bridge.empty() ? nullptr : &bridge)) return false;
    if (target.group.empty()) {
        applog::line("сервер " + server.host + ":" + std::to_string(server.port) +
                     (server.xray.empty() ? "" : " через Xray (" + server.xray + ")") +
                     (relay ? ", промежуточный профиль: " + relay->name : ""));
    } else if (target.failover) {
        applog::line("сервер " + server.host + ":" + std::to_string(server.port) +
                     (server.xray.empty() ? "" : " через Xray (" + server.xray + ")") +
                     ", запасных: " + std::to_string(target.group.size() - 1));
    } else {
        applog::line("автовыбор из " + std::to_string(target.group.size()) + ", ядро переключает само");
    }
    return true;
}

std::vector<std::string> Tunnel::failoverTags() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return failoverTags_;
}

bool Tunnel::startBlocking(const Settings& settings) {
    Settings actual = settings;
    if (actual.ipv6 && !net::hasGlobalIpv6()) actual.ipv6 = false;

    SingBoxConfig::Ports ports;
    if (actual.transport == Transport::Proxy) {
        ports.proxy = net::freePort(SingBoxConfig::kProxyPort, SingBoxConfig::kPortRange);
        ports.clashApi = net::freePort(SingBoxConfig::kClashApiPort, SingBoxConfig::kPortRange);
        if (ports.proxy == 0 || ports.clashApi == 0) return false;
        ports.apiSecret = randomSecret();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        apiSecret_ = ports.apiSecret;
    }
    if (!startConfig(SingBoxConfig::buildBlocking(actual, ports), actual.transport == Transport::Proxy, ports.clashApi,
                     actual.transport == Transport::Proxy ? ports.proxy : 0)) return false;
    applog::line("трафик заблокирован до восстановления связи");
    return true;
}

bool Tunnel::waitUntilReady() {
    // Пока api ядра молчит, туннеля еще нет: ядро успевает поднять адаптер, разобрать
    // конфиг и стянуть геосписки. Раньше мы просто ждали 700 мс и писали "подключено",
    // хотя сайты в этот момент еще не открывались.
    const std::string url = "http://127.0.0.1:" + std::to_string(apiPort_.load()) + "/version";
    const std::string secret = apiSecret();
    const ULONGLONG deadline = GetTickCount64() + 8000;

    for (;;) {
        if (stopping_.load()) return false;
        if (http::get(url, &stopping_, 700, http::RequestProfile::General, secret).ok) return true;
        if (GetTickCount64() >= deadline) return false;
        // ждем на процессе, а не спим: если ядро умрет, выйдем сразу
        if (WaitForSingleObject(process_, 150) == WAIT_OBJECT_0) return false;
    }
}

bool Tunnel::startWithConfig(const std::string& config, bool waitForApi, int apiPort, const std::string& secret) {
    // Конфиги проверялки не меняют системный прокси. Владение нельзя угадывать по
    // JSON: сессию открывает только start()/startBlocking() в режиме Proxy.
    {
        // У готового конфига свой секрет или никакого: старый ему не подходит.
        std::lock_guard<std::mutex> lock(mutex_);
        apiSecret_ = secret;
    }
    return startConfig(config, waitForApi, apiPort, 0);
}

bool Tunnel::startConfig(const std::string& config, bool waitForApi, int apiPort, int proxyPort,
                         const std::wstring& guardedTun, const XrayConfig::Bridge* bridge) {
    if (apiPort > 0) apiPort_.store(apiPort);
    if (!stop(false)) return false;
    if (ownedProxy_) {
        setState(VpnState::Error, "Не удалось вернуть прежние настройки прокси. Повторите отключение");
        return false;
    }
    stopping_.store(false);
    gracefulStop_.store(false);
    setState(VpnState::Starting, "");

    std::string error;
    if (guardedTun.empty() && guardHeld_.load()) {
        if (!guard_.disarm(error)) {
            setState(VpnState::Error, "Не удалось снять предыдущую защиту трафика. " + error);
            return false;
        }
        guardHeld_.store(false);
        guardHealthy_.store(false);
    }
    if (!writeConfig(config, error)) {
        setState(VpnState::Error, error);
        return false;
    }

    std::wstring exe = paths::coreExe();
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        setState(VpnState::Error, "Рядом с программой нет папки core с sing-box.exe");
        return false;
    }

    // Xray поднимаем первым: группа автовыбора начинает мерить серверы сразу после
    // старта ядра, и закрытый вход выглядел бы для неё мёртвым сервером.
    if (bridge != nullptr && !bridge->empty()) {
        // В группе сервер, который Xray не принял, просто выпадает: остальные работают.
        // Одиночный сервер выпасть не может, тогда это ошибка подключения.
        std::vector<std::string> rejected;
        const bool group = bridge->members.size() > 1 || bridge->members.front().tag != LinkParser::kProxyTag;
        if (!xray_.start(*bridge, paths::xrayConfigFile(), paths::xrayLogFile(), &stopping_, error,
                         group ? &rejected : nullptr)) {
            setState(VpnState::Error, error);
            return false;
        }
        if (!rejected.empty()) applog::line("серверов, которые Xray не принял: " + std::to_string(rejected.size()));
    }

    // весь вывод ядра пишем в свой файл, иначе он просто теряется.
    // ядро пишет строчку на каждое сорванное соединение, так что на плохой сети файл
    // разрастается быстро: раз в запуск смотрим размер и начинаем с чистого листа
    DWORD creation = OPEN_ALWAYS;
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (GetFileAttributesExW(paths::coreLogFile().c_str(), GetFileExInfoStandard, &info) &&
        (info.nFileSizeHigh > 0 || info.nFileSizeLow > 2 * 1024 * 1024)) {
        creation = CREATE_ALWAYS;
    }

    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    logFile_ = CreateFileW(paths::coreLogFile().c_str(), FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                           creation, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (logFile_ == INVALID_HANDLE_VALUE) logFile_ = nullptr;

    // ядро в job, чтобы при падении окна туннель не остался висеть в системе
    job_ = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job_ || !SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        closeProcess();
        setState(VpnState::Error, "Не удалось подготовить безопасный запуск ядра");
        return false;
    }

    std::wstring commandLine = L"\"" + exe + L"\" run -c \"" + paths::configFile() + L"\" -D \"" + paths::dataDir() + L"\"";
    std::wstring workDir = paths::coreDir();

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = logFile_;
    si.hStdError = logFile_;
    si.hStdInput = nullptr;

    PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> mutableLine(commandLine.begin(), commandLine.end());
    mutableLine.push_back(L'\0');

    // Старую сессию уже закончил stop() выше. Сохранять раньше нельзя: её уборка
    // затёрла бы новый снимок. При ошибке записи ядро не получает право менять сеть.
    if (proxyPort > 0) {
        ownedProxy_ = sysproxy::begin(proxyPort);
        if (!ownedProxy_) {
            closeProcess();
            setState(VpnState::Error, "Не удалось сохранить прежние настройки прокси. Подключение отменено");
            return false;
        }
    }

    // консоль скрытая, она нужна только чтобы потом послать ctrl+break.
    // группа своя, иначе это событие прилетит и нам
    BOOL ok = CreateProcessW(exe.c_str(), mutableLine.data(), nullptr, nullptr, TRUE,
                             CREATE_NEW_CONSOLE | CREATE_NEW_PROCESS_GROUP | CREATE_SUSPENDED,
                             nullptr, workDir.c_str(), &si, &pi);
    if (!ok) {
        DWORD code = GetLastError();
        applog::line("не запустился sing-box, ошибка " + std::to_string(code));
        closeProcess();
        restoreOwnedProxy();
        setState(VpnState::Error, "Не удалось запустить ядро, ошибка " + std::to_string(code));
        return false;
    }

    process_ = pi.hProcess;
    if (!AssignProcessToJobObject(job_, process_) || ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
        DWORD code = GetLastError();
        TerminateProcess(process_, code);
        CloseHandle(pi.hThread);
        closeProcess();
        restoreOwnedProxy();
        setState(VpnState::Error, "Не удалось запустить ядро, ошибка " + std::to_string(code));
        return false;
    }
    CloseHandle(pi.hThread);

    // если конфиг кривой, ядро умирает почти сразу, так что немного подождем
    DWORD ready = WaitForSingleObject(process_, 700);
    if (ready != WAIT_TIMEOUT) {
        DWORD code = 1;
        GetExitCodeProcess(process_, &code);
        closeProcess();
        restoreOwnedProxy();
        const std::string reason = explainCoreError();
        applog::line("ядро сразу вышло с кодом " + std::to_string(code) + ": " + reason);
        setState(VpnState::Error, reason);
        return false;
    }

    if (waitForApi && !waitUntilReady()) {
        // ядро могло умереть уже на этом шаге, тогда объясняем причину
        if (WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) {
            DWORD code = 1;
            GetExitCodeProcess(process_, &code);
            closeProcess();
            restoreOwnedProxy();
            const std::string reason = explainCoreError();
            applog::line("ядро вышло с кодом " + std::to_string(code) + ": " + reason);
            setState(VpnState::Error, reason);
            return false;
        }
        if (stopping_.load()) return false;
        // Живой процесс не доказывает, что туннель готов. Останавливаем его обычным
        // путём, чтобы следующая попытка не получила занятый порт или старый адаптер.
        applog::line("ядро не ответило по api за 8 секунд, отменяем подключение");
        stop(false);
        setState(VpnState::Error,
                 "Ядро не подтвердило готовность за 8 секунд. Попробуйте подключиться снова; подробности в журнале");
        return false;
    }

    if (ownedProxy_) {
        if (WaitForSingleObject(process_, 0) != WAIT_TIMEOUT || !sysproxy::activate(ownedProxy_)) {
            stop();
            setState(VpnState::Error, ownedProxy_
                ? "Прокси не включён, прежние настройки не восстановлены. Повторите отключение"
                : "Не удалось включить прокси. Проверьте настройки Windows и повторите подключение");
            return false;
        }
    }

    if (!guardedTun.empty()) {
        NET_LUID luid{};
        MIB_IF_ROW2 row{};
        const NETIO_STATUS found = ConvertInterfaceAliasToLuid(guardedTun.c_str(), &luid);
        row.InterfaceLuid = luid;
        // Имя задаётся только нашему ядру. Дополнительно проверяем живой Wintun,
        // чтобы совпадение имени обычного адаптера не стало исключением в защите.
        const bool ownTun = found == NO_ERROR && GetIfEntry2(&row) == NO_ERROR &&
            row.OperStatus == IfOperStatusUp && guardedTun == row.Alias &&
            text::lowerW(row.Description).find(L"wintun") != std::wstring::npos;
        if (!ownTun || !guard_.allowInterface(luid.Value, error) || !guard_.active()) {
            stop(false);
            guardHealthy_.store(guard_.active());
            setState(VpnState::Error, "Туннель не подтверждён для защиты трафика. " + error +
                (guardHealthy_.load() ? " Фильтры защиты остаются включены до отключения Vinyl"
                                      : " Состояние защиты Windows не подтверждено. Повторите подключение или отключитесь"));
            return false;
        }
        guardHealthy_.store(true);
    }

    applog::line("ядро поднялось");
    setState(VpnState::Running, "");

    try {
        watcher_ = std::thread(&Tunnel::watch, this);
    } catch (const std::exception&) {
        stop(false);
        setState(VpnState::Error, "Не удалось запустить наблюдение за ядром");
        return false;
    }
    return true;
}

void Tunnel::watch() {
    if (!process_) return;
    // stop() должен завершаться даже если Windows не смогла прибить процесс.
    // Дескриптор остается открыт до join(), поэтому ожидание не гоняется с closeProcess().
    ULONGLONG checkedGuard = GetTickCount64();
    // Xray ждём вместе с ядром: без него серверы REALITY, XHTTP и mKCP — тупик, хоть ядро и живо.
    const HANDLE watched[] = { process_, xray_.process() };
    const DWORD count = watched[1] != nullptr ? 2 : 1;
    bool xrayDied = false;
    while (!stopping_.load()) {
        DWORD result = WaitForMultipleObjects(count, watched, FALSE, 100);
        if (result == WAIT_OBJECT_0) break;
        if (count == 2 && result == WAIT_OBJECT_0 + 1) {
            xrayDied = true;
            break;
        }
        if (result != WAIT_TIMEOUT) return;
        if (guardHeld_.load() && GetTickCount64() - checkedGuard >= 1000) {
            checkedGuard = GetTickCount64();
            if (!guard_.active()) {
                guardHealthy_.store(false);
                setState(VpnState::Error, "Windows не подтвердила наличие фильтров защиты. Проверьте службу BFE и повторите подключение");
                return;
            }
        }
    }
    if (stopping_.load()) return;

    // сюда попадаем только если ядро или Xray отвалились сами
    DWORD code = 1;
    GetExitCodeProcess(xrayDied ? watched[1] : process_, &code);
    applog::line(std::string(xrayDied ? "xray" : "ядро") + " неожиданно завершился, код " + std::to_string(code));
    if (guardHeld_.load()) {
        std::string error;
        const bool blocked = guard_.block(error);
        guardHealthy_.store(blocked && guard_.active());
        if (!guardHealthy_.load()) {
            applog::line("не удалось подтвердить защиту после обрыва: " + error);
            setState(VpnState::Error, "Ядро остановилось. Защита трафика не подтверждена: " + error);
            return;
        }
    }
    // Здесь нельзя звать stop(): он ждёт этот же watcher. Настройки возвращаем
    // отдельно и до Error, чтобы UI не начал retry поверх старого снимка.
    restoreOwnedProxy();
    setState(VpnState::Error, xrayDied ? "Xray остановился сам, смотри data\\xray.log"
                                       : "Ядро остановилось само, смотри data\\core.log");
}

bool Tunnel::askToStop() {
    if (!process_) return false;
    DWORD pid = GetProcessId(process_);
    if (pid == 0) return false;

    FreeConsole();
    if (!AttachConsole(pid)) return false;

    // ctrl+break через nullptr не игнорируется, в отличие от ctrl+c, поэтому ставим свой
    // обработчик. и шлем событие ровно в группу ядра, а не всем в консоли
    SetConsoleCtrlHandler(&swallowCtrl, TRUE);
    bool sent = GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, pid) != 0;
    if (!sent) releaseConsole();
    return sent;
}

// консоль и обработчик отпускаем только когда ядро уже завершилось
void Tunnel::releaseConsole() {
    SetConsoleCtrlHandler(&swallowCtrl, FALSE);
    FreeConsole();
}

bool Tunnel::stop(bool releaseGuard) {
    if (!releaseGuard && guardHeld_.load()) {
        std::string error;
        if (!guard_.block(error)) {
            guardHealthy_.store(false);
            setState(VpnState::Error, "Не удалось подготовить защиту к перезапуску. " + error);
            return false;
        }
        guardHealthy_.store(true);
    }
    stopping_.store(true);

    if (process_ && WaitForSingleObject(process_, 0) != WAIT_OBJECT_0) {
        setState(VpnState::Stopping, "");
        // сначала по-хорошему, иначе в системе остается мертвый адаптер
        bool asked = askToStop();
        if (asked && WaitForSingleObject(process_, 5000) == WAIT_OBJECT_0) {
            gracefulStop_.store(true);
            // Мы сами попросили его закрыться — раньше это писалось как «закрылось само»
            // и выглядело падением ядра при каждой смене сервера.
            applog::line("ядро закрылось по запросу");
        } else {
            gracefulStop_.store(false);
            applog::line(asked ? "ядро не закрылось за 5 секунд, прибиваем" : "ядро прибиваем сразу");
            TerminateProcess(process_, 0);
            WaitForSingleObject(process_, 3000);
        }
        if (asked) releaseConsole();
    }
    if (watcher_.joinable()) watcher_.join();

    closeProcess();
    restoreOwnedProxy();
    if (releaseGuard) {
        std::string error;
        if (!guard_.disarm(error)) {
            setState(VpnState::Error, "Ядро остановлено, но защиту трафика снять не удалось. Повторите отключение. " + error);
            return false;
        }
        guardHeld_.store(false);
        guardHealthy_.store(false);
    }
    if (ownedProxy_) {
        setState(VpnState::Error,
                 "Ядро остановлено, но настройки прокси не восстановлены. Повторная попытка подключения повторит восстановление");
        return false;
    }
    if (state_.load() != VpnState::Stopped) {
        applog::line("ядро остановлено");
        setState(VpnState::Stopped, "");
    }
    return true;
}

void Tunnel::restoreOwnedProxy() {
    if (!ownedProxy_) return;
    if (!sysproxy::restore(ownedProxy_)) {
        // Снимок остаётся на диске для следующей попытки. Не выдаём ошибку записи
        // реестра за успешное восстановление и не забываем владение до stop().
        applog::line("не удалось вернуть системный прокси, повторим восстановление при остановке");
    } else {
        ownedProxy_ = {};
    }
}

void Tunnel::closeProcess() {
    xray_.stop();
    if (process_) {
        CloseHandle(process_);
        process_ = nullptr;
    }
    if (job_) {
        CloseHandle(job_);
        job_ = nullptr;
    }
    if (logFile_) {
        CloseHandle(logFile_);
        logFile_ = nullptr;
    }
}
