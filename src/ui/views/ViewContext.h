#pragma once

#include <map>
#include <set>
#include <string>
#include <vector>

#include "app/Processes.h"
#include "data/Models.h"
#include "ui/Actions.h"
#include "ui/Painter.h"
#include "ui/Theme.h"
#include "ui/Widgets.h"
#include "vpn/Tunnel.h"
#include "vpn/Stats.h"

// Что с базами профиля маршрутов: качаются, собраны, не скачались.
struct ProfileView {
    bool preparing = false;
    bool ready = false;
    std::string error;
    size_t missing = 0;   // сколько категорий профиля нет в базе провайдера
};

// все что нужно экрану для отрисовки, менять состояние он не умеет
struct ViewContext {
    Painter& p;
    Ui& ui;

    const AppState& state;
    const std::map<std::string, int>& pings;
    const std::set<std::string>& refreshing;
    const std::vector<processes::Item>& apps;
    const std::vector<std::wstring>& logLines;
    const std::wstring& vpnError;
    const std::wstring& appSearch;
    const std::wstring& serverSearch;
    // пусто, если на гитхабе нет версии новее нашей
    const std::wstring& updateVersion;
    // ответ на "откуда меня видно": адрес и страна, либо пусто пока не спрашивали
    const std::wstring& whereAmI;
    // на автовыборе — имя сервера, который ядро держит прямо сейчас
    const std::wstring& activeServer;
    const TrafficStats& stats;
    // живые соединения, снимок обновляется раз в секунду
    const std::vector<LiveConnection>& connections;

    const Server* server;        // выбранный или лучший по пингу, бывает и пусто
    D2D1_RECT_F* editRect;       // сюда экран кладет место под системное поле ввода

    VpnState vpn;
    bool pinging;
    bool needReconnect;
    // не дали прав администратора: предлагаем режим, которому они не нужны
    bool proxyHint;
    bool checkingWhere;
    int logSource;   // 0 — журнал ядра, 1 — свой
    bool autostart;
    bool editingAdd;
    bool editingDomain;
    int editAction;                  // какое поле сейчас в фокусе, ActNone если никакое
    const std::wstring& editValue;   // что в нем набрано
    const w::FieldEdit& editState;   // каретка и выделение
    float scroll;
    float angle;
    bool appsLoading;
    bool checkingConnection = false;
    size_t connectionCheckCount = 0;
    bool canStopRecovery = false;
    // Настоящая проверка связи: запрос через туннель до сайта-пробника.
    // Задержка в миллисекундах, 0 пока не мерили.
    int latency = 0;
    // ядро живо, но через сервер ничего не проходит — самое коварное состояние VPN
    bool unreachable = false;
    // на автовыборе ядро само перейдёт на живой сервер, на одиночном нужен человек
    bool autoSelect = false;
    // обновление: -1 не качаем, иначе проценты; ready — скачано, проверено, ждёт перезапуска
    int updateProgress = -1;
    bool updateReady = false;
    // журнал прокручивается сам по себе, независимо от страницы
    float logScroll = 0.f;
    // почему подписка не обновилась в последний раз, по id подписки
    const std::map<std::string, std::string>* refreshErrors = nullptr;
    // профили маршрутов по имени; nullptr — ничего не известно
    const std::map<std::string, ProfileView>* profiles = nullptr;
    // Время сцены для превью темы.
    float time = 0.f;
    bool stream = false;
    bool trafficGuardVerified = false;
};

inline std::wstring statusText(VpnState vpn) {
    switch (vpn) {
    case VpnState::Stopped:  return L"Не подключено";
    case VpnState::Starting: return L"Подключение";
    case VpnState::Stopping: return L"Отключение";
    case VpnState::Running:  return L"Подключено";
    case VpnState::Error:    return L"Не удалось подключиться";
    }
    return L"Не подключено";
}

inline D2D1_COLOR_F statusColor(VpnState vpn) {
    switch (vpn) {
    case VpnState::Running:  return theme::success;
    case VpnState::Starting: return theme::warning;
    case VpnState::Stopping: return theme::warning;
    case VpnState::Error:    return theme::danger;
    default:                 return theme::textMuted;
    }
}
