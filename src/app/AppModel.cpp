#include "app/AppModel.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "app/Install.h"
#include "app/Log.h"
#include "core/Clock.h"
#include "core/Errors.h"
#include "core/LinkParser.h"
#include "core/ProxyUri.h"
#include "core/SingBoxConfig.h"
#include "core/Text.h"
#include "data/Storage.h"
#include "net/Http.h"
#include "net/Host.h"
#include "net/Ping.h"
#include "net/Update.h"
#include "net/Whoami.h"

namespace {

// заголовок вида: upload=123; download=456; total=789; expire=1700000000
std::map<std::string, long long> parseUserInfo(const std::string& header) {
    std::map<std::string, long long> out;
    for (const std::string& part : text::split(header, ';')) {
        std::string key = text::lower(text::trim(text::before(part, "=", part)));
        std::string value = text::trim(text::after(part, "=", ""));
        if (key.empty() || value.empty()) continue;
        out[key] = std::max(0ll, text::toLong(value, 0));
    }
    return out;
}

std::string parseTitle(const std::string& header) {
    std::string value = text::trim(header);
    if (value.empty()) return std::string();
    if (text::startsWith(value, "base64:")) {
        std::string decoded;
        if (text::fromBase64(value.substr(7), decoded)) return text::trim(text::sanitizeUtf8(decoded));
    }
    return text::sanitizeUtf8(value);
}

bool looksLikeSubscription(const std::string& line) {
    std::string lower = text::lower(line);
    return text::startsWith(lower, "http://") || text::startsWith(lower, "https://");
}

} // namespace

AppModel::AppModel() {
    try {
        worker_ = std::thread(&AppModel::worker, this, false);
        pingWorker_ = std::thread(&AppModel::worker, this, true);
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
    }
    queueReady_.notify_all();
    saveReady_.notify_all();
    if (worker_.joinable()) worker_.join();
    if (pingWorker_.joinable()) pingWorker_.join();
    if (saveWorker_.joinable()) saveWorker_.join();

    // поток встал, значит никто больше не позовет колбеки, можно спокойно их убрать
    std::lock_guard<std::mutex> lock(mutex_);
    onChanged_ = nullptr;
    onMessage_ = nullptr;
    refreshing_.clear();
    refreshVersions_.clear();
    pinging_ = false;
}

bool AppModel::post(std::function<void()> job, bool pingJob) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (stopping_.load()) return false;
        (pingJob ? pingQueue_ : queue_).push_back(std::move(job));
    }
    queueReady_.notify_all();
    return true;
}

void AppModel::worker(bool pingJobs) {
    auto& jobs = pingJobs ? pingQueue_ : queue_;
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
    AppState loaded = Storage::load();
    std::lock_guard<std::mutex> lock(mutex_);
    state_ = std::move(loaded);
    pruneServersLocked();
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

bool AppModel::importFrom(const std::wstring& path) {
    AppState loaded;
    if (!Storage::loadFrom(path, loaded)) {
        say("Это не похоже на файл настроек Vinyl");
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        state_ = std::move(loaded);
        pruneServersLocked();
        saveLocked();
    }
    // серверы и правила сменились целиком, старый туннель к ним отношения не имеет
    setNeedReconnect(true);
    say("Настройки восстановлены");
    changed();
    return true;
}

void AppModel::addFromText(const std::string& text) {
    std::string body = ::text::trim(text);
    if (body.empty()) {
        say("В буфере обмена ничего нет");
        return;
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
    uint64_t version = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_.load() || refreshing_.count(subId) > 0) return;
        for (const Subscription& sub : state_.subscriptions) {
            if (sub.id == subId) {
                url = sub.url;
                break;
            }
        }
        if (url.empty()) return;
        refreshing_.insert(subId);
        version = ++nextRefresh_;
        refreshVersions_[subId] = version;
    }
    changed();

    if (!post([this, subId, url, version, quiet] {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = refreshVersions_.find(subId);
            if (stopping_.load() || it == refreshVersions_.end() || it->second != version) return;
        }
        std::string message;
        try {
            http::Response response = http::get(url, &stopping_, 20000, http::RequestProfile::Subscription);
            if (!response.ok) {
                message = response.error;
            } else {
                std::vector<Server> servers = LinkParser::parseSubscription(response.body, subId);
                if (servers.empty()) {
                    message = "В подписке нет поддерживаемых серверов";
                } else {
                    auto info = parseUserInfo(response.headers["subscription-userinfo"]);
                    std::string title = parseTitle(response.headers["profile-title"]);
                    std::lock_guard<std::mutex> lock(mutex_);
                    auto pending = refreshVersions_.find(subId);
                    auto sub = std::find_if(state_.subscriptions.begin(), state_.subscriptions.end(),
                        [&subId](const Subscription& item) { return item.id == subId; });
                    // ответ старого запроса не должен возвращать удаленную подписку
                    if (stopping_.load() || pending == refreshVersions_.end() ||
                        pending->second != version || sub == state_.subscriptions.end()) return;

                    std::erase_if(state_.servers, [&subId](const Server& server) {
                        return server.subscriptionId == subId;
                    });
                    mergeServers(servers, subId);
                    pruneServersLocked();
                    sub->updatedAt = clk::nowMs();
                    if (!title.empty()) sub->name = title;
                    sub->uploadBytes = info["upload"];
                    sub->downloadBytes = info["download"];
                    sub->totalBytes = info["total"];
                    constexpr long long maxExpire = (std::numeric_limits<long long>::max)() / 1000;
                    sub->expireAt = std::clamp(info["expire"], 0ll, maxExpire) * 1000;
                    saveLocked();
                    message = "Обновлено серверов: " + std::to_string(servers.size());
                }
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
        }
        applog::line("подписка обновлена: " + message);
        // фоновое обновление не дергает человека: он его не просил
        if (!quiet) say(message);
        changed();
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
    const long long maxAge = 6 * 60 * 60 * 1000ll;
    const long long now = clk::nowMs();

    std::vector<std::string> ids;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const Subscription& sub : state_.subscriptions) {
            if (sub.updatedAt <= 0 || now - sub.updatedAt > maxAge) ids.push_back(sub.id);
        }
    }
    for (const std::string& id : ids) refresh(id, true);
}

void AppModel::deleteSubscription(const std::string& subId) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<Server> keep;
        for (const Server& s : state_.servers) {
            if (s.subscriptionId != subId) keep.push_back(s);
        }
        state_.servers = keep;

        std::vector<Subscription> subs;
        for (const Subscription& sub : state_.subscriptions) {
            if (sub.id != subId) subs.push_back(sub);
        }
        state_.subscriptions = subs;
        refreshing_.erase(subId);
        refreshVersions_.erase(subId);
        pruneServersLocked();
        saveLocked();
    }
    changed();
}

void AppModel::deleteServer(const std::string& id) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<Server> keep;
        for (const Server& s : state_.servers) {
            if (s.id != id) keep.push_back(s);
        }
        state_.servers = keep;
        pruneServersLocked();
        saveLocked();
    }
    changed();
}

void AppModel::select(const std::string& id) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_.selectedId == id) return;
        if (id != kAutoServerId && std::none_of(state_.servers.begin(), state_.servers.end(),
                [&id](const Server& server) { return server.id == id && server.unsupported.empty(); })) return;
        state_.selectedId = id;
        saveLocked();
    }
    setNeedReconnect(true);
}

void AppModel::pingAll() {
    std::vector<Server> servers;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_.load() || pinging_ || state_.servers.empty()) return;
        pinging_ = true;
        servers = state_.servers;
    }
    changed();

    if (!post([this, servers = std::move(servers)] {
        auto lastUpdate = std::chrono::steady_clock::now();
        try {
            ping::all(servers, [this, &lastUpdate](std::string id, int ms) {
                bool notify = false;
                {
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
            }, &stopping_);
        } catch (const std::exception& error) {
            applog::line(std::string("ошибка проверки серверов: ") + error.what());
            say("Не удалось проверить все серверы");
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pruneServersLocked();
            pinging_ = false;
        }
        changed();
    }, true)) {
        std::lock_guard<std::mutex> lock(mutex_);
        pinging_ = false;
    }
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

void AppModel::checkUpdate() {
    post([this] {
        update::Info info = update::check(install::kVersion, &stopping_);
        if (!info.found) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_.load()) return;
            updateVersion_ = info.version;
            updateUrl_ = info.url;
        }
        changed();
    });
}

std::string AppModel::updateVersion() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return updateVersion_;
}

std::string AppModel::updateUrl() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return updateUrl_;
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

void AppModel::rememberConnected(const std::string& id) {
    if (id.empty()) return;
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
        std::vector<std::string>& list = state_.routing.directDomains;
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

void AppModel::removeDomain(const std::string& domain) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<std::string>& list = state_.routing.directDomains;
        list.erase(std::remove(list.begin(), list.end(), domain), list.end());
        saveLocked();
    }
    setNeedReconnect(true);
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
