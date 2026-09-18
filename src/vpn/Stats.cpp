#include "vpn/Stats.h"

#include <algorithm>
#include <chrono>
#include <string>

#include "core/Json.h"
#include "core/SingBoxConfig.h"
#include "net/Http.h"

namespace {

long long nowSeconds() {
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::seconds>(now).count();
}

} // namespace

TrafficStats::~TrafficStats() {
    stop();
}

void TrafficStats::reset() {
    downSpeed_.store(0);
    upSpeed_.store(0);
    downTotal_.store(0);
    upTotal_.store(0);
}

void TrafficStats::start() {
    stop();
    reset();
    startedAt_.store(nowSeconds());
    stopping_.store(false);
    try {
        worker_ = std::thread(&TrafficStats::loop, this);
    } catch (...) {
        stopping_.store(true);
        startedAt_.store(0);
        throw;
    }
}

void TrafficStats::stop() {
    stopping_.store(true);
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
    startedAt_.store(0);
}

long long TrafficStats::uptime() const {
    long long started = startedAt_.load();
    if (started == 0) return 0;
    return nowSeconds() - started;
}

void TrafficStats::loop() {
    std::string url = "http://127.0.0.1:" + std::to_string(SingBoxConfig::kClashApiPort) + "/connections";
    long long lastDown = -1;
    long long lastUp = -1;
    auto lastSample = std::chrono::steady_clock::now();

    while (!stopping_.load()) {
        auto nextPoll = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        bool received = false;
        try {
            http::Response response = http::get(url, &stopping_, 1000);
            if (stopping_.load()) break;
            if (response.ok) {
                Json json = Json::parse(response.body);
                long long down = std::max(0ll, json.at("downloadTotal").get<long long>());
                long long up = std::max(0ll, json.at("uploadTotal").get<long long>());
                auto sampledAt = std::chrono::steady_clock::now();

                if (lastDown >= 0) {
                    long long deltaDown = down - lastDown;
                    long long deltaUp = up - lastUp;
                    double seconds = std::chrono::duration<double>(sampledAt - lastSample).count();
                    // запрос тоже занимает время: разность счетчиков сама по себе не скорость
                    downSpeed_.store(static_cast<long long>(std::max(0ll, deltaDown) / std::max(1.0, seconds)));
                    upSpeed_.store(static_cast<long long>(std::max(0ll, deltaUp) / std::max(1.0, seconds)));
                }
                lastDown = down;
                lastUp = up;
                lastSample = sampledAt;
                downTotal_.store(down);
                upTotal_.store(up);
                received = true;
            }
        } catch (const std::exception&) {
            // ядро могло еще не поднять свой api, просто ждем следующий круг
        }
        if (!received) {
            downSpeed_.store(0);
            upSpeed_.store(0);
        }

        std::unique_lock<std::mutex> lock(waitMutex_);
        wake_.wait_until(lock, nextPoll, [this] { return stopping_.load(); });
    }
    downSpeed_.store(0);
    upSpeed_.store(0);
}
