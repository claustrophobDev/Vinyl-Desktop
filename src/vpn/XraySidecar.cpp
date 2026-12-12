#include "vpn/XraySidecar.h"

#include <fstream>
#include <vector>

#include "app/Log.h"
#include "app/Paths.h"
#include "core/Text.h"
#include "net/Host.h"

namespace {

// Последняя строка с ошибкой из лога Xray: он пишет причину одной строкой "Failed to start: ...".
std::string lastError(const std::wstring& logPath) {
    std::ifstream in(logPath.c_str(), std::ios::binary | std::ios::ate);
    std::string last;
    if (!in) return last;
    const std::streamoff size = in.tellg();
    in.seekg(size > 8192 ? size - 8192 : 0);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string lower = text::lower(line);
        if (lower.find("failed") != std::string::npos || lower.find("error") != std::string::npos) last = line;
    }
    return last;
}

std::string explain(const std::string& raw) {
    const std::string lower = text::lower(raw);
    if (lower.find("only one usage") != std::string::npos || lower.find("address already in use") != std::string::npos) {
        return "Порт для Xray занят другой программой. Попробуйте подключиться ещё раз";
    }
    if (raw.empty()) return "Xray не запустился, подробности в data\\xray.log";
    // от длинной цепочки "a > b > c" полезен только хвост
    const size_t arrow = raw.rfind(" > ");
    std::string tail = text::trim(arrow == std::string::npos ? raw : raw.substr(arrow + 3));
    if (tail.size() > 160) tail = tail.substr(0, 160) + "…";
    return "Xray не принял настройки сервера: " + tail;
}

// Номер выхода, на котором споткнулся Xray: "failed to build outbound config with tag out-3".
// -1 — дело не в конкретном сервере.
int brokenMember(const std::string& raw) {
    const std::string marker = "with tag out-";
    const size_t at = raw.find(marker);
    if (at == std::string::npos) return -1;
    size_t end = at + marker.size();
    while (end < raw.size() && raw[end] >= '0' && raw[end] <= '9') end++;
    return text::toInt(raw.substr(at + marker.size(), end - at - marker.size()), -1);
}

} // namespace

bool XraySidecar::available() {
    return GetFileAttributesW(paths::xrayExe().c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool XraySidecar::start(const XrayConfig::Bridge& bridge, const std::wstring& configPath, const std::wstring& logPath,
                        const std::atomic<bool>* cancel, std::string& error, std::vector<std::string>* rejected) {
    XrayConfig::Bridge current = bridge;
    for (;;) {
        std::string raw;
        const Launch result = launch(current, configPath, logPath, cancel, error, raw);
        if (result == Launch::Ready) return true;
        if (result != Launch::Exited) return false;
        // Одна кривая ссылка не должна валить остальные серверы: убираем её и пробуем снова.
        // Вход sing-box к ней останется закрытым, и группа просто не выберет этот сервер.
        const int broken = brokenMember(raw);
        if (rejected == nullptr || broken < 0 || broken >= static_cast<int>(current.members.size()) ||
            current.members.size() < 2) {
            return false;
        }
        applog::line("xray не принял сервер " + current.members[static_cast<size_t>(broken)].tag + ": " + error);
        rejected->push_back(current.members[static_cast<size_t>(broken)].tag);
        current.members.erase(current.members.begin() + broken);
    }
}

XraySidecar::Launch XraySidecar::launch(const XrayConfig::Bridge& bridge, const std::wstring& configPath,
                                        const std::wstring& logPath, const std::atomic<bool>* cancel,
                                        std::string& error, std::string& raw) {
    stop();
    const std::wstring exe = paths::xrayExe();
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        error = "Рядом с программой нет core\\xray.exe: без него серверы REALITY, XHTTP и mKCP не работают";
        return Launch::Failed;
    }
    {
        std::ofstream out(configPath.c_str(), std::ios::binary | std::ios::trunc);
        out << XrayConfig::build(bridge);
        out.close();
        if (!out) {
            error = "Не удалось записать настройки Xray рядом с программой";
            return Launch::Failed;
        }
    }

    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    log_ = CreateFileW(logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                       CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log_ == INVALID_HANDLE_VALUE) log_ = nullptr;

    // в job, чтобы Xray не пережил программу, даже если та упадёт
    job_ = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job_ || !SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        stop();
        error = "Не удалось подготовить безопасный запуск Xray";
        return Launch::Failed;
    }

    std::wstring line = L"\"" + exe + L"\" run -c \"" + configPath + L"\"";
    std::vector<wchar_t> mutableLine(line.begin(), line.end());
    mutableLine.push_back(L'\0');
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = log_;
    si.hStdError = log_;
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe.c_str(), mutableLine.data(), nullptr, nullptr, TRUE,
                        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, paths::coreDir().c_str(), &si, &pi)) {
        const DWORD code = GetLastError();
        stop();
        error = "Не удалось запустить Xray, ошибка " + std::to_string(code);
        return Launch::Failed;
    }
    process_ = pi.hProcess;
    if (!AssignProcessToJobObject(job_, process_) || ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
        const DWORD code = GetLastError();
        TerminateProcess(process_, code);
        CloseHandle(pi.hThread);
        stop();
        error = "Не удалось запустить Xray, ошибка " + std::to_string(code);
        return Launch::Failed;
    }
    CloseHandle(pi.hThread);

    // Готов, когда открыты все входы: sing-box начнёт стучаться в них сразу после старта.
    const ULONGLONG deadline = GetTickCount64() + 8000;
    size_t ready = 0;
    for (;;) {
        if (cancel && cancel->load()) {
            stop();
            error = "Отменено";
            return Launch::Failed;
        }
        if (WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) {
            DWORD code = 1;
            GetExitCodeProcess(process_, &code);
            stop();
            raw = lastError(logPath);
            error = explain(raw);
            applog::line("xray сразу вышел с кодом " + std::to_string(code) + ": " + error);
            return Launch::Exited;
        }
        while (ready < bridge.members.size() && net::listening(bridge.members[ready].port)) ready++;
        if (ready == bridge.members.size()) break;
        if (GetTickCount64() >= deadline) {
            stop();
            error = "Xray не открыл входы за 8 секунд, подробности в data\\xray.log";
            return Launch::Failed;
        }
        WaitForSingleObject(process_, 50);
    }
    applog::line("xray поднялся, серверов через него: " + std::to_string(bridge.members.size()));
    return Launch::Ready;
}

bool XraySidecar::running() const {
    return process_ && WaitForSingleObject(process_, 0) == WAIT_TIMEOUT;
}

void XraySidecar::stop() {
    if (process_) {
        TerminateProcess(process_, 0);
        WaitForSingleObject(process_, 3000);
        CloseHandle(process_);
        process_ = nullptr;
    }
    if (job_) {
        CloseHandle(job_);
        job_ = nullptr;
    }
    if (log_) {
        CloseHandle(log_);
        log_ = nullptr;
    }
}
