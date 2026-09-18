#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <thread>

#include "app/AppModel.h"
#include "app/Paths.h"
#include "data/Storage.h"
#include "net/Http.h"
#include "net/Ping.h"
#include "ui/Actions.h"

using namespace std::chrono_literals;

namespace {
int failed = 0;
int checks = 0;
void check(bool ok, const char* name) {
    ++checks;
    if (!ok) { ++failed; std::printf("FAIL: %s\n", name); }
}

// Только loopback и случайный свободный порт, без внешних сервисов и VPN.
class LocalServer {
public:
    explicit LocalServer(std::function<std::string(const std::string&)> reply) {
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (listener_ == INVALID_SOCKET || bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
            listen(listener_, 2) != 0) throw std::runtime_error("loopback listener failed");
        int size = sizeof(address);
        getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &size);
        port = ntohs(address.sin_port);
        worker_ = std::jthread([this, reply](std::stop_token stop) {
            while (!stop.stop_requested()) {
                fd_set readable;
                FD_ZERO(&readable);
                FD_SET(listener_, &readable);
                timeval wait{0, 25000};
                if (select(0, &readable, nullptr, nullptr, &wait) <= 0) continue;
                SOCKET client = accept(listener_, nullptr, nullptr);
                if (client == INVALID_SOCKET) return;
                DWORD timeout = 1000;
                setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
                setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
                std::string request;
                char buffer[4096];
                while (request.find("\r\n\r\n") == std::string::npos && request.size() < 65536) {
                    int received = recv(client, buffer, sizeof(buffer), 0);
                    if (received <= 0) break;
                    request.append(buffer, received);
                }
                accepted.store(true);
                std::string response = reply(request);
                size_t sent = 0;
                while (sent < response.size()) {
                    int n = send(client, response.data() + sent, static_cast<int>(response.size() - sent), 0);
                    if (n <= 0) break;
                    sent += n;
                }
                shutdown(client, SD_BOTH);
                closesocket(client);
                finished.store(true);
                return;
            }
        });
    }
    ~LocalServer() {
        worker_.request_stop();
        worker_.join();
        closesocket(listener_);
    }
    std::string url() const { return "http://127.0.0.1:" + std::to_string(port); }
    int port = 0;
    std::atomic<bool> accepted{false};
    std::atomic<bool> finished{false};
private:
    SOCKET listener_ = INVALID_SOCKET;
    std::jthread worker_;
};

bool waitFor(const std::function<bool()>& ready) {
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!ready() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(5ms);
    return ready();
}

std::string response(const std::string& body) {
    return "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) +
           "\r\nprofile-title: Test\r\n\r\n" + body;
}

void testHttp() {
    check(!http::get("").ok, "empty URL");
    check(!http::get("file:///test").ok, "non-HTTP URL");
    std::atomic<bool> cancelled{true};
    check(!http::get("http://127.0.0.1", &cancelled).ok, "cancel before request");
    {
        std::string request;
        LocalServer server([&](const std::string& value) { request = value; return response("hello"); });
        const std::string token(4000, 'a');
        auto result = http::get(server.url() + "/sub?token=" + token + "#title");
        check(result.ok && result.body == "hello", "complete response");
        check(result.headers["profile-title"] == "Test", "subscription headers");
        check(waitFor([&] { return server.finished.load(); }), "server finished");
        check(request.find("/sub?token=" + token + " HTTP") != std::string::npos, "long query retained and fragment removed");
    }
    for (const std::string& reply : {
            std::string("HTTP/1.1 200 OK\r\nContent-Length: 10\r\nConnection: close\r\n\r\nshort"),
            std::string("HTTP/1.1 200 OK\r\nContent-Length: 8388609\r\n\r\n"),
            std::string("HTTP/1.1 503 Unavailable\r\nContent-Length: 0\r\n\r\n")}) {
        LocalServer server([reply](const std::string&) { return reply; });
        auto result = http::get(server.url());
        check(!result.ok && result.body.empty() && !result.error.empty(), "failed or incomplete response not imported");
    }
    {
        LocalServer server([](const std::string&) { std::this_thread::sleep_for(350ms); return response("late"); });
        auto start = std::chrono::steady_clock::now();
        auto result = http::get(server.url(), nullptr, 100);
        check(!result.ok && std::chrono::steady_clock::now() - start < 500ms, "request deadline");
    }
    {
        cancelled.store(false);
        LocalServer server([](const std::string&) { std::this_thread::sleep_for(500ms); return response("late"); });
        std::jthread cancel([&] { waitFor([&] { return server.accepted.load(); }); cancelled.store(true); });
        auto start = std::chrono::steady_clock::now();
        auto result = http::get(server.url(), &cancelled, 20000);
        check(!result.ok && std::chrono::steady_clock::now() - start < 500ms, "in-flight request cancellation");
    }
    check(ping::tcp("127.0.0.1", 80, 1000, &cancelled) == ping::kTimeout, "cancelled ping");
    check(ping::tcp("127.0.0.1", 0) == ping::kTimeout, "invalid ping port");
    {
        LocalServer server([](const std::string&) { return std::string(); });
        check(ping::tcp("127.0.0.1", server.port, 1000) > 0, "loopback TCP ping");
    }
}

void testModel() {
    paths::ensureDataDir();
    check(Storage::save(AppState{}), "create isolated state");
    {
        AppModel model;
        model.load();
        int messages = 0;
        model.onMessage([&](const std::string&) { model.state(); ++messages; });
        check(model.addDomain("example.com"), "add domain");
        check(!model.addDomain("https://example.com/path"), "duplicate domain returns without deadlock");
        check(messages == 1 && model.state().routing.directDomains.size() == 1, "duplicate leaves state intact");
        model.setIpv6(true);
        model.setDns(RemoteDns::Quad9);
        model.setAutoConnect(true);
        model.stop();
        auto saved = Storage::load();
        check(saved.settings.ipv6 && saved.settings.dns == RemoteDns::Quad9 && saved.settings.autoConnect,
              "shutdown flushes pending settings");
        check(saved.routing.directDomains.size() == 1, "shutdown flushes domains");
    }
    check(Storage::save(AppState{}), "reset isolated state");
    {
        const std::string link = "trojan://password@127.0.0.1:443#Local";
        LocalServer server([&](const std::string&) { std::this_thread::sleep_for(150ms); return response(link); });
        AppModel model;
        model.load();
        model.addFromText(server.url() + "/subscription");
        check(waitFor([&] { return server.accepted.load(); }), "subscription request started");
        auto state = model.state();
        check(state.subscriptions.size() == 1, "subscription created");
        if (!state.subscriptions.empty()) model.deleteSubscription(state.subscriptions.front().id);
        check(waitFor([&] { return server.finished.load(); }), "deleted subscription response received");
        std::this_thread::sleep_for(100ms);
        model.stop();
        check(model.state().servers.empty() && model.state().subscriptions.empty(), "in-flight response cannot restore deleted subscription");
        check(Storage::load().subscriptions.empty(), "subscription deletion persisted");
    }
    {
        AppModel model;
        model.load();
        model.addFromText("trojan://password@127.0.0.1:443#Local");
        auto state = model.state();
        check(state.servers.size() == 1, "manual import");
        if (!state.servers.empty()) {
            const auto id = state.servers.front().id;
            model.select(id);
            check(model.needReconnect(), "server selection requires reconnect");
            model.deleteServer(id);
            check(model.state().selectedId == kAutoServerId, "deleted selection falls back to automatic");
        }
        model.stop();
    }
}
}

int main() {
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 1;
    testHttp();
    testModel();
    WSACleanup();
    std::printf("%d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
