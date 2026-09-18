#pragma once

#include <string>

// угадываем флаг страны по названию сервера
namespace Flags {

// вытаскивает флаг из названия, а если его там нет - пробует угадать по словам
// flag это эмодзи, clean это название уже без флага
void split(const std::string& name, std::string& flag, std::string& clean);

// "RU" -> эмодзи флага
std::string flagOf(const std::string& code);

// обратно: из эмодзи достаем "RU", пусто если там не флаг
std::string codeOf(const std::string& emoji);

} // namespace Flags
