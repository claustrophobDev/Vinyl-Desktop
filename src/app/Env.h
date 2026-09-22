#pragma once

#include <string>
#include <vector>

// Что за машина под нами.
//
// Нужно это не программе, а журналу. Отзывы приходят одинаковые — "не работает", — а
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
