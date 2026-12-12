#include "net/Ping.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include "core/Text.h"
#include <chrono>
#include <memory>
#include <thread>

namespace ping {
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

using Clock = std::chrono::steady_clock;
using Addresses = std::unique_ptr<ADDRINFOEXW, decltype(&FreeAddrInfoExW)>;

bool interrupted(const std::atomic<bool>* cancel, Clock::time_point deadline) {
    return (cancel && cancel->load()) || Clock::now() >= deadline;
}

Addresses lookup(const std::string& host, const wchar_t* service, Clock::time_point deadline,
                 const std::atomic<bool>* cancel) {
    ensureWinsock();
    Addresses result(nullptr, FreeAddrInfoExW);
    if (host.empty() || interrupted(cancel, deadline)) return result;

    ADDRINFOEXW hints = {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    PADDRINFOEXW list = nullptr;
    OVERLAPPED lookup = {};
    lookup.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!lookup.hEvent) return result;
    HANDLE cancelLookup = nullptr;
    const int timeoutMs = static_cast<int>(std::max(1ll,
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count()));
    timeval timeout = { timeoutMs / 1000, (timeoutMs % 1000) * 1000 };
    const std::wstring hostname = text::wide(host);
    int resolved = GetAddrInfoExW(hostname.c_str(), service, NS_DNS, nullptr, &hints,
                                  &list, &timeout, &lookup, nullptr, &cancelLookup);
    if (resolved == WSA_IO_PENDING) {
        while (WaitForSingleObject(lookup.hEvent, 25) == WAIT_TIMEOUT) {
            if (interrupted(cancel, deadline)) {
                GetAddrInfoExCancel(&cancelLookup);
                // OVERLAPPED и адреса принадлежат WinSock до завершения отмены.
                WaitForSingleObject(lookup.hEvent, INFINITE);
                break;
            }
        }
        resolved = GetAddrInfoExOverlappedResult(&lookup);
    }
    CloseHandle(lookup.hEvent);
    result.reset(list);
    if (resolved != 0 || interrupted(cancel, deadline)) result.reset();
    return result;
}

} // namespace

bool resolves(const std::string& host, int timeoutMs, const std::atomic<bool>* cancel) {
    return static_cast<bool>(lookup(host, nullptr, Clock::now() + std::chrono::milliseconds(timeoutMs), cancel));
}

int tcp(const std::string& host, int port, int timeoutMs, const std::atomic<bool>* cancel) {
    if (port < 1 || port > 65535) return kTimeout;
    const auto started = Clock::now();
    const auto deadline = started + std::chrono::milliseconds(timeoutMs);
    const auto service = std::to_wstring(port);
    const auto addresses = lookup(host, service.c_str(), deadline, cancel);

    int result = kTimeout;
    for (auto* item = addresses.get(); item && !interrupted(cancel, deadline); item = item->ai_next) {
        SOCKET sock = socket(item->ai_family, item->ai_socktype, item->ai_protocol);
        if (sock == INVALID_SOCKET) continue;
        u_long nonBlocking = 1;
        if (ioctlsocket(sock, FIONBIO, &nonBlocking) != 0) { closesocket(sock); continue; }
        int connected = connect(sock, item->ai_addr, static_cast<int>(item->ai_addrlen));
        int error = connected == 0 ? 0 : WSAGetLastError();
        bool ready = connected == 0;
        while (!ready && error == WSAEWOULDBLOCK && !interrupted(cancel, deadline)) {
            fd_set writable, failed;
            FD_ZERO(&writable);
            FD_ZERO(&failed);
            FD_SET(sock, &writable);
            FD_SET(sock, &failed);
            timeval wait = { 0, 25000 };
            int selected = select(0, nullptr, &writable, &failed, &wait);
            if (selected < 0) break;
            if (selected > 0) {
                int size = sizeof(error);
                ready = getsockopt(sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) == 0 && error == 0;
                break;
            }
        }
        if (ready && !interrupted(cancel, deadline)) {
            const auto elapsed = Clock::now() - started;
            result = std::max(1, static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
        }
        closesocket(sock);
        if (result != kTimeout) break;
    }
    return result;
}
void all(const std::vector<Server>& servers, const std::function<void(std::string, int)>& onResult,
         const std::atomic<bool>* cancel) {
    std::atomic<size_t> next{ 0 };
    unsigned threads = 16;
    if (servers.size() < threads) threads = (unsigned)servers.size();
    if (threads == 0) return;

    std::vector<std::jthread> workers;
    for (unsigned i = 0; i < threads; i++) {
        workers.emplace_back([&] {
            for (;;) {
                if (cancel != nullptr && cancel->load()) return;
                size_t index = next.fetch_add(1);
                if (index >= servers.size()) return;
                const Server& server = servers[index];
                if (!server.unsupported.empty()) {
                    onResult(server.id, kTimeout);
                    continue;
                }
                // hy2, tuic и wireguard живут на udp, на tcp они не ответят
                int ms = protocolIsUdp(server.protocol) ? kUdp : tcp(server.host, server.port, 2500, cancel);
                onResult(server.id, ms);
            }
        });
    }
    for (std::jthread& worker : workers) worker.join();
}

} // namespace ping
