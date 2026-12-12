#include "vpn/Stats.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <string>

#include <windows.h>
#include <winioctl.h>

#include "core/Json.h"
#include "core/Text.h"
#include "core/LinkParser.h"
#include "core/SingBoxConfig.h"
#include "core/XrayConfig.h"
#include "app/Log.h"
#include "net/DeckAbi.h"
#include "net/Http.h"

namespace {

// Сколько раз подряд выбранный сервер должен ответить, чтобы мы вернулись на него с запасного.
constexpr int kFailoverReturnStreak = 3;

class DeckReports {
public:
    DeckReports() {
        device_ = CreateFileW(VINYL_DECK_PATH, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    }

    ~DeckReports() {
        if (device_ != INVALID_HANDLE_VALUE) CloseHandle(device_);
    }

    DeckReports(const DeckReports&) = delete;
    DeckReports& operator=(const DeckReports&) = delete;

    void record(uint32_t event) const {
        if (device_ == INVALID_HANDLE_VALUE) return;
        DWORD written = 0;
        DeviceIoControl(device_, VINYL_DECK_REPORT, &event, sizeof(event), nullptr, 0, &written, nullptr);
    }

private:
    HANDLE device_;
};

bool isUserProxyConnection(const Json& item) {
    const auto meta = item.find("metadata");
    const auto chains = item.find("chains");
    if (meta == item.end() || !meta->is_object() || chains == item.end() || !chains->is_array()) return false;
    const auto inbound = meta->value("type", std::string());
    if (inbound != "mixed/vinyl-proxy" && inbound != "tun/vinyl-tun") return false;
    return std::find(chains->begin(), chains->end(), LinkParser::kProxyTag) != chains->end();
}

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

void TrafficStats::start(int apiPort, const std::string& secret, const std::vector<std::string>& failoverTags) {
    stop();
    reset();
    apiPort_.store(apiPort > 0 ? apiPort : SingBoxConfig::kClashApiPort);
    secret_ = secret;
    failoverTags_ = failoverTags;
    guarded_.store(failoverTags_.size() > 1);
    onBackup_.store(false);
    latency_.store(0);
    failures_.store(0);
    startedAt_.store(nowSeconds());
    stopping_.store(false);
    try {
        worker_ = std::thread(&TrafficStats::loop, this);
        prober_ = std::thread(&TrafficStats::probe, this);
    } catch (...) {
        stop();
        throw;
    }
}

void TrafficStats::stop() {
    {
        // флаг под тем же mutex, что и ожидание: иначе поток может уснуть мимо notify
        std::lock_guard<std::mutex> lock(waitMutex_);
        stopping_.store(true);
    }
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
    if (prober_.joinable()) prober_.join();
    lastProxyDownload_.store(0);
    startedAt_.store(0);
    latency_.store(0);
    failures_.store(0);
}

bool TrafficStats::receivingProxyData() const {
    const auto last = lastProxyDownload_.load();
    return last != 0 && nowSeconds() - last < 5;
}

bool TrafficStats::unreachable() const {
    return failures_.load() >= 2 && !receivingProxyData();
}

void TrafficStats::probeNow() const {
    {
        std::lock_guard<std::mutex> lock(waitMutex_);
        probeRequested_.store(true);
    }
    wake_.notify_all();
}

void TrafficStats::probe() {
    using namespace std::chrono;
    const DeckReports deck;
    const std::string base = "http://127.0.0.1:" + std::to_string(apiPort_.load());
    const std::string proxies = base + "/proxies/";
    const std::string direct = proxies + LinkParser::kProxyTag + "/delay";
    const std::string group = base + "/group/" + LinkParser::kProxyTag + "/delay";
    const char* preferredProbe = SingBoxConfig::kProbeUrl;
    bool answered = false;
    // Страховка: ядро держит выбранный сервер (первый тег), переключаем его мы.
    const bool hasBackups = failoverTags_.size() > 1;
    const std::string primary = hasBackups ? failoverTags_.front() : std::string();
    std::string current = primary;
    bool synced = !hasBackups;
    int primaryStreak = 0;
    auto probeUrl = [](const std::string& endpoint, int timeout, const char* site) {
        return endpoint + "?timeout=" + std::to_string(timeout) + "&url=" + http::encodeQuery(site);
    };
    auto otherProbe = [](const char* site) {
        return site == SingBoxConfig::kProbeUrl ? SingBoxConfig::kBackupProbeUrl : SingBoxConfig::kProbeUrl;
    };
    auto measureDelay = [&](const std::string& endpoint, int timeout, const char* site) {
        const auto response = http::get(probeUrl(endpoint, timeout, site), &stopping_, timeout + 2000,
                                        http::RequestProfile::General, secret_);
        if (!response.ok) return 0;
        const auto measured = Json::parse(response.body, nullptr, false);
        if (!measured.is_object()) return 0;
        const auto delay = measured.find("delay");
        return delay != measured.end() && delay->is_number_integer() ? delay->get<int>() : 0;
    };
    auto measureBoth = [&](const std::string& endpoint, int timeout, const char*& preferred) {
        const int delay = measureDelay(endpoint, timeout, preferred);
        if (delay > 0 || stopping_.load()) return delay;
        const char* alternate = otherProbe(preferred);
        const int backupDelay = measureDelay(endpoint, timeout, alternate);
        if (backupDelay > 0) preferred = alternate;
        return backupDelay;
    };
    auto select = [&](const std::string& tag) {
        Json body = Json::object();
        body["name"] = tag;
        if (!guarded()) return false;
        const http::Response response = http::putJson(base + "/proxies/" + LinkParser::kProxyTag, body.dump(), &stopping_,
                                                      3000, secret_);
        if (!response.ok) return false;
        current = tag;
        // новому серверу снова даём время на первое соединение
        answered = false;
        onBackup_.store(tag != primary);
        std::lock_guard<std::mutex> lock(connectionsMutex_);
        activeMember_ = tag;
        return true;
    };

    // Первым соединениям ядра даём полторы секунды: TUN ещё раздаёт маршруты.
    auto next = steady_clock::now() + milliseconds(1500);
    while (!stopping_.load()) {
        {
            std::unique_lock<std::mutex> lock(waitMutex_);
            wake_.wait_until(lock, next, [this] { return stopping_.load() || probeRequested_.load(); });
            probeRequested_.store(false);
        }
        if (stopping_.load()) break;
        const bool useBackups = guarded();

        if (useBackups && !synced) {
            // Ядро запоминает выбор в cache.db и после переподключения встаёт на запасной,
            // на котором остановилось в прошлый раз. Человек выбрал другой: начинаем с него,
            // а молчит он — проверка ниже уйдёт на запасной за секунды.
            current.clear();
            synced = select(primary);
        }

        // Перед автоперезапуском даём одиночному серверу столько же времени, как при первом подключении.
        const bool confirmingFailure = failoverTags_.empty() && failures_.load() > 0;
        const int timeout = (!answered && !useBackups) || confirmingFailure ? 9000 : 5000;
        const int delay = measureBoth(direct, timeout, preferredProbe);
        if (stopping_.load()) break;
        const unsigned probeSequence = lastProbe_.load().sequence + 1;
        if (delay > 0) {
            deck.record(VINYL_DECK_HTTPS_PASSED);
            lastProbe_.store({probeSequence, delay});
            answered = true;
            latency_.store(delay);
            failures_.store(0);
            // Со страховкой проверяем вдвое чаще: чем раньше заметим молчание, тем короче обрыв.
            next = steady_clock::now() + seconds(useBackups ? 15 : 30);
            if (guarded() && current != primary) {
                // На запасном. Основной должен ответить несколько раз подряд: блокировки
                // «мигают», и по первому же ответу мы бы прыгали туда-обратно.
                const char* recoveryProbe = preferredProbe;
                const int primaryDelay = measureBoth(proxies + http::encodeQuery(primary) + "/delay", 5000, recoveryProbe);
                primaryStreak = primaryDelay > 0 ? primaryStreak + 1 : 0;
                if (stopping_.load()) break;
                if (primaryStreak >= kFailoverReturnStreak && select(primary)) {
                    primaryStreak = 0;
                    deck.record(VINYL_DECK_PRIMARY_RESTORED);
                    applog::line("страховка: выбранный сервер снова отвечает, вернулись на него");
                }
                next = steady_clock::now() + seconds(20);
            }
            continue;
        }
        if (stopping_.load()) break;
        deck.record(VINYL_DECK_HTTPS_FAILED);
        if (receivingProxyData()) {
            // Сайт проверки молчит, но открытые соединения ещё получают данные.
            lastProbe_.store({probeSequence, 0});
            latency_.store(0);
            failures_.store(0);
            next = steady_clock::now() + seconds(5);
            continue;
        }
        const int failed = failures_.fetch_add(1) + 1;
        if (guarded()) {
            // Со страховкой мерим всех уже по первому промаху: если выбранный жив, он и
            // победит (он первый по порядку), а если нет — уходим, не теряя ещё полминуты.
            // Один запрос — ядро меряет выбранный сервер и все запасные разом. Сначала
            // быстро; если не ответил никто, даём время медленным на вход транспортам (XMC).
            std::map<std::string, int> delays;
            auto measureGroup = [&](int timeout, const char* site) {
                const auto response = http::get(probeUrl(group, timeout, site), &stopping_, timeout + 3000,
                                                http::RequestProfile::General, secret_);
                if (!response.ok) return;
                const Json measured = Json::parse(response.body, nullptr, false);
                if (!measured.is_object()) return;
                for (auto it = measured.begin(); it != measured.end(); ++it) {
                    if (!it.value().is_number_integer()) continue;
                    const int sample = it.value().get<int>();
                    if (sample > 0) delays.try_emplace(it.key(), sample);
                }
            };
            measureGroup(5000, preferredProbe);
            if (guarded() && failoverChoice(failoverTags_, delays).empty() && !stopping_.load()) {
                measureGroup(9000, otherProbe(preferredProbe));
            }
            if (stopping_.load()) break;
            const std::string chosen = failoverChoice(failoverTags_, delays);
            if (!chosen.empty() && chosen != current && !receivingProxyData() && select(chosen)) {
                primaryStreak = 0;
                deck.record(chosen == primary ? VINYL_DECK_PRIMARY_RESTORED : VINYL_DECK_BACKUP_SELECTED);
                latency_.store(delays[chosen]);
                lastProbe_.store({probeSequence, delays[chosen]});
                failures_.store(0);
                applog::line(chosen == primary ? "страховка: вернулись на выбранный сервер"
                                               : "страховка: сервер не пропускает трафик, перешли на запасной");
                next = steady_clock::now() + seconds(5);
                continue;
            }
        } else if (!hasBackups && (failed == 2 || (failed > 2 && failed % 6 == 0))) {
            // У одиночного сервера /group ответит 404: вреда нет, а группу это спасает.
            http::get(probeUrl(group, 5000, preferredProbe), &stopping_, 8000,
                      http::RequestProfile::General, secret_);
        }
        if (!stopping_.load()) lastProbe_.store({probeSequence, 0});
        // Первый промах перепроверяем быстро: это может быть случайная потеря пакета.
        next = steady_clock::now() + (failed == 1 ? seconds(3) : seconds(8));
    }
}

std::string failoverChoice(const std::vector<std::string>& tags, const std::map<std::string, int>& delays) {
    for (const std::string& tag : tags) {
        auto it = delays.find(tag);
        if (it != delays.end() && it->second > 0) return tag;
    }
    return std::string();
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
    std::map<std::string, long long> previousDownloads;
    auto lastSample = std::chrono::steady_clock::now();
    // Через Xray каждый байт проходит ядро дважды: программа → socks-вход Xray, и потом
    // Xray → сервер через наш вход xray-egress. Второй круг вычитаем, иначе скорость и
    // трафик были бы вдвое больше настоящих. Закрытые соединения помним суммой.
    const std::string egressType = std::string("/") + XrayConfig::kEgressTag;
    std::map<std::string, std::pair<long long, long long>> egressOpen;
    long long egressClosedDown = 0;
    long long egressClosedUp = 0;
    auto isEgress = [&egressType](const Json& item) {
        auto meta = item.find("metadata");
        if (meta == item.end() || !meta->is_object()) return false;
        const std::string type = meta->value("type", std::string());
        return type.size() >= egressType.size() &&
               type.compare(type.size() - egressType.size(), egressType.size(), egressType) == 0;
    };

    while (!stopping_.load()) {
        auto nextPoll = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        bool received = false;
        try {
            http::Response response = http::get(url, &stopping_, 1000, http::RequestProfile::General, secret_);
            if (stopping_.load()) break;
            if (response.ok) {
                Json json = Json::parse(response.body);
                long long down = std::max(0ll, json.at("downloadTotal").get<long long>());
                long long up = std::max(0ll, json.at("uploadTotal").get<long long>());
                auto sampledAt = std::chrono::steady_clock::now();

                std::map<std::string, std::pair<long long, long long>> egressNow;
                auto all = json.find("connections");
                if (all != json.end() && all->is_array()) {
                    for (const Json& item : *all) {
                        if (!item.is_object() || !isEgress(item)) continue;
                        egressNow[item.value("id", std::string())] = {
                            std::max(0ll, item.value("download", 0ll)), std::max(0ll, item.value("upload", 0ll)) };
                    }
                }
                for (const auto& [id, counted] : egressOpen) {
                    if (egressNow.count(id) > 0) continue;
                    egressClosedDown += counted.first;
                    egressClosedUp += counted.second;
                }
                egressOpen = egressNow;
                long long egressDown = egressClosedDown;
                long long egressUp = egressClosedUp;
                for (const auto& [id, counted] : egressNow) {
                    egressDown += counted.first;
                    egressUp += counted.second;
                }
                down = std::max(0ll, down - egressDown);
                up = std::max(0ll, up - egressUp);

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
                std::map<std::string, long long> downloads;
                auto list = json.find("connections");
                if (list != json.end() && list->is_array()) {
                    live.reserve(list->size());
                    for (const Json& item : *list) {
                        // соединения самого Xray к серверам — служебные, человеку не нужны
                        if (!item.is_object() || isEgress(item)) continue;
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
                        const auto id = item.value("id", std::string());
                        if (!id.empty() && isUserProxyConnection(item)) {
                            const auto prev = previousDownloads.find(id);
                            if (prev != previousDownloads.end() && entry.download > prev->second) {
                                lastProxyDownload_.store(nowSeconds());
                            }
                            downloads.emplace(id, entry.download);
                        }
                        if (entry.host.empty()) continue;
                        live.push_back(std::move(entry));
                    }
                    // самые тяжелые наверх, хвост не показываем: список и так живой
                    std::sort(live.begin(), live.end(), [](const LiveConnection& a, const LiveConnection& b) {
                        return a.download + a.upload > b.download + b.upload;
                    });
                    if (live.size() > 60) live.resize(60);
                }
                previousDownloads = std::move(downloads);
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
                http::Response group = http::get(groupUrl, &stopping_, 1000, http::RequestProfile::General, secret_);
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
