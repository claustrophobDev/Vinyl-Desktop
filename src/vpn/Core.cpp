#include "vpn/Core.h"

#include <fstream>

#include "app/Log.h"
#include "app/Paths.h"
#include "core/Errors.h"
#include "core/LinkParser.h"
#include "core/SingBoxConfig.h"
#include "core/Text.h"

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

VpnCore::~VpnCore() {
    stop();
}

void VpnCore::onState(std::function<void(VpnState, const std::string&)> callback) {
    std::lock_guard<std::mutex> lock(mutex_);
    callback_ = std::move(callback);
}

std::string VpnCore::message() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return message_;
}

void VpnCore::setState(VpnState state, const std::string& message) {
    std::function<void(VpnState, const std::string&)> callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        message_ = message;
        state_.store(state);
        callback = callback_;
    }
    if (callback) callback(state, message);
}

bool VpnCore::start(const Server& server, const Routing& routing, const Settings& settings) {
    if (!server.unsupported.empty()) {
        stop();
        setState(VpnState::Error, server.unsupported);
        return false;
    }

    std::string config;
    try {
        Proxy proxy = LinkParser::toProxy(server.link);
        config = SingBoxConfig::build(proxy, routing, settings);
    } catch (const std::exception& e) {
        stop();
        setState(VpnState::Error, e.what());
        return false;
    }

    if (!startWithConfig(config)) return false;
    applog::line("сервер " + server.host + ":" + std::to_string(server.port));
    return true;
}

bool VpnCore::startWithConfig(const std::string& config) {
    stop();
    stopping_.store(false);
    gracefulStop_.store(false);
    setState(VpnState::Starting, "");

    std::string error;
    if (!writeConfig(config, error)) {
        setState(VpnState::Error, error);
        return false;
    }

    std::wstring exe = paths::coreExe();
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        setState(VpnState::Error, "Рядом с программой нет папки core с sing-box.exe");
        return false;
    }

    // весь вывод ядра пишем в свой файл, иначе он просто теряется
    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    logFile_ = CreateFileW(paths::coreLogFile().c_str(), FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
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

    // консоль скрытая, она нужна только чтобы потом послать ctrl+break.
    // группа своя, иначе это событие прилетит и нам
    BOOL ok = CreateProcessW(exe.c_str(), mutableLine.data(), nullptr, nullptr, TRUE,
                             CREATE_NEW_CONSOLE | CREATE_NEW_PROCESS_GROUP | CREATE_SUSPENDED,
                             nullptr, workDir.c_str(), &si, &pi);
    if (!ok) {
        DWORD code = GetLastError();
        applog::line("не запустился sing-box, ошибка " + std::to_string(code));
        closeProcess();
        setState(VpnState::Error, "Не удалось запустить ядро, ошибка " + std::to_string(code));
        return false;
    }

    process_ = pi.hProcess;
    if (!AssignProcessToJobObject(job_, process_) || ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
        DWORD code = GetLastError();
        TerminateProcess(process_, code);
        CloseHandle(pi.hThread);
        closeProcess();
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
        const std::string reason = explainCoreError();
        applog::line("ядро сразу вышло с кодом " + std::to_string(code) + ": " + reason);
        setState(VpnState::Error, reason);
        return false;
    }

    applog::line("ядро поднялось");
    setState(VpnState::Running, "");

    try {
        watcher_ = std::thread(&VpnCore::watch, this);
    } catch (const std::exception&) {
        stop();
        setState(VpnState::Error, "Не удалось запустить наблюдение за ядром");
        return false;
    }
    return true;
}

void VpnCore::watch() {
    if (!process_) return;
    // stop() должен завершаться даже если Windows не смогла прибить процесс.
    // Дескриптор остается открыт до join(), поэтому ожидание не гоняется с closeProcess().
    while (!stopping_.load()) {
        DWORD result = WaitForSingleObject(process_, 100);
        if (result == WAIT_OBJECT_0) break;
        if (result != WAIT_TIMEOUT) return;
    }
    if (stopping_.load()) return;

    // сюда попадаем только если ядро отвалилось само
    DWORD code = 1;
    GetExitCodeProcess(process_, &code);
    applog::line("ядро неожиданно завершилось, код " + std::to_string(code));
    setState(VpnState::Error, "Ядро остановилось само, смотри data\\core.log");
}

bool VpnCore::askToStop() {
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
void VpnCore::releaseConsole() {
    SetConsoleCtrlHandler(&swallowCtrl, FALSE);
    FreeConsole();
}

void VpnCore::stop() {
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
    if (state_.load() != VpnState::Stopped) {
        applog::line("ядро остановлено");
        setState(VpnState::Stopped, "");
    }
}

void VpnCore::closeProcess() {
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
