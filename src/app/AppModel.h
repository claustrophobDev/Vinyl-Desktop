#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "data/Models.h"

// вся логика приложения без окон: серверы, подписки, пинг, настройки
// тяжелое (сеть, пинг) уходит в отдельные потоки, наружу дергается onChanged
class AppModel {
public:
    AppModel();
    ~AppModel();

    AppModel(const AppModel&) = delete;
    AppModel& operator=(const AppModel&) = delete;

    // звать пока окно еще живо: колбеки держат на него указатель
    void stop();

    void load();
    // зовется из любого потока, окно просто шлет себе сообщение и перерисовывается
    void onChanged(std::function<void()> callback);
    void onMessage(std::function<void(const std::string&)> callback);

    AppState state() const;
    std::map<std::string, int> pings() const;
    bool pinging() const;
    std::set<std::string> refreshing() const;

    // какой сервер реально пойдет в ядро: выбранный или лучший по пингу
    bool pickServer(Server& out) const;
    // Что отдать ядру целиком. На конкретном сервере это он один, на автовыборе —
    // лучшие по пингу, из которых ядро дальше выбирает само.
    std::vector<Server> pickGroup(size_t limit) const;
    bool findServer(const std::string& id, Server& out) const;

    // перенос настроек файлом
    bool exportTo(const std::wstring& path);
    bool importFrom(const std::wstring& path);

    // серверы
    void addFromText(const std::string& text);
    void deleteServer(const std::string& id);
    void select(const std::string& id);
    void toggleFavorite(const std::string& id);
    void setSort(ServerSort sort);
    void pingAll();
    // туннель поднялся: запоминаем на чем, чтобы автовыбор не начинал с нуля
    void rememberConnected(const std::string& id);

    // подписки
    // quiet: обновление по таймеру, без всплывающих сообщений
    void refresh(const std::string& subId, bool quiet = false);
    void refreshAll();
    // обновляет только те, что давно не обновлялись. зовется на старте и по таймеру
    void refreshStale();
    void deleteSubscription(const std::string& subId);

    // маршруты
    void setAppMode(AppMode mode);
    void setSiteMode(SiteMode mode);
    void toggleApp(const std::string& exe);
    bool addDomain(const std::string& domain);
    void removeDomain(const std::string& domain);
    void setBypassBanks(bool on);
    void setDirectRuSites(bool on);

    // настройки
    void setTransport(Transport transport);
    void setIpv6(bool on);
    void setKillSwitch(bool on);
    void setDns(RemoteDns dns);
    bool setCustomDns(const std::string& url);
    void setOutboundInterface(const std::string& name);
    void setAutoConnect(bool on);

    // "а точно ли работает": спрашиваем внешний сервис, откуда нас видно.
    // только по нажатию человека, сами не ходим
    void checkWhereAmI();
    std::string whereAmI() const;
    bool checkingWhere() const;

    // проверка новой версии на гитхабе, результат забирают геттерами ниже
    void checkUpdate();
    std::string updateVersion() const;
    std::string updateUrl() const;

    // после смены маршрутов надо переподключиться чтобы применилось
    bool needReconnect() const { return needReconnect_.load(); }
    void setNeedReconnect(bool on);

private:
    // пинг не должен ждать медленную подписку, а запись на диск — ни то ни другое
    bool post(std::function<void()> job, bool pingJob = false);
    void worker(bool pingJobs);
    void saveWorker();

    void changed();
    void say(const std::string& message);
    void saveLocked();
    void pruneServersLocked();
    // добавляет разобранные серверы, возвращает сколько новых
    int mergeServers(const std::vector<Server>& servers, const std::string& subId);

    mutable std::mutex mutex_;
    AppState state_;
    std::map<std::string, int> pings_;
    std::set<std::string> refreshing_;
    std::map<std::string, uint64_t> refreshVersions_;
    uint64_t nextRefresh_ = 0;
    bool pinging_ = false;
    bool savePending_ = false;
    std::atomic<bool> needReconnect_{ false };

    std::string whereAmI_;
    bool checkingWhere_ = false;
    std::string updateVersion_;
    std::string updateUrl_;

    std::function<void()> onChanged_;
    std::function<void(const std::string&)> onMessage_;

    std::thread worker_;
    std::thread pingWorker_;
    std::thread saveWorker_;
    std::mutex queueMutex_;
    std::condition_variable queueReady_;
    std::condition_variable saveReady_;
    std::deque<std::function<void()>> queue_;
    std::deque<std::function<void()>> pingQueue_;
    std::atomic<bool> stopping_{ false };
};
