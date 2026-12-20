#pragma once

#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

enum class ConnectionRoute { Unknown, Vpn, Direct };

// одно живое соединение: что куда идет прямо сейчас
struct LiveConnection {
    std::string host;      // домен, а если его не узнали — адрес
    std::string process;   // имя exe без пути, ядро подсказывает не всегда
    ConnectionRoute route = ConnectionRoute::Unknown;
    std::string rule;      // какое правило сработало
    long long download = 0;
    long long upload = 0;
};

// Кого держать при страховке: первый по порядку предпочтения из ответивших. tags — выбранный
// сервер и запасные, delays — замер ядра (тег → мс, только ответившие). Пусто — никто не ответил.
std::string failoverChoice(const std::vector<std::string>& tags, const std::map<std::string, int>& delays);

// раз в секунду спрашивает у ядра сколько прокачано и считает скорость
// ядро отдает это через свой локальный api, который мы включили в конфиге
//
// Отдельным потоком проверяет саму связь: настоящий запрос через туннель до сайта-пробника.
// Живое ядро ещё не значит работающий VPN — сервер могли заблокировать или он лёг.
class TrafficStats {
public:
    ~TrafficStats();

    // apiPort и секрет выбираются при запуске ядра, поэтому передаются снаружи
    // failoverTags — страховка: теги выходов ядра, первый — выбранный сервер, дальше его
    // запасные по порядку. Пусто или один — проверяем связь, но никуда не переключаем.
    void start(int apiPort, const std::string& secret = std::string(),
               const std::vector<std::string>& failoverTags = {});
    void stop();
    void reset();

    // Задержка последней удачной проверки через туннель, 0 пока не мерили.
    int latency() const { return latency_.load(); }
    bool unreachable() const;
    // сколько раз подряд проверка не прошла
    int failures() const { return failures_.load(); }
    // Проверить связь прямо сейчас, не дожидаясь очередного круга: сеть сменилась.
    // const, потому что это просьба к фоновому потоку, а не изменение счётчиков.
    void probeNow() const;
    struct ProbeSample {
        unsigned sequence = 0;
        int delay = 0;
    };
    ProbeSample lastProbe() const { return lastProbe_.load(); }

    long long downSpeed() const { return downSpeed_.load(); }
    long long upSpeed() const { return upSpeed_.load(); }
    long long downTotal() const { return downTotal_.load(); }
    long long upTotal() const { return upTotal_.load(); }
    // секунды с момента подключения
    long long uptime() const;
    // снимок живых соединений, отсортированный по трафику
    std::vector<LiveConnection> connections() const;
    // какой сервер группа автовыбора держит прямо сейчас, пусто если группы нет
    std::string activeMember() const;
    // Страховка включена: за выбранным сервером есть запасные.
    bool guarded() const { return guarded_.load() && failoverAllowed_.load(); }
    void setFailoverAllowed(bool allowed) const { failoverAllowed_.store(allowed); }
    // Выбранный сервер молчит, работаем через запасной.
    bool onBackup() const { return onBackup_.load(); }

private:
    void loop();
    void probe();
    bool receivingProxyData() const;

    std::thread worker_;
    std::thread prober_;
    std::string secret_;
    std::vector<std::string> failoverTags_;
    std::atomic<bool> guarded_{ false };
    mutable std::atomic<bool> failoverAllowed_{ true };
    std::atomic<bool> onBackup_{ false };
    std::atomic<ProbeSample> lastProbe_{};
    std::atomic<int> latency_{ 0 };
    std::atomic<long long> lastProxyDownload_{ 0 };
    std::atomic<int> failures_{ 0 };
    mutable std::atomic<bool> probeRequested_{ false };
    std::atomic<bool> stopping_{ true };
    mutable std::mutex waitMutex_;
    mutable std::condition_variable wake_;
    std::atomic<long long> downSpeed_{ 0 };
    std::atomic<long long> upSpeed_{ 0 };
    std::atomic<long long> downTotal_{ 0 };
    std::atomic<long long> upTotal_{ 0 };
    std::atomic<long long> startedAt_{ 0 };
    std::atomic<int> apiPort_{ 0 };

    mutable std::mutex connectionsMutex_;
    std::vector<LiveConnection> connections_;
    std::string activeMember_;
};
