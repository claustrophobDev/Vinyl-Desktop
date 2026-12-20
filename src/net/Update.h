#pragma once

#include <atomic>
#include <string>

// Спрашиваем у гитхаба, не вышла ли версия новее. Сама установка — в app/Updater:
// здесь только разбор ответа и адреса файлов выпуска.
namespace update {

enum class CheckState { Unavailable, Current, Available, NoPackage, Cancelled };

struct Info {
    bool found = false;     // проверка прошла и там действительно версия новее нашей
    std::string version;    // 2.3.0
    std::string url;        // страница выпуска, если ставить руками
    // Архив под эту Windows и файл с контрольными суммами того же выпуска.
    // Адреса собраны из проверенного тега, а не взяты из ответа как есть.
    std::string archiveName;
    std::string archiveUrl;
    long long archiveSize = 0;
    std::string sumsUrl;    // пусто, если в выпуске нет SHA256SUMS.txt — тогда только вручную
    // "Что нового": текст выпуска, обрезанный и без разметки
    std::string notes;
    CheckState state = CheckState::Unavailable;
};

enum class Architecture { X64, Arm64 };
inline constexpr const char* kRepository = "claustrophobDev/Vinyl-Releases";
inline constexpr const char* kLatestUrl = "https://api.github.com/repos/claustrophobDev/Vinyl-Releases/releases/latest";

// Не предлагаем черновики, предрелизы и релизы без архива для этой Windows.
// Ссылку строим из проверенного тега: html_url ответа не передаём в ShellExecute.
Info parseRelease(const std::string& body, const std::string& currentVersion, Architecture architecture);

// currentVersion передает вызывающий: слой сети не обязан знать, кто мы такие
Info check(const std::string& currentVersion, const std::atomic<bool>* cancel = nullptr);
const char* manualCheckMessage(CheckState state);

// Возвращает true, если прежняя подготовка скачивания больше не подходит.
bool recordCheck(Info& offer, const Info& observation);

// сравнение по числам, а не по строкам: 2.10.0 новее чем 2.9.3
bool isNewer(const std::string& candidate, const std::string& current);

// Текст выпуска для окна "что нового": без разметки и таблицы хешей.
std::string releaseNotes(const std::string& markdown);

} // namespace update
