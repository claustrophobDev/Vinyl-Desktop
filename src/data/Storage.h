#pragma once

#include <string>

#include "data/Models.h"

// состояние лежит в data/state.json рядом с exe, формат тот же что и на телефоне
namespace Storage {

// Чем закончилась загрузка. Повреждённый файл не должен молча превращаться в пустой
// список: первое же сохранение затёрло бы серверы и подписки человека.
enum class LoadStatus {
    Fresh,      // файла ещё нет, первый запуск
    Loaded,     // прочитали как есть
    Restored,   // основной файл не читался, подняли резервную копию
    Broken,     // не читается ни основной файл, ни копия
};

struct LoadResult {
    AppState state;
    LoadStatus status = LoadStatus::Fresh;
    // куда отложили нечитаемый файл, пусто если откладывать было нечего
    std::wstring setAside;
};

LoadResult loadChecked();
AppState load();
// Пишет через временный файл и оставляет прошлую версию в state.json.bak.
bool save(const AppState& state);

std::string toJson(const AppState& state);
AppState fromJson(const std::string& text);

// Перенос настроек файлом: человек уносит серверы и правила на другую машину.
// parse отличает наш файл от постороннего json, fromJson для этого не годится —
// он терпимый и на мусоре просто отдает пустое состояние.
bool parse(const std::string& text, AppState& out);
bool saveTo(const AppState& state, const std::wstring& path);
// why — почему файл не подошёл, словами для человека. Файл после Блокнота с меткой
// UTF-8 или в «Юникоде» (UTF-16) читается так же, как сохранённый программой.
bool loadFrom(const std::wstring& path, AppState& out, std::string* why = nullptr);
// байты текстового файла в UTF-8: снимает метку UTF-8 и переводит UTF-16 с меткой
std::string decodeText(const std::string& raw);

} // namespace Storage
