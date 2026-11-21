#pragma once

#include <string>

// Vinyl управляет системным прокси и сохраняет изменения, сделанные вне приложения.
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

struct Plan {
    enum class Action { Leave, Restore, Clear } action = Action::Leave;
    std::wstring server;
    std::wstring skip;
    bool enabled = false;
};

Plan plan(bool nowEnabled, const std::wstring& nowServer, const Saved& saved,
          int ownedPort = 0);

// адрес принадлежит нашему ядру (порт мог сдвинуться, если основной был занят)
bool ours(const std::wstring& server, int ownedPort = 0);

// Включаем прокси после готовности ядра, если системный адрес остался прежним.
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
