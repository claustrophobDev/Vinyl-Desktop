#include "app/ProgramSession.h"

#include <filesystem>
#include <memory>

namespace {

struct CloseHandleOnExit {
    void operator()(void* handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleOnExit>;

bool readElevation(HANDLE token, bool& elevated) {
    TOKEN_ELEVATION info{};
    DWORD size = 0;
    if (!GetTokenInformation(token, TokenElevation, &info, sizeof(info), &size)) return false;
    elevated = info.TokenIsElevated != 0;
    return true;
}

Handle desktopToken() {
    const HWND shell = GetShellWindow();
    DWORD pid = 0;
    if (!shell || !GetWindowThreadProcessId(shell, &pid) || !pid) return {};
    Handle explorer(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    HANDLE raw = nullptr;
    if (!explorer || !OpenProcessToken(explorer.get(), TOKEN_QUERY | TOKEN_DUPLICATE, &raw)) return {};
    const Handle token(raw);
    bool elevated = false;
    if (!readElevation(token.get(), elevated) || elevated) return {};
    HANDLE primary = nullptr;
    if (!DuplicateTokenEx(token.get(), TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY, nullptr,
                          SecurityImpersonation, TokenPrimary, &primary)) return {};
    return Handle(primary);
}

DWORD spawn(const std::wstring& path, PROCESS_INFORMATION& process) {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return GetLastError();
    const Handle self(raw);
    bool elevated = false;
    if (!readElevation(self.get(), elevated)) return GetLastError();

    std::wstring line = L"\"" + path + L"\"";
    const std::wstring directory = std::filesystem::path(path).parent_path().native();
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    BOOL started = FALSE;
    if (elevated) {
        // Права VPN могут быть выше прав рабочего стола. Программу запускаем от рабочего стола.
        const Handle desktop = desktopToken();
        if (!desktop) return ERROR_ACCESS_DENIED;
        started = CreateProcessWithTokenW(desktop.get(), LOGON_WITH_PROFILE, path.c_str(), line.data(),
                                          CREATE_SUSPENDED, nullptr, directory.c_str(), &startup, &process);
    } else {
        started = CreateProcessW(path.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED,
                                 nullptr, directory.c_str(), &startup, &process);
    }
    return started ? ERROR_SUCCESS : GetLastError();
}

} // namespace

bool isExecutablePath(const std::wstring& path) {
    if (path.empty() || path.find(L'"') != std::wstring::npos || path.find(L'\0') != std::wstring::npos) return false;
    const std::filesystem::path file(path);
    return file.is_absolute() && _wcsicmp(file.extension().c_str(), L".exe") == 0;
}

ProgramSession::~ProgramSession() { reset(); }

DWORD ProgramSession::launch(const std::wstring& path) {
    if (job_) return ERROR_ALREADY_EXISTS;
    if (!isExecutablePath(path)) return ERROR_INVALID_NAME;

    Handle job(CreateJobObjectW(nullptr, nullptr));
    if (!job) return GetLastError();
    PROCESS_INFORMATION process{};
    if (const DWORD error = spawn(path, process)) return error;
    const Handle child(process.hProcess);
    const Handle thread(process.hThread);
    if (!AssignProcessToJobObject(job.get(), child.get()) || ResumeThread(thread.get()) == DWORD(-1)) {
        const DWORD error = GetLastError();
        TerminateProcess(child.get(), error);
        return error;
    }
    job_ = job.release();
    return ERROR_SUCCESS;
}

ProgramSession::State ProgramSession::state() const {
    if (!job_) return State::Exited;
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting{};
    if (!QueryInformationJobObject(job_, JobObjectBasicAccountingInformation, &accounting, sizeof(accounting), nullptr)) {
        return State::Unknown;
    }
    return accounting.ActiveProcesses ? State::Running : State::Exited;
}

void ProgramSession::reset() {
    if (!job_) return;
    CloseHandle(job_);
    job_ = nullptr;
}
