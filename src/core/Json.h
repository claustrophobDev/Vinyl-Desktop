#pragma once

#include <json.hpp>

// Сохраняем порядок полей в конфиге ядра и в журнале.
using Json = nlohmann::ordered_json;
