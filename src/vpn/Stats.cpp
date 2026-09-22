#include "vpn/Stats.h"

#include <algorithm>
#include <chrono>
#include <string>

#include "core/Json.h"
#include "core/Text.h"
#include "core/LinkParser.h"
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

void TrafficStats::start(int apiPort) {
    stop();
    reset();
    apiPort_.store(apiPort > 0 ? apiPort : SingBoxConfig::kClashApiPort);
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

std::vector<LiveConnection> TrafficStats::connections() const {
    std::lock_guard<std::mutex> lock(connectionsMutex_);
    return connections_;
}

std::string TrafficStats::activeMember() const {
    std::lock_guard<std::mutex> lock(connectionsMutex_);
    return activeMember_;
}

long long TrafficStats::uptime() const {
    long long started = startedAt_.load();
    if (started == 0) return 0;
    return nowSeconds() - started;
}

void TrafficStats::loop() {
    const std::string base = "http://127.0.0.1:" + std::to_string(apiPort_.load());
    const std::string url = base + "/connections";
    // Кого держит группа автовыбора, меняется редко, поэтому спрашиваем раз в пять кругов.
    const std::string groupUrl = base + "/proxies/" + LinkParser::kProxyTag;
    int groupTick = 0;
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

                // тот же ответ содержит и список живых соединений, второй раз ходить незачем
                std::vector<LiveConnection> live;
                auto list = json.find("connections");
                if (list != json.end() && list->is_array()) {
                    live.reserve(list->size());
                    for (const Json& item : *list) {
                        if (!item.is_object()) continue;
                        LiveConnection entry;
                        auto meta = item.find("metadata");
                        if (meta != item.end() && meta->is_object()) {
                            entry.host = meta->value("host", std::string());
                            if (entry.host.empty()) entry.host = meta->value("destinationIP", std::string());
                            const std::string path = meta->value("processPath", std::string());
                            entry.process = text::afterLast(path, '\\');
                        }
                        auto chains = item.find("chains");
                        if (chains != item.end() && chains->is_array() && !chains->empty()) {
                            // цепочка идет от последнего звена к первому, наружу смотрит нулевое
                            const Json& first = (*chains)[0];
                            if (first.is_string()) entry.outbound = first.get<std::string>();
                        }
                        entry.rule = item.value("rule", std::string());
                        entry.download = std::max(0ll, item.value("download", 0ll));
                        entry.upload = std::max(0ll, item.value("upload", 0ll));
                        if (entry.host.empty()) continue;
                        live.push_back(std::move(entry));
                    }
                    // самые тяжелые наверх, хвост не показываем: список и так живой
                    std::sort(live.begin(), live.end(), [](const LiveConnection& a, const LiveConnection& b) {
                        return a.download + a.upload > b.download + b.upload;
                    });
                    if (live.size() > 60) live.resize(60);
                }
                {
                    std::lock_guard<std::mutex> lock(connectionsMutex_);
                    connections_ = std::move(live);
                }
            }
        } catch (const std::exception&) {
            // ядро могло еще не поднять свой api, просто ждем следующий круг
        }
        if (!received) {
            downSpeed_.store(0);
            upSpeed_.store(0);
        }

        if (received && --groupTick <= 0) {
            groupTick = 5;
            try {
                http::Response group = http::get(groupUrl, &stopping_, 1000);
                if (group.ok) {
                    Json json = Json::parse(group.body);
                    // у одиночного сервера тип не URLTest и поля now нет — это нормально
                    const std::string now = json.value("now", std::string());
                    std::lock_guard<std::mutex> lock(connectionsMutex_);
                    activeMember_ = now;
                }
            } catch (const std::exception&) {
                // не ответило — покажем прошлое значение, беды нет
            }
        }

        std::unique_lock<std::mutex> lock(waitMutex_);
        wake_.wait_until(lock, nextPoll, [this] { return stopping_.load(); });
    }
    downSpeed_.store(0);
    upSpeed_.store(0);
    std::lock_guard<std::mutex> lock(connectionsMutex_);
    connections_.clear();
    activeMember_.clear();
}
