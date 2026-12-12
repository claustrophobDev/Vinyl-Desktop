#include "app/ConnectionController.h"

#include <algorithm>
#include <system_error>

#include "app/AppModel.h"
#include "app/Elevation.h"
#include "app/Log.h"
#include "core/Text.h"

using connection::CoreState;
using connection::Selection;

namespace {

// на автовыборе отдаём ядру не всё подряд: сотня участников — это сотня замеров в минуту
const size_t kAutoGroupSize = 16;

class TunnelBackend : public connection::Backend {
public:
    void observe(std::function<void()> wake) override {
        tunnel_.onState([wake](VpnState, const std::string&) { wake(); });
    }
    void start(const std::vector<Server>& servers, const Routing& routing, const Settings& settings,
               bool failover, const Server* relay) override {
        tunnel_.start(servers, routing, settings, failover, relay);
    }
    void stop() override { tunnel_.stop(); }
    CoreState read() const override {
        return { tunnel_.state(), tunnel_.message(), tunnel_.hasTrafficGuard(), tunnel_.trafficGuardVerified() };
    }
    void startStats() override { stats_.start(tunnel_.apiPort(), tunnel_.apiSecret(), tunnel_.failoverTags()); }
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
        if (selection.available && selection.state.selectedId != kAutoServerId) {
            const auto route = selection.state.settings.relays.find(selection.server.id);
            if (route != selection.state.settings.relays.end()) {
                Server relay;
                if (model.findServer(route->second, relay) && relay.unsupported.empty() && relay.id != selection.server.id) {
                    selection.relay = std::move(relay);
                } else {
                    selection.relayError = L"Промежуточный сервер недоступен. Выберите его заново в настройках.";
                }
            }
        }
        // Выбран конкретный сервер, а в группе их несколько — это он и его запасные.
        selection.failover = selection.state.selectedId != kAutoServerId && selection.group.size() > 1;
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
    // Колбэки не обнуляем до остановки: наблюдатель ядра зовёт wake из своего потока,
    // и запись в callbacks_ здесь была бы гонкой. shutdown дожидается обоих потоков.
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
    // Занятость не пускает сюда второй раз, но join дешевле падения на живом потоке.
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
    // Человек сам выбрал подключиться: подсказка про режим прокси своё отработала.
    // Если причина останется, проверка перед запуском покажет её снова.
    view_.proxyHint = false;
    run(true);
}

void ConnectionController::disconnect() {
    if (view_.busy) {
        disconnectPending_ = true;
        wantConnected_ = false;
        cancelRetry();
        return;
    }
    run(false);
}

void ConnectionController::preparationFailed(const std::wstring& error, bool proxyHint) {
    view_.vpn = VpnState::Error;
    view_.error = error;
    view_.proxyHint = proxyHint;
    view_.recovering = backend_->read().guardHeld;
    if (!view_.recovering) wantConnected_ = false;
    publish();
}

void ConnectionController::run(bool connect, bool checked) {
    if (view_.busy || closing_) return;
    Selection selection;
    if (connect) selection = dependencies_.select();
    if (connect && !selection.available) {
        // Подписку могли удалить во время проверки: «Подключение» не должно зависнуть.
        cancelRetry();
        view_.recovering = backend_->read().guardHeld;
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

    if (connect && !selection.relayError.empty()) {
        if (backend_->read().state == VpnState::Running && !view_.recovering) {
            view_.vpn = VpnState::Running;
            view_.error = selection.relayError;
            publish();
        } else {
            preparationFailed(selection.relayError);
        }
        return;
    }

    if (connect && !checked) {
        // Сначала объясняем заведомую причину отказа, потом просим права и меняем сеть.
        // Перечисление процессов и адаптеров не должно задерживать отрисовку окна.
        view_.checking = true;
        view_.busy = true;
        checkedTransport_ = selection.state.settings.transport;
        checkedInterface_ = selection.state.settings.outboundInterface;
        // Смена сервера и восстановление идут при живом нашем туннеле: адаптер, который
        // увидит проверка, — наш же, а не чужой VPN.
        const VpnState current = backend_->read().state;
        ownTunnel_ = current == VpnState::Running || current == VpnState::Starting ||
                     current == VpnState::Stopping || backend_->read().guardHeld;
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

    // Туннель без прав администратора не поднять: свой сетевой адаптер создать не дадут.
    if (connect && selection.state.settings.transport == Transport::Tunnel && !dependencies_.elevated()) {
        // Права уже просили и не получили: второй раз спрашивать бессмысленно.
        if (!dependencies_.relaunched()) {
            if (callbacks_.message) callbacks_.message("Нужны права администратора, перезапускаю");
            if (callbacks_.requestElevation && callbacks_.requestElevation()) {
                // новый экземпляр уже ждёт, пока мы освободим место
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
        // отключил человек — обрыв больше не повод что-то поднимать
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

    // На автовыборе отдаём ядру целую группу: дальше оно само меряет задержку и держит
    // лучший сервер, а если тот отвалится — переключится без нашего участия.
    std::vector<Server> group = std::move(selection.group);
    if (connect && group.empty()) group.push_back(selection.server);
    const Routing routing = selection.state.routing;
    const Settings settings = selection.state.settings;
    const bool failover = selection.failover;
    if (!launch([this, connect, group, routing, settings, failover, relay = std::move(selection.relay)] {
            backend_->stopStats();
            if (connect) backend_->start(group, routing, settings, failover, relay ? &*relay : nullptr);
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
        if (disconnectPending_) {
            disconnectPending_ = false;
            view_.checking = false;
            run(false);
            return;
        }
        if (view_.checking) finishPreflight();
        else applyCore();
    }
    if (coreChanged_.exchange(false)) applyCore();
}

void ConnectionController::finishPreflight() {
    if (!view_.checking || closing_) return;
    view_.checking = false;
    // Настройки могли поменяться, пока шла проверка: чужой результат применять нельзя.
    const Settings settings = dependencies_.select().state.settings;
    if (settings.transport != checkedTransport_ || settings.outboundInterface != checkedInterface_) {
        run(true);
        return;
    }
    view_.checks = std::move(pendingChecks_);
    pendingChecks_.clear();
    if (ownTunnel_) {
        view_.checks.erase(std::remove_if(view_.checks.begin(), view_.checks.end(),
                                          [](const env::Check& check) { return check.code == "tunnel_active"; }),
                           view_.checks.end());
    }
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
    }
    if (!keepRunning && wantConnected_ && wasRunning_ && failure->code == "interface_unavailable") {
        view_.recovering = true;
        view_.vpn = VpnState::Starting;
        scheduleRetry(60000);
    } else if (!keepRunning && !backend_->read().guardHeld) {
        view_.recovering = false;
        wantConnected_ = false;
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
        view_.vpn = VpnState::Starting;
        view_.error = text::wide(core.error);
        publish();
        return;
    }

    view_.vpn = core.state;
    view_.error = text::wide(core.error);

    if (view_.vpn == VpnState::Running && before != VpnState::Running) {
        // Про восстановление говорим только если до этого рвалось: иначе это обычное
        // подключение, и сообщать не о чем.
        if (reconnectTry_ > 0 && callbacks_.notify) callbacks_.notify(L"Связь восстановлена");
        backend_->startStats();
        reconnectTry_ = 0;
        wasRunning_ = true;
        if (dependencies_.connected) dependencies_.connected(view_.server.id);
    }
    if (view_.vpn != VpnState::Running && !view_.busy) backend_->stopStats();

    if (core.state == VpnState::Error && wantConnected_ && wasRunning_ && !view_.busy && !retryPending_) {
        const unsigned delays[] = { 2000, 5000, 15000, 60000 };
        const unsigned last = core.guardHeld ? 2 : 3;
        const unsigned delay = delays[std::min(reconnectTry_, last)];
        if (reconnectTry_ == 0) {
            const std::string message = core.guardHeld && core.guardHealthy
                ? "Связь потеряна. Фильтры защиты остаются включены, переподключаемся"
                : core.guardHeld ? "Связь потеряна. Защита не подтверждена; подробности в диагностике"
                : "Соединение потеряно, переподключаемся";
            if (callbacks_.message) callbacks_.message(message);
            if (callbacks_.notify) callbacks_.notify(text::wide(message));
        }
        if (reconnectTry_ < last + 1) ++reconnectTry_;
        view_.recovering = true;
        view_.vpn = VpnState::Starting;
        scheduleRetry(delay);
    }
    publish();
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
    if (!retryPending_) return;
    cancelRetry();
    if (!wantConnected_ || closing_) return;
    // ядро сейчас занято — подождём и попробуем снова
    if (view_.busy) scheduleRetry(1000);
    else run(true);
}

void ConnectionController::onResume() {
    onNetworkChanged();
}

void ConnectionController::onNetworkChanged() {
    if (!wantConnected_ || closing_ || view_.busy) return;
    if (view_.vpn == VpnState::Running) stats().probeNow();
    else if (view_.recovering && retryPending_) onRetryTimer();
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
