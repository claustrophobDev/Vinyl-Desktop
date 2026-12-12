#pragma once
#include <string>

// все пути считаем от папки с exe, чтобы версия была портативной
// ничего не пишем в AppData и прочие места, кроме ярлыка при установке
namespace paths {

std::wstring exeDir();
std::wstring exePath();

// файлы рядом с exe
std::wstring dataDir();      // папка data, там состояние и логи
std::wstring stateFile();    // сохраненные серверы и настройки
std::wstring logFile();      // лог приложения
std::wstring coreLogFile();  // лог ядра
std::wstring configFile();   // сгенерированный конфиг для sing-box
std::wstring coreDir();
// заранее скачанные наборы правил рядом с программой: без них ядро не стартует,
// когда гитхаб недоступен
std::wstring geoDir();      // папка core, рядом с sing-box лежит wintun.dll
std::wstring coreExe();      // sing-box.exe
// Xray рядом с sing-box: для REALITY, XHTTP, mKCP и подобных серверов
std::wstring xrayExe();      // core\xray.exe
std::wstring xrayConfigFile();
std::wstring xrayLogFile();
// Профили маршрутов: кеш баз провайдера и собранные из них наборы, по папке на профиль
std::wstring routingDir();                               // data\routing
std::wstring routingProfileDir(const std::string& name); // data\routing\<хеш имени>

void ensureDataDir();

} // namespace paths
