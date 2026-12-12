#pragma once

#include <string>

// те же форматы что и на телефоне, чтобы цифры выглядели одинаково
namespace fmt {

std::wstring bitRate(long long bytesPerSecond);
std::wstring speed(long long bytesPerSecond);   // 12,4 МБ/с
std::wstring bytes(long long value);            // 1,25 ГБ
std::wstring duration(long long seconds);       // 1:02:33
std::wstring ago(long long timestampMs);        // 5 мин назад
std::wstring date(long long timestampMs);       // 3 мар 2026
std::wstring serversWord(size_t count);         // сервер / сервера / серверов
std::wstring appsWord(size_t count);
// Первая буква для значка. Эмодзи в UTF-16 — пара суррогатов, и substr(0, 1)
// оставлял от него половину, которая рисовалась квадратом.
std::wstring initial(const std::wstring& title);

} // namespace fmt
