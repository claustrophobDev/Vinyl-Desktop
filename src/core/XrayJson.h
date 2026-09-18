#pragma once

#include <string>
#include <vector>

// Часть панелей отдает подписку не столбиком ссылок, а json-конфигами для xray (так делает
// v2rayN). Переворачиваем их обратно в обычные ссылки, дальше работает тот же парсер.
namespace XrayJson {

// пусто если это вообще не json или в нем нет знакомых outbound-ов
std::vector<std::string> toLinks(const std::string& body);

} // namespace XrayJson
