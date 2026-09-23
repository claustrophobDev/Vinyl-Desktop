#pragma once

#include <atomic>
#include <string>

// Спрашиваем у гитхаба, не вышла ли версия новее. Программа портативная, сама себя
// не обновляет: наше дело сказать человеку и открыть страницу релиза.
namespace update {

struct Info {
    bool found = false;     // проверка прошла и там действительно версия новее нашей
    std::string version;    // 2.3.0
    std::string url;        // куда отправить человека скачивать
};

enum class Architecture { X64, Arm64 };
inline constexpr const char* kRepository = "claustrophobDev/Vinyl-Releases";
inline constexpr const char* kLatestUrl = "https://api.github.com/repos/claustrophobDev/Vinyl-Releases/releases/latest";

// Не предлагаем черновики, предрелизы и релизы без архива для этой Windows.
// Ссылку строим из проверенного тега: html_url ответа не передаём в ShellExecute.
Info parseRelease(const std::string& body, const std::string& currentVersion, Architecture architecture);

// currentVersion передает вызывающий: слой сети не обязан знать, кто мы такие
Info check(const std::string& currentVersion, const std::atomic<bool>* cancel = nullptr);

// сравнение по числам, а не по строкам: 2.10.0 новее чем 2.9.3
bool isNewer(const std::string& candidate, const std::string& current);

} // namespace update
