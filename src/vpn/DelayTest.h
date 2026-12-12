#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "core/XrayConfig.h"
#include "data/Models.h"

// Настоящая проверка серверов. TCP-пинг отвечал только на вопрос "открыт ли порт":
// у заблокированного сервера он был зелёным, а у Hysteria2, TUIC и WireGuard его не было
// вовсе. Здесь отдельный sing-box без TUN и без системного прокси поднимает серверы как
// выходы, и задержка меряется запросом через каждый из них до сайта-пробника.
namespace delaytest {

// Задержка в миллисекундах; kDead — запрос через сервер не прошёл.
inline constexpr int kDead = -1;

struct Options {
    // ожидание ответа через один сервер
    int timeoutMs = 4000;
    // сколько серверов проверяем одновременно
    unsigned parallel = 16;
    // сколько серверов в одном запуске ядра: тысяча выходов в одном конфиге
    // запускается дольше, а одна неудачная ссылка не должна валить всю проверку
    size_t batch = 200;
    // Сайт-пробник. Пусто — общий для всех клиентов на sing-box, см. kProbeUrl.
    // Тесты подставляют свой локальный, чтобы не зависеть от интернета.
    std::string url;
};

// onResult зовётся из рабочих потоков для каждого проверенного сервера.
// onFallback получает серверы, для которых ядро не смогло выполнить замер.
void run(const std::vector<Server>& servers,
         const std::function<void(const std::string& id, int ms)>& onResult,
         const std::function<void(const std::vector<Server>&)>& onFallback,
         const std::atomic<bool>* cancel, const Options& options = Options());

// Конфиг тестового ядра без запуска: для тестов и проверки настоящим sing-box check.
// tags получает id серверов, которые попали в конфиг.
// bridge — мост к Xray с готовыми портами и паролем: серверы XHTTP, mKCP, REALITY и подобные
// пристраиваются к нему. Без моста такие серверы в конфиг не попадают.
// addresses — заранее найденные адреса серверов (имя → IPv4), см. net/Resolve.h.
std::string buildConfig(const std::vector<Server>& servers, int apiPort, const std::string& secret,
                        std::vector<std::string>& tags, XrayConfig::Bridge* bridge = nullptr,
                        const std::map<std::string, std::vector<std::string>>& addresses = {});

} // namespace delaytest
