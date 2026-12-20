#include "app/AppModel.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "app/GeoFiles.h"
#include "app/Install.h"
#include "app/Log.h"
#include "app/Updater.h"
#include "core/Clock.h"
#include "core/Errors.h"
#include "core/LinkParser.h"
#include "core/Provider.h"
#include "core/ProxyUri.h"
#include "core/SingBoxConfig.h"
#include "core/Text.h"
#include "data/Storage.h"
#include "net/Http.h"
#include "net/Host.h"
#include "net/Ping.h"
#include "net/Resolve.h"
#include "net/Update.h"
#include "net/Whoami.h"
#include "vpn/DelayTest.h"

namespace {

// "Сервер ответил кодом 403" человеку ничего не говорит. Самые частые ответы панелей
// переводим в то, что с ними делать.
std::string explainSubscriptionError(const http::Response& response) {
    switch (response.status) {
    case 401:
    case 403: return "Панель отказала в доступе (" + std::to_string(response.status) +
                     "): подписка могла закончиться или ссылка устарела";
    case 404: return "Ссылка подписки больше не действует (404). Возьмите новую у провайдера";
    case 410: return "Подписка удалена на стороне панели (410)";
    case 429: return "Панель просит подождать (429). Обновим позже";
    default: break;
    }
    if (response.status >= 500) return "Панель сейчас не работает (код " + std::to_string(response.status) + ")";
    if (response.error == "Сервер не ответил вовремя" || response.error.rfind("Ошибка загрузки", 0) == 0) {
        // В России адреса панелей блокируют чаще всего: через туннель они открываются.
        return "Панель не отвечает. Если её адрес заблокирован, подключитесь к VPN и обновите снова";
    }
    return response.error.empty() ? "Панель не ответила" : response.error;
}

bool looksLikeSubscription(const std::string& line) {
    std::string lower = text::lower(line);
    return text::startsWith(lower, "http://") || text::startsWith(lower, "https://");
}

} // namespace

AppModel::AppModel() {
    try {
        worker_ = std::thread(&AppModel::worker, this, Queue::Main);
        pingWorker_ = std::thread(&AppModel::worker, this, Queue::Ping);
        geoWorker_ = std::thread(&AppModel::worker, this, Queue::Geo);
        saveWorker_ = std::thread(&AppModel::saveWorker, this);
    } catch (...) {
        stop();
        throw;
    }
}

AppModel::~AppModel() {
    stop();
}

void AppModel::stop() {
    {
        // Флаг меняется под обоими mutex ожидания: иначе saveWorker может
        // заснуть между проверкой stopping_ и notify_all и навсегда задержать join.
        std::scoped_lock lock(queueMutex_, mutex_);
        if (stopping_.exchange(true)) return;
        queue_.clear();
        pingQueue_.clear();
        geoQueue_.clear();
    }
    queueReady_.notify_all();
    saveReady_.notify_all();
    if (worker_.joinable()) worker_.join();
    if (pingWorker_.joinable()) pingWorker_.join();
    // загрузка базы смотрит на stopping_ и обрывается на ближайшем куске
    if (geoWorker_.joinable()) geoWorker_.join();
    if (saveWorker_.joinable()) saveWorker_.join();
    // загрузка смотрит на stopping_ и обрывается на ближайшем куске
    if (updateWorker_.joinable()) updateWorker_.join();

    // поток встал, значит никто больше не позовет колбеки, можно спокойно их убрать
    std::lock_guard<std::mutex> lock(mutex_);
    onChanged_ = nullptr;
    onMessage_ = nullptr;
    refreshing_.clear();
    refreshVersions_.clear();
    pinging_ = false;
}

bool AppModel::post(std::function<void()> job, bool pingJob) {
    return enqueue(pingJob ? Queue::Ping : Queue::Main, std::move(job));
}

bool AppModel::enqueue(Queue queue, std::function<void()> job) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (stopping_.load()) return false;
        (queue == Queue::Ping ? pingQueue_ : queue == Queue::Geo ? geoQueue_ : queue_).push_back(std::move(job));
    }
    queueReady_.notify_all();
    return true;
}

void AppModel::worker(Queue queue) {
    auto& jobs = queue == Queue::Ping ? pingQueue_ : queue == Queue::Geo ? geoQueue_ : queue_;
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            queueReady_.wait(lock, [this, &jobs] { return stopping_.load() || !jobs.empty(); });
            if (stopping_.load()) return;
            job = std::move(jobs.front());
            jobs.pop_front();
        }
        try {
            job();
        } catch (const std::exception& error) {
            applog::line(std::string("фоновая задача: ") + error.what());
            say("Не удалось завершить операцию. Попробуйте еще раз");
        }
    }
}

void AppModel::saveWorker() {
    for (;;) {
        AppState snapshot;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            saveReady_.wait(lock, [this] { return stopping_.load() || savePending_; });
            if (!savePending_) return;
            // несколько быстрых переключений записываем одним снимком
            saveReady_.wait_for(lock, std::chrono::milliseconds(120), [this] { return stopping_.load(); });
            snapshot = state_;
            savePending_ = false;
        }
        try {
            if (!Storage::save(snapshot)) say("Не удалось сохранить настройки на диск");
        } catch (const std::exception& error) {
            applog::line(std::string("сохранение настроек: ") + error.what());
            say("Не удалось сохранить настройки на диск");
        }
    }
}

void AppModel::load() {
    Storage::LoadResult loaded = Storage::loadChecked();
    std::string notice;
    if (loaded.status == Storage::LoadStatus::Restored) {
        notice = "Файл настроек был повреждён. Серверы и правила восстановлены из резервной копии";
    } else if (loaded.status == Storage::LoadStatus::Broken) {
        notice = "Файл настроек повреждён, а резервной копии нет. Он сохранён в папке data, "
                 "Vinyl начинает с чистого листа";
    }
    if (!loaded.setAside.empty()) applog::line("нечитаемый файл настроек отложен: " + text::narrow(loaded.setAside));
    if (loaded.status == Storage::LoadStatus::Restored) applog::line("настройки подняты из state.json.bak");
    // Что умеет программа, меняется от версии к версии: серверы, которые раньше были
    // серыми (XHTTP и mKCP до Xray), пересматриваем по самой ссылке, а не по файлу.
    for (Server& server : loaded.state.servers) {
        Server fresh;
        // ссылка не разбирается вовсе — оставляем как было записано
        if (!LinkParser::toServer(server.link, server.subscriptionId, fresh)) continue;
        server.unsupported = fresh.unsupported;
        server.xray = fresh.xray;
        server.description = fresh.description;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        state_ = std::move(loaded.state);
        loadNotice_ = notice;
        pruneServersLocked();
    }
    // базы включённого профиля могли устареть, пока программа была закрыта
    prepareActiveIfStale();
}

std::string AppModel::takeLoadNotice() {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::exchange(loadNotice_, std::string());
}

void AppModel::onChanged(std::function<void()> callback) {
    std::lock_guard<std::mutex> lock(mutex_);
    onChanged_ = std::move(callback);
}

void AppModel::onMessage(std::function<void(const std::string&)> callback) {
    std::lock_guard<std::mutex> lock(mutex_);
    onMessage_ = std::move(callback);
}

AppState AppModel::state() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
}

std::map<std::string, int> AppModel::pings() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return pings_;
}

bool AppModel::pinging() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return pinging_;
}

std::set<std::string> AppModel::refreshing() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return refreshing_;
}

std::map<std::string, std::string> AppModel::refreshErrors() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return refreshErrors_;
}

void AppModel::changed() {
    if (stopping_.load()) return;
    std::function<void()> callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        callback = onChanged_;
    }
    if (callback) callback();
}

void AppModel::say(const std::string& message) {
    if (stopping_.load()) return;
    std::function<void(const std::string&)> callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        callback = onMessage_;
    }
    if (callback) callback(message);
}

void AppModel::saveLocked() {
    savePending_ = true;
    saveReady_.notify_one();
}

void AppModel::pruneServersLocked() {
    std::erase_if(state_.servers, LinkParser::isSubscriptionNotice);
    std::unordered_set<std::string> ids;
    ids.reserve(state_.servers.size());
    for (const Server& server : state_.servers) ids.insert(server.id);
    if (state_.selectedId != kAutoServerId && !ids.count(state_.selectedId)) {
        state_.selectedId = kAutoServerId;
    }
    std::erase_if(pings_, [&ids](const auto& entry) { return !ids.count(entry.first); });
}

std::vector<Server> AppModel::pickGroup(size_t limit) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Server> out;
    if (state_.servers.empty() || limit == 0) return out;

    if (state_.selectedId != kAutoServerId) {
        for (const Server& server : state_.servers) {
            if (server.id == state_.selectedId && server.unsupported.empty()) {
                out.push_back(server);
                break;
            }
        }
        if (!out.empty() && !state_.settings.failover && !state_.settings.relays.contains(out.front().id)) {
            const auto measured = pings_.find(out.front().id);
            if (measured != pings_.end() && measured->second == delaytest::kDead) {
                for (const auto& candidate : state_.servers) {
                    const auto ping = pings_.find(candidate.id);
                    if (ping == pings_.end() || ping->second <= 0) continue;
                    auto transport = LinkParser::directTransport(out.front(), candidate, serverAddresses_);
                    if (transport) {
                        out.front() = candidate;
                        out.front().directTransport = std::move(transport);
                        break;
                    }
                }
            }
        }
        // Страховка: за выбранным сервером идут запасные, см. failoverOrder.
        if (!out.empty() && state_.settings.failover && !state_.settings.relays.contains(out.front().id)) {
            for (size_t i : failoverOrder(state_.servers, out.front(), pings_, kFailoverBackups, serverAddresses_)) {
                out.push_back(state_.servers[i]);
            }
        }
        return out;
    }

    std::vector<size_t> indexes;
    for (size_t i = 0; i < state_.servers.size(); ++i) {
        if (state_.servers[i].unsupported.empty()) indexes.push_back(i);
    }
    sortServers(state_.servers, indexes, ServerSort::Ping, pings_, state_.favorites);

    // Сервер, на котором все работало в прошлый раз, в группе должен быть обязательно:
    // на холодном старте пингов еще нет, и без этого он мог бы туда не попасть.
    if (!state_.lastConnectedId.empty()) {
        auto known = std::find_if(indexes.begin(), indexes.end(), [&](size_t i) {
            return state_.servers[i].id == state_.lastConnectedId;
        });
        if (known != indexes.end() && (size_t)std::distance(indexes.begin(), known) >= limit) {
            const size_t keep = *known;
            indexes.erase(known);
            indexes.insert(indexes.begin(), keep);
        }
    }

    for (size_t i : indexes) {
        if (out.size() >= limit) break;
        out.push_back(state_.servers[i]);
    }
    return out;
}

bool AppModel::findServer(const std::string& id, Server& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const Server& s : state_.servers) {
        if (s.id == id) {
            out = s;
            return true;
        }
    }
    return false;
}

bool AppModel::pickServer(Server& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_.servers.empty()) return false;

    if (state_.selectedId != kAutoServerId) {
        for (const Server& s : state_.servers) {
            if (s.id == state_.selectedId && s.unsupported.empty()) {
                out = s;
                return true;
            }
        }
    }

    // Пингов еще нет (холодный старт, автоподключение): берем тот, на котором в прошлый
    // раз все получилось. Иначе выбор свелся бы к "первый в списке".
    if (pings_.empty() && !state_.lastConnectedId.empty()) {
        for (const Server& s : state_.servers) {
            if (s.id == state_.lastConnectedId && s.unsupported.empty()) {
                out = s;
                return true;
            }
        }
    }

    // автовыбор: берем с самым маленьким пингом, а если не пинговали то первый рабочий
    const Server* best = nullptr;
    int bestPing = 0;
    for (const Server& s : state_.servers) {
        if (!s.unsupported.empty()) continue;
        auto it = pings_.find(s.id);
        int ms = (it == pings_.end()) ? ping::kTimeout : it->second;
        if (best == nullptr) {
            best = &s;
            bestPing = ms;
            continue;
        }
        bool better = (ms > 0) && (bestPing <= 0 || ms < bestPing);
        if (better) {
            best = &s;
            bestPing = ms;
        }
    }
    if (best == nullptr) return false;
    out = *best;
    return true;
}

int AppModel::mergeServers(const std::vector<Server>& servers, const std::string& subId) {
    int added = 0;
    std::unordered_map<std::string, size_t> positions;
    positions.reserve(state_.servers.size() + servers.size());
    for (size_t i = 0; i < state_.servers.size(); ++i) positions.emplace(state_.servers[i].id, i);
    for (const Server& server : servers) {
        auto it = positions.find(server.id);
        if (it != positions.end()) {
            Server& old = state_.servers[it->second];
            // сервер уже есть, просто обновляем данные
            std::string keepSub = old.subscriptionId;
            old = server;
            if (old.subscriptionId.empty()) old.subscriptionId = keepSub;
        } else {
            positions.emplace(server.id, state_.servers.size());
            state_.servers.push_back(server);
            added++;
        }
    }
    (void)subId;
    return added;
}

bool AppModel::exportTo(const std::wstring& path) {
    AppState snapshot;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        snapshot = state_;
    }
    const bool ok = Storage::saveTo(snapshot, path);
    say(ok ? "Настройки сохранены в файл" : "Не удалось записать файл");
    return ok;
}

bool AppModel::readBackup(const std::wstring& path, AppState& out, std::string& why) {
    why.clear();
    return Storage::loadFrom(path, out, &why);
}

void AppModel::restoreFrom(AppState loaded) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // прежнее состояние держим целиком: «Вернуть» возвращает всё как было
        restoreUndo_ = std::move(state_);
        hasRestoreUndo_ = true;
        state_ = std::move(loaded);
        pruneServersLocked();
        saveLocked();
    }
    // серверы и правила сменились целиком, старый туннель к ним отношения не имеет
    setNeedReconnect(true);
    changed();
}

bool AppModel::undoRestore() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!hasRestoreUndo_) return false;
        state_ = std::move(restoreUndo_);
        restoreUndo_ = AppState();
        hasRestoreUndo_ = false;
        saveLocked();
    }
    setNeedReconnect(true);
    changed();
    return true;
}

bool AppModel::importFrom(const std::wstring& path) {
    AppState loaded;
    std::string why;
    if (!readBackup(path, loaded, why)) {
        say(why);
        return false;
    }
    restoreFrom(std::move(loaded));
    say("Настройки восстановлены");
    return true;
}

void AppModel::addFromText(const std::string& text) {
    std::string body = ::text::trim(text);
    if (body.empty()) {
        say("В буфере обмена ничего нет");
        return;
    }

    // Профиль маршрутов: ссылка happ://routing/... или сам JSON профиля.
    {
        routing::Link link;
        bool found = false;
        for (const std::string& candidate : routing::findLinks(body)) {
            if (routing::parseLink(candidate, link)) {
                found = true;
                break;
            }
        }
        if (!found && body.front() == '{' && routing::fromJson(body, link.profile)) {
            link.action = routing::LinkAction::Add;
            found = true;
        }
        if (found) {
            ProfileChange change;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                change = applyProfileLocked(link, "", true);
            }
            if (link.action == routing::LinkAction::Off && !change.turnedOff) say("Маршруты провайдера и так выключены");
            afterProfileChange(change, true);
            return;
        }
        if (routing::isLink(::text::before(body, "\n", body))) {
            say("Не получилось прочитать профиль маршрутов из ссылки");
            return;
        }
    }

    // сначала ищем обычные ключи
    std::vector<Server> direct = LinkParser::parseSubscription(body, "");
    if (!direct.empty()) {
        int added;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            added = mergeServers(direct, "");
            saveLocked();
        }
        say(added > 0 ? "Добавлено: " + std::to_string(added)
                      : "Такие серверы уже есть");
        changed();
        if (added > 0) pingAll();
        return;
    }

    // иначе считаем что это ссылка на подписку
    std::string url;
    for (const std::string& line : ::text::split(body, '\n')) {
        std::string item = ::text::trim(line);
        if (looksLikeSubscription(item) && ::text::isValidUtf8(item)) {
            url = item;
            break;
        }
    }
    if (url.empty()) {
        say("Не похоже ни на ключ, ни на ссылку подписки");
        return;
    }

    std::string id = ::text::sha1Short(url);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        bool exists = false;
        for (const Subscription& sub : state_.subscriptions) {
            if (sub.id == id) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            Subscription sub;
            sub.id = id;
            sub.url = url;
            // после решетки панели обычно пишут название подписки, до первого обновления берем его
            std::string title = ::text::trim(::text::sanitizeUtf8(::text::urlDecode(::text::after(url, "#", ""))));
            sub.name = title.empty() ? "Подписка" : title;
            state_.subscriptions.push_back(sub);
            saveLocked();
        }
    }
    changed();
    refresh(id);
}

void AppModel::refresh(const std::string& subId, bool quiet) {
    std::string url;
    std::string fallback;
    uint64_t version = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_.load() || refreshing_.count(subId) > 0) return;
        for (const Subscription& sub : state_.subscriptions) {
            if (sub.id == subId) {
                url = sub.url;
                fallback = sub.fallbackUrl;
                break;
            }
        }
        if (url.empty()) return;
        refreshing_.insert(subId);
        version = ++nextRefresh_;
        refreshVersions_[subId] = version;
    }
    changed();

    if (!post([this, subId, url, fallback, version, quiet] {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = refreshVersions_.find(subId);
            if (stopping_.load() || it == refreshVersions_.end() || it->second != version) return;
        }
        std::string message;
        bool succeeded = false;
        ProfileChange profileChange;
        try {
            auto fetch = [&](http::RequestProfile profile) {
                http::Response first = http::get(url, &stopping_, 20000, profile);
                // Домен панели заблокировали или она лежит: провайдер заранее дал запасной адрес.
                if (!first.ok && !fallback.empty() && fallback != url && !stopping_.load()) {
                    http::Response second = http::get(fallback, &stopping_, 20000, profile);
                    if (second.ok) {
                        applog::line("подписка: основной адрес не ответил, взяли запасной");
                        return second;
                    }
                }
                return first;
            };
            auto response = fetch(http::RequestProfile::Subscription);
            bool panelNotice = false;
            std::vector<Server> servers;
            if (response.ok) servers = LinkParser::parseSubscription(response.body, subId, &panelNotice);
            for (const auto profile : {http::RequestProfile::SubscriptionDesktop, http::RequestProfile::SubscriptionLegacy}) {
                if (!servers.empty() || stopping_.load()) break;
                auto other = fetch(profile);
                if (!other.ok) continue;
                bool notice = false;
                auto parsed = LinkParser::parseSubscription(other.body, subId, &notice);
                if (!parsed.empty() || !response.ok || (notice && !panelNotice)) {
                    response = std::move(other);
                    servers = std::move(parsed);
                    panelNotice = notice;
                }
            }
            if (!response.ok) {
                message = explainSubscriptionError(response);
            } else {
                const provider::Info info = provider::parse(response.headers, response.body, url);
                // Без серверов ответ бывает и чужой страницей (портал Wi-Fi, заглушка
                // провайдера связи). Тогда старое не трогаем. Но если панель назвала себя
                // данными подписки, её слова важны: у кончившейся подписки серверов нет,
                // а срок и кнопка "Продлить" — как раз то, что человеку нужно увидеть.
                const bool hasMetadata = info.expireAt > 0 || info.total > 0 || !info.renewUrl.empty() ||
                                         !info.info.empty() || !info.announce.empty();
                const bool fromPanel = !servers.empty() || (!panelNotice && hasMetadata);
                // Профиль маршрутов провайдера: заголовок routing или ссылка в теле подписки.
                // routing-enable: 0 — провайдер просит маршруты выключить.
                routing::Link routingLink;
                {
                    std::vector<std::string> candidates;
                    auto header = response.headers.find("routing");
                    if (header != response.headers.end()) candidates.push_back(header->second);
                    for (const std::string& line : routing::findLinks(response.body)) candidates.push_back(line);
                    for (const std::string& candidate : candidates) {
                        if (routing::parseLink(candidate, routingLink)) break;
                    }
                    std::string enable;
                    auto enableHeader = response.headers.find("routing-enable");
                    if (enableHeader != response.headers.end()) enable = enableHeader->second;
                    else enable = provider::bodyParams(response.body)["routing-enable"];
                    enable = text::lower(text::trim(enable));
                    if (enable == "0" || enable == "false") routingLink.action = routing::LinkAction::Off;
                }
                std::lock_guard<std::mutex> lock(mutex_);
                auto pending = refreshVersions_.find(subId);
                auto sub = std::find_if(state_.subscriptions.begin(), state_.subscriptions.end(),
                    [&subId](const Subscription& item) { return item.id == subId; });
                // ответ старого запроса не должен возвращать удаленную подписку
                if (stopping_.load() || pending == refreshVersions_.end() ||
                    pending->second != version || sub == state_.subscriptions.end()) return;

                if (!servers.empty()) {
                    std::erase_if(state_.servers, [&subId](const Server& server) {
                        return server.subscriptionId == subId;
                    });
                    mergeServers(servers, subId);
                    pruneServersLocked();
                    sub->updatedAt = clk::nowMs();
                    message = "Обновлено серверов: " + std::to_string(servers.size());
                    succeeded = true;
                } else {
                    message = panelNotice
                        ? "Провайдер прислал предупреждение вместо серверов. Проверьте подписку у провайдера"
                        : "В подписке нет поддерживаемых серверов";
                }
                if (fromPanel) {
                    if (!info.title.empty() && !sub->customName) sub->name = info.title;
                    // Пустой заголовок значит "панель больше не сообщает": старое не держим.
                    sub->announce = info.announce;
                    sub->supportUrl = info.supportUrl;
                    sub->webPageUrl = info.webPageUrl;
                    sub->updateHours = info.updateHours;
                    sub->uploadBytes = info.upload;
                    sub->downloadBytes = info.download;
                    sub->totalBytes = info.total;
                    constexpr long long maxExpire = (std::numeric_limits<long long>::max)() / 1000;
                    sub->expireAt = std::clamp(info.expireAt, 0ll, maxExpire) * 1000;
                    sub->fallbackUrl = info.fallbackUrl;
                    sub->renewUrl = info.renewUrl;
                    sub->infoColor = info.info.color;
                    sub->infoText = info.info.text;
                    sub->infoButtonText = info.info.buttonText;
                    sub->infoButtonLink = info.info.buttonLink;
                    // Провайдер переехал: старый домен заблокировали. Дальше ходим по новому;
                    // до следующего обновления прежний остаётся запасным, потом решает панель.
                    if (succeeded && !info.newUrl.empty() && info.newUrl != sub->url) {
                        if (sub->fallbackUrl.empty()) sub->fallbackUrl = sub->url;
                        sub->url = info.newUrl;
                        applog::line("подписка: провайдер перенёс её на новый адрес");
                        message += ". Провайдер перенёс подписку на новый адрес";
                    }
                    if (routingLink.action != routing::LinkAction::None) {
                        profileChange = applyProfileLocked(routingLink, subId, false);
                    }
                }
                if (succeeded || fromPanel) saveLocked();
            }
        } catch (const std::exception& error) {
            applog::line(std::string("ошибка обновления подписки: ") + error.what());
            message = "Не удалось прочитать подписку. Попробуйте еще раз";
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = refreshVersions_.find(subId);
            if (it == refreshVersions_.end() || it->second != version) return;
            refreshVersions_.erase(it);
            refreshing_.erase(subId);
            if (succeeded) refreshErrors_.erase(subId);
            else if (!stopping_.load()) refreshErrors_[subId] = message;
        }
        applog::line("подписка обновлена: " + message);
        // фоновое обновление не дергает человека: он его не просил
        if (!quiet) say(message);
        afterProfileChange(profileChange, false);
        changed();
        // Человек только что добавил или обновил подписку руками: показываем задержки
        // сразу, а не после нажатия на секундомер. Автовыбору они тоже нужны.
        if (succeeded && !quiet) pingAll();
    })) {
        std::lock_guard<std::mutex> lock(mutex_);
        refreshVersions_.erase(subId);
        refreshing_.erase(subId);
    }
}

void AppModel::refreshAll() {
    std::vector<std::string> ids;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const Subscription& sub : state_.subscriptions) ids.push_back(sub.id);
    }
    for (const std::string& id : ids) refresh(id);
}

void AppModel::refreshStale() {
    // Раз в несколько часов панель успевает поменять список серверов, а человек об этом
    // не знает: у него просто перестает подключаться. Обновляем сами, молча.
    // Интервал берём у панели, если она его назвала, но не чаще раза в час.
    const long long now = clk::nowMs();

    std::vector<std::string> ids;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const Subscription& sub : state_.subscriptions) {
            const long long hours = sub.updateHours > 0 ? std::clamp(sub.updateHours, 1, 24) : 6;
            const long long maxAge = hours * 60 * 60 * 1000ll;
            if (sub.updatedAt <= 0 || now - sub.updatedAt > maxAge) ids.push_back(sub.id);
        }
    }
    for (const std::string& id : ids) refresh(id, true);
    prepareActiveIfStale();
}

std::string AppModel::deleteSubscription(const std::string& subId) {
    std::string name;
    bool profileOff = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto sub = std::find_if(state_.subscriptions.begin(), state_.subscriptions.end(),
                                [&subId](const Subscription& item) { return item.id == subId; });
        if (sub == state_.subscriptions.end()) return std::string();
        name = sub->name;

        Trash trash;
        trash.any = true;
        trash.hasSubscription = true;
        trash.subscriptionIndex = static_cast<size_t>(std::distance(state_.subscriptions.begin(), sub));
        trash.subscription = *sub;
        trash.selectedId = state_.selectedId;
        std::vector<Server> keep;
        keep.reserve(state_.servers.size());
        for (size_t i = 0; i < state_.servers.size(); ++i) {
            if (state_.servers[i].subscriptionId == subId) trash.servers.emplace_back(i, state_.servers[i]);
            else keep.push_back(state_.servers[i]);
        }
        state_.servers = std::move(keep);
        state_.subscriptions.erase(sub);
        // Профили маршрутов подписки уходят вместе с ней (как у Happ), но в корзину:
        // кнопка "Вернуть" вернёт и их.
        auto& profiles = state_.routing.profiles;
        for (auto it = profiles.begin(); it != profiles.end();) {
            if (it->subscriptionId != subId) {
                ++it;
                continue;
            }
            if (state_.routing.activeProfile == it->name) {
                trash.activeProfile = it->name;
                state_.routing.activeProfile.clear();
                profileOff = true;
            }
            trash.profiles.push_back(std::move(*it));
            it = profiles.erase(it);
        }
        trash_ = std::move(trash);

        refreshing_.erase(subId);
        refreshErrors_.erase(subId);
        refreshVersions_.erase(subId);
        pruneServersLocked();
        saveLocked();
    }
    if (profileOff) setNeedReconnect(true);
    changed();
    return name;
}

bool AppModel::renameSubscription(const std::string& subId, const std::string& name) {
    const std::string clean = ::text::trim(::text::sanitizeUtf8(name));
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto sub = std::find_if(state_.subscriptions.begin(), state_.subscriptions.end(),
                                [&subId](const Subscription& item) { return item.id == subId; });
        if (sub == state_.subscriptions.end()) return false;
        // Пустое имя возвращает подписке название от панели при следующем обновлении.
        sub->customName = !clean.empty();
        if (!clean.empty()) sub->name = clean.size() > 80 ? ::text::sanitizeUtf8(clean.substr(0, 80)) : clean;
        saveLocked();
    }
    changed();
    return true;
}

std::string AppModel::deleteServer(const std::string& id) {
    std::string name;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto server = std::find_if(state_.servers.begin(), state_.servers.end(),
                                   [&id](const Server& item) { return item.id == id; });
        if (server == state_.servers.end()) return std::string();
        name = server->name;
        Trash trash;
        trash.any = true;
        trash.selectedId = state_.selectedId;
        trash.servers.emplace_back(static_cast<size_t>(std::distance(state_.servers.begin(), server)), *server);
        state_.servers.erase(server);
        trash_ = std::move(trash);
        pruneServersLocked();
        saveLocked();
    }
    changed();
    return name;
}

bool AppModel::undoDelete() {
    bool reconnect = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!trash_.any) return false;
        Trash trash = std::move(trash_);
        trash_ = Trash();

        if (trash.hasSubscription &&
            std::none_of(state_.subscriptions.begin(), state_.subscriptions.end(),
                         [&trash](const Subscription& item) { return item.id == trash.subscription.id; })) {
            const size_t at = std::min(trash.subscriptionIndex, state_.subscriptions.size());
            state_.subscriptions.insert(state_.subscriptions.begin() + static_cast<std::ptrdiff_t>(at), trash.subscription);
        }
        // Индексы запомнены по возрастанию, поэтому вставка по порядку возвращает
        // каждую строку ровно на её место. Сервер, добавленный заново, не дублируем.
        std::unordered_set<std::string> present;
        for (const Server& server : state_.servers) present.insert(server.id);
        for (auto& [index, server] : trash.servers) {
            if (!present.insert(server.id).second) continue;
            const size_t at = std::min(index, state_.servers.size());
            state_.servers.insert(state_.servers.begin() + static_cast<std::ptrdiff_t>(at), std::move(server));
        }
        if (!trash.selectedId.empty() && state_.selectedId == kAutoServerId && trash.selectedId != kAutoServerId &&
            present.count(trash.selectedId)) {
            state_.selectedId = trash.selectedId;
        }
        // профили маршрутов подписки возвращаются вместе с ней, включённый — включённым
        for (RoutingProfile& profile : trash.profiles) {
            const bool known = std::any_of(state_.routing.profiles.begin(), state_.routing.profiles.end(),
                                           [&profile](const RoutingProfile& p) { return p.name == profile.name; });
            if (!known) state_.routing.profiles.push_back(std::move(profile));
        }
        if (!trash.activeProfile.empty() && state_.routing.activeProfile.empty() && state_.routing.profiles.size() > 0) {
            state_.routing.activeProfile = trash.activeProfile;
            if (!state_.routing.active()) state_.routing.activeProfile.clear();
            else reconnect = true;
        }

        if (trash.hasDomain) {
            std::vector<std::string>& list = trash.proxyList ? state_.routing.proxyDomains : state_.routing.directDomains;
            if (std::find(list.begin(), list.end(), trash.domain) == list.end()) {
                const size_t at = std::min(trash.domainIndex, list.size());
                list.insert(list.begin() + static_cast<std::ptrdiff_t>(at), trash.domain);
            }
            reconnect = true;
        }
        saveLocked();
    }
    if (reconnect) setNeedReconnect(true);
    else changed();
    return true;
}

bool AppModel::select(const std::string& id) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.selectedId == id) return false;
        if (id != kAutoServerId && std::none_of(state_.servers.begin(), state_.servers.end(),
                [&id](const Server& server) { return server.id == id && server.unsupported.empty(); })) return false;
        state_.selectedId = id;
        saveLocked();
    }
    setNeedReconnect(true);
    return true;
}

void AppModel::pingAll() {
    std::vector<Server> servers;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_.load() || state_.servers.empty()) return;
        if (pinging_) {
            // Идёт замер старого списка, а подписка уже принесла новые серверы:
            // перемерим ещё раз, когда текущий закончится.
            pingAgain_ = true;
            return;
        }
        pinging_ = true;
        servers = state_.servers;
    }
    changed();

    if (!post([this, servers = std::move(servers)] {
        auto lastUpdate = std::chrono::steady_clock::now();
        std::mutex resultMutex;
        try {
            auto record = [this, &lastUpdate, &resultMutex](const std::string& id, int ms) {
                bool notify = false;
                {
                    std::lock_guard<std::mutex> guard(resultMutex);
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (stopping_.load()) return;
                    pings_[id] = ms;
                    auto now = std::chrono::steady_clock::now();
                    if (now - lastUpdate >= std::chrono::milliseconds(80)) {
                        lastUpdate = now;
                        notify = true;
                    }
                }
                if (notify) changed();
            };
            delaytest::run(servers, record, [&](const std::vector<Server>& unavailable) {
                for (const Server& server : unavailable) record(server.id, 0);
            }, &stopping_);
            auto addresses = net::rememberedServers();
            {
                std::lock_guard<std::mutex> lock(mutex_);
                serverAddresses_ = std::move(addresses);
            }
        } catch (const std::exception& error) {
            applog::line(std::string("ошибка проверки серверов: ") + error.what());
            say("Не удалось проверить все серверы");
        }
        bool again = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pruneServersLocked();
            pinging_ = false;
            again = std::exchange(pingAgain_, false) && !stopping_.load();
        }
        changed();
        if (again) pingAll();
    }, true)) {
        std::lock_guard<std::mutex> lock(mutex_);
        pinging_ = false;
    }
}

void AppModel::pingOne(const std::string& id) {
    Server server;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = std::find_if(state_.servers.begin(), state_.servers.end(), [&id](const Server& s) { return s.id == id; });
        if (stopping_.load() || it == state_.servers.end()) return;
        server = *it;
        pings_.erase(id);   // "—" на время замера, а не старая цифра
    }
    changed();
    post([this, server] {
        auto record = [this](const std::string& serverId, int ms) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (stopping_.load()) return;
                pings_[serverId] = ms;
            }
            changed();
        };
        delaytest::run({ server }, record, [&](const std::vector<Server>& unavailable) {
            for (const Server& item : unavailable) record(item.id, 0);
        }, &stopping_);
    }, true);
}

void AppModel::checkWhereAmI() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (checkingWhere_) return;
        checkingWhere_ = true;
        whereAmI_.clear();
    }
    changed();

    if (!post([this] {
        whoami::Where where = whoami::check(&stopping_);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            checkingWhere_ = false;
            if (stopping_.load()) return;
            whereAmI_ = where.ok ? (where.country.empty() ? where.ip : where.ip + " · " + where.country)
                                 : where.error;
        }
        changed();
    })) {
        std::lock_guard<std::mutex> lock(mutex_);
        checkingWhere_ = false;
    }
}

std::string AppModel::whereAmI() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return whereAmI_;
}

bool AppModel::checkingWhere() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return checkingWhere_;
}

void AppModel::checkUpdate(bool manual) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (checkingUpdate_) return;
        checkingUpdate_ = true;
    }
    if (!post([this, manual] {
        update::Info info = update::check(install::kVersion, &stopping_);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            checkingUpdate_ = false;
            if (stopping_.load()) return;
            if (update::recordCheck(updateInfo_, info)) {
                // Начатая загрузка больше не может вернуть старое предложение.
                ++updateRevision_;
                updateStaged_.clear();
            }
        }
        if (manual) {
            if (const char* message = update::manualCheckMessage(info.state)) say(message);
        }
        changed();
    })) {
        std::lock_guard<std::mutex> lock(mutex_);
        checkingUpdate_ = false;
    }
}

std::string AppModel::updateNotes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return updateInfo_.notes;
}

int AppModel::updateProgress() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return updateProgress_;
}

std::wstring AppModel::updateStaged() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return updateStaged_;
}

AppModel::PreparedUpdate AppModel::preparedUpdate() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return {updateStaged_, updateInfo_.version, updateRevision_};
}

AppModel::InstallResult AppModel::launchPreparedUpdate(const PreparedUpdate& expected, bool reconnect) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_.load() || expected.path.empty() || expected.path != updateStaged_ ||
        expected.revision != updateRevision_ || expected.version != updateInfo_.version) return InstallResult::Stale;
    return updater::launchInstall(expected.path, reconnect) ? InstallResult::Started : InstallResult::Failed;
}

void AppModel::downloadUpdate() {
    update::Info info;
    std::uint64_t revision = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_.load() || !updateInfo_.found || updateProgress_ >= 0 || !updateStaged_.empty()) return;
        info = updateInfo_;
        revision = updateRevision_;
        updateProgress_ = 0;
    }
    if (updateWorker_.joinable()) updateWorker_.join();
    changed();
    try {
        updateWorker_ = std::thread([this, info, revision] {
            int lastShown = -1;
            const updater::Prepared prepared = updater::prepare(info, &stopping_, [&](int percent) {
                if (percent == lastShown) return;
                lastShown = percent;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (revision != updateRevision_) return;
                    updateProgress_ = percent;
                }
                changed();
            });
            bool stillOffered = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                stillOffered = revision == updateRevision_;
                updateProgress_ = -1;
                if (prepared.ok && stillOffered) updateStaged_ = prepared.stagedDir;
            }
            if (!prepared.ok && stillOffered && !stopping_.load()) {
                applog::line("обновление не подготовлено: " + prepared.error);
                say(prepared.error);
            }
            changed();
        });
    } catch (const std::exception&) {
        std::lock_guard<std::mutex> lock(mutex_);
        updateProgress_ = -1;
    }
}

std::string AppModel::updateVersion() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return updateInfo_.version;
}

std::string AppModel::updateUrl() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return updateInfo_.url;
}

void AppModel::toggleFavorite(const std::string& id) {
    if (id.empty()) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = state_.favorites.find(id);
        if (it == state_.favorites.end()) state_.favorites.insert(id);
        else state_.favorites.erase(it);
        saveLocked();
    }
    changed();
}

void AppModel::setSort(ServerSort sort) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.settings.sort == sort) return;
        state_.settings.sort = sort;
        saveLocked();
    }
    // это только про вид списка, переподключаться незачем
    changed();
}

void AppModel::setTheme(const std::string& key) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.settings.theme == key) return;
        state_.settings.theme = key;
        saveLocked();
    }
    // оформление туннеля не касается
    changed();
}

void AppModel::setThemeMotion(bool on) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.settings.themeMotion == on) return;
        state_.settings.themeMotion = on;
        saveLocked();
    }
    changed();
}

void AppModel::rememberConnected(const std::string& id) {
    if (id.empty()) return;
    // Туннель поднялся: базы профиля, которые не скачались напрямую (GitHub из РФ открывается
    // не везде), теперь пойдут через него.
    bool retry = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const RoutingProfile* profile = state_.routing.active();
        if (profile) {
            auto status = profileStatus_.find(profile->name);
            retry = status == profileStatus_.end() || !status->second.ready;
        }
    }
    if (retry) prepareActiveIfStale();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.lastConnectedId == id) return;
        state_.lastConnectedId = id;
        saveLocked();
    }
    changed();
}

void AppModel::setNeedReconnect(bool on) {
    needReconnect_.store(on);
    changed();
}

void AppModel::setAppMode(AppMode mode) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.routing.appMode == mode) return;
        state_.routing.appMode = mode;
        saveLocked();
    }
    setNeedReconnect(true);
}

void AppModel::setSiteMode(SiteMode mode) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.routing.siteMode == mode) return;
        state_.routing.siteMode = mode;
        saveLocked();
    }
    setNeedReconnect(true);
}

void AppModel::toggleApp(const std::string& exe) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<std::string>& apps = state_.routing.apps;
        auto it = std::find(apps.begin(), apps.end(), exe);
        if (it == apps.end()) apps.push_back(exe);
        else apps.erase(it);
        std::sort(apps.begin(), apps.end());
        saveLocked();
    }
    setNeedReconnect(true);
}

bool AppModel::addDomain(const std::string& domain) {
    std::string clean;
    if (!SingBoxConfig::cleanDomain(domain, clean)) {
        say("Не похоже на адрес сайта");
        return false;
    }
    bool duplicate = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<std::string>& list = state_.routing.sites();
        duplicate = std::find(list.begin(), list.end(), clean) != list.end();
        if (!duplicate) {
            list.push_back(clean);
            saveLocked();
        }
    }
    if (duplicate) {
        say("Такой сайт уже есть");
        return false;
    }
    setNeedReconnect(true);
    return true;
}

int AppModel::addDomains(const std::string& text) {
    std::vector<std::string> found;
    std::string piece;
    auto flush = [&] {
        std::string clean;
        if (!piece.empty() && SingBoxConfig::cleanDomain(piece, clean) &&
            std::find(found.begin(), found.end(), clean) == found.end()) found.push_back(clean);
        piece.clear();
    };
    for (char c : text) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ',' || c == ';') flush();
        else piece.push_back(c);
    }
    flush();
    if (found.empty()) {
        say("Не похоже на адреса сайтов");
        return 0;
    }
    int added = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<std::string>& list = state_.routing.sites();
        for (const std::string& domain : found) {
            if (std::find(list.begin(), list.end(), domain) != list.end()) continue;
            list.push_back(domain);
            ++added;
        }
        if (added > 0) saveLocked();
    }
    if (added == 0) {
        say(found.size() == 1 ? "Такой сайт уже есть" : "Все эти сайты уже в списке");
        return 0;
    }
    if (found.size() > 1) say("Добавлено сайтов: " + std::to_string(added));
    setNeedReconnect(true);
    return added;
}

bool AppModel::removeDomain(const std::string& domain) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<std::string>& list = state_.routing.sites();
        auto it = std::find(list.begin(), list.end(), domain);
        if (it == list.end()) return false;
        Trash trash;
        trash.any = true;
        trash.hasDomain = true;
        trash.proxyList = state_.routing.siteMode == SiteMode::Only;
        trash.domainIndex = static_cast<size_t>(std::distance(list.begin(), it));
        trash.domain = *it;
        list.erase(it);
        trash_ = std::move(trash);
        saveLocked();
    }
    setNeedReconnect(true);
    return true;
}

void AppModel::setBypassBanks(bool on) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.routing.bypassBanks == on) return;
        state_.routing.bypassBanks = on;
        saveLocked();
    }
    setNeedReconnect(true);
}

void AppModel::setDirectRuSites(bool on) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.routing.directRuSites == on) return;
        state_.routing.directRuSites = on;
        saveLocked();
    }
    setNeedReconnect(true);
}

void AppModel::setYamikoViaVpn(bool on) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.routing.yamikoViaVpn == on) return;
        state_.routing.yamikoViaVpn = on;
        saveLocked();
    }
    setNeedReconnect(true);
}

AppModel::ProfileChange AppModel::applyProfileLocked(const routing::Link& link, const std::string& subId, bool userAction) {
    ProfileChange change;
    Routing& rules = state_.routing;
    if (link.action == ::routing::LinkAction::Off) {
        // happ://routing/off: провайдер просит выключить маршруты
        if (!rules.activeProfile.empty()) {
            rules.activeProfile.clear();
            change.activeChanged = true;
            change.turnedOff = true;
        }
        return change;
    }
    if (link.action == ::routing::LinkAction::None) return change;

    RoutingProfile incoming = link.profile;
    incoming.subscriptionId = subId;
    change.name = incoming.name;
    auto existing = std::find_if(rules.profiles.begin(), rules.profiles.end(),
                                 [&incoming](const RoutingProfile& p) { return p.name == incoming.name; });
    const bool fresh = existing == rules.profiles.end();
    if (fresh) {
        rules.profiles.push_back(incoming);
        change.updated = true;
    } else if (incoming.lastUpdated > existing->lastUpdated ||
               (incoming.lastUpdated == 0 && ::routing::toJson(incoming) != ::routing::toJson(*existing))) {
        // Как у Happ: тот же профиль обновляется, только если LastUpdated стал больше.
        // Без LastUpdated — если он правда другой.
        change.force = incoming.lastUpdated > existing->lastUpdated;
        *existing = incoming;
        change.updated = true;
    }
    const bool active = rules.activeProfile == incoming.name;
    if (link.action == ::routing::LinkAction::Activate && (change.updated || userAction)) {
        // onadd: включить сразу, даже если включён другой
        if (!active) {
            rules.activeProfile = incoming.name;
            change.activeChanged = true;
        }
    } else if (link.action == ::routing::LinkAction::Add && fresh && rules.activeProfile.empty()) {
        // add: первый профиль включается, когда соберутся его базы
        change.activateWhenReady = true;
    }
    if (change.updated && active) change.activeChanged = true;
    if (change.updated || change.activeChanged) saveLocked();
    return change;
}

void AppModel::afterProfileChange(const ProfileChange& change, bool userAction) {
    if (change.turnedOff) {
        applog::line("маршруты провайдера выключены");
        setNeedReconnect(true);
        if (userAction) say("Маршруты провайдера выключены");
        changed();
        return;
    }
    if (change.name.empty()) return;
    bool active = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        active = state_.routing.activeProfile == change.name;
    }
    if (change.updated) applog::line("профиль маршрутов «" + change.name + "» " + (change.force ? "обновлён" : "получен"));
    if (change.updated || change.activateWhenReady) prepareProfile(change.name, change.force, change.activateWhenReady);
    else if (active) prepareActiveIfStale();
    if (change.activeChanged) setNeedReconnect(true);
    if (userAction) {
        if (active) say("Профиль маршрутов «" + change.name + "» включён");
        else if (change.activateWhenReady) say("Профиль маршрутов «" + change.name + "» добавлен и включится, когда загрузятся списки");
        else if (change.updated) say("Профиль маршрутов «" + change.name + "» добавлен. Включить его можно в «Маршрутах»");
        else say("Такой профиль маршрутов уже есть");
    }
    changed();
}

void AppModel::prepareProfile(const std::string& name, bool force, bool activate) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (activate) pendingActivate_.insert(name);
        ProfileStatus& status = profileStatus_[name];
        if (status.preparing) return;
        status.preparing = true;
        status.error.clear();
    }
    changed();
    const bool queued = enqueue(Queue::Geo, [this, name, force] {
        RoutingProfile profile;
        bool exists = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const RoutingProfile& item : state_.routing.profiles) {
                if (item.name == name) {
                    profile = item;
                    exists = true;
                }
            }
            if (!exists) {
                profileStatus_.erase(name);
                pendingActivate_.erase(name);
                return;
            }
        }
        const geofiles::Result result = geofiles::prepare(profile, force, &stopping_);
        if (stopping_.load()) return;
        bool activated = false;
        bool active = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ProfileStatus& status = profileStatus_[name];
            status.preparing = false;
            status.ready = result.ok;
            status.error = result.error;
            status.missing = result.missing;
            const bool pending = pendingActivate_.erase(name) > 0;
            const bool stillThere = std::any_of(state_.routing.profiles.begin(), state_.routing.profiles.end(),
                                                [&name](const RoutingProfile& p) { return p.name == name; });
            if (result.ok && pending && stillThere && state_.routing.activeProfile.empty()) {
                state_.routing.activeProfile = name;
                saveLocked();
                activated = true;
            }
            active = state_.routing.activeProfile == name;
        }
        if (result.ok) {
            applog::line("профиль маршрутов «" + name + "»: списки собраны" +
                         (result.missing.empty() ? std::string() : ", нет в базе: " + std::to_string(result.missing.size())));
        } else {
            applog::line("профиль маршрутов «" + name + "»: " + result.error);
        }
        // свежие списки попадут в ядро только при переподключении
        if (result.ok && active) setNeedReconnect(true);
        if (activated) say("Профиль маршрутов «" + name + "» включён");
        changed();
    });
    if (!queued) {
        std::lock_guard<std::mutex> lock(mutex_);
        profileStatus_[name].preparing = false;
    }
}

void AppModel::prepareActiveIfStale() {
    std::string name;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const RoutingProfile* profile = state_.routing.active();
        if (!profile || profileStatus_[profile->name].preparing) return;
        name = profile->name;
    }
    // Проверка — чтение пары файлов, но и его не делаем в потоке окна.
    enqueue(Queue::Geo, [this, name] {
        RoutingProfile profile;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const RoutingProfile* active = state_.routing.active();
            if (!active || active->name != name) return;
            profile = *active;
        }
        if (geofiles::fresh(profile)) {
            bool changedStatus = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                ProfileStatus& status = profileStatus_[name];
                changedStatus = !status.ready;
                status.ready = true;
            }
            if (changedStatus) changed();
            return;
        }
        prepareProfile(name, false, false);
    });
}

void AppModel::setActiveProfile(const std::string& name) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool known = name.empty() || std::any_of(state_.routing.profiles.begin(), state_.routing.profiles.end(),
                                                       [&name](const RoutingProfile& p) { return p.name == name; });
        if (!known || state_.routing.activeProfile == name) return;
        state_.routing.activeProfile = name;
        saveLocked();
    }
    setNeedReconnect(true);
    changed();
    if (!name.empty()) prepareActiveIfStale();
}

void AppModel::deleteProfile(const std::string& name) {
    bool wasActive = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto& profiles = state_.routing.profiles;
        auto it = std::find_if(profiles.begin(), profiles.end(), [&name](const RoutingProfile& p) { return p.name == name; });
        // профиль подписки живёт вместе с ней: удалишь — придёт снова при обновлении
        if (it == profiles.end() || !it->subscriptionId.empty()) return;
        profiles.erase(it);
        wasActive = state_.routing.activeProfile == name;
        if (wasActive) state_.routing.activeProfile.clear();
        profileStatus_.erase(name);
        pendingActivate_.erase(name);
        saveLocked();
    }
    geofiles::remove(name);
    if (wasActive) setNeedReconnect(true);
    say("Профиль маршрутов «" + name + "» удалён");
    changed();
}

std::map<std::string, AppModel::ProfileStatus> AppModel::profileStatus() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return profileStatus_;
}

std::string AppModel::routeSite(const std::string& host, bool viaVpn) {
    const std::string site = SingBoxConfig::siteOf(host);
    if (site.empty()) return "У этого соединения нет имени сайта, правило по сайту к нему не применится";
    std::string message;
    bool changedRules = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        Routing& routing = state_.routing;
        // Правило для yamiko.ru стоит раньше всех списков: запись в список его не перебьёт,
        // и человек думал бы, что сайт пошёл напрямую.
        if (routing.yamikoViaVpn && std::any_of(SingBoxConfig::yamikoDomains().begin(), SingBoxConfig::yamikoDomains().end(),
                                                [&](const std::string& rule) { return SingBoxConfig::coveredBy(host, rule); })) {
            return viaVpn ? site + " и так всегда через VPN"
                          : site + " всегда идёт через VPN. Это выключается в «Маршрутах»";
        }
        const bool only = routing.siteMode == SiteMode::Only;
        std::vector<std::string>& list = routing.sites();
        // В обычном режиме список значит "мимо VPN", в режиме Only — "через VPN".
        // Добавляем, если человек просит то, что этот список и делает, иначе убираем.
        const bool add = only == viaVpn;
        if (add) {
            const bool covered = std::any_of(list.begin(), list.end(),
                                             [&](const std::string& rule) { return SingBoxConfig::coveredBy(site, rule); });
            if (!covered) {
                list.push_back(site);
                changedRules = true;
            }
            message = viaVpn ? site + " теперь через VPN" : site + " теперь напрямую";
        } else {
            const size_t before = list.size();
            list.erase(std::remove_if(list.begin(), list.end(),
                                      [&](const std::string& rule) { return SingBoxConfig::coveredBy(host, rule); }),
                       list.end());
            changedRules = list.size() != before;
            if (changedRules) message = viaVpn ? site + " снова через VPN" : site + " снова напрямую";
            else if (!only) message = site + " идёт напрямую по готовому набору. Наборы выключаются в «Маршрутах»";
            else message = site + " и так не в списке";
        }
        if (changedRules) saveLocked();
    }
    if (changedRules) setNeedReconnect(true);
    return message;
}

std::string AppModel::routeApp(const std::string& exe, bool viaVpn) {
    std::string name = ::text::lower(::text::trim(exe));
    if (name.empty()) return "Ядро не знает, какая программа открыла это соединение";
    bool changedRules = false;
    std::string message;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        Routing& routing = state_.routing;
        std::vector<std::string>& apps = routing.apps;
        const bool listed = std::find(apps.begin(), apps.end(), name) != apps.end();
        if (routing.appMode == AppMode::All) {
            if (viaVpn) return name + " и так идёт через VPN";
            // Старый список собирался для другого режима: включи мы исключения поверх
            // него, мимо VPN молча ушли бы и те программы. Тут решает сам человек.
            if (!apps.empty() && !listed) {
                return "В «Маршрутах» уже есть список программ. Включите там режим «Кроме выбранных»";
            }
            routing.appMode = AppMode::Except;
            if (!listed) apps.push_back(name);
            changedRules = true;
            message = name + " теперь мимо VPN. Список — в «Маршрутах»";
        } else {
            // Except: список — мимо VPN. Only: список — через VPN.
            const bool add = (routing.appMode == AppMode::Only) == viaVpn;
            if (add && !listed) apps.push_back(name);
            if (!add && listed) apps.erase(std::remove(apps.begin(), apps.end(), name), apps.end());
            changedRules = add != listed;
            std::sort(apps.begin(), apps.end());
            message = name + (viaVpn ? " теперь через VPN" : " теперь мимо VPN");
        }
        if (changedRules) saveLocked();
    }
    if (changedRules) setNeedReconnect(true);
    return message;
}

void AppModel::setIpv6(bool on) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.settings.ipv6 == on) return;
        state_.settings.ipv6 = on;
        saveLocked();
    }
    // включать нечего, если провайдер ipv6 не раздает: ядро все равно поднимет туннель
    // без него, и лучше сказать об этом сразу, чем оставить человека гадать
    if (on && !net::hasGlobalIpv6()) say("У этой сети нет IPv6, туннель поднимется без него");
    setNeedReconnect(true);
}

void AppModel::setTransport(Transport transport) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.settings.transport == transport) return;
        state_.settings.transport = transport;
        saveLocked();
    }
    setNeedReconnect(true);
}

void AppModel::setKillSwitch(bool on) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.settings.killSwitch == on) return;
        state_.settings.killSwitch = on;
        saveLocked();
    }
    // Фильтры должны действовать ещё до первого обрыва, поэтому новый режим
    // применяется целиком при следующем подключении.
    setNeedReconnect(true);
}

void AppModel::setFailover(bool on) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.settings.failover == on) return;
        state_.settings.failover = on;
        saveLocked();
    }
    // запасные серверы ядро получает при запуске
    setNeedReconnect(true);
}

void AppModel::setRelay(const std::string& serverId, const std::string& relayId) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (serverId.empty() || serverId == kAutoServerId || serverId == relayId) return;
        auto& relays = state_.settings.relays;
        if (relayId.empty()) {
            if (!relays.erase(serverId)) return;
        } else {
            auto it = relays.find(serverId);
            if (it != relays.end() && it->second == relayId) return;
            relays[serverId] = relayId;
        }
        saveLocked();
    }
    setNeedReconnect(true);
}

void AppModel::setOutboundInterface(const std::string& name) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.settings.outboundInterface == name) return;
        state_.settings.outboundInterface = name;
        saveLocked();
    }
    setNeedReconnect(true);
}

void AppModel::setDns(RemoteDns dns) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.settings.dns == dns) return;
        state_.settings.dns = dns;
        saveLocked();
    }
    setNeedReconnect(true);
}

bool AppModel::setCustomDns(const std::string& url) {
    HttpsEndpoint endpoint;
    if (!HttpsEndpoint::parse(url, endpoint)) {
        say("Укажите адрес вида https://dns.example/dns-query, без логина, ? и #");
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.settings.dns == RemoteDns::Custom && state_.settings.customDnsUrl == endpoint.url) return true;
        state_.settings.customDnsUrl = endpoint.url;
        state_.settings.dns = RemoteDns::Custom;
        saveLocked();
    }
    setNeedReconnect(true);
    return true;
}

void AppModel::setAutoConnect(bool on) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.settings.autoConnect == on) return;
        state_.settings.autoConnect = on;
        saveLocked();
    }
    changed();
}
