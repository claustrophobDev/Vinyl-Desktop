#pragma once

#include <string>

#include "data/Models.h"

// состояние лежит в data/state.json рядом с exe, формат тот же что и на телефоне
namespace Storage {

AppState load();
bool save(const AppState& state);

std::string toJson(const AppState& state);
AppState fromJson(const std::string& text);

} // namespace Storage
