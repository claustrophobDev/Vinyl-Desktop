#pragma once

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// одно живое соединение: что куда идет прямо сейчас
struct LiveConnection {
    std::string host;      // домен, а если его не узнали — адрес
    std::string process;   // имя exe без пути, ядро подсказывает не всегда
    std::string outbound;  // proxy или direct
    std::string rule;      // какое правило сработало
    long long download = 0;
    long long upload = 0;
};

// раз в секунду спрашивает у ядра сколько прокачано и считает скорость
// ядро отдает это через свой локальный api, который мы включили в конфиге
class TrafficStats {
public:
    ~TrafficStats();

    // apiPort выбирается при запуске ядра, поэтому передается снаружи
    void start(int apiPort);
    void stop();
    void reset();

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

private:
    void loop();

    std::thread worker_;
    std::atomic<bool> stopping_{ true };
    std::mutex waitMutex_;
    std::condition_variable wake_;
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
