#include <windows.h>
#include <winioctl.h>

#include <cstdio>

#include "net/DeckAbi.h"

static_assert(sizeof(VinylDeckInfo) == 8 && sizeof(VinylDeckCounters) == 32);

int main() {
    const HANDLE device = CreateFileW(VINYL_DECK_PATH, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (device == INVALID_HANDLE_VALUE) {
        std::fprintf(stderr, "Cannot open Vinyl Deck (Windows error %lu).\n", GetLastError());
        return 1;
    }

    VinylDeckInfo info{};
    DWORD bytes = 0;
    const BOOL ok = DeviceIoControl(device, VINYL_DECK_QUERY, nullptr, 0,
                                    &info, sizeof(info), &bytes, nullptr);
    const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    if (!ok) {
        CloseHandle(device);
        std::fprintf(stderr, "Cannot query Vinyl Deck (Windows error %lu).\n", error);
        return 1;
    }
    if (bytes != sizeof(info) || info.size != sizeof(info) || info.version != VINYL_DECK_ABI_VERSION) {
        CloseHandle(device);
        std::fprintf(stderr, "Unsupported Vinyl Deck reply (ABI %lu, %lu bytes).\n",
                     static_cast<unsigned long>(info.version), bytes);
        return 1;
    }

    VinylDeckCounters counters{};
    const BOOL read = DeviceIoControl(device, VINYL_DECK_COUNTERS, nullptr, 0,
                                      &counters, sizeof(counters), &bytes, nullptr);
    const DWORD readError = read ? ERROR_SUCCESS : GetLastError();
    CloseHandle(device);
    if (!read || bytes != sizeof(counters)) {
        std::fprintf(stderr, "Cannot read Vinyl Deck counters (Windows error %lu).\n", readError);
        return 1;
    }

    std::printf("Vinyl Deck ABI %lu\n", static_cast<unsigned long>(info.version));
    std::printf("HTTPS passed: %llu\nHTTPS failed: %llu\nBackup selected: %llu\nPrimary restored: %llu\n",
                static_cast<unsigned long long>(counters.httpsPassed),
                static_cast<unsigned long long>(counters.httpsFailed),
                static_cast<unsigned long long>(counters.backupSelected),
                static_cast<unsigned long long>(counters.primaryRestored));
    return 0;
}
