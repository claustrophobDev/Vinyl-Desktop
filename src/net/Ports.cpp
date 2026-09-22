#include "net/Ports.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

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

    // без этого висящий в TIME_WAIT хвост чужого клиента выглядел бы как занятый порт,
    // а с ним — наоборот, поэтому оставляем поведение по умолчанию и просто пробуем
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons((unsigned short)port);

    const bool ok = bind(probe, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
    closesocket(probe);
    return ok;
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

} // namespace net
