#pragma once

#include <windows.h>

#include <atomic>
#include <functional>
#include <string>

#include "net/Update.h"

// Обновление в один клик. Программа портативная, и раньше обновиться значило скачать
// архив, распаковать и перенести папку data руками. Теперь:
//   1. prepare: скачать архив выпуска, сверить SHA256 с файлом сумм того же выпуска и
//      подпись нового vinyl.exe с подписью текущего, распаковать в update\staging;
//   2. launchInstall: запустить новый vinyl.exe оттуда и выйти;
//   3. apply (уже в новом exe): дождаться выхода старого, заменить файлы программы,
//      сохранив прежние в update\rollback, и запустить обновлённую. При любой ошибке —
//      вернуть прежние файлы и запустить старую версию. Папку data не трогаем никогда.
namespace updater {

struct Prepared {
    bool ok = false;
    std::string error;
    std::wstring stagedDir;   // папка с новой версией, где лежит её vinyl.exe
};

// progress — проценты загрузки, из рабочего потока.
Prepared prepare(const update::Info& info, const std::atomic<bool>* cancel,
                 const std::function<void(int)>& progress);

// Запускает установщик из подготовленной папки. reconnect — подключиться после
// перезапуска, если VPN был включён.
bool launchInstall(const std::wstring& stagedDir, bool reconnect);

// Точка входа установщика: vinyl.exe --apply-update <папка программы> <pid> [--connect].
int apply(const std::wstring& appDir, DWORD waitPid, bool reconnect);

// Чем кончилось прошлое обновление: "ok:1.12.0", "fail:причина" или пусто.
// Читается один раз, файл с результатом удаляется. Заодно убирает остатки установки.
std::string takeResult();

// Сумма SHA-256 файла строчными hex, пусто если файл не прочитать.
std::string sha256File(const std::wstring& path);

// Сердце установки, отдельно для тестов: файлы новой версии ложатся в папку программы,
// прежние уезжают в app\update\rollback. data не трогается. При ошибке всё возвращается
// как было, failure объясняет почему.
bool replaceFiles(const std::wstring& staged, const std::wstring& app, std::string& failure);

// Распаковка zip встроенными средствами Windows.
bool extractArchive(const std::wstring& zip, const std::wstring& into);

// Строка из SHA256SUMS.txt для нужного архива; пусто, если такой строки нет.
std::string expectedHash(const std::string& sums, const std::string& archiveName);

} // namespace updater
