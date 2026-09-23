#pragma once

#include <string>

// Настройками Windows владеет Vinyl. Ядро только слушает localhost: иначе при
// закрытии оно выключает даже чужой прокси, назначенный пользователем позднее.
namespace sysproxy {

struct Session {
    int port = 0;
    std::wstring id;
    explicit operator bool() const { return port > 0 && !id.empty(); }
};

// что стояло в системе
struct Saved {
    bool enabled = false;
    std::wstring server;
    std::wstring skip;    // ProxyOverride: адреса в обход прокси
    bool valid = false;   // запись есть и ей можно верить
    int port = 0;        // конкретный порт сессии, которая сохранила запись
    bool restoring = false; // восстановление началось, но не все записи завершились
    std::wstring session;
    bool activating = false; // возможна частичная запись при включении
    bool activated = false;  // Vinyl включил этот адрес после готовности ядра
};

// Что делать с системными настройками. Решение отделено от реестра нарочно:
// проверять его на живой машине — это ронять человеку интернет ради теста.
struct Plan {
    enum class Action { Leave, Restore, Clear } action = Action::Leave;
    std::wstring server;
    std::wstring skip;
    bool enabled = false;
};

// nowServer — что прописано в системе прямо сейчас, saved — что мы запомнили до запуска
Plan plan(bool nowEnabled, const std::wstring& nowServer, const Saved& saved,
          int ownedPort = 0);

// адрес принадлежит нашему ядру (порт мог сдвинуться, если основной был занят)
bool ours(const std::wstring& server, int ownedPort = 0);

// Снимок до запуска ещё не разрешает менять Windows. Включение — только после
// подтверждения готовности ядра, если пользователь за это время не сменил прокси.
Session begin(int ownedPort);
bool activate(const Session& session);
bool restore(const Session& session = {});

class RegistryStore {
public:
    RegistryStore();
    // Изолированные интеграционные тесты используют собственную ветку HKCU.
    // Путь разрешён только внутри Software\\Vinyl\\Tests; Windows не уведомляем.
    static RegistryStore sandbox(const std::wstring& root);
    Session begin(int ownedPort);
    bool activate(const Session& session);
    bool restore(const Session& session = {});

private:
    RegistryStore(std::wstring settings, std::wstring backup, bool notify);
    std::wstring settings_;
    std::wstring backup_;
    bool notify_ = true;
};

} // namespace sysproxy
