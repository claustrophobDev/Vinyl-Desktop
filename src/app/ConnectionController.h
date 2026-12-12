#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "app/Env.h"
#include "data/Models.h"
#include "vpn/Stats.h"
#include "vpn/Tunnel.h"

class AppModel;

namespace connection {

struct CoreState {
    VpnState state = VpnState::Stopped;
    std::string error;
    bool guardHeld = false;
    bool guardHealthy = false;
};

// Граница нужна для проверки обрывов и отказов без запуска ядра, WFP и системного прокси.
class Backend {
public:
    virtual ~Backend() = default;
    virtual void observe(std::function<void()> wake) = 0;
    // failover: servers — выбранный сервер и его запасные (страховка), а не группа автовыбора.
    virtual void start(const std::vector<Server>& servers, const Routing& routing, const Settings& settings,
                       bool failover, const Server* relay) = 0;
    virtual void stop() = 0;
    virtual CoreState read() const = 0;
    virtual void startStats() = 0;
    virtual void stopStats() = 0;
    virtual const TrafficStats& stats() const = 0;
};

struct Selection {
    AppState state;
    Server server;
    std::vector<Server> group;
    bool available = false;
    std::optional<Server> relay;
    std::wstring relayError;
    // group — выбранный сервер и запасные за ним, а не участники автовыбора
    bool failover = false;
};

struct Dependencies {
    std::function<Selection()> select;
    std::function<void()> starting;
    std::function<void(const std::string&)> connected;
    std::function<std::vector<env::Check>(Transport, const std::string&)> check;
    std::function<bool()> elevated;
    std::function<bool()> relaunched;
};

struct Snapshot {
    VpnState vpn = VpnState::Stopped;
    std::wstring error;
    bool busy = false;
    bool checking = false;
    bool proxyHint = false;
    bool recovering = false;
    bool guardHeld = false;
    bool guardHealthy = false;
    Server server;
    std::vector<env::Check> checks;
};

struct Callbacks {
    // Только wake вызывается из фоновых потоков. Остальные — из оконного потока.
    std::function<void()> wake;
    std::function<void(const Snapshot&)> changed;
    // false, если Windows не дала таймер: тогда сами скажем, что восстановления не будет
    std::function<bool(unsigned)> retryTimer;
    std::function<void()> cancelTimer;
    std::function<void(const std::string&)> message;
    std::function<void(const std::wstring&)> notify;
    std::function<void()> showServers;
    std::function<bool()> requestElevation;
    // Окно должно отложить закрытие: уничтожать контроллер внутри его вызова нельзя.
    std::function<void()> exitForRelaunch;
};

} // namespace connection

// Методы, кроме wake из backend, вызываются одним оконным потоком. Системные операции
// выполняет один worker; shutdown дожидается его до уничтожения окна и callbacks.
class ConnectionController {
public:
    explicit ConnectionController(AppModel& model);
    ConnectionController(connection::Dependencies dependencies, std::unique_ptr<connection::Backend> backend);
    ~ConnectionController();
    ConnectionController(const ConnectionController&) = delete;
    ConnectionController& operator=(const ConnectionController&) = delete;

    void callbacks(connection::Callbacks callbacks);
    const connection::Snapshot& snapshot() const { return view_; }
    const TrafficStats& stats() const { return backend_->stats(); }
    void toggle();
    void connect();
    void disconnect();
    void processPending();
    void onRetryTimer();
    void onResume();
    void onNetworkChanged();
    void shutdown();

private:
    void run(bool connect, bool checked = false);
    void finishPreflight();
    void applyCore();
    void publish();
    void wake();
    bool launch(std::function<void()> work);
    void scheduleRetry(unsigned delayMs);
    void cancelRetry();
    void preparationFailed(const std::wstring& error, bool proxyHint = false);

    connection::Dependencies dependencies_;
    std::unique_ptr<connection::Backend> backend_;
    connection::Callbacks callbacks_;
    connection::Snapshot view_;
    std::thread worker_;
    std::atomic<bool> closing_{false};
    std::atomic<bool> workerDone_{false};
    std::atomic<bool> coreChanged_{false};
    // Результат рабочего потока читается только после join.
    std::vector<env::Check> pendingChecks_;
    // проверку запустили при живом нашем туннеле: «активен туннель» — про него самого
    bool ownTunnel_ = false;
    Transport checkedTransport_ = Transport::Tunnel;
    std::string checkedInterface_;
    bool wantConnected_ = false;
    bool wasRunning_ = false;
    bool retryPending_ = false;
    bool disconnectPending_ = false;
    unsigned reconnectTry_ = 0;
};
