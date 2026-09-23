#include "vpn/TrafficGuard.h"

#include <windows.h>

#include <cstdio>

namespace {
bool elevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION info{};
    DWORD bytes = 0;
    const bool ok = GetTokenInformation(token, TokenElevation, &info, sizeof(info), &bytes) != FALSE;
    CloseHandle(token);
    return ok && info.TokenIsElevated != 0;
}
}

int wmain(int argc, wchar_t** argv) {
    // Этот режим намеренно не зарегистрирован в CTest. Даже elevated запуск
    // без точного opt-in аргумента не открывает BFE и не создаёт транзакцию.
    if (argc != 3 || std::wstring(argv[1]) != L"--validate-aborted-policy") {
        std::fputs("Manual smoke only: vinyl_wfp_smoke --validate-aborted-policy <absolute-core-exe>\n"
                   "All conditions are staged then ABORTED; no filter is committed.\n", stderr);
        return 2;
    }
    if (!elevated()) {
        std::fputs("SKIP: an elevated test shell is required; WFP was not opened.\n", stderr);
        return 2;
    }
    std::string error;
    if (!trafficguard::validatePolicy(argv[2], error)) {
        std::fprintf(stderr, "FAIL: %s\n", error.c_str());
        return 1;
    }
    std::puts("PASS: production IPv4/IPv6 ALE conditions accepted, transaction ABORTED, session closed.\n"
              "No filter was committed. Traffic blocking and leak resistance were NOT tested.");
    return 0;
}
