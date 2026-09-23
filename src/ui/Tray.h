#pragma once

#include <windows.h>

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "data/Models.h"

namespace tray {

enum class Action { Open, Toggle, Servers, Exit, SelectServer };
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
    std::wstring toggleLabel;
    bool toggleEnabled = false;
    std::vector<ServerItem> servers;
    std::wstring fallbackServer;
};

// Отбор отделён от Win32: одинаково проверяем пустую подписку, занятое подключение
// и большие списки, не открывая настоящее меню на рабочем столе.
Menu makeMenu(const AppState& state, const std::map<std::string, int>& pings,
              bool on, bool busy, const Server* picked);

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
    void notify(const std::wstring& title, const std::wstring& text);
    bool handleMessage(UINT message, LPARAM parameter);

private:
    void add();
    void showMenu();
    HWND owner_ = nullptr;
    HINSTANCE instance_ = nullptr;
    UINT callbackMessage_ = 0;
    bool added_ = false;
    std::wstring tip_ = L"Vinyl — не подключено";
    MenuProvider menu_;
    CommandHandler command_;
};

} // namespace tray
