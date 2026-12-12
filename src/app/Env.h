#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Что за машина под нами.
//
// Снимок нужен журналу и проверке перед подключением. Отзывы одинаковые — "не работает", — а
// причина каждый раз своя: десятка вместо одиннадцати, арм вместо интела, антивирус,
// hyper-v со своими адаптерами, чужой vpn, корпоративный прокси. Разбирать такое по
// переписке невозможно, поэтому снимок машины пишем в журнал сами, на старте.
namespace env {

// чем адаптер является с нашей точки зрения
enum class Link { Physical, Virtual, Tunnel, Loopback, Other };

struct Adapter {
    std::wstring name;
    Link link = Link::Other;
    unsigned metric = 0;
    bool up = false;
    bool gateway = false;   // через него уходит маршрут по умолчанию
    std::wstring alias;     // имя для route.default_interface, а не описание драйвера
    std::uint32_t gatewayV4 = 0;
};

struct Snapshot {
    std::wstring windows;               // "Windows 11 Pro 24H2 (сборка 26200.1234)"
    std::wstring arch;                  // архитектура самой машины, не наша
    bool emulated = false;              // x64-сборка на arm64: туннель так не поднять
    bool admin = false;
    bool ipv4 = false;
    bool ipv6 = false;
    bool systemProxy = false;
    std::wstring systemProxyServer;
    std::vector<std::wstring> dns;
    std::vector<Adapter> adapters;
    std::vector<std::wstring> security; // антивирусы, которые видно по процессам
    std::vector<std::wstring> rivals;   // другие vpn-клиенты
};

Snapshot take();

enum class Severity { Warning, Error };
enum class Action { None, UseProxy };

struct Check {
    std::string code;           // постоянный код для журнала, без адресов и настроек
    Severity severity;
    Action action;
    std::wstring title;
    std::wstring detail;
};

// Чистая проверка снимка: ошибки идут первыми, предупреждения запуск не запрещают.
// UseProxy предлагаем только тогда, когда для этого режима есть ядро.
std::vector<Check> preflight(const Snapshot& snapshot, bool tunnelMode,
                             bool corePresent, bool wintunPresent, const std::wstring& selectedInterface = {});
// Свежий снимок и наличие файлов рядом с программой; систему не изменяет.
std::vector<Check> checkConnection(bool tunnelMode, const std::wstring& selectedInterface = {});
std::vector<Check> checkConnection(const Snapshot& snapshot, bool tunnelMode,
                                   const std::wstring& selectedInterface = {});

// снимок человеческими строками: одни и те же и в журнал, и на консоль
std::vector<std::string> describe(const Snapshot& snapshot);
void writeToLog(const Snapshot& snapshot);

// Разбор имен вынесен отдельно: проверять его надо на всех машинах сразу,
// а не только на той, где оказался hyper-v.
Link classify(const std::wstring& description, unsigned ifType);
// nullptr, если программа нам незнакома
const char* knownSecurity(const std::string& exe);
const char* knownRival(const std::string& exe);

} // namespace env
