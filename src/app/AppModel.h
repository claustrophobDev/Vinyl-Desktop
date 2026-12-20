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

#include "core/RoutingProfile.h"
#include "data/Models.h"
#include "net/Update.h"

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
    // Что сказать человеку про загрузку: файл настроек мог оказаться повреждённым.
    // Отдаётся один раз, пусто если всё прочиталось как обычно.
    std::string takeLoadNotice();
    // зовется из любого потока, окно просто шлет себе сообщение и перерисовывается
    void onChanged(std::function<void()> callback);
    void onMessage(std::function<void(const std::string&)> callback);

    AppState state() const;
    std::map<std::string, int> pings() const;
    bool pinging() const;
    std::set<std::string> refreshing() const;
    // Почему подписка не обновилась в последний раз. Висит до первого удачного обновления:
    // фоновое обновление молчит, и без этого человек не узнал бы, что панель отвечает 403.
    std::map<std::string, std::string> refreshErrors() const;

    // какой сервер реально пойдет в ядро: выбранный или лучший по пингу
    bool pickServer(Server& out) const;
    // Что отдать ядру целиком. На конкретном сервере это он один, на автовыборе —
    // лучшие по пингу, из которых ядро дальше выбирает само.
    std::vector<Server> pickGroup(size_t limit) const;
    bool findServer(const std::string& id, Server& out) const;

    // перенос настроек файлом
    bool exportTo(const std::wstring& path);
    // Прочитать файл и проверить, что он наш, ничего не меняя: окно сначала показывает,
    // что в нём, и спрашивает. why — почему файл не подошёл.
    static bool readBackup(const std::wstring& path, AppState& out, std::string& why);
    // Заменить всё содержимым файла. Прежнее состояние держим до следующей замены:
    // undoRestore() возвращает всё как было.
    void restoreFrom(AppState state);
    bool undoRestore();
    // прочитать и сразу заменить — для тестов и случаев без вопроса
    bool importFrom(const std::wstring& path);

    // серверы
    void addFromText(const std::string& text);
    // Удаление подписки, сервера и сайта можно отменить, пока не удалили следующее.
    // Возвращают имя удалённого для сообщения, пусто если удалять было нечего.
    std::string deleteServer(const std::string& id);
    bool undoDelete();
    // true если выбор правда сменился
    bool select(const std::string& id);
    void toggleFavorite(const std::string& id);
    void setSort(ServerSort sort);
    // оформление окна: ключ темы и движение в ней
    void setTheme(const std::string& key);
    void setThemeMotion(bool on);
    void pingAll();
    // один сервер, из его меню: не ждать, пока перемеряется вся подписка
    void pingOne(const std::string& id);
    // туннель поднялся: запоминаем на чем, чтобы автовыбор не начинал с нуля
    void rememberConnected(const std::string& id);

    // подписки
    // quiet: обновление по таймеру, без всплывающих сообщений
    void refresh(const std::string& subId, bool quiet = false);
    void refreshAll();
    // обновляет только те, что давно не обновлялись. зовется на старте и по таймеру
    void refreshStale();
    std::string deleteSubscription(const std::string& subId);
    // Своё название. Пустое — снова брать название у панели.
    bool renameSubscription(const std::string& subId, const std::string& name);

    // маршруты
    void setAppMode(AppMode mode);
    void setSiteMode(SiteMode mode);
    void toggleApp(const std::string& exe);
    bool addDomain(const std::string& domain);
    // Пачка сайтов через пробел, запятую или с новой строки: списки обычно копируют
    // из чата или заметок целиком. Возвращает, сколько добавилось.
    int addDomains(const std::string& text);
    bool removeDomain(const std::string& domain);
    void setBypassBanks(bool on);
    void setDirectRuSites(bool on);
    void setYamikoViaVpn(bool on);

    // Профили маршрутов провайдеров (формат Happ). Включить по имени, пусто — выключить.
    void setActiveProfile(const std::string& name);
    // Удалить профиль, добавленный руками. Профиль подписки уходит только вместе с ней.
    void deleteProfile(const std::string& name);
    // Что с базами профиля: качаются, готовы, не скачались, каких категорий нет.
    struct ProfileStatus {
        bool preparing = false;
        bool ready = false;
        std::string error;
        std::vector<std::string> missing;
    };
    std::map<std::string, ProfileStatus> profileStatus() const;
    // С экрана "Трафик": увидел соединение — одним нажатием поменял ему маршрут.
    // Возвращают, что сделали, человеческой фразой для сообщения.
    std::string routeSite(const std::string& host, bool viaVpn);
    std::string routeApp(const std::string& exe, bool viaVpn);

    // настройки
    void setTransport(Transport transport);
    void setIpv6(bool on);
    void setKillSwitch(bool on);
    void setFailover(bool on);
    void setDns(RemoteDns dns);
    bool setCustomDns(const std::string& url);
    void setOutboundInterface(const std::string& name);
    void setRelay(const std::string& serverId, const std::string& relayId);
    void setAutoConnect(bool on);

    // "а точно ли работает": спрашиваем внешний сервис, откуда нас видно.
    // только по нажатию человека, сами не ходим
    void checkWhereAmI();
    std::string whereAmI() const;
    bool checkingWhere() const;

    // проверка новой версии на гитхабе, результат забирают геттерами ниже
    // manual: человек нажал "проверить" — ему надо ответить, даже если нового нет
    void checkUpdate(bool manual = false);
    std::string updateVersion() const;
    std::string updateUrl() const;
    std::string updateNotes() const;
    // Скачать и проверить выпуск в фоне. Готовность — updateStaged() не пустой.
    void downloadUpdate();
    int updateProgress() const;         // -1 — не качаем, иначе проценты
    std::wstring updateStaged() const;  // папка новой версии, готовой к установке
    struct PreparedUpdate {
        std::wstring path;
        std::string version;
        std::uint64_t revision;
    };
    enum class InstallResult { Started, Stale, Failed };
    PreparedUpdate preparedUpdate() const;
    InstallResult launchPreparedUpdate(const PreparedUpdate& expected, bool reconnect);

    // после смены маршрутов надо переподключиться чтобы применилось
    bool needReconnect() const { return needReconnect_.load(); }
    void setNeedReconnect(bool on);

private:
    // пинг не должен ждать медленную подписку, а запись на диск — ни то ни другое.
    // Базы маршрутов качаются минутами — у них своя очередь.
    enum class Queue { Main, Ping, Geo };
    bool post(std::function<void()> job, bool pingJob = false);
    bool enqueue(Queue queue, std::function<void()> job);
    void worker(Queue queue);
    void saveWorker();

    // Профиль из ссылки или подписки. userAction — человек сам вставил ссылку: тогда
    // onadd включает профиль, даже если он уже был таким же. Под mutex_.
    struct ProfileChange {
        std::string name;
        bool updated = false;          // профиль новый или новее прежнего
        bool force = false;            // провайдер поднял LastUpdated: базы перекачать
        bool activeChanged = false;    // правила подключения поменялись
        bool activateWhenReady = false;
        bool turnedOff = false;
    };
    ProfileChange applyProfileLocked(const routing::Link& link, const std::string& subId, bool userAction);
    // после applyProfileLocked, уже без mutex_: базы, переподключение, сообщение
    void afterProfileChange(const ProfileChange& change, bool userAction);
    // собрать базы профиля в фоне; activate — включить, когда соберутся
    void prepareProfile(const std::string& name, bool force, bool activate);
    // включённый профиль без свежих баз — собрать
    void prepareActiveIfStale();

    void changed();
    void say(const std::string& message);
    void saveLocked();
    void pruneServersLocked();
    // добавляет разобранные серверы, возвращает сколько новых
    int mergeServers(const std::vector<Server>& servers, const std::string& subId);

    mutable std::mutex mutex_;
    AppState state_;
    std::map<std::string, int> pings_;
    ServerAddresses serverAddresses_;
    std::set<std::string> refreshing_;
    std::map<std::string, std::string> refreshErrors_;
    std::map<std::string, uint64_t> refreshVersions_;
    uint64_t nextRefresh_ = 0;
    bool pinging_ = false;
    bool pingAgain_ = false;
    bool savePending_ = false;
    std::atomic<bool> needReconnect_{ false };

    // Что удалили последним. Отмена кладёт всё на прежние места, а если список за это
    // время поменялся — в конец, но ничего не теряет и не дублирует.
    struct Trash {
        bool any = false;
        bool hasSubscription = false;
        size_t subscriptionIndex = 0;
        Subscription subscription;
        std::vector<std::pair<size_t, Server>> servers;
        std::string selectedId;
        bool hasDomain = false;
        // из какого списка сайт: режим могли переключить, пока висела кнопка отмены
        bool proxyList = false;
        size_t domainIndex = 0;
        std::string domain;
        // профили маршрутов удалённой подписки и какой из них был включён
        std::vector<RoutingProfile> profiles;
        std::string activeProfile;
    };
    Trash trash_;
    // состояние до восстановления из файла, для кнопки «Вернуть»
    AppState restoreUndo_;
    bool hasRestoreUndo_ = false;
    std::string loadNotice_;
    std::string whereAmI_;
    bool checkingWhere_ = false;
    update::Info updateInfo_;
    std::uint64_t updateRevision_ = 0;
    int updateProgress_ = -1;
    std::wstring updateStaged_;
    bool checkingUpdate_ = false;
    // загрузка обновления идёт минутами и не должна держать очередь подписок
    std::thread updateWorker_;

    std::function<void()> onChanged_;
    std::function<void(const std::string&)> onMessage_;

    std::map<std::string, ProfileStatus> profileStatus_;
    // профили, которые включатся, как только соберутся их базы (happ://routing/add)
    std::set<std::string> pendingActivate_;

    std::thread worker_;
    std::thread pingWorker_;
    std::thread geoWorker_;
    std::thread saveWorker_;
    std::mutex queueMutex_;
    std::condition_variable queueReady_;
    std::condition_variable saveReady_;
    std::deque<std::function<void()>> queue_;
    std::deque<std::function<void()>> pingQueue_;
    std::deque<std::function<void()>> geoQueue_;
    std::atomic<bool> stopping_{ false };
};
