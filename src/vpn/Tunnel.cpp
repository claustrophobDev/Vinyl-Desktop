#include <winsock2.h>
#include <ws2tcpip.h>

#include "vpn/Tunnel.h"

#include <wininet.h>
#include <iphlpapi.h>
#include <netioapi.h>

#include <fstream>

#include "app/Log.h"
#include "app/Paths.h"
#include "core/Errors.h"
#include "core/LinkParser.h"
#include "core/SingBoxConfig.h"
#include "core/Text.h"
#include "net/Http.h"
#include "net/Host.h"
#include "vpn/SystemProxy.h"

namespace {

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

} // namespace

bool Tunnel::start(const std::vector<Server>& servers, const Routing& routing, const Settings& settings) {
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
    ports.clashApi = net::freePort(SingBoxConfig::kClashApiPort, SingBoxConfig::kPortRange);
    if (actual.transport == Transport::Proxy) {
        ports.proxy = net::freePort(SingBoxConfig::kProxyPort, SingBoxConfig::kPortRange);
    }
    if (ports.clashApi == 0 || ports.proxy == 0) {
        stop(false);
        setState(VpnState::Error, "Все порты заняты другими программами");
        return false;
    }
    if (ports.clashApi != SingBoxConfig::kClashApiPort) {
        applog::line("порт api занят, берем " + std::to_string(ports.clashApi));
    }
    if (ports.proxy != SingBoxConfig::kProxyPort) {
        applog::line("порт прокси занят, берем " + std::to_string(ports.proxy));
    }
    apiPort_.store(ports.clashApi);

    // Собираем группу автовыбора. Участником может стать не каждый: wireguard в sing-box
    // живет отдельной секцией и в группу не умеет, а часть ссылок ядро просто не понимает.
    SingBoxConfig::Target target;
    if (servers.size() > 1) {
        for (const Server& item : servers) {
            if (!item.unsupported.empty()) continue;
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
    }

    std::string config;
    try {
        if (target.group.empty()) target.single = LinkParser::toProxy(server.link);
        config = SingBoxConfig::build(target, routing, actual, ports, readyGeoDir());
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
                     protect ? text::wide(ports.tunName) : std::wstring())) return false;
    if (target.group.empty()) {
        applog::line("сервер " + server.host + ":" + std::to_string(server.port));
    } else {
        applog::line("автовыбор из " + std::to_string(target.group.size()) + ", ядро переключает само");
    }
    return true;
}

bool Tunnel::startBlocking(const Settings& settings) {
    Settings actual = settings;
    if (actual.ipv6 && !net::hasGlobalIpv6()) actual.ipv6 = false;

    SingBoxConfig::Ports ports;
    if (actual.transport == Transport::Proxy) {
        ports.proxy = net::freePort(SingBoxConfig::kProxyPort, SingBoxConfig::kPortRange);
        ports.clashApi = net::freePort(SingBoxConfig::kClashApiPort, SingBoxConfig::kPortRange);
        if (ports.proxy == 0 || ports.clashApi == 0) return false;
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
    const ULONGLONG deadline = GetTickCount64() + 8000;

    for (;;) {
        if (stopping_.load()) return false;
        if (http::get(url, &stopping_, 700).ok) return true;
        if (GetTickCount64() >= deadline) return false;
        // ждем на процессе, а не спим: если ядро умрет, выйдем сразу
        if (WaitForSingleObject(process_, 150) == WAIT_OBJECT_0) return false;
    }
}

bool Tunnel::startWithConfig(const std::string& config, bool waitForApi, int apiPort) {
    // Конфиги проверялки не меняют системный прокси. Владение нельзя угадывать по
    // JSON: сессию открывает только start()/startBlocking() в режиме Proxy.
    return startConfig(config, waitForApi, apiPort, 0);
}

bool Tunnel::startConfig(const std::string& config, bool waitForApi, int apiPort, int proxyPort,
                         const std::wstring& guardedTun) {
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
    while (!stopping_.load()) {
        DWORD result = WaitForSingleObject(process_, 100);
        if (result == WAIT_OBJECT_0) break;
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

    // сюда попадаем только если ядро отвалилось само
    DWORD code = 1;
    GetExitCodeProcess(process_, &code);
    applog::line("ядро неожиданно завершилось, код " + std::to_string(code));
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
    setState(VpnState::Error, "Ядро остановилось само, смотри data\\core.log");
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
            applog::line("ядро закрылось само");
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
