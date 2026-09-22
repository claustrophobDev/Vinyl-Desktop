#include "core/Clock.h"

#include <windows.h>

namespace clk {

long long nowMs() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER value;
    value.LowPart = ft.dwLowDateTime;
    value.HighPart = ft.dwHighDateTime;
    // из 1601 года в 1970, и из сотен наносекунд в миллисекунды
    return (long long)((value.QuadPart - 116444736000000000ull) / 10000ull);
}

} // namespace clk
