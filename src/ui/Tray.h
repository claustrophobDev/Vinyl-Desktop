#pragma once

#include <windows.h>

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "data/Models.h"

namespace tray {

enum class Action { Open, Toggle, Servers, Exit, SelectServer, Mini, RunOnce, Wifi, Stream };
struct Command {
    Action action = Action::Open;
    std::string serverId;
};

struct ServerItem {
    std::string id;
    std::wstring label;
    bool selected = false;
};

struct Menu {
    // первая строка меню, некликабельная: "Подключено · Amsterdam · 84 мс"
    std::wstring status;
    std::wstring toggleLabel;
    bool toggleEnabled = false;
    std::vector<ServerItem> servers;
    std::wstring fallbackServer;
};

// Отбор отделён от Win32: одинаково проверяем пустую подписку, занятое подключение
// и большие списки, не открывая настоящее меню на рабочем столе.
Menu makeMenu(const AppState& state, const std::map<std::string, int>& pings,
              bool on, bool busy, const Server* picked);
std::optional<Command> pickServer(HWND owner, const Menu& state, POINT anchor);

// Что показывает значок. По одинаковой иконке было не понять, включён ли VPN,
// не открывая окно, а это первый вопрос к любому клиенту в трее.
enum class State { Off, Busy, On, Warning };

class Icon {
public:
    using MenuProvider = std::function<Menu()>;
    using CommandHandler = std::function<void(const Command&)>;
    ~Icon();
    Icon() = default;
    Icon(const Icon&) = delete;
    Icon& operator=(const Icon&) = delete;

    void install(HWND owner, HINSTANCE instance, UINT callbackMessage,
                 MenuProvider menu, CommandHandler command);
    void remove();
    void setTip(const std::wstring& text);
    void setState(State state);
    void setPrivate(bool enabled);
    void notify(const std::wstring& title, const std::wstring& text);
    bool handleMessage(UINT message, LPARAM parameter);

private:
    void add();
    void showMenu();
    HICON iconFor(State state);
    void dropIcons();
    HWND owner_ = nullptr;
    HINSTANCE instance_ = nullptr;
    UINT callbackMessage_ = 0;
    bool added_ = false;
    bool private_ = false;
    State state_ = State::Off;
    // иконки собираются один раз на состояние и размер системного значка
    HICON icons_[4] = {};
    int iconSize_ = 0;
    std::wstring tip_ = L"Vinyl — не подключено";
    MenuProvider menu_;
    CommandHandler command_;
};

} // namespace tray
