#pragma once

#include <string>
#include <vector>

#include "app/Env.h"
#include "data/Models.h"

// Отчёт для поддержки провайдера. Отвечает на вопрос "почему не работает" без
// переписки на десять сообщений, и при этом не раскрывает ничего лишнего: ключи,
// ссылки подписок, адреса и сайты, которые человек открывал, вычищаются до копирования.
namespace report {

struct Input {
    std::string version;
    AppState state;
    std::string connection;        // "подключено", "ошибка" и так далее
    std::string lastError;
    std::vector<env::Check> checks;
    std::vector<std::string> machine;   // env::describe
    std::vector<std::string> appLog;    // последние строки, новые снизу
    std::vector<std::string> coreLog;
    std::vector<std::string> xrayLog;   // пусто, если Xray не запускался
    int latency = 0;
    bool unreachable = false;
};

std::string build(const Input& input);

// Чистка одной строки: ссылки любых схем, UUID, IP-адреса и имена сайтов заменяются
// метками. Имена наших файлов (vinyl.log, sing-box.exe) остаются: по ним видно, о чём речь.
std::string scrub(const std::string& line);

// Последние строки текстового файла, без цветовых кодов ядра. Новые снизу.
std::vector<std::string> tail(const std::wstring& path, size_t count);

} // namespace report
