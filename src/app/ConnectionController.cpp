#include "app/ConnectionController.h"

#include <system_error>
#include <utility>

#include "app/AppModel.h"
#include "app/Elevation.h"
#include "app/Log.h"
#include "core/Text.h"

using connection::CoreState;
using connection::Selection;

namespace {

constexpr size_t kAutoGroupSize = 16;

class TunnelBackend : public connection::Backend {
public:
    void observe(std::function<void()> wake) override {
        tunnel_.onState([wake](VpnState, const std::string&) { wake(); });
    }
    void start(const std::vector<Server>& servers, const Routing& routing, const Settings& settings) override {
        tunnel_.start(servers, routing, settings);
    }
    void stop() override { tunnel_.stop(); }
    CoreState read() const override {
        return { tunnel_.state(), tunnel_.message(), tunnel_.hasTrafficGuard(), tunnel_.trafficGuardVerified() };
    }
    void startStats() override { stats_.start(tunnel_.apiPort()); }
    void stopStats() override { stats_.stop(); }
    const TrafficStats& stats() const override { return stats_; }

private:
    Tunnel tunnel_;
    TrafficStats stats_;
};

connection::Dependencies fromModel(AppModel& model) {
    connection::Dependencies out;
    out.select = [&model] {
        Selection selection;
        selection.state = model.state();
        selection.available = model.pickServer(selection.server);
        if (selection.available) selection.group = model.pickGroup(kAutoGroupSize);
        return selection;
    };
    out.starting = [&model] { model.setNeedReconnect(false); };
    out.connected = [&model](const std::string& id) { model.rememberConnected(id); };
    out.check = [](Transport mode, const std::string& selected) {
        return env::checkConnection(mode == Transport::Tunnel, text::wide(selected));
    };
    out.elevated = [] { return elevation::isElevated(); };
    out.relaunched = [] { return elevation::relaunched(); };
    return out;
}

} // namespace

ConnectionController::ConnectionController(AppModel& model)
    : ConnectionController(fromModel(model), std::make_unique<TunnelBackend>()) {}

ConnectionController::ConnectionController(connection::Dependencies dependencies,
                                           std::unique_ptr<connection::Backend> backend)
    : dependencies_(std::move(dependencies)), backend_(std::move(backend)) {
    backend_->observe([this] {
        coreChanged_ = true;
        wake();
    });
}

ConnectionController::~ConnectionController() {
    // Фоновые потоки могут вызвать wake до завершения shutdown.
    shutdown();
}

void ConnectionController::callbacks(connection::Callbacks callbacks) {
    callbacks_ = std::move(callbacks);
}

void ConnectionController::wake() {
    if (callbacks_.wake) callbacks_.wake();
}

void ConnectionController::publish() {
    if (callbacks_.changed) callbacks_.changed(view_);
}

bool ConnectionController::launch(std::function<void()> work) {
    if (worker_.joinable()) worker_.join();
    workerDone_ = false;
    try {
        worker_ = std::thread([this, work = std::move(work)] {
            work();
            workerDone_ = true;
            wake();
        });
    } catch (const std::system_error&) {
        return false;
    }
    return true;
}

void ConnectionController::toggle() {
    if (view_.busy) return;
    const bool guard = backend_->read().guardHeld;
    run(!view_.recovering && !guard && view_.vpn != VpnState::Running && view_.vpn != VpnState::Starting);
}

void ConnectionController::connect() {
    if (view_.busy || closing_) return;
    view_.proxyHint = false;
    run(true);
}

void ConnectionController::disconnect() { run(false); }

void ConnectionController::preparationFailed(const std::wstring& error, bool proxyHint) {
    view_.vpn = VpnState::Error;
    view_.error = error;
    view_.proxyHint = proxyHint;
    if (!view_.recovering) wantConnected_ = false;
    publish();
}

void ConnectionController::run(bool connect, bool checked) {
    if (view_.busy || closing_) return;
    Selection selection;
    if (connect) selection = dependencies_.select();
    if (connect && !selection.available) {
        // Подписку могли удалить во время проверки.
        cancelRetry();
        view_.vpn = view_.recovering ? VpnState::Starting : backend_->read().state;
        if (view_.vpn != VpnState::Running && !view_.recovering) {
            wantConnected_ = false;
            wasRunning_ = false;
        }
        publish();
        if (callbacks_.message) callbacks_.message("Сначала добавьте сервер");
        if (callbacks_.showServers) callbacks_.showServers();
        return;
    }

    if (connect && !checked) {
        // Проверяем процессы и адаптеры в фоне до запроса прав администратора.
        view_.checking = true;
        view_.busy = true;
        checkedTransport_ = selection.state.settings.transport;
        checkedInterface_ = selection.state.settings.outboundInterface;
        if (view_.vpn != VpnState::Running) view_.vpn = VpnState::Starting;
        pendingChecks_.clear();
        publish();
        const Transport mode = checkedTransport_;
        const std::string selected = checkedInterface_;
        if (!launch([this, mode, selected] { pendingChecks_ = dependencies_.check(mode, selected); })) {
            view_.checking = false;
            view_.busy = false;
            preparationFailed(L"Не удалось запустить проверку подключения");
        }
        return;
    }

    if (connect && selection.state.settings.transport == Transport::Tunnel && !dependencies_.elevated()) {
        if (!dependencies_.relaunched()) {
            if (callbacks_.message) callbacks_.message("Нужны права администратора, перезапускаю");
            if (callbacks_.requestElevation && callbacks_.requestElevation()) {
                if (callbacks_.exitForRelaunch) callbacks_.exitForRelaunch();
                return;
            }
        }
        // Отказ UAC не отменяет ещё работающий системный прокси.
        const bool keepRunning = backend_->read().state == VpnState::Running && !view_.recovering;
        view_.vpn = keepRunning ? VpnState::Running : VpnState::Error;
        view_.error = L"Без прав администратора туннель не поднять";
        view_.proxyHint = true;
        if (!keepRunning && !view_.recovering) wantConnected_ = false;
        publish();
        if (keepRunning && callbacks_.message) callbacks_.message("Переход в туннель отменён. Режим прокси продолжает работать");
        return;
    }

    view_.proxyHint = false;
    if (connect) {
        view_.server = selection.server;
        if (dependencies_.starting) dependencies_.starting();
    } else {
        wantConnected_ = false;
        wasRunning_ = false;
        reconnectTry_ = 0;
    }

    cancelRetry();
    if (connect) wantConnected_ = true;
    view_.recovering = false;
    view_.busy = true;
    view_.vpn = connect ? VpnState::Starting : VpnState::Stopping;
    view_.error.clear();
    publish();

    if (connect && selection.group.empty()) selection.group.push_back(selection.server);
    if (!launch([this, connect, group = std::move(selection.group),
                 routing = std::move(selection.state.routing), settings = std::move(selection.state.settings)] {
            backend_->stopStats();
            if (connect) backend_->start(group, routing, settings);
            else backend_->stop();
        })) {
        view_.busy = false;
        preparationFailed(L"Не удалось запустить подключение");
    }
}

void ConnectionController::processPending() {
    if (closing_) return;
    if (workerDone_.exchange(false)) {
        if (worker_.joinable()) worker_.join();
        view_.busy = false;
        if (view_.checking) finishPreflight();
        else applyCore();
    }
    if (coreChanged_.exchange(false)) applyCore();
}

void ConnectionController::finishPreflight() {
    if (!view_.checking || closing_) return;
    view_.checking = false;
    // Если изменился режим или интерфейс, проверяем новое подключение.
    const Settings settings = dependencies_.select().state.settings;
    if (settings.transport != checkedTransport_ || settings.outboundInterface != checkedInterface_) {
        run(true);
        return;
    }
    view_.checks = std::move(pendingChecks_);
    pendingChecks_.clear();
    const env::Check* failure = nullptr;
    for (const auto& check : view_.checks) {
        applog::line("проверка подключения [" + check.code + "]: " + text::narrow(check.title));
        if (!failure && check.severity == env::Severity::Error) failure = &check;
    }
    if (!failure) {
        run(true, true);
        return;
    }
    cancelRetry();
    // Отказ проверки не останавливает уже работающий туннель.
    const bool keepRunning = backend_->read().state == VpnState::Running && !view_.recovering;
    if (keepRunning) {
        view_.vpn = VpnState::Running;
    } else {
        view_.vpn = VpnState::Error;
        if (!view_.recovering) wantConnected_ = false;
    }
    view_.error = failure->title;
    view_.proxyHint = failure->action == env::Action::UseProxy;
    publish();
    if (keepRunning && callbacks_.message) callbacks_.message("Переподключение отменено. Причина — в диагностике");
}

void ConnectionController::applyCore() {
    if (view_.checking || closing_) return;
    const VpnState before = view_.vpn;
    const CoreState core = backend_->read();
    view_.guardHeld = core.guardHeld;
    view_.guardHealthy = core.guardHealthy;
    if (view_.busy && (core.state == VpnState::Stopped || core.state == VpnState::Stopping)) return;

    if (view_.recovering) {
        // Фильтры остаются активными между попытками подключения.
        view_.vpn = VpnState::Starting;
        view_.error = text::wide(core.error);
        publish();
        return;
    }

    view_.vpn = core.state;
    view_.error = text::wide(core.error);

    if (view_.vpn == VpnState::Running && before != VpnState::Running) {
        if (reconnectTry_ > 0 && callbacks_.notify) callbacks_.notify(L"Связь восстановлена");
        backend_->startStats();
        reconnectTry_ = 0;
        wasRunning_ = true;
        if (dependencies_.connected) dependencies_.connected(view_.server.id);
    }
    if (view_.vpn != VpnState::Running && !view_.busy) backend_->stopStats();

    // Переподключаемся только после обрыва уже работавшей сессии.
    if (view_.vpn == VpnState::Error && wantConnected_ && wasRunning_ && !view_.busy && !retryPending_) {
        retryAfterDrop(core);
    }
    publish();
}

void ConnectionController::retryAfterDrop(const CoreState& core) {
    constexpr unsigned delays[] = {2000, 5000, 15000};
    constexpr unsigned attempts = sizeof(delays) / sizeof(delays[0]);
    if (reconnectTry_ >= attempts && !core.guardHeld) {
        applog::line("исчерпаны попытки переподключения");
        wantConnected_ = false;
        wasRunning_ = false;
        reconnectTry_ = 0;
        return;
    }

    // Пока фильтры активны, продолжаем попытки с последним интервалом.
    const unsigned delay = delays[reconnectTry_ < attempts ? reconnectTry_ : attempts - 1];
    ++reconnectTry_;
    applog::line("туннель оборвался, попытка " + std::to_string(reconnectTry_) +
                 " через " + std::to_string(delay / 1000) + " с");

    std::string message = "Соединение потеряно, переподключаемся";
    if (core.guardHeld) {
        message = core.guardHealthy
            ? "Связь потеряна. Фильтры защиты остаются включены, переподключаемся"
            : "Связь потеряна. Защита не подтверждена; подробности в диагностике";
    }
    if (callbacks_.message) callbacks_.message(message);
    if (reconnectTry_ == 1 && callbacks_.notify) callbacks_.notify(text::wide(message));
    scheduleRetry(delay);
    if (core.guardHeld) {
        view_.recovering = true;
        view_.vpn = VpnState::Starting;
    }
}

void ConnectionController::scheduleRetry(unsigned delayMs) {
    if (closing_) return;
    retryPending_ = callbacks_.retryTimer && callbacks_.retryTimer(delayMs);
    if (!retryPending_ && callbacks_.message) {
        callbacks_.message("Не удалось запланировать восстановление. Нажмите «Переподключить»");
    }
}

void ConnectionController::cancelRetry() {
    if (callbacks_.cancelTimer) callbacks_.cancelTimer();
    retryPending_ = false;
}

void ConnectionController::onRetryTimer() {
    cancelRetry();
    if (!wantConnected_ || closing_) return;
    if (view_.busy) scheduleRetry(1000);
    else run(true);
}

void ConnectionController::onResume() {
    // После сна переподключаемся с учётом актуальных маршрутов и интерфейсов.
    if (!wantConnected_ || closing_) return;
    applog::line("вернулись из сна, переподключаемся");
    reconnectTry_ = 0;
    scheduleRetry(3000);
}

void ConnectionController::shutdown() {
    if (closing_.exchange(true)) return;
    wantConnected_ = false;
    view_.checking = false;
    cancelRetry();
    if (worker_.joinable()) worker_.join();
    view_.busy = false;
    backend_->stopStats();
    backend_->stop();
}
