#include "app/Elevation.h"
#include "app/ProgramSession.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <thread>

namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;

fs::path executable() {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    return fs::path(path);
}

bool startLeaf(const fs::path& file) {
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(file.c_str(), nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &child)) return false;
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    return true;
}

} // namespace

int wmain() {
    const auto self = executable();
    if (self.filename() == L"leaf process.exe") {
        std::this_thread::sleep_for(900ms);
        return 0;
    }
    if (self.filename() == L"test application.exe") {
        return startLeaf(self.parent_path() / L"leaf process.exe") ? 0 : 1;
    }
    if (isExecutablePath(L"test.exe") || isExecutablePath(L"C:\\Apps\\test.cmd") ||
        isExecutablePath(L"C:\\Apps\\\"test\".exe") || !isExecutablePath(L"C:\\Some Apps\\test.EXE")) return 2;
    if (elevation::isElevated() && !GetShellWindow()) {
        std::puts("Executable paths passed; desktop token unavailable on this host.");
        return 0;
    }

    const auto directory = fs::temp_directory_path() / (L"VinylProgramTest-" + std::to_wstring(GetCurrentProcessId()) +
                                                       L"-" + std::to_wstring(GetTickCount64()));
    fs::create_directory(directory);
    const auto app = directory / L"test application.exe";
    const auto leaf = directory / L"leaf process.exe";
    fs::copy_file(self, app);
    fs::copy_file(self, leaf);
    ProgramSession session;
    const auto started = std::chrono::steady_clock::now();
    const DWORD error = session.launch(app.native());
    if (error) {
        std::printf("Program session failed to launch: %lu\n", error);
        fs::remove(app);
        fs::remove(leaf);
        fs::remove(directory);
        return 3;
    }
    const auto limit = started + 8s;
    bool sawProcess = false;
    while (session.state() == ProgramSession::State::Running && std::chrono::steady_clock::now() < limit) {
        sawProcess = true;
        std::this_thread::sleep_for(25ms);
    }
    const bool stopped = session.state() == ProgramSession::State::Exited;
    const bool childTracked = std::chrono::steady_clock::now() - started >= 750ms;
    session.reset();
    if (stopped) {
        std::error_code cleanup;
        fs::remove(app, cleanup);
        fs::remove(leaf, cleanup);
        fs::remove(directory, cleanup);
    }
    if (!sawProcess || !stopped || !childTracked) {
        std::puts("The session must track the child after the first process exits.");
        return 4;
    }
    std::puts("Program and child exited; session finished.");
    return 0;
}
