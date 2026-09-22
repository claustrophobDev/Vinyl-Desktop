#include "net/Host.h"

#include <winsock2.h>
#include <ws2ipdef.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#include <vector>

namespace net {
namespace {

struct Winsock {
    Winsock() {
        WSADATA data;
        WSAStartup(MAKEWORD(2, 2), &data);
    }
    ~Winsock() { WSACleanup(); }
};

void ensureWinsock() {
    static Winsock once;
    (void)once;
}

bool canBind(int port) {
    SOCKET probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (probe == INVALID_SOCKET) return false;

    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons((unsigned short)port);

    const bool ok = bind(probe, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
    closesocket(probe);
    return ok;
}

// 2000::/3 — единственный диапазон, который реально маршрутизируется в интернете.
// fd... (наш же туннель) и fe80... туда не считаем
bool isGlobalUnicast(const sockaddr* address) {
    if (address == nullptr || address->sa_family != AF_INET6) return false;
    const sockaddr_in6* v6 = reinterpret_cast<const sockaddr_in6*>(address);
    return (v6->sin6_addr.s6_addr[0] & 0xE0) == 0x20;
}

} // namespace

int freePort(int first, int count) {
    ensureWinsock();
    for (int i = 0; i < count; i++) {
        const int port = first + i;
        if (port < 1 || port > 65535) break;
        if (canBind(port)) return port;
    }
    return 0;
}

bool hasGlobalIpv6() {
    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                        GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_SKIP_FRIENDLY_NAME;

    std::vector<unsigned char> buffer(16384);
    ULONG size = (ULONG)buffer.size();
    IP_ADAPTER_ADDRESSES* list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    ULONG result = GetAdaptersAddresses(AF_INET6, flags, nullptr, list, &size);
    if (result == ERROR_BUFFER_OVERFLOW) {
        buffer.resize(size);
        list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
        result = GetAdaptersAddresses(AF_INET6, flags, nullptr, list, &size);
    }
    if (result != NO_ERROR) return false;

    for (const IP_ADAPTER_ADDRESSES* adapter = list; adapter != nullptr; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp) continue;
        if (adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        // teredo, 6to4 и isatap выдают глобальный адрес, но связности с него нет
        if (adapter->IfType == IF_TYPE_TUNNEL) continue;

        for (const IP_ADAPTER_UNICAST_ADDRESS* address = adapter->FirstUnicastAddress;
             address != nullptr; address = address->Next) {
            // адрес может быть еще в проверке на дубликат или уже устаревший
            if (address->DadState != IpDadStatePreferred) continue;
            if (isGlobalUnicast(address->Address.lpSockaddr)) return true;
        }
    }
    return false;
}

} // namespace net
