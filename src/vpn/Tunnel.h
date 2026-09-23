#pragma once

#include <windows.h>

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/SingBoxConfig.h"
#include "data/Models.h"
#include "vpn/SystemProxy.h"
#include "vpn/TrafficGuard.h"

enum class VpnState { Stopped, Starting, Running, Stopping, Error };

// запускает рядом лежащий sing-box.exe и следит чтобы он не убежал
// само ядро в отдельном процессе: если оно упадет, окно останется живым
class Tunnel {
public:
    Tunnel() = default;
    ~Tunnel();

    Tunnel(const Tunnel&) = delete;
    Tunnel& operator=(const Tunnel&) = delete;

    // зовется из чужого потока, в ui надо перекидывать сообщением
    void onState(std::function<void(VpnState, const std::string&)> callback);

    // Первый сервер — основной. Если их несколько, ядро само меряет задержку и держит
    // лучший, переключаясь без разрыва живых соединений.
    bool start(const std::vector<Server>& servers, const Routing& routing, const Settings& settings);
    bool start(const Server& server, const Routing& routing, const Settings& settings) {
        return start(std::vector<Server>{ server }, routing, settings);
    }
    // поднимает туннель, который никуда не пускает: защита на время переподключения
    bool startBlocking(const Settings& settings);
    // Запуск по готовому конфигу, отдельно чтобы можно было проверить без tun.
    // waitForApi: дождаться ответа локального api ядра, прежде чем сказать "подключено".
    // Для конфигов без api (глухой туннель, тесты) его надо выключать, иначе ждем впустую.
    // apiPort нужен только вместе с waitForApi: по нему и стучимся
    bool startWithConfig(const std::string& config, bool waitForApi = false, int apiPort = 0);
    // Внутренний перезапуск сохраняет WFP; явное отключение снимает свои фильтры.
    bool stop(bool releaseGuard = true);
    // Кеш владения для UI, без синхронных запросов к BFE на каждом кадре.
    bool hasTrafficGuard() const { return guardHeld_.load(); }
    bool trafficGuardVerified() const { return guardHealthy_.load(); }

    VpnState state() const { return state_.load(); }

    // порт локального api выбирается при запуске, статистика читает его отсюда
    int apiPort() const { return apiPort_.load(); }
    std::string message() const;
    // закрылось ли ядро само в прошлый раз, или пришлось прибивать
    bool stoppedGracefully() const { return gracefulStop_.load(); }

private:
    bool startConfig(const std::string& config, bool waitForApi, int apiPort, int proxyPort,
                     const std::wstring& guardedTun = {});
    void restoreOwnedProxy();
    void setState(VpnState state, const std::string& message);
    void watch();
    // ждет, пока ядро действительно поднимется: живой процесс это еще не туннель
    bool waitUntilReady();
    void closeProcess();
    // просит ядро закрыться самостоятельно, false если не получилось даже попросить
    bool askToStop();
    void releaseConsole();

    std::atomic<VpnState> state_{ VpnState::Stopped };
    std::atomic<int> apiPort_{ SingBoxConfig::kClashApiPort };

    mutable std::mutex mutex_;
    std::string message_;
    std::function<void(VpnState, const std::string&)> callback_;

    HANDLE process_ = nullptr;
    HANDLE job_ = nullptr;
    HANDLE logFile_ = nullptr;
    std::thread watcher_;
    std::atomic<bool> stopping_{ false };
    std::atomic<bool> gracefulStop_{ false };
    // start пишет до создания watcher, stop читает после join; сам watcher только
    // восстанавливает свою сессию до уведомления UI об ошибке.
    sysproxy::Session ownedProxy_;
    TrafficGuard guard_;
    std::atomic<bool> guardHeld_{false};
    std::atomic<bool> guardHealthy_{false};
};
