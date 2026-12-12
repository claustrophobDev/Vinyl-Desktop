#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>

#include "app/AppModel.h"
#include "app/Paths.h"
#include "app/Updater.h"
#include "core/LinkParser.h"
#include "core/Text.h"
#include "data/Storage.h"
#include "net/Http.h"
#include "net/Ping.h"
#include "net/Host.h"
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

// Проверяем только наличие заголовков: реальные HWID и имя машины не попадают
// ни в диагностический вывод теста, ни в ответ локального сервера.
int deviceHeaderMask(const std::string& request) {
    const std::string lower = text::lower(request);
    int mask = 0;
    if (lower.find("\r\nx-hwid:") != std::string::npos) mask |= 1;
    if (lower.find("\r\nx-device-os:") != std::string::npos) mask |= 2;
    if (lower.find("\r\nx-ver-os:") != std::string::npos) mask |= 4;
    if (lower.find("\r\nx-device-model:") != std::string::npos) mask |= 8;
    return mask;
}

std::string redirectResponse(int status, const std::string& location) {
    return "HTTP/1.1 " + std::to_string(status) + " Redirect\r\nConnection: close\r\nLocation: " +
           location + "\r\nContent-Length: 0\r\n\r\n";
}

void testRedirectPolicy() {
    using http::RequestProfile;
    const auto relative = http::resolveRedirect("https://EXAMPLE.test:443/a/b?old=1",
                                               "../final?token=a%2Fb#title", RequestProfile::Subscription);
    check(relative.allowed && relative.profile == RequestProfile::Subscription,
          "relative redirect retains subscription profile on same origin");
    check(relative.url.find("/final?token=a%2Fb") != std::string::npos && relative.url.find('#') == std::string::npos,
          "relative redirect resolves parent path and preserves encoded query without fragment");
    const auto same = http::resolveRedirect("https://EXAMPLE.test:443/start", "https://example.test/end",
                                           RequestProfile::Subscription);
    check(same.allowed && same.profile == RequestProfile::Subscription,
          "origin uses normalized hostname and effective default port");
    const auto dotted = http::resolveRedirect("https://example.test./start", "https://EXAMPLE.test/end",
                                             RequestProfile::Subscription);
    check(dotted.allowed && dotted.profile == RequestProfile::Subscription, "DNS trailing dot is normalized");
    for (const std::string& target : { "https://other.test/end", "https://example.test:8443/end", "//other.test/end" }) {
        const auto cross = http::resolveRedirect("https://example.test/start", target, RequestProfile::Subscription);
        check(cross.allowed && cross.profile == RequestProfile::General,
              "hostname or port change removes subscription device headers");
    }
    const auto upgrade = http::resolveRedirect("http://example.test/start", "https://example.test/end",
                                              RequestProfile::Subscription);
    check(upgrade.allowed && upgrade.profile == RequestProfile::General, "scheme change removes device headers");
    for (const auto profile : { RequestProfile::General, RequestProfile::Subscription }) {
        const auto down = http::resolveRedirect("https://example.test/start", "http://example.test/end", profile);
        check(!down.allowed && !down.error.empty(), "HTTPS downgrade is rejected for both profiles");
    }
    const auto returned = http::resolveRedirect("https://other.test/start", "https://example.test/end",
                                               RequestProfile::General);
    check(returned.allowed && returned.profile == RequestProfile::General, "return to original host never restores device headers");
    const auto query = http::resolveRedirect("https://example.test/path?old=1", "?next=2", RequestProfile::General);
    check(query.allowed && query.url == "https://example.test/path?next=2", "query-only redirect replaces query");
    const auto emptyPath = http::resolveRedirect("https://example.test/start", "https://example.test?token=1", RequestProfile::Subscription);
    check(emptyPath.allowed && emptyPath.url == "https://example.test/?token=1" && emptyPath.profile == RequestProfile::Subscription,
          "absolute redirect with query and empty path preserves origin and query");
    const std::string longQuery = "?token=" + std::string(4000, 'a');
    const auto longUrl = http::resolveRedirect("https://example.test/path", longQuery, RequestProfile::General);
    check(longUrl.allowed && longUrl.url == "https://example.test/path" + longQuery, "redirect preserves long subscription token");
    for (const std::string& invalid : { "", "file:///local", "javascript:alert(1)", "https://user:pass@example.test/",
                                       "https://example.test/\r\nx-hwid: injected", "\\\\other.test/path" }) {
        const auto rejected = http::resolveRedirect("https://example.test/start", invalid, RequestProfile::Subscription);
        check(!rejected.allowed && !rejected.error.empty(), "invalid redirect target is rejected without network access");
    }
}

void testHttpRedirects() {
    using http::RequestProfile;
    for (const int status : { 301, 302, 303, 307, 308 }) {
        std::atomic<int> hits{ 0 };
        LocalServer server([&](const std::string& request) {
            hits.fetch_add(1);
            if (request.starts_with("GET /a/start ")) return redirectResponse(status, "../final?value=a%2Fb#title");
            const bool target = request.starts_with("GET /final?value=a%2Fb ");
            return response(target ? std::to_string(deviceHeaderMask(request)) : "wrong path", "Final title");
        });
        const auto result = http::get(server.url() + "/a/start", nullptr, 2000, RequestProfile::Subscription);
        check(result.ok && result.body == "15" && hits.load() == 2, "all redirect statuses resolve relative Location with same-origin headers");
        const auto title = result.headers.find("profile-title");
        check(title != result.headers.end() && title->second == "Final title", "subscription metadata comes from final response");
    }
    {
        std::string originalUrl;
        std::atomic<int> originalMask{ -1 }, foreignMask{ -1 };
        LocalServer foreign([&](const std::string& request) {
            foreignMask.store(deviceHeaderMask(request));
            return redirectResponse(308, originalUrl + "/return");
        });
        LocalServer original([&](const std::string& request) {
            if (request.starts_with("GET /start ")) {
                originalMask.store(deviceHeaderMask(request));
                return redirectResponse(302, foreign.url() + "/hop");
            }
            return response(std::to_string(deviceHeaderMask(request)));
        });
        originalUrl = original.url();
        const auto result = http::get(originalUrl + "/start", nullptr, 2000, RequestProfile::Subscription);
        check(result.ok && result.body == "0" && originalMask.load() == 15 && foreignMask.load() == 0,
              "cross-origin redirect strips identifiers permanently for A to B to A chain");
        const auto general = http::get(originalUrl + "/start", nullptr, 2000);
        check(general.ok && general.body == "0" && originalMask.load() == 0 && foreignMask.load() == 0,
              "general redirect chain never sends device identifiers");
    }
    {
        std::atomic<int> hits{ 0 };
        LocalServer loop([&](const std::string&) { hits.fetch_add(1); return redirectResponse(302, "/loop"); });
        const auto result = http::get(loop.url() + "/loop", nullptr, 2000);
        check(!result.ok && !result.error.empty() && hits.load() == http::kMaxRedirects + 1,
              "redirect loop stops at a bounded hop count");
    }
    {
        LocalServer missing([](const std::string&) {
            return std::string("HTTP/1.1 302 Redirect\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
        });
        const auto result = http::get(missing.url(), nullptr, 2000);
        check(!result.ok && result.body.empty() && !result.error.empty(), "redirect without Location fails clearly");
    }
    {
        std::atomic<int> hits{ 0 };
        LocalServer slow([&](const std::string&) {
            const int visit = hits.fetch_add(1);
            std::this_thread::sleep_for(180ms);
            return visit == 0 ? redirectResponse(302, "/second") : response("late");
        });
        const auto start = std::chrono::steady_clock::now();
        const auto result = http::get(slow.url() + "/first", nullptr, 280);
        check(!result.ok && hits.load() == 2 && std::chrono::steady_clock::now() - start < 600ms,
              "redirect hops share one total deadline instead of resetting timeout");
    }
    {
        std::atomic<bool> cancelled{ false };
        std::atomic<int> hits{ 0 };
        LocalServer source([&](const std::string&) {
            hits.fetch_add(1);
            cancelled.store(true);
            return redirectResponse(307, "/must-not-request");
        });
        const auto result = http::get(source.url(), &cancelled, 2000);
        check(!result.ok && hits.load() == 1 && !result.error.empty(), "cancelled redirect never starts next hop");
    }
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
    std::atomic<int> headerMask{ 0 };
    LocalServer server([&](const std::string& request) {
        headerMask.store(deviceHeaderMask(request));
        hits.fetch_add(1);
        return response(link);
    });

    {
        AppModel model;
        model.load();
        model.addFromText(server.url() + "/subscription");
        check(waitFor([&] { return hits.load() >= 1 && model.refreshing().empty(); }), "subscription fetched on import");
        check(headerMask.load() == 15, "subscription import opts in to device headers for HWID panels");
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
        check(headerMask.load() == 15, "subscription background refresh retains HWID compatibility");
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
        // в режиме Only сайт лежит в своём списке, а список обычного режима пуст
        check(state.routing.proxyDomains.size() == 1 && state.routing.directDomains.empty(), "domain restored");
        check(state.favorites.count(savedId) == 1, "favorite restored");
        check(model.needReconnect(), "restore asks for reconnect");

        // Сначала читаем без замены и называем причину отказа словами.
        AppState preview;
        std::string why;
        check(!AppModel::readBackup(broken, preview, why) && why.find("Vinyl") != std::string::npos,
              "foreign json explained");
        check(!AppModel::readBackup(paths::dataDir() + L"\\нет-такого.json", preview, why) && !why.empty(),
              "missing file explained");
        check(AppModel::readBackup(file, preview, why) && preview.servers.size() == 1, "backup previewed");
        check(model.state().servers.size() == 1, "preview changes nothing");

        // Файл, пересохранённый в Блокноте в «Юникоде», восстанавливается так же.
        const std::wstring unicode = paths::dataDir() + L"\\unicode-backup.json";
        {
            std::ifstream in(file.c_str(), std::ios::binary);
            std::ostringstream body;
            body << in.rdbuf();
            const std::wstring wide = text::wide(body.str());
            std::ofstream out(unicode.c_str(), std::ios::binary | std::ios::trunc);
            out.write("\xFF\xFE", 2);
            out.write(reinterpret_cast<const char*>(wide.data()), static_cast<std::streamsize>(wide.size() * sizeof(wchar_t)));
        }
        check(AppModel::readBackup(unicode, preview, why) && preview.servers.size() == 1, "UTF-16 backup readable");
        DeleteFileW(unicode.c_str());

        // «Вернуть» после восстановления возвращает всё как было.
        model.restoreFrom(AppState{});
        check(model.state().servers.empty(), "restore replaced everything");
        check(model.undoRestore(), "restore can be undone");
        check(model.state().servers.size() == 1, "undo brought servers back");
        check(!model.undoRestore(), "undo works once");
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
        LocalServer server([](const std::string& request) {
            return response(std::to_string(deviceHeaderMask(request)));
        });
        auto general = http::get(server.url() + "/version");
        check(general.ok && general.body == "0", "ordinary GET carries no device headers");
        auto subscription = http::get(server.url() + "/subscription", nullptr, 20000,
                                      http::RequestProfile::Subscription);
        check(subscription.ok && subscription.body == "15", "subscription explicitly includes HWID panel headers");
        // Сессия WinHTTP общая. Даже после подписки служебные запросы не должны
        // наследовать идентификаторы с предыдущего запроса.
        auto later = http::get(server.url() + "/update", nullptr, 20000, http::RequestProfile::General);
        check(later.ok && later.body == "0", "general request after subscription does not inherit device headers");
    }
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
        model.setNeedReconnect(false);
        check(model.setCustomDns("https://dns.example:8443/profile"), "valid custom DoH address accepted");
        check(model.state().settings.dns == RemoteDns::Custom && model.needReconnect(), "custom DoH selects custom resolver and requires reconnect");
        check(!model.setCustomDns("http://dns.example/profile"), "unencrypted custom DNS rejected");
        check(model.state().settings.customDnsUrl == "https://dns.example:8443/profile" && model.state().settings.dns == RemoteDns::Custom,
              "invalid custom DNS does not replace previous settings");
        model.setAutoConnect(true);
        model.stop();
        auto saved = Storage::load();
        check(saved.settings.ipv6 && saved.settings.dns == RemoteDns::Custom && saved.settings.autoConnect,
              "shutdown flushes pending settings");
        check(saved.settings.customDnsUrl == "https://dns.example:8443/profile", "custom DNS address survives save and reload");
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
            // Отмена возвращает сервер и прежний выбор, а повторная отмена ничего не делает.
            check(model.undoDelete(), "server deletion can be undone");
            check(model.state().servers.size() == 1 && model.state().selectedId == id, "undo restores server and selection");
            check(!model.undoDelete(), "second undo is a no-op");
            check(model.state().servers.size() == 1, "second undo does not duplicate");
        }
        model.stop();
    }
}

// Панель отказала: причина видна у подписки, пока не пройдёт удачное обновление.
void testRefreshError() {
    paths::ensureDataDir();
    check(Storage::save(AppState{}), "reset state before refresh error");
    std::atomic<bool> deny{ true };
    std::atomic<bool> sendNotice{ false };
    std::atomic<bool> allowDesktop{ false };
    std::atomic<bool> sawVinyl{ false };
    LocalServer server([&](const std::string& request) {
        if (text::lower(request).find("\r\nuser-agent: vinyl/") != std::string::npos) sawVinyl = true;
        if (allowDesktop.load() && text::lower(request).find("\r\nuser-agent: v2rayn/") != std::string::npos) {
            return response("trojan://password@127.0.0.1:443#Fallback");
        }
        if (sendNotice.load()) {
            return response("vless://0f1e2d3c-4b5a-6978-8796-a5b4c3d2e1f0@192.0.2.0:443#Unavailable",
                            "Unsupported client");
        }
        if (deny.load()) return std::string("HTTP/1.1 403 Forbidden\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
        return response("trojan://password@127.0.0.1:443#Ok");
    });
    {
        AppModel model;
        model.load();
        model.addFromText(server.url() + "/sub/token");
        check(waitFor([&] { return model.refreshing().empty() && !model.refreshErrors().empty(); }),
              "failed refresh leaves a reason");
        const auto errors = model.refreshErrors();
        check(!errors.empty() && errors.begin()->second.find("отказала") != std::string::npos,
              "403 explained in words, not as a code");
        deny.store(false);
        const auto subs = model.state().subscriptions;
        if (!subs.empty()) model.refresh(subs.front().id);
        check(waitFor([&] { return model.refreshing().empty() && model.refreshErrors().empty(); }),
              "successful refresh clears the reason");
        check(model.state().servers.size() == 1, "servers arrive after the panel recovers");
        check(sawVinyl.load(), "subscription sends the Vinyl user agent");
        sendNotice = true;
        if (!subs.empty()) model.refresh(subs.front().id);
        check(waitFor([&] { return model.refreshing().empty() && !model.refreshErrors().empty(); }),
              "placeholder response leaves a refresh error");
        const auto afterNotice = model.state();
        check(afterNotice.servers.size() == 1 && afterNotice.servers.front().name == "Ok",
              "placeholder response keeps the previous server");
        check(!afterNotice.subscriptions.empty() && afterNotice.subscriptions.front().name == "Test",
              "placeholder response does not rename the subscription");
        allowDesktop = true;
        if (!subs.empty()) model.refresh(subs.front().id);
        check(waitFor([&] { return model.refreshing().empty() && model.refreshErrors().empty(); }),
              "desktop compatibility request recovers from a placeholder response");
        const auto recovered = model.state();
        check(recovered.servers.size() == 1 && recovered.servers.front().name == "Fallback",
              "working fallback replaces the old list");
        model.stop();
    }
    check(Storage::save(AppState{}), "reset state after refresh error");
}

// Подписку удалили мышью по ошибке: вернуть её надо с серверами, на то же место и
// не задвоив, даже если в промежутке человек добавил тот же сервер заново.
void testUndo() {
    paths::ensureDataDir();
    AppState seeded;
    for (int s = 0; s < 3; ++s) {
        Subscription sub;
        sub.id = "sub-" + std::to_string(s);
        sub.name = "Подписка " + std::to_string(s);
        sub.url = "https://example.invalid/" + std::to_string(s);
        seeded.subscriptions.push_back(sub);
        for (int i = 0; i < 2; ++i) {
            Server server;
            server.id = sub.id + "-srv-" + std::to_string(i);
            server.name = server.id;
            server.link = "trojan://p@" + server.id + ".invalid:443";
            server.host = server.id + ".invalid";
            server.port = 443;
            server.subscriptionId = sub.id;
            seeded.servers.push_back(server);
        }
    }
    seeded.selectedId = "sub-1-srv-1";
    seeded.routing.directDomains = { "a.ru", "b.ru", "c.ru" };
    check(Storage::save(seeded), "seed state for undo");
    {
        AppModel model;
        model.load();
        check(model.deleteSubscription("sub-1") == "Подписка 1", "delete returns subscription name");
        auto state = model.state();
        check(state.subscriptions.size() == 2 && state.servers.size() == 4, "subscription and its servers removed");
        check(state.selectedId == kAutoServerId, "selection inside deleted subscription falls back");
        check(model.undoDelete(), "subscription deletion undone");
        state = model.state();
        check(state.subscriptions.size() == 3 && state.subscriptions[1].id == "sub-1", "subscription back in its place");
        check(state.servers.size() == 6 && state.servers[2].id == "sub-1-srv-0" && state.servers[3].id == "sub-1-srv-1",
              "servers back in their places");
        check(state.selectedId == "sub-1-srv-1", "selection restored with subscription");

        check(model.removeDomain("b.ru"), "domain removed");
        check(model.undoDelete(), "domain removal undone");
        check(model.state().routing.directDomains == std::vector<std::string>({ "a.ru", "b.ru", "c.ru" }),
              "domain back in its place");

        // Экран трафика: одно нажатие меняет маршрут сайту и программе.
        model.routeSite("rr1---sn-x.googlevideo.com", false);
        auto direct = model.state().routing.directDomains;
        check(std::find(direct.begin(), direct.end(), "googlevideo.com") != direct.end(), "site sent direct by its domain");
        model.routeSite("rr1---sn-x.googlevideo.com", true);
        direct = model.state().routing.directDomains;
        check(std::find(direct.begin(), direct.end(), "googlevideo.com") == direct.end(), "site returned to VPN");
        model.setSiteMode(SiteMode::Only);
        model.routeSite("www.youtube.com", true);
        check(model.state().routing.proxyDomains == std::vector<std::string>({ "youtube.com" }),
              "in Only mode the site goes to its own list");
        model.setSiteMode(SiteMode::Bypass);
        model.routeApp("Telegram.exe", false);
        check(model.state().routing.appMode == AppMode::Except &&
              model.state().routing.apps == std::vector<std::string>({ "telegram.exe" }), "app sent around VPN");
        model.routeApp("telegram.exe", true);
        check(model.state().routing.apps.empty(), "app returned to VPN");

        // Удалили, добавили тот же сервер руками, отменили: дубля быть не должно.
        model.deleteServer("sub-0-srv-0");
        model.addFromText("trojan://p@sub-0-srv-0.invalid:443");
        model.undoDelete();
        size_t copies = 0;
        for (const auto& server : model.state().servers) copies += server.host == "sub-0-srv-0.invalid";
        check(copies >= 1 && model.state().servers.size() <= 7, "undo never loses or duplicates a server");
        model.stop();
    }
    check(Storage::save(AppState{}), "reset state after undo");
}

// Установка обновления: файлы программы заменяются, прежние уходят в rollback, data не
// трогается, а если файл занят — всё возвращается как было.
void testUpdater() {
    namespace fs = std::filesystem;
    const fs::path root = fs::path(paths::dataDir()) / L"updater-test";
    std::error_code error;
    fs::remove_all(root, error);
    const fs::path app = root / L"app";
    const fs::path staged = root / L"Vinyl-9.9.9";
    auto write = [](const fs::path& path, const std::string& body) {
        std::error_code ignored;
        fs::create_directories(path.parent_path(), ignored);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << body;
    };
    auto read = [](const fs::path& path) {
        std::ifstream in(path, std::ios::binary);
        std::ostringstream buffer;
        buffer << in.rdbuf();
        return buffer.str();
    };
    write(app / L"vinyl.exe", "old exe");
    write(app / L"core" / L"sing-box.exe", "old core");
    write(app / L"data" / L"state.json", "keep me");
    write(staged / L"vinyl.exe", "new exe");
    write(staged / L"core" / L"sing-box.exe", "new core");
    write(staged / L"core" / L"VinylDeck.sys", "deck payload");
    write(staged / L"NEW.txt", "added");
    write(staged / L"data" / L"state.json", "must not overwrite");

    std::string failure;
    check(updater::replaceFiles(staged.wstring(), app.wstring(), failure), "update replaces program files");
    check(read(app / L"vinyl.exe") == "new exe" && read(app / L"core" / L"sing-box.exe") == "new core",
          "new files in place");
    check(read(app / L"NEW.txt") == "added", "new file added");
    check(read(app / L"core" / L"VinylDeck.sys") == "deck payload", "update copies Deck next to the core");
    check(read(app / L"data" / L"state.json") == "keep me", "user data untouched by update");
    check(read(app / L"update" / L"rollback" / L"vinyl.exe") == "old exe", "previous version kept for rollback");

    // Занятый файл: замена откатывается целиком, ничего не теряется и не мешается.
    write(staged / L"vinyl.exe", "newer exe");
    write(staged / L"ANOTHER.txt", "x");
    HANDLE busy = CreateFileW((app / L"core" / L"sing-box.exe").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(busy != INVALID_HANDLE_VALUE, "lock a program file");
    const bool replaced = updater::replaceFiles(staged.wstring(), app.wstring(), failure);
    if (busy != INVALID_HANDLE_VALUE) CloseHandle(busy);
    check(!replaced && !failure.empty(), "locked file stops the update with a reason");
    check(read(app / L"vinyl.exe") == "new exe", "rollback restores replaced files");
    check(!fs::exists(app / L"ANOTHER.txt"), "rollback removes files added by the failed update");
    check(read(app / L"core" / L"sing-box.exe") == "new core", "locked file kept as it was");

    // суммы: формат sha256sum, имя целиком, а не префикс
    const std::string sums = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef  Vinyl-1.12.0-arm64.zip\n"
                             "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  Vinyl-1.12.0.zip\n";
    check(updater::expectedHash(sums, "Vinyl-1.12.0.zip") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
          "hash for the archive found");
    check(updater::expectedHash(sums, "Vinyl-1.12.zip").empty(), "no prefix matches in sums");
    write(root / L"abc.txt", "abc");
    check(updater::sha256File((root / L"abc.txt").wstring()) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "sha256 of a file");

    // Архив выпуска собирает Compress-Archive, а в нём файл с русским именем.
    // Встроенный tar на таком имени спотыкался, распаковка обязана справиться.
    const fs::path source = root / L"zip" / L"Vinyl-9.9.9";
    write(source / L"vinyl.exe", "exe");
    write(source / L"Как пользоваться.txt", "readme");
    const fs::path zip = root / L"release.zip";
    const std::wstring command = L"powershell -NoProfile -NonInteractive -Command \"Compress-Archive -Path '" +
                                 source.wstring() + L"' -DestinationPath '" + zip.wstring() + L"'\"";
    if (_wsystem(command.c_str()) == 0 && fs::exists(zip)) {
        const fs::path unpacked = root / L"unpacked";
        fs::create_directories(unpacked, error);
        check(updater::extractArchive(zip.wstring(), unpacked.wstring()), "release zip extracted");
        check(read(unpacked / L"Vinyl-9.9.9" / L"vinyl.exe") == "exe", "program extracted into its folder");
        check(fs::exists(unpacked / L"Vinyl-9.9.9" / L"Как пользоваться.txt"), "cyrillic file name survives extraction");

        // Подготовка целиком, как у людей, только выпуск отдаёт локальный сервер:
        // скачать, сверить сумму, распаковать. Подменённый архив не проходит.
        const std::string archive = read(zip);
        const std::string goodSum = updater::sha256File(zip.wstring());
        std::string published = goodSum + "  Vinyl-9.9.9.zip\n";
        LocalServer server([&](const std::string& request) {
            if (request.find("GET /SHA256SUMS.txt") == 0) return response(published);
            return std::string("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: ") +
                   std::to_string(archive.size()) + "\r\n\r\n" + archive;
        });
        update::Info info;
        info.found = true;
        info.version = "9.9.9";
        info.archiveName = "Vinyl-9.9.9.zip";
        info.archiveUrl = server.url() + "/Vinyl-9.9.9.zip";
        info.archiveSize = static_cast<long long>(archive.size());
        info.sumsUrl = server.url() + "/SHA256SUMS.txt";
        int lastPercent = -1;
        const auto prepared = updater::prepare(info, nullptr, [&](int percent) { lastPercent = percent; });
        check(prepared.ok, "update prepared from a verified archive");
        check(lastPercent == 100, "download progress reaches 100%");
        check(!prepared.stagedDir.empty() && fs::exists(fs::path(prepared.stagedDir) / L"vinyl.exe"),
              "staged version has the program");

        published = std::string(64, 'a') + "  Vinyl-9.9.9.zip\n";
        const auto tampered = updater::prepare(info, nullptr, nullptr);
        check(!tampered.ok && tampered.error.find("сумм") != std::string::npos, "tampered archive rejected");
        check(!fs::exists(fs::path(paths::exeDir()) / L"update" / L"Vinyl-9.9.9.zip"), "rejected archive removed");

        info.sumsUrl.clear();
        check(!updater::prepare(info, nullptr, nullptr).ok, "release without sums is not installed automatically");
        fs::remove_all(fs::path(paths::exeDir()) / L"update", error);
    } else {
        std::printf("Compress-Archive недоступен, распаковку не проверяем\n");
    }
    fs::remove_all(root, error);
}

// state.json испорчен (питание, антивирус, ручная правка): раньше программа молча
// начинала с пустого списка, и первое сохранение затирало всё насовсем.
void testCorruptState() {
    paths::ensureDataDir();
    const std::wstring path = paths::stateFile();
    const std::wstring backup = path + L".bak";
    DeleteFileW(backup.c_str());

    AppState first;
    first.routing.directDomains = { "first.example" };
    check(Storage::save(first), "first save");
    AppState second;
    second.routing.directDomains = { "second.example" };
    check(Storage::save(second), "second save keeps previous in .bak");

    {
        std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);
        out << std::string(64, '\0');   // так выглядит файл после отключения питания
    }
    auto loaded = Storage::loadChecked();
    check(loaded.status == Storage::LoadStatus::Restored, "broken state restored from backup");
    check(loaded.state.routing.directDomains.size() == 1 && loaded.state.routing.directDomains[0] == "first.example",
          "backup holds the previous version");
    check(!loaded.setAside.empty() && GetFileAttributesW(loaded.setAside.c_str()) != INVALID_FILE_ATTRIBUTES,
          "broken file kept aside, not deleted");
    if (!loaded.setAside.empty()) DeleteFileW(loaded.setAside.c_str());

    {
        AppModel model;
        model.load();
        check(!model.takeLoadNotice().empty(), "user is told about recovery");
        check(model.takeLoadNotice().empty(), "notice is shown once");
        model.stop();
    }

    // нет ни основного, ни копии в рабочем виде
    {
        std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);
        out << "{ не json";
    }
    {
        std::ofstream out(backup.c_str(), std::ios::binary | std::ios::trunc);
        out << "тоже мусор";
    }
    loaded = Storage::loadChecked();
    check(loaded.status == Storage::LoadStatus::Broken && loaded.state.servers.empty(), "nothing readable reported as broken");
    if (!loaded.setAside.empty()) DeleteFileW(loaded.setAside.c_str());

    DeleteFileW(path.c_str());
    DeleteFileW(backup.c_str());
    check(Storage::loadChecked().status == Storage::LoadStatus::Fresh, "missing files mean first run");
    check(Storage::save(AppState{}), "reset state after corruption test");
}

// Слой провайдера на живом обмене: запасной адрес, переезд подписки и кончившийся срок.
void testProviderRefresh() {
    paths::ensureDataDir();
    check(Storage::save(AppState{}), "reset state before provider test");
    std::atomic<int> mode{ 0 };
    LocalServer backup([&](const std::string&) {
        const std::string body = "trojan://password@127.0.0.1:443#FromBackup\ntrojan://password@127.0.0.2:443#Second\n";
        return "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    });
    LocalServer moved([&](const std::string&) -> std::string {
        if (mode.load() != 3) return response("trojan://password@127.0.0.3:443#Moved");
        // кончилась: серверов нет, зато срок, кнопка продления и инфоблок
        return "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: 0\r\n"
               "subscription-userinfo: upload=1; download=2; total=0; expire=1000000000\r\n"
               "sub-expire-button-link: https://pay.example.com/renew\r\n"
               "sub-info-text: base64:" + text::toBase64("Продлите подписку") + "\r\nsub-info-color: red\r\n\r\n";
    });
    LocalServer main([&](const std::string&) -> std::string {
        const int m = mode.load();
        if (m == 1) return "HTTP/1.1 503 Busy\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
        std::string extra = "fallback-url: " + backup.url() + "/sub\r\n";
        if (m == 2) extra += "new-url: " + moved.url() + "/sub\r\n";
        const std::string body = "trojan://password@127.0.0.1:443#Main\n";
        return "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) + "\r\n" +
               extra + "\r\n" + body;
    });
    {
        AppModel model;
        model.load();
        model.addFromText(main.url() + "/sub/token");
        check(waitFor([&] { return model.refreshing().empty() && model.state().servers.size() == 1; }),
              "first refresh brings servers");
        auto subs = model.state().subscriptions;
        check(subs.size() == 1 && subs[0].fallbackUrl == backup.url() + "/sub", "fallback-url remembered");

        // основной лёг: берём запасной, основной адрес не меняется
        mode.store(1);
        model.refresh(subs[0].id);
        check(waitFor([&] { return model.refreshing().empty() && model.state().servers.size() == 2; }),
              "dead main falls back to the backup address");
        check(model.state().subscriptions[0].url == main.url() + "/sub/token", "fallback does not replace the main url");
        check(model.refreshErrors().empty(), "fallback refresh counts as success");

        // провайдер переехал: дальше ходим по новому адресу, прежний остаётся запасным
        mode.store(2);
        model.refresh(subs[0].id);
        check(waitFor([&] { return model.refreshing().empty() && model.state().subscriptions[0].url == moved.url() + "/sub"; }),
              "new-url moves the subscription");
        check(model.state().subscriptions[0].fallbackUrl == backup.url() + "/sub", "panel fallback kept after move");
        model.refresh(subs[0].id);
        check(waitFor([&] {
            const auto servers = model.state().servers;
            return model.refreshing().empty() && servers.size() == 1 && servers[0].name == "Moved";
        }), "next refresh goes to the new address");

        // кончившаяся подписка: серверы остаются, срок и кнопка появляются
        mode.store(3);
        model.refresh(subs[0].id);
        check(waitFor([&] { return model.refreshing().empty() && !model.state().subscriptions[0].renewUrl.empty(); }),
              "expired panel answer still delivers the renew link");
        const auto after = model.state();
        check(after.servers.size() == 1, "servers kept when the panel sends none");
        check(after.subscriptions[0].expireAt == 1000000000ll * 1000, "expiry taken from the panel");
        check(after.subscriptions[0].infoText == "Продлите подписку" && after.subscriptions[0].infoColor == "red",
              "info block decoded");
        check(!model.refreshErrors().empty(), "no servers is still reported");
        model.stop();
    }
    check(Storage::save(AppState{}), "reset state after provider test");
}

// Профиль маршрутов приходит от панели заголовком routing, базы — с её же сервера.
std::string pbVarint(uint64_t value) {
    std::string out;
    do {
        unsigned char byte = static_cast<unsigned char>(value & 0x7F);
        value >>= 7;
        if (value) byte |= 0x80;
        out.push_back(static_cast<char>(byte));
    } while (value);
    return out;
}
std::string pbBytes(uint32_t number, const std::string& bytes) {
    return pbVarint((static_cast<uint64_t>(number) << 3) | 2) + pbVarint(bytes.size()) + bytes;
}
std::string pbNumber(uint32_t number, uint64_t value) { return pbVarint(static_cast<uint64_t>(number) << 3) + pbVarint(value); }

void testRoutingProfileRefresh() {
    paths::ensureDataDir();
    check(Storage::save(AppState{}), "reset state before routing profile test");
    std::error_code ignored;
    std::filesystem::remove_all(paths::routingDir(), ignored);

    const std::string geosite = pbBytes(1, pbBytes(1, "RU") + pbBytes(2, pbNumber(1, 2) + pbBytes(2, "yandex.ru")));
    const std::string geoip = pbBytes(1, pbBytes(1, "RU") + pbBytes(2, pbBytes(1, std::string("\x05\x03\x00\x00", 4)) + pbNumber(2, 16)));
    std::atomic<int> siteHits{ 0 }, ipHits{ 0 };
    LocalServer files([&](const std::string& request) -> std::string {
        const bool site = request.rfind("GET /geosite.dat", 0) == 0;
        const bool ip = request.rfind("GET /geoip.dat", 0) == 0;
        if (!site && !ip) return "HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
        (site ? siteHits : ipHits)++;
        const std::string& body = site ? geosite : geoip;
        return "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    });
    const std::string profile = R"({"Name":"Тест-маршруты","GlobalProxy":"true","Geositeurl":")" + files.url() +
                                R"(/geosite.dat","Geoipurl":")" + files.url() + R"(/geoip.dat","DirectSites":["geosite:ru"],)"
                                R"("DirectIp":["geoip:ru"],"LastUpdated":"100"})";
    const std::string link = "happ://routing/add/" + text::toBase64(profile);
    std::atomic<int> mode{ 0 };
    LocalServer panel([&](const std::string&) -> std::string {
        const std::string body = "trojan://password@127.0.0.1:443#Ok\n";
        const std::string extra = mode.load() == 0 ? "routing: " + link + "\r\n" : "routing-enable: 0\r\n";
        return "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) + "\r\n" + extra +
               "\r\n" + body;
    });
    {
        AppModel model;
        model.load();
        model.addFromText(panel.url() + "/sub");
        check(waitFor([&] { return model.refreshing().empty() && model.state().routing.profiles.size() == 1; }),
              "routing header delivers the profile");
        // add и первый профиль: включается, когда собраны базы
        const auto ready = [&] {
            const auto status = model.profileStatus();
            auto it = status.find("Тест-маршруты");
            return it != status.end() && it->second.ready && !it->second.preparing &&
                   model.state().routing.activeProfile == "Тест-маршруты";
        };
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        while (!ready() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(20ms);
        check(ready(), "profile activates once its lists are built");
        const std::wstring dir = paths::routingProfileDir("Тест-маршруты");
        std::string rules;
        {
            std::ifstream in((dir + L"\\geosite-ru.json").c_str(), std::ios::binary);
            std::ostringstream buffer;
            buffer << in.rdbuf();
            rules = buffer.str();
        }
        check(rules.find("yandex.ru") != std::string::npos, "geosite category turned into a sing-box rule set");
        check(GetFileAttributesW((dir + L"\\geoip-ru.json").c_str()) != INVALID_FILE_ATTRIBUTES, "geoip rule set written");
        check(siteHits.load() == 1 && ipHits.load() == 1, "each base downloaded once");
        check(model.state().routing.profiles[0].subscriptionId == model.state().subscriptions[0].id,
              "profile bound to its subscription");

        // тот же профиль с тем же LastUpdated: ничего не качаем заново
        const auto subs = model.state().subscriptions;
        model.refresh(subs[0].id);
        check(waitFor([&] { return model.refreshing().empty(); }), "second refresh finishes");
        std::this_thread::sleep_for(200ms);
        check(siteHits.load() == 1 && ipHits.load() == 1, "unchanged profile does not re-download bases");

        // routing-enable: 0 — провайдер выключил маршруты
        mode.store(1);
        model.refresh(subs[0].id);
        check(waitFor([&] { return model.refreshing().empty() && model.state().routing.activeProfile.empty(); }),
              "routing-enable 0 turns the profile off");
        // профиль подписки уходит вместе с ней
        model.deleteSubscription(subs[0].id);
        check(model.state().routing.profiles.empty(), "subscription profile removed with the subscription");
        check(model.undoDelete() && model.state().routing.profiles.size() == 1, "undo brings the profile back");
        model.stop();
    }
    check(Storage::save(AppState{}), "reset state after routing profile test");
    std::filesystem::remove_all(paths::routingDir(), ignored);
}

// Прошлые версии записали XHTTP-серверы как неподдерживаемые. После обновления они
// должны ожить сами, без обновления подписки.
void testXrayMigration() {
    paths::ensureDataDir();
    AppState old;
    Server server;
    server.id = "old-xhttp";
    server.name = "Рига";
    server.protocol = Protocol::Vless;
    server.host = "example.com";
    server.port = 443;
    server.link = "vless://0f1e2d3c-4b5a-6978-8796-a5b4c3d2e1f0@example.com:443?type=xhttp&security=tls&path=%2Fx#Riga";
    server.unsupported = "XHTTP не поддерживается ядром sing-box";
    old.servers.push_back(server);
    check(Storage::save(old), "old state with grey xhttp saved");
    {
        AppModel model;
        model.load();
        const AppState state = model.state();
        check(state.servers.size() == 1 && state.servers[0].unsupported.empty(), "xhttp server is usable after update");
        check(state.servers.size() == 1 && state.servers[0].xray == "XHTTP", "xhttp server goes through xray");
        model.stop();
    }
    check(Storage::save(AppState{}), "reset state after xray migration test");

    // порты моста: сколько просили, все разные и свободны и для TCP, и для UDP
    const std::vector<int> ports = net::freePorts(36180, 500, 5);
    std::set<int> unique(ports.begin(), ports.end());
    check(ports.size() == 5 && unique.size() == 5, "bridge ports are distinct");
    check(net::freePorts(65530, 3, 10).empty(), "not enough ports gives nothing");
    check(!ports.empty() && !net::listening(ports[0]), "free port is not listening");
}
}

int main() {
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 1;
    testRedirectPolicy();
    testHttpRedirects();
    testHttp();
    testModel();
    testUndo();
    testRefreshError();
    testCorruptState();
    testXrayMigration();
    testProviderRefresh();
    testRoutingProfileRefresh();
    testUpdater();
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
