#pragma once

#include <string>
#include <vector>

#include "app/Env.h"
#include "data/Models.h"
#include "vpn/Tunnel.h"

// Отчёт собирается из разрешённых полей, без исходных строк журнала.
namespace report {

struct Input {
    std::string version;
    AppState state;
    VpnState connection = VpnState::Stopped;
    bool hadError = false;
    std::vector<env::Check> checks;
    env::Snapshot machine;
    std::vector<std::string> appLog;    // последние строки, новые снизу
    std::vector<std::string> coreLog;
    std::vector<std::string> xrayLog;   // пусто, если Xray не запускался
    int latency = 0;
    bool unreachable = false;
};

std::string build(const Input& input, bool includeJournal = false);

// Чистка одной строки: ссылки любых схем, UUID, IP-адреса и имена сайтов заменяются
// метками. Имена наших файлов (vinyl.log, sing-box.exe) остаются: по ним видно, о чём речь.
std::string scrub(const std::string& line);

// Последние строки текстового файла, без цветовых кодов ядра. Новые снизу.
std::vector<std::string> tail(const std::wstring& path, size_t count);

} // namespace report
