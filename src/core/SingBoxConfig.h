#pragma once

#include <string>
#include <vector>

#include "core/LinkParser.h"
#include "data/Models.h"

// конфиг под sing-box 1.14
// старый формат (dns с address, outbound dns/block, sniff в inbound) новое ядро уже не принимает!
namespace SingBoxConfig {

// локальный api ядра, оттуда берем скорость и статистику
inline const int kClashApiPort = 9191;
// порт системного прокси. номер намеренно не круглый: 1080 и 2080 уже заняты
// соседями по жанру, а два клиента на одном порту просто не запустятся
inline const int kProxyPort = 12080;
// сколько соседних портов пробуем, если наш все-таки занят
inline const int kPortRange = 10;

// Порты выбираются в момент запуска: рядом может работать другой клиент.
// По умолчанию — те, что выше, чтобы тесты и проверка конфигов не зависели от машины.
struct Ports {
    int clashApi = kClashApiPort;
    int proxy = kProxyPort;
    // Имя выбирает владелец процесса. Пусто — обычный конфиг без внешней защиты.
    std::string tunName;
};

const std::vector<std::string>& ruDomains();
const std::vector<std::string>& bankDomains();

// Участник группы автовыбора: свой тег и свой outbound
struct GroupMember {
    std::string tag;
    Proxy proxy;
};

// Что подключаем. Либо один сервер, либо группа, в которой ядро само меряет задержку
// и берет лучший — и переключается, если он отвалился.
struct Target {
    Proxy single;
    std::vector<GroupMember> group;
};

// Имена файлов наборов. Их кладет рядом с программой сборщик релиза, а ядро читает
// на старте: без локальной копии оно отказывается запускаться, если сеть недоступна.
const std::vector<std::string>& geoFileNames();

// geoDir пустой — наборы не подключаем вовсе. Лучше остаться на встроенных списках
// доменов, чем не подключиться совсем.
std::string build(const Target& target, const Routing& routing, const Settings& settings,
                  const Ports& ports = Ports(), const std::string& geoDir = std::string());

// то же самое для одиночного сервера, чтобы не плодить Target на каждый вызов
std::string build(const Proxy& proxy, const Routing& routing, const Settings& settings,
                  const Ports& ports = Ports(), const std::string& geoDir = std::string());

// Туннель, который никуда не ведет: адаптер поднят, наружу не выпускается ничего.
// Нужен на те секунды, пока мы переподключаемся, иначе трафик утекает мимо VPN.
std::string buildBlocking(const Settings& settings, const Ports& ports = Ports());

// https://Site.ru/path -> site.ru, false если получился мусор
bool cleanDomain(const std::string& input, std::string& out);

// на телефоне это были include_package/exclude_package у tun,
// на винде так нельзя, поэтому делим трафик правилами по имени процесса
void splitByProcess(const Routing& routing, std::vector<std::string>& viaProxy, std::vector<std::string>& viaDirect);

} // namespace SingBoxConfig
