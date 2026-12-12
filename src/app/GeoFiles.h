#pragma once

#include <atomic>
#include <string>
#include <vector>

#include "data/Models.h"

// Базы профиля маршрутов: geosite.dat и geoip.dat провайдера. Качаем не чаще раза в неделю
// (или когда провайдер поднял LastUpdated), достаём категории, которые профиль использует,
// и кладём наборами правил sing-box в папку профиля. Ядро их только читает.
namespace geofiles {

struct Result {
    bool ok = false;
    std::string error;                  // человеческая причина, если не ok
    std::vector<std::string> missing;   // "geosite:xxx" — такой категории в базе нет
};

// Собраны ли наборы под этот профиль и не старше недели. Только чтение файлов.
bool fresh(const RoutingProfile& profile);

// Скачать базы (если надо) и собрать наборы. force — качать, даже если кеш свежий.
// Долго: до нескольких минут на медленной сети. cancel — выход программы.
Result prepare(const RoutingProfile& profile, bool force, const std::atomic<bool>* cancel);

// Убрать собранные наборы профиля: его удалили.
void remove(const std::string& profileName);

} // namespace geofiles
