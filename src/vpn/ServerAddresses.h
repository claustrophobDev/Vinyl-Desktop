#pragma once

#include <map>
#include <string>
#include <vector>

#include "core/LinkParser.h"

// Адреса серверов для одного запуска ядра — туннеля или проверки задержек.
namespace serveraddr {

// Имя сервера из выхода: адрес в выходе sing-box или в настройках выхода Xray.
// Пусто — адрес уже числовой или выход без сервера (wireguard живёт в endpoints).
std::string hostOf(const Proxy& proxy);

// Все имена, которые понадобятся серверу: само имя и адрес отдельного соединения для
// загрузки у XHTTP (downloadSettings). Без повторов, в нижнем регистре, без IP.
std::vector<std::string> namesOf(const Proxy& proxy);

// Найти адреса для всех имён сразу (net::resolveServers) и записать в журнал, сколько
// нашлось. Имя в нижнем регистре → IPv4; ненайденных в ответе нет.
std::map<std::string, std::vector<std::string>> resolve(const std::vector<const Proxy*>& proxies, int deadlineMs);

} // namespace serveraddr
