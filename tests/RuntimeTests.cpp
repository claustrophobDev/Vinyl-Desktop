#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <thread>

#include "app/AppModel.h"
#include "app/Paths.h"
#include "core/LinkParser.h"
#include "data/Storage.h"
#include "net/Http.h"
#include "net/Ping.h"
#include "net/Ports.h"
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

std::string response(const std::string& body, const std::string& title = "Test", const std::string& userInfo = "") {
    return "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) +
           "\r\nprofile-title: " + title + "\r\nsubscription-userinfo: " + userInfo + "\r\n\r\n" + body;
}

bool serializable(const AppState& state) {
    try {
        Storage::toJson(state);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

void testImportPersistence() {
    paths::ensureDataDir();
    check(Storage::save(AppState{}), "reset state before malformed names");
    const std::string link = "trojan://password@127.0.0.1:443#%FF";
    const auto mixed = LinkParser::parseSubscription("trojan://bad\xFF@127.0.0.1:443#Broken\n" + link, "");
    check(mixed.size() == 1 && mixed.front().link == link, "invalid UTF-8 credentials rejected without losing valid servers");
    {
        AppModel model;
        model.load();
        model.addFromText(link);
        check(model.state().servers.size() == 1, "import server with malformed display name");
        check(serializable(model.state()), "malformed server name cannot prevent saving");
        model.setIpv6(true);
        model.stop();
        const auto saved = Storage::load();
        check(saved.servers.size() == 1 && saved.settings.ipv6, "server and later settings survive restart");
        if (!saved.servers.empty()) check(saved.servers.front().link == link, "original connection link preserved");
    }
    {
        LocalServer server([&](const std::string&) {
            std::this_thread::sleep_for(150ms);
            return response(link, "base64:/w==", "upload=-1; download=18446744073709551617; total=42; expire=-1");
        });
        AppModel model;
        model.load();
        model.addFromText(server.url() + "/subscription#%FF");
        check(serializable(model.state()), "malformed subscription URL title cannot prevent saving");
        check(waitFor([&] { return model.refreshing().empty(); }), "malformed title subscription completes");
        check(model.state().servers.size() == 2, "malformed title does not discard subscription servers");
        check(serializable(model.state()), "malformed base64 title cannot prevent saving");
        const auto state = model.state();
        check(state.subscriptions.size() == 1, "subscription retained after malformed metadata");
        if (!state.subscriptions.empty()) {
            const auto& sub = state.subscriptions.front();
            check(sub.uploadBytes == 0 && sub.downloadBytes == 0 && sub.totalBytes == 42 && sub.expireAt == 0,
                  "negative and overflowing subscription counters ignored");
        }
        model.stop();
        check(Storage::load().servers.size() == 2, "subscription and manual server survive restart");
    }
    check(Storage::save(AppState{}), "reset state after malformed names");
}

// Подписки протухают: панель меняет серверы, а человек об этом не знает.
// Проверяем, что по таймеру обновляются только залежавшиеся, а свежие не трогаем.
void testStaleRefresh() {
    paths::ensureDataDir();
    check(Storage::save(AppState{}), "reset state before stale refresh");
    const std::string link = "trojan://password@127.0.0.1:443#Local";
    std::atomic<int> hits{ 0 };
    LocalServer server([&](const std::string&) {
        hits.fetch_add(1);
        return response(link);
    });

    {
        AppModel model;
        model.load();
        model.addFromText(server.url() + "/subscription");
        check(waitFor([&] { return hits.load() >= 1 && model.refreshing().empty(); }), "subscription fetched on import");
        const int afterImport = hits.load();
        model.refreshStale();
        std::this_thread::sleep_for(150ms);
        check(hits.load() == afterImport, "fresh subscription is left alone");
        model.stop();
    }

    {
        AppState state = Storage::load();
        check(state.subscriptions.size() == 1, "subscription persisted");
        if (!state.subscriptions.empty()) state.subscriptions.front().updatedAt = 1;
        check(Storage::save(state), "subscription aged on disk");
    }

    {
        const int before = hits.load();
        AppModel model;
        model.load();
        int messages = 0;
        model.onMessage([&](const std::string&) { ++messages; });
        model.refreshStale();
        check(waitFor([&] { return hits.load() > before; }), "stale subscription refreshed by itself");
        check(waitFor([&] { return model.refreshing().empty(); }), "background refresh completes");
        check(messages == 0, "background refresh stays silent");
        model.stop();
    }
    check(Storage::save(AppState{}), "reset state after stale refresh");
}

// Рядом может работать другой клиент на sing-box: порт должен подбираться, а не
// приводить к падению ядра на старте.
void testFreePort() {
    LocalServer taken([](const std::string&) { return std::string(); });
    check(net::freePort(taken.port, 1) == 0, "busy port is not offered");
    const int neighbour = net::freePort(taken.port, 5);
    check(neighbour > taken.port, "busy port is skipped for a neighbour");
    check(net::freePort(neighbour, 1) == neighbour, "free port is returned as is");
    check(net::freePort(0, 1) == 0, "invalid port range returns nothing");
}

// Холодный старт без пингов: автовыбор должен брать сервер, на котором в прошлый раз
// все получилось, а не первый попавшийся.
void testAutoPick() {
    paths::ensureDataDir();
    check(Storage::save(AppState{}), "reset state before auto pick");
    std::string secondId;
    {
        AppModel model;
        model.load();
        model.addFromText("trojan://password@127.0.0.1:443#First\n"
                          "trojan://password@127.0.0.2:443#Second");
        const auto state = model.state();
        check(state.servers.size() == 2, "two servers imported");
        if (state.servers.size() != 2) return;

        Server picked;
        check(model.pickServer(picked), "auto picks something without pings");
        check(picked.id == state.servers.front().id, "without memory the first server is taken");

        secondId = state.servers.back().id;
        model.rememberConnected(secondId);
        check(model.pickServer(picked), "auto picks after remembering");
        check(picked.id == secondId, "auto prefers the server that worked last time");

        // звездочка живет отдельно от списка серверов и переживает перезапуск
        model.toggleFavorite(secondId);
        check(model.state().favorites.count(secondId) == 1, "favorite set");
        model.toggleFavorite(secondId);
        check(model.state().favorites.empty(), "favorite toggled off");
        model.toggleFavorite(secondId);
        model.stop();
    }
    {
        AppModel model;
        model.load();
        Server picked;
        check(model.pickServer(picked), "auto picks after restart");
        check(picked.id == secondId, "remembered server survives restart");
        check(model.state().favorites.count(secondId) == 1, "favorite survives restart");
        model.stop();
    }
    check(Storage::save(AppState{}), "reset state after auto pick");
}

// Перенос настроек файлом: человек уносит серверы на другую машину, а заодно
// это единственная страховка от переустановки.
void testBackup() {
    paths::ensureDataDir();
    check(Storage::save(AppState{}), "reset state before backup");
    const std::wstring file = paths::dataDir() + L"\\backup-test.json";
    const std::wstring broken = paths::dataDir() + L"\\backup-broken.json";
    DeleteFileW(file.c_str());
    DeleteFileW(broken.c_str());

    std::string savedId;
    {
        AppModel model;
        model.load();
        model.addFromText("trojan://password@127.0.0.1:443#Backup");
        model.setSiteMode(SiteMode::Only);
        check(model.addDomain("rutracker.org"), "domain added before export");
        const auto state = model.state();
        check(state.servers.size() == 1, "server imported before export");
        if (!state.servers.empty()) savedId = state.servers.front().id;
        model.toggleFavorite(savedId);

        check(model.exportTo(file), "settings exported to file");
        model.stop();
    }

    // всё стерли, как после переустановки
    check(Storage::save(AppState{}), "state wiped");
    {
        AppModel model;
        model.load();
        check(model.state().servers.empty(), "wiped state has no servers");

        // посторонний json не должен молча затирать настройки
        {
            std::ofstream out(broken.c_str(), std::ios::binary | std::ios::trunc);
            out << R"({"hello":"world"})";
        }
        check(!model.importFrom(broken), "foreign json rejected");
        check(!model.importFrom(paths::dataDir() + L"\\нет-такого.json"), "missing file rejected");

        check(model.importFrom(file), "settings restored from file");
        const auto state = model.state();
        check(state.servers.size() == 1, "server restored");
        check(state.routing.siteMode == SiteMode::Only, "site mode restored");
        check(state.routing.directDomains.size() == 1, "domain restored");
        check(state.favorites.count(savedId) == 1, "favorite restored");
        check(model.needReconnect(), "restore asks for reconnect");
        model.stop();
        check(Storage::load().servers.size() == 1, "restored state persisted");
    }
    DeleteFileW(file.c_str());
    DeleteFileW(broken.c_str());
    check(Storage::save(AppState{}), "reset state after backup");
}

void testIdleShutdown() {
    // Создание и немедленное закрытие состязаются с переходом saveWorker в ожидание.
    // CTest ограничивает весь тест по времени и обнаружит потерянное пробуждение.
    for (int i = 0; i < 300; ++i) {
        AppModel model;
        if (i % 2) std::this_thread::yield();
        model.stop();
        model.stop();
    }
    check(true, "idle model shutdown completes repeatedly");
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
    testImportPersistence();
    testStaleRefresh();
    testFreePort();
    testAutoPick();
    testBackup();
    testIdleShutdown();
    WSACleanup();
    std::printf("%d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
