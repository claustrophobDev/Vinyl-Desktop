#pragma once

#include <string>

#include "data/Models.h"

// состояние лежит в data/state.json рядом с exe, формат тот же что и на телефоне
namespace Storage {

AppState load();
bool save(const AppState& state);

std::string toJson(const AppState& state);
AppState fromJson(const std::string& text);

// Перенос настроек файлом: человек уносит серверы и правила на другую машину.
// parse отличает наш файл от постороннего json, fromJson для этого не годится —
// он терпимый и на мусоре просто отдает пустое состояние.
bool parse(const std::string& text, AppState& out);
bool saveTo(const AppState& state, const std::wstring& path);
bool loadFrom(const std::wstring& path, AppState& out);

} // namespace Storage
