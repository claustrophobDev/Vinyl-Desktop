// Стейт-машина подключения без ядра, WFP и прав: ядро подменено, окно тоже.
// Проверяем то, что раньше жило в окне и тестам было недоступно: проверку перед запуском,
// перезапуск с правами, переподключение после обрыва и защиту, которая держит до конца.

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "app/ConnectionController.h"

namespace {

int gChecks = 0;
int gFailed = 0;

void group(const char* name) { printf("\n%s\n", name); }

void check(bool ok, const char* what, int line) {
    gChecks++;
    if (!ok) {
        gFailed++;
        printf("  ПРОВАЛ  %s (строка %d)\n", what, line);
    }
}

#define CHECK(cond) check((cond), #cond, __LINE__)

using connection::CoreState;

// Ядро понарошку. start и stop зовутся из рабочего потока контроллера, crash — как
// из наблюдателя за процессом, поэтому состояние под мьютексом.
class FakeBackend : public connection::Backend {
public:
    void observe(std::function<void()> wake) override { wake_ = std::move(wake); }

    void start(const std::vector<Server>& servers, const Routing&, const Settings&, bool failover, const Server* relay) override {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            starts++;
            lastGroup = servers;
            lastFailover = failover;
            lastRelay = relay ? relay->id : std::string();
            core_.state = afterStart;
            core_.error = afterStart == VpnState::Error ? "ядро не поднялось" : "";
            core_.guardHeld = guard;
            core_.guardHealthy = guard;
        }
        wake_();
    }

    void stop() override {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stops++;
            core_ = CoreState{};
        }
        wake_();
    }

    CoreState read() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return core_;
    }

    void startStats() override { statsStarts++; }
    void stopStats() override { statsStops++; }
    const TrafficStats& stats() const override { return stats_; }

    // обрыв: защита, если была, остаётся — так ведёт себя настоящий туннель
    void crash() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            core_.state = VpnState::Error;
            core_.error = "Ядро остановилось само";
        }
        wake_();
    }

    std::atomic<VpnState> afterStart{ VpnState::Running };
    std::atomic<bool> guard{ false };
    std::atomic<int> starts{ 0 };
    std::atomic<int> stops{ 0 };
    std::atomic<int> statsStarts{ 0 };
    std::atomic<int> statsStops{ 0 };
    std::vector<Server> lastGroup;
    bool lastFailover = false;
    std::string lastRelay;

private:
    mutable std::mutex mutex_;
    CoreState core_;
    std::function<void()> wake_;
    TrafficStats stats_;
};

// Всё, что контроллер спрашивает у модели и сообщает окну, записываем сюда.
struct Harness {
    FakeBackend* core = nullptr;
    std::unique_ptr<ConnectionController> controller;

    connection::Selection selection;
    std::vector<env::Check> checks;
    std::atomic<int> checkCalls{ 0 };
    // что поменять в настройках, пока идёт проверка
    std::string interfaceDuringCheck;
    bool elevated = true;
    bool relaunched = false;
    bool elevationGranted = false;
    bool timerOk = true;

    std::atomic<bool> woke{ false };
    std::vector<std::string> messages;
    std::vector<std::wstring> notifies;
    std::vector<unsigned> timers;
    std::vector<std::string> connectedIds;
    int cancels = 0;
    int showServers = 0;
    int elevationRequests = 0;
    int exits = 0;
    int starting = 0;
    int changes = 0;

    explicit Harness(Transport transport = Transport::Proxy) {
        Server server;
        server.id = "srv-1";
        server.name = "Amsterdam";
        selection.server = server;
        selection.available = true;
        selection.state.settings.transport = transport;

        connection::Dependencies deps;
        deps.select = [this] { return selection; };
        deps.starting = [this] { starting++; };
        deps.connected = [this](const std::string& id) { connectedIds.push_back(id); };
        deps.check = [this](Transport, const std::string&) {
            // зовётся из рабочего потока; окно в это время ничего не трогает
            if (checkCalls++ == 0 && !interfaceDuringCheck.empty()) {
                selection.state.settings.outboundInterface = interfaceDuringCheck;
            }
            return checks;
        };
        deps.elevated = [this] { return elevated; };
        deps.relaunched = [this] { return relaunched; };

        auto backend = std::make_unique<FakeBackend>();
        core = backend.get();
        controller = std::make_unique<ConnectionController>(std::move(deps), std::move(backend));

        connection::Callbacks callbacks;
        callbacks.wake = [this] { woke = true; };
        callbacks.changed = [this](const connection::Snapshot&) { changes++; };
        callbacks.retryTimer = [this](unsigned ms) {
            timers.push_back(ms);
            return timerOk;
        };
        callbacks.cancelTimer = [this] { cancels++; };
        callbacks.message = [this](const std::string& text) { messages.push_back(text); };
        callbacks.notify = [this](const std::wstring& text) { notifies.push_back(text); };
        callbacks.showServers = [this] { showServers++; };
        callbacks.requestElevation = [this] {
            elevationRequests++;
            return elevationGranted;
        };
        callbacks.exitForRelaunch = [this] { exits++; };
        controller->callbacks(std::move(callbacks));
    }

    // Крутим очередь окна, пока фоновая работа не закончится и будить перестанут.
    void settle() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            if (woke.exchange(false)) {
                controller->processPending();
                continue;
            }
            if (!controller->snapshot().busy) {
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
                if (!woke.load()) return;
                continue;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        printf("  ПРОВАЛ  контроллер не успокоился за 5 секунд\n");
        gFailed++;
    }

    const connection::Snapshot& view() const { return controller->snapshot(); }

    bool said(const std::string& part) const {
        for (const auto& text : messages) {
            if (text.find(part) != std::string::npos) return true;
        }
        return false;
    }

    void connectAndSettle() {
        controller->connect();
        settle();
    }
};

env::Check failing(env::Action action = env::Action::None) {
    return { "no-core", env::Severity::Error, action, L"Нет ядра", L"Рядом с программой нет sing-box.exe" };
}

env::Check warning() {
    return { "rival", env::Severity::Warning, env::Action::None, L"Рядом другой VPN", L"" };
}

void testHappyPath() {
    group("обычное подключение");
    Harness h;
    h.connectAndSettle();
    CHECK(h.checkCalls == 1);
    CHECK(h.core->starts == 1);
    CHECK(h.view().vpn == VpnState::Running);
    CHECK(!h.view().busy);
    CHECK(!h.view().checking);
    CHECK(h.core->statsStarts == 1);
    CHECK(h.starting == 1);
    CHECK(h.connectedIds.size() == 1 && h.connectedIds[0] == "srv-1");
    CHECK(h.view().server.id == "srv-1");
    // одиночный сервер уходит в ядро сам, если группы нет
    CHECK(h.core->lastGroup.size() == 1);
    CHECK(!h.core->lastFailover);
    CHECK(h.messages.empty());
    CHECK(h.changes > 0);
}

void testFailoverSelection() {
    group("страховка: выбранный сервер и запасные уходят в ядро вместе");
    Harness h;
    Server spare;
    spare.id = "srv-2";
    spare.name = "Amsterdam Hy2s";
    h.selection.group = { h.selection.server, spare };
    h.selection.failover = true;
    h.connectAndSettle();
    CHECK(h.view().vpn == VpnState::Running);
    CHECK(h.core->lastFailover);
    CHECK(h.core->lastGroup.size() == 2);
    CHECK(h.core->lastGroup.size() == 2 && h.core->lastGroup[0].id == "srv-1");
    // запомнили выбранный, а не запасной
    CHECK(h.connectedIds.size() == 1 && h.connectedIds[0] == "srv-1");
}

void testRelaySelection() {
    group("промежуточный профиль не заменяет конечный");
    Harness h;
    h.selection.relay.emplace();
    h.selection.relay->id = "relay-from-another-subscription";
    h.connectAndSettle();
    CHECK(h.view().vpn == VpnState::Running);
    CHECK(h.core->lastRelay == "relay-from-another-subscription");
    CHECK(h.core->lastGroup.size() == 1 && h.core->lastGroup.front().id == "srv-1");

    h.selection.relay.reset();
    h.selection.relayError = L"Промежуточный сервер недоступен";
    h.connectAndSettle();
    CHECK(h.view().vpn == VpnState::Running);
    CHECK(h.core->starts == 1);
}

void testNoServer() {
    group("серверов нет");
    Harness h;
    h.selection.available = false;
    h.connectAndSettle();
    CHECK(h.said("Сначала добавьте сервер"));
    CHECK(h.showServers == 1);
    CHECK(h.checkCalls == 0);
    CHECK(h.core->starts == 0);
    CHECK(!h.view().busy);

    // подписку удалили, пока туннель работает: работающее не ломаем
    Harness running;
    running.connectAndSettle();
    running.selection.available = false;
    running.connectAndSettle();
    CHECK(running.view().vpn == VpnState::Running);
    CHECK(running.core->stops == 0);
}

void testPreflight() {
    group("проверка перед запуском");
    Harness blocked;
    blocked.checks = { failing(env::Action::UseProxy) };
    blocked.connectAndSettle();
    CHECK(blocked.core->starts == 0);
    CHECK(blocked.view().vpn == VpnState::Error);
    CHECK(blocked.view().error == L"Нет ядра");
    CHECK(blocked.view().proxyHint);
    CHECK(blocked.view().checks.size() == 1);

    // предупреждение — не повод не подключаться
    Harness warned;
    warned.checks = { warning() };
    warned.connectAndSettle();
    CHECK(warned.core->starts == 1);
    CHECK(warned.view().vpn == VpnState::Running);
    CHECK(warned.view().checks.size() == 1);

    // отказ проверки не рвёт уже работающее подключение
    Harness running;
    running.connectAndSettle();
    running.checks = { failing() };
    running.connectAndSettle();
    CHECK(running.view().vpn == VpnState::Running);
    CHECK(running.core->starts == 1);
    CHECK(running.said("Переподключение отменено"));

    // настройки сменили посреди проверки: чужой результат не применяем, проверяем заново
    Harness changed;
    changed.interfaceDuringCheck = "Ethernet 2";
    changed.connectAndSettle();
    CHECK(changed.checkCalls == 2);
    CHECK(changed.core->starts == 1);
    CHECK(changed.view().vpn == VpnState::Running);
}

void testElevation() {
    group("права администратора");
    Harness relaunch(Transport::Tunnel);
    relaunch.elevated = false;
    relaunch.elevationGranted = true;
    relaunch.connectAndSettle();
    CHECK(relaunch.elevationRequests == 1);
    CHECK(relaunch.exits == 1);
    CHECK(relaunch.core->starts == 0);

    Harness denied(Transport::Tunnel);
    denied.elevated = false;
    denied.connectAndSettle();
    CHECK(denied.elevationRequests == 1);
    CHECK(denied.exits == 0);
    CHECK(denied.view().vpn == VpnState::Error);
    CHECK(denied.view().proxyHint);
    CHECK(denied.view().error == L"Без прав администратора туннель не поднять");

    // уже перезапускались: второй раз UAC не дёргаем, сразу предлагаем прокси
    Harness again(Transport::Tunnel);
    again.elevated = false;
    again.relaunched = true;
    again.connectAndSettle();
    CHECK(again.elevationRequests == 0);
    CHECK(again.view().proxyHint);

    // режиму прокси права не нужны вовсе
    Harness proxy(Transport::Proxy);
    proxy.elevated = false;
    proxy.connectAndSettle();
    CHECK(proxy.elevationRequests == 0);
    CHECK(proxy.view().vpn == VpnState::Running);

    // подсказка про прокси уходит, как только человек сам нажал подключиться
    denied.selection.state.settings.transport = Transport::Proxy;
    denied.connectAndSettle();
    CHECK(!denied.view().proxyHint);
    CHECK(denied.view().vpn == VpnState::Running);
}

void testReconnect() {
    group("обрыв и переподключение");
    Harness h;
    h.connectAndSettle();
    h.core->crash();
    h.settle();
    CHECK(h.timers.size() == 1 && h.timers[0] == 2000);
    CHECK(h.said("Соединение потеряно, переподключаемся"));
    CHECK(h.notifies.size() == 1);
    CHECK(h.view().recovering);

    h.controller->onRetryTimer();
    h.settle();
    CHECK(h.core->starts == 2);
    CHECK(h.view().vpn == VpnState::Running);
    CHECK(h.notifies.size() == 2 && h.notifies[1] == L"Связь восстановлена");

    // после восстановления счётчик попыток с нуля: следующий обрыв снова ждёт 2 секунды
    h.core->crash();
    h.settle();
    CHECK(h.timers.size() == 2 && h.timers[1] == 2000);
}

void testLongOutage() {
    Harness h;
    h.connectAndSettle();
    h.core->afterStart = VpnState::Error;
    h.core->crash();
    h.settle();
    for (int i = 0; i < 4; ++i) {
        h.controller->onRetryTimer();
        h.settle();
    }
    const std::vector<unsigned> delays{2000, 5000, 15000, 60000, 60000};
    CHECK(h.timers == delays);
    CHECK(h.notifies.size() == 1);
    h.checks = {{"interface_unavailable", env::Severity::Error, env::Action::None, L"Нет Wi-Fi", L""}};
    h.controller->onRetryTimer();
    h.settle();
    CHECK(h.view().recovering);
    CHECK(h.timers.back() == 60000);
    h.checks.clear();
    h.core->afterStart = VpnState::Running;
    h.controller->onNetworkChanged();
    h.settle();
    CHECK(h.view().vpn == VpnState::Running);
    CHECK(h.connectedIds.size() == 2 && h.connectedIds.front() == h.connectedIds.back());
    h.controller->onRetryTimer();
    h.settle();
    CHECK(h.core->starts == 6);

    h.core->crash();
    h.settle();
    h.controller->toggle();
    h.settle();
    h.controller->onNetworkChanged();
    h.controller->onRetryTimer();
    h.settle();
    CHECK(h.view().vpn == VpnState::Stopped);
    CHECK(h.core->starts == 6);
}

void testNoRetryBeforeRunning() {
    group("ни разу не поднялось — не обрыв");
    Harness h;
    h.core->afterStart = VpnState::Error;
    h.connectAndSettle();
    CHECK(h.view().vpn == VpnState::Error);
    CHECK(h.timers.empty());
    CHECK(h.core->starts == 1);
}

void testGuard() {
    group("защита держит, пока человек не отключит");
    Harness h(Transport::Proxy);
    h.core->guard = true;
    h.connectAndSettle();
    CHECK(h.view().guardHeld);
    h.core->afterStart = VpnState::Error;
    h.core->crash();
    h.settle();
    CHECK(h.view().recovering);
    CHECK(h.view().vpn == VpnState::Starting);
    CHECK(h.said("Фильтры защиты остаются включены"));
    // с защитой не сдаёмся: трафик и так заблокирован, пробуем дальше
    for (int i = 0; i < 6; ++i) {
        h.controller->onRetryTimer();
        h.settle();
    }
    CHECK(h.timers.size() == 7);
    CHECK(h.timers.size() == 7 && h.timers[6] == 15000);
    CHECK(h.view().recovering);

    // кнопка при удержанной защите — это отключение, а не ещё одна попытка
    const int starts = h.core->starts;
    h.controller->toggle();
    h.settle();
    CHECK(h.core->stops == 1);
    CHECK(h.core->starts == starts);
    CHECK(!h.view().recovering);
    CHECK(!h.view().guardHeld);
    h.controller->onRetryTimer();
    h.settle();
    CHECK(h.core->starts == starts);
}

void testDisconnect() {
    group("отключение");
    Harness h;
    h.connectAndSettle();
    h.controller->toggle();
    h.settle();
    CHECK(h.core->stops == 1);
    CHECK(h.view().vpn == VpnState::Stopped);
    // запоздалая ошибка после отключения — не повод поднимать туннель
    h.core->crash();
    h.settle();
    CHECK(h.timers.empty());
}

void testTimers() {
    group("таймеры");
    Harness resume;
    resume.connectAndSettle();
    resume.controller->onResume();
    CHECK(resume.timers.empty());
    CHECK(resume.core->starts == 1);

    // после сна, если человек не просил подключения, ничего не делаем
    Harness idle;
    idle.controller->onResume();
    CHECK(idle.timers.empty());

    // Запоздалое сообщение таймера во время ручного подключения.
    Harness busy;
    busy.connectAndSettle();
    busy.controller->connect();
    busy.controller->onRetryTimer();
    CHECK(busy.timers.empty());
    busy.settle();
    CHECK(busy.core->starts == 2);

    Harness cancelled;
    cancelled.connectAndSettle();
    cancelled.core->crash();
    cancelled.settle();
    cancelled.controller->onNetworkChanged();
    cancelled.controller->disconnect();
    cancelled.settle();
    cancelled.controller->onNetworkChanged();
    cancelled.controller->onRetryTimer();
    cancelled.settle();
    CHECK(cancelled.core->starts == 1);
    CHECK(cancelled.view().vpn == VpnState::Stopped);

    // Windows не дала таймер — говорим человеку, а не молчим
    Harness broken;
    broken.timerOk = false;
    broken.connectAndSettle();
    broken.core->crash();
    broken.settle();
    CHECK(broken.said("Не удалось запланировать восстановление"));
}

void testShutdown() {
    group("выход");
    Harness h;
    h.connectAndSettle();
    h.controller->shutdown();
    CHECK(h.core->stops == 1);
    h.controller->shutdown();
    CHECK(h.core->stops == 1);
    // после выхода очередь окна уже никого не будит
    h.core->crash();
    h.controller->processPending();
    CHECK(h.timers.empty());

    // выход посреди проверки дожидается рабочего потока, а не бросает его
    Harness mid;
    mid.controller->connect();
    mid.controller->shutdown();
    CHECK(!mid.view().busy);
    CHECK(mid.core->starts == 0);
}

} // namespace

int main() {
    testHappyPath();
    testFailoverSelection();
    testRelaySelection();
    testNoServer();
    testPreflight();
    testElevation();
    testReconnect();
    testLongOutage();
    testNoRetryBeforeRunning();
    testGuard();
    testDisconnect();
    testTimers();
    testShutdown();

    printf("\n----------------------------------------\n");
    if (gFailed == 0) {
        printf("всё хорошо: %d проверок\n", gChecks);
        return 0;
    }
    printf("провалено %d из %d проверок\n", gFailed, gChecks);
    return 1;
}
