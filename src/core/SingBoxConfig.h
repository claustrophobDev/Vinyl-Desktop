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

const std::vector<std::string>& ruDomains();
const std::vector<std::string>& bankDomains();

std::string build(const Proxy& proxy, const Routing& routing, const Settings& settings);

// https://Site.ru/path -> site.ru, false если получился мусор
bool cleanDomain(const std::string& input, std::string& out);

// на телефоне это были include_package/exclude_package у tun,
// на винде так нельзя, поэтому делим трафик правилами по имени процесса
void splitByProcess(const Routing& routing, std::vector<std::string>& viaProxy, std::vector<std::string>& viaDirect);

} // namespace SingBoxConfig
