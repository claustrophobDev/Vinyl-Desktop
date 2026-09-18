#pragma once

// одна большая шапка из E:\dev\deps, в гит ее не кладем
#include <json.hpp>

// ordered_json а не обычный json: ключи остаются в том порядке в котором их положили,
// иначе конфиг для ядра получается перемешанный и его неудобно читать в логах
using Json = nlohmann::ordered_json;
