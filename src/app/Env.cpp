#include "app/Env.h"

#include <winsock2.h>
#include <ws2ipdef.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#include <algorithm>

#include "app/Elevation.h"
#include "app/Log.h"
#include "app/Paths.h"
#include "app/Processes.h"
#include "core/Text.h"
#include "vpn/SystemProxy.h"

#pragma comment(lib, "iphlpapi.lib")

namespace env {
namespace {

// Имена из iphlpapi без заголовка не прочитать, а тащить его в тесты не хочется.
// Числа те же самые, это константы из mib-таблиц и меняться им незачем.
const unsigned kLoopback = 24;   // IF_TYPE_SOFTWARE_LOOPBACK
const unsigned kTunnel = 131;    // IF_TYPE_TUNNEL

bool contains(const std::wstring& haystack, const wchar_t* needle) {
    return haystack.find(needle) != std::wstring::npos;
}

std::wstring registryString(HKEY root, const wchar_t* path, const wchar_t* name) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, path, 0, KEY_READ, &key) != ERROR_SUCCESS) return std::wstring();
    wchar_t buffer[512] = {};
    DWORD size = sizeof(buffer);
    DWORD type = 0;
    std::wstring value;
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(buffer), &size) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        value = buffer;
    }
    RegCloseKey(key);
    return value;
}

DWORD registryDword(HKEY root, const wchar_t* path, const wchar_t* name) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, path, 0, KEY_READ, &key) != ERROR_SUCCESS) return 0;
    DWORD value = 0;
    DWORD size = sizeof(value);
    DWORD type = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &size) != ERROR_SUCCESS ||
        type != REG_DWORD) {
        value = 0;
    }
    RegCloseKey(key);
    return value;
}

std::wstring windowsName() {
    const wchar_t* path = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    std::wstring name = registryString(HKEY_LOCAL_MACHINE, path, L"ProductName");
    const std::wstring release = registryString(HKEY_LOCAL_MACHINE, path, L"DisplayVersion");
    const std::wstring build = registryString(HKEY_LOCAL_MACHINE, path, L"CurrentBuildNumber");
    const DWORD patch = registryDword(HKEY_LOCAL_MACHINE, path, L"UBR");

    // На одиннадцатой винде ProductName до сих пор пишет "Windows 10": майкрософт
    // так и не поправили ключ, поэтому версию определяем по номеру сборки.
    unsigned long buildNumber = build.empty() ? 0 : wcstoul(build.c_str(), nullptr, 10);
    if (buildNumber >= 22000 && name.find(L"Windows 10") == 0) {
        name = L"Windows 11" + name.substr(wcslen(L"Windows 10"));
    }
    if (name.empty()) name = L"Windows";
    if (!release.empty()) name += L" " + release;
    if (buildNumber != 0) {
        name += L" (сборка " + build;
        if (patch != 0) name += L"." + std::to_wstring(patch);
        name += L")";
    }
    return name;
}

std::wstring machineName(unsigned short machine) {
    switch (machine) {
    case 0x8664: return L"x64";
    case 0x014c: return L"x86";
    case 0xAA64: return L"arm64";
    case 0x01c4: return L"arm";
    default: return L"неизвестно";
    }
}

// Под какой процессор собрана сама машина. Наша сборка x64, и на arm64 она поедет в
// эмуляции: программа будет работать, а вот драйвер туннеля — нет, он в другой азбуке.
void readArchitecture(Snapshot& out) {
    out.arch = L"x64";
    typedef BOOL(WINAPI* Wow64Two)(HANDLE, USHORT*, USHORT*);
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    Wow64Two ask = kernel ? (Wow64Two)GetProcAddress(kernel, "IsWow64Process2") : nullptr;
    if (ask == nullptr) return;   // до Windows 10 1511 такой вопрос задать нечем

    USHORT process = 0;
    USHORT native = 0;
    if (!ask(GetCurrentProcess(), &process, &native)) return;
    out.arch = machineName(native);
    out.emulated = process != 0 && process != native;
}

std::wstring addressText(const sockaddr* address) {
    if (address == nullptr) return std::wstring();
    wchar_t buffer[64] = {};
    DWORD size = 64;
    if (WSAAddressToStringW(const_cast<sockaddr*>(address),
                            address->sa_family == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in),
                            nullptr, buffer, &size) != 0) {
        return std::wstring();
    }
    std::wstring value = buffer;
    // WSAAddressToString дописывает порт, нам он тут не нужен
    const size_t colon = value.rfind(L':');
    if (address->sa_family == AF_INET && colon != std::wstring::npos) value = value.substr(0, colon);
    return value;
}

bool isGlobalV6(const sockaddr* address) {
    if (address == nullptr || address->sa_family != AF_INET6) return false;
    const sockaddr_in6* v6 = reinterpret_cast<const sockaddr_in6*>(address);
    return (v6->sin6_addr.s6_addr[0] & 0xE0) == 0x20;
}

bool isUsableV4(const sockaddr* address) {
    if (address == nullptr || address->sa_family != AF_INET) return false;
    const unsigned long value = ntohl(reinterpret_cast<const sockaddr_in*>(address)->sin_addr.s_addr);
    if ((value >> 24) == 127) return false;              // сам себе
    if ((value & 0xFFFF0000) == 0xA9FE0000) return false; // 169.254, адрес не дали
    return true;
}

// Через какие интерфейсы уходит маршрут по умолчанию. Их может быть несколько:
// две сетевые карты, hyper-v, чужой туннель — и виноват в поломке обычно именно этот список.
std::vector<NET_LUID> defaultRoutes() {
    std::vector<NET_LUID> out;
    MIB_IPFORWARD_TABLE2* table = nullptr;
    if (GetIpForwardTable2(AF_UNSPEC, &table) != NO_ERROR || table == nullptr) return out;
    for (ULONG i = 0; i < table->NumEntries; i++) {
        const MIB_IPFORWARD_ROW2& row = table->Table[i];
        if (row.DestinationPrefix.PrefixLength != 0) continue;
        out.push_back(row.InterfaceLuid);
    }
    FreeMibTable(table);
    return out;
}

void readAdapters(Snapshot& out) {
    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_INCLUDE_GATEWAYS;
    std::vector<unsigned char> buffer(32768);
    ULONG size = (ULONG)buffer.size();
    IP_ADAPTER_ADDRESSES* list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    ULONG result = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, list, &size);
    if (result == ERROR_BUFFER_OVERFLOW) {
        buffer.resize(size);
        list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
        result = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, list, &size);
    }
    if (result != NO_ERROR) return;

    const std::vector<NET_LUID> routed = defaultRoutes();

    for (const IP_ADAPTER_ADDRESSES* item = list; item != nullptr; item = item->Next) {
        Adapter adapter;
        adapter.name = item->Description != nullptr ? item->Description : L"";
        adapter.alias = item->FriendlyName != nullptr ? item->FriendlyName : L"";
        adapter.link = classify(adapter.name, item->IfType);
        adapter.up = item->OperStatus == IfOperStatusUp;
        adapter.metric = (unsigned)item->Ipv4Metric;
        adapter.gateway = std::any_of(routed.begin(), routed.end(), [&](const NET_LUID& luid) {
            return luid.Value == item->Luid.Value;
        });
        for (auto* gateway = item->FirstGatewayAddress; gateway; gateway = gateway->Next) {
            const auto* address = gateway->Address.lpSockaddr;
            if (address && address->sa_family == AF_INET) {
                adapter.gatewayV4 = reinterpret_cast<const sockaddr_in*>(address)->sin_addr.s_addr;
                break;
            }
        }

        if (adapter.up && adapter.link != Link::Loopback) {
            for (const IP_ADAPTER_UNICAST_ADDRESS* address = item->FirstUnicastAddress;
                 address != nullptr; address = address->Next) {
                if (address->DadState != IpDadStatePreferred) continue;
                if (isUsableV4(address->Address.lpSockaddr)) out.ipv4 = true;
                if (adapter.link != Link::Tunnel && isGlobalV6(address->Address.lpSockaddr)) out.ipv6 = true;
            }
            for (const IP_ADAPTER_DNS_SERVER_ADDRESS* dns = item->FirstDnsServerAddress;
                 dns != nullptr; dns = dns->Next) {
                const std::wstring value = addressText(dns->Address.lpSockaddr);
                // один и тот же сервер обычно прописан сразу на нескольких адаптерах
                if (!value.empty() && std::find(out.dns.begin(), out.dns.end(), value) == out.dns.end()) {
                    out.dns.push_back(value);
                }
            }
        }
        if (adapter.link == Link::Loopback) continue;
        out.adapters.push_back(adapter);
    }
}

void readProxy(Snapshot& out) {
    const wchar_t* path = L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings";
    out.systemProxy = registryDword(HKEY_CURRENT_USER, path, L"ProxyEnable") != 0;
    out.systemProxyServer = registryString(HKEY_CURRENT_USER, path, L"ProxyServer");
}

void readNeighbours(Snapshot& out) {
    for (const std::string& exe : processes::allNames()) {
        if (const char* name = knownSecurity(exe)) {
            const std::wstring value = text::wide(name);
            if (std::find(out.security.begin(), out.security.end(), value) == out.security.end()) {
                out.security.push_back(value);
            }
        }
        if (const char* name = knownRival(exe)) {
            const std::wstring value = text::wide(name);
            if (std::find(out.rivals.begin(), out.rivals.end(), value) == out.rivals.end()) {
                out.rivals.push_back(value);
            }
        }
    }
}

const wchar_t* linkName(Link link) {
    switch (link) {
    case Link::Physical: return L"сеть";
    case Link::Virtual: return L"виртуальный";
    case Link::Tunnel: return L"туннель";
    case Link::Loopback: return L"петля";
    default: return L"прочее";
    }
}

std::string join(const std::vector<std::wstring>& items) {
    std::string out;
    for (const std::wstring& item : items) {
        if (!out.empty()) out += ", ";
        out += text::narrow(item);
    }
    return out;
}

} // namespace

Link classify(const std::wstring& description, unsigned ifType) {
    if (ifType == kLoopback) return Link::Loopback;

    const std::wstring name = text::lowerW(description);
    // Виртуальные адаптеры нам мешают дважды: они лезут в автовыбор интерфейса и
    // держат свои маршруты по умолчанию. Смотрим по описанию, типа интерфейса тут мало.
    if (contains(name, L"hyper-v") || contains(name, L"virtual ethernet") ||
        contains(name, L"vethernet") || contains(name, L"vmware") || contains(name, L"virtualbox") ||
        contains(name, L"vbox") || contains(name, L"wsl") || contains(name, L"docker") ||
        contains(name, L"loopback adapter") || contains(name, L"npcap") || contains(name, L"bluetooth")) {
        return Link::Virtual;
    }
    // Чужой туннель. Свой wintun тут же, отличить его можно только по имени адаптера,
    // но в журнале он и должен быть виден наравне с остальными.
    if (contains(name, L"wintun") || contains(name, L"sing-tun") || contains(name, L"tap-windows") ||
        contains(name, L"tap adapter") || contains(name, L"wireguard") || contains(name, L"openvpn") ||
        contains(name, L"anywhere") || contains(name, L"proton") || contains(name, L"nordlynx") ||
        contains(name, L"warp") || contains(name, L"cisco") || contains(name, L"fortinet") ||
        contains(name, L"pangp") || contains(name, L"globalprotect") || contains(name, L"juniper") ||
        contains(name, L"checkpoint") || contains(name, L"tailscale") || contains(name, L"zerotier") ||
        contains(name, L"mullvad") || contains(name, L"hamachi") || contains(name, L"softether")) {
        return Link::Tunnel;
    }
    if (ifType == kTunnel) return Link::Tunnel;

    if (contains(name, L"ethernet") || contains(name, L"wi-fi") || contains(name, L"wireless") ||
        contains(name, L"wlan") || contains(name, L"realtek") || contains(name, L"intel") ||
        contains(name, L"killer") || contains(name, L"broadcom") || contains(name, L"mediatek") ||
        contains(name, L"qualcomm") || contains(name, L"marvell") || contains(name, L"aquantia") ||
        contains(name, L"gbe") || contains(name, L"nic")) {
        return Link::Physical;
    }
    return Link::Other;
}

const char* knownSecurity(const std::string& exe) {
    struct Item { const char* exe; const char* name; };
    static const Item list[] = {
        { "avp.exe", "Kaspersky" }, { "kavfs.exe", "Kaspersky" }, { "avpui.exe", "Kaspersky" },
        { "ekrn.exe", "ESET" }, { "egui.exe", "ESET" },
        { "avastui.exe", "Avast" }, { "aswidsagent.exe", "Avast" }, { "avastsvc.exe", "Avast" },
        { "avgui.exe", "AVG" }, { "avgsvc.exe", "AVG" },
        { "bdagent.exe", "Bitdefender" }, { "vsserv.exe", "Bitdefender" },
        { "dwengine.exe", "Dr.Web" }, { "drwebsng.exe", "Dr.Web" },
        { "ns.exe", "Norton" }, { "nortonsecurity.exe", "Norton" },
        { "mcshield.exe", "McAfee" }, { "masvc.exe", "McAfee" },
        { "cmdagent.exe", "Comodo" },
        { "mbamservice.exe", "Malwarebytes" }, { "mbam.exe", "Malwarebytes" },
        { "savservice.exe", "Sophos" }, { "sophosui.exe", "Sophos" },
        { "csfalconservice.exe", "CrowdStrike" },
        { "sentinelagent.exe", "SentinelOne" },
        { "tmbmsrv.exe", "Trend Micro" },
        { "360tray.exe", "360" },
        { "msmpeng.exe", "Defender" },
    };
    for (const Item& item : list) {
        if (exe == item.exe) return item.name;
    }
    return nullptr;
}

const char* knownRival(const std::string& exe) {
    struct Item { const char* exe; const char* name; };
    static const Item list[] = {
        { "xray.exe", "Xray" }, { "v2ray.exe", "V2Ray" }, { "v2rayn.exe", "v2rayN" },
        { "nekobox.exe", "NekoBox" }, { "nekoray.exe", "NekoRay" },
        { "hiddify.exe", "Hiddify" }, { "hiddifyn.exe", "Hiddify" },
        { "clash.exe", "Clash" }, { "clash-verge.exe", "Clash Verge" }, { "clashn.exe", "ClashN" },
        { "mihomo.exe", "Mihomo" }, { "clash-meta.exe", "Clash Meta" },
        { "happ.exe", "Happ" }, { "throne.exe", "Throne" },
        { "outline.exe", "Outline" }, { "shadowsocks.exe", "Shadowsocks" }, { "ss-local.exe", "Shadowsocks" },
        { "wireguard.exe", "WireGuard" }, { "openvpn.exe", "OpenVPN" }, { "openvpn-gui.exe", "OpenVPN" },
        { "amneziavpn.exe", "AmneziaVPN" }, { "tun2socks.exe", "tun2socks" },
        { "nordvpn.exe", "NordVPN" }, { "expressvpn.exe", "ExpressVPN" },
        { "protonvpn.exe", "ProtonVPN" }, { "surfshark.exe", "Surfshark" },
        { "windscribe.exe", "Windscribe" }, { "warp-svc.exe", "Cloudflare WARP" },
        { "psiphon3.exe", "Psiphon" }, { "vpnclient.exe", "Cisco VPN" },
    };
    for (const Item& item : list) {
        if (exe == item.exe) return item.name;
    }
    return nullptr;
}

Snapshot take() {
    Snapshot out;
    out.windows = windowsName();
    readArchitecture(out);
    out.admin = elevation::isElevated();
    readAdapters(out);
    readProxy(out);
    readNeighbours(out);
    return out;
}

std::vector<Check> preflight(const Snapshot& snapshot, bool tunnelMode,
                             bool corePresent, bool wintunPresent, const std::wstring& selectedInterface) {
    std::vector<Check> out;
    if (!selectedInterface.empty()) {
        const auto chosen = std::find_if(snapshot.adapters.begin(), snapshot.adapters.end(), [&](const Adapter& adapter) {
            return adapter.alias == selectedInterface;
        });
        if (chosen == snapshot.adapters.end() || !chosen->up) {
            out.push_back({ "interface_unavailable", Severity::Error, Action::None,
                L"Выбранный сетевой интерфейс недоступен",
                L"Подключите выбранный адаптер или откройте настройки и верните автоматический выбор. "
                L"Vinyl не заменяет явно выбранный интерфейс другим без вашего решения." });
        } else if (selectedInterface.rfind(L"Vinyl-", 0) == 0) {
            out.push_back({ "interface_is_vinyl", Severity::Error, Action::None,
                L"Нельзя использовать собственный туннель для выхода в сеть",
                L"Выберите Wi-Fi, Ethernet или автоматический выбор в настройках подключения." });
        }
    }
    if (!corePresent) {
        out.push_back({ "core_missing", Severity::Error, Action::None,
            L"Не найдено ядро подключения",
            L"В папке core отсутствует sing-box.exe. Распакуйте полный архив Vinyl заново. "
            L"Если файл снова пропадёт, проверьте карантин антивируса." });
    }

    const Action fallback = corePresent ? Action::UseProxy : Action::None;
    if (tunnelMode && !wintunPresent) {
        out.push_back({ "wintun_missing", Severity::Error, fallback,
            L"Не найден драйвер туннеля",
            L"В папке core отсутствует wintun.dll. Распакуйте полный архив Vinyl заново "
            L"или используйте режим «Прокси», которому этот файл не нужен." });
    }
    if (tunnelMode && snapshot.emulated && text::lowerW(snapshot.arch) == L"arm64") {
        out.push_back({ "tunnel_emulated", Severity::Error, fallback,
            L"Туннель недоступен в эмуляции ARM64",
            L"Эта сборка Vinyl работает через эмуляцию x64. Для неё туннель на ARM64 "
            L"не поддерживается. Используйте режим «Прокси»." });
    }

    // Запущенный клиент ещё не означает конфликт маршрутов. Не останавливаем его
    // и не запрещаем подключаться: корпоративный VPN может быть нужен для сети.
    if (!snapshot.rivals.empty()) {
        out.push_back({ "vpn_running", Severity::Warning, Action::None,
            L"Запущен другой VPN-клиент",
            L"Другой клиент может менять маршруты или настройки прокси. "
            L"Если подключение не заработает, проверьте, нужен ли он сейчас." });
    }
    const bool activeTunnel = std::any_of(snapshot.adapters.begin(), snapshot.adapters.end(),
        [](const Adapter& adapter) { return adapter.up && adapter.link == Link::Tunnel; });
    if (activeTunnel) {
        // sing-tun бывает и нашим: при переподключении снимок может увидеть старый
        // адаптер. Его имя не доказывает наличие другого VPN.
        out.push_back({ "tunnel_active", Severity::Warning, Action::None,
            L"В системе активен туннель",
            L"Это может быть другой VPN или предыдущее подключение Vinyl. "
            L"Если связь не появится, проверьте, нет ли другого активного подключения." });
    }
    // Пустой снимок бывает при ошибке системного запроса. Не выдаём отсутствие
    // данных за отсутствие интернета; сеть только с IPv6 тоже не блокируем.
    if (!snapshot.ipv4 && (snapshot.ipv6 || !snapshot.adapters.empty())) {
        out.push_back({ "ipv4_unavailable", Severity::Warning, Action::None,
            L"Не найден адрес IPv4",
            snapshot.ipv6
                ? L"Обнаружена сеть IPv6. Серверы, доступные только по IPv4, могут не отвечать; "
                  L"подключение всё равно можно попробовать."
                : L"Сетевой адаптер пока не получил подходящий адрес IPv4. Проверьте Wi-Fi или кабель. "
                  L"Состояние сети могло измениться после проверки." });
    }
    if (!tunnelMode && snapshot.systemProxy && !snapshot.systemProxyServer.empty() &&
        !sysproxy::ours(snapshot.systemProxyServer)) {
        out.push_back({ "system_proxy", Severity::Warning, Action::None,
            L"В Windows уже настроен прокси",
            L"Режим «Прокси» временно заменит текущую настройку. "
            L"Если этот прокси нужен для доступа к сети, подключение может не заработать." });
    }
    return out;
}

std::vector<Check> checkConnection(bool tunnelMode, const std::wstring& selectedInterface) {
    return checkConnection(take(), tunnelMode, selectedInterface);
}

std::vector<Check> checkConnection(const Snapshot& snapshot, bool tunnelMode, const std::wstring& selectedInterface) {
    const auto filePresent = [](const std::wstring& path) {
        const DWORD attributes = GetFileAttributesW(path.c_str());
        return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
    };
    return preflight(snapshot, tunnelMode, filePresent(paths::coreExe()),
                     filePresent(paths::coreDir() + L"\\wintun.dll"), selectedInterface);
}

std::vector<std::string> describe(const Snapshot& snapshot) {
    std::vector<std::string> out;
    out.push_back("машина: " + text::narrow(snapshot.windows) + ", " + text::narrow(snapshot.arch) +
                  (snapshot.emulated ? " (нас запустили в эмуляции)" : "") +
                  (snapshot.admin ? ", с правами" : ", без прав"));

    std::string stack = "адреса:";
    stack += snapshot.ipv4 ? " ipv4" : " без ipv4";
    stack += snapshot.ipv6 ? ", ipv6" : ", без ipv6";
    out.push_back(stack);

    if (!snapshot.dns.empty()) out.push_back("dns системы: " + join(snapshot.dns));

    for (const Adapter& adapter : snapshot.adapters) {
        if (!adapter.up && !adapter.gateway) continue;   // выключенных железок обычно десятки
        out.push_back("адаптер: " + text::narrow(adapter.name) + " [" + text::narrow(linkName(adapter.link)) +
                      ", метрика " + std::to_string(adapter.metric) +
                      (adapter.gateway ? ", маршрут по умолчанию" : "") + (adapter.up ? "" : ", выключен") + "]");
    }

    if (snapshot.systemProxy) {
        out.push_back("в системе уже стоит прокси: " + text::narrow(snapshot.systemProxyServer));
    }
    if (!snapshot.security.empty()) out.push_back("антивирус рядом: " + join(snapshot.security));
    if (!snapshot.rivals.empty()) out.push_back("другие vpn-клиенты запущены: " + join(snapshot.rivals));
    return out;
}

void writeToLog(const Snapshot& snapshot) {
    for (const std::string& line : describe(snapshot)) applog::line(line);
}

} // namespace env
