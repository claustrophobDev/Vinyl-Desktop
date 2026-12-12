#include "app/GeoFiles.h"

#include <windows.h>

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <map>
#include <set>
#include <fstream>
#include <sstream>

#include "app/Log.h"
#include "app/Paths.h"
#include "core/GeoDat.h"
#include "core/Json.h"
#include "core/RoutingProfile.h"
#include "core/Text.h"
#include "net/Http.h"

namespace geofiles {
namespace {

// Happ обновляет базы не чаще раза в неделю, так и мы: файлы по десятку мегабайт.
constexpr long long kWeek = 7ll * 24 * 60 * 60;
// Базы Loyalsoldier и runetfreedom весят десятки мегабайт. Больше — уже не база.
constexpr unsigned long long kMaxDat = 160ull * 1024 * 1024;
constexpr int kDownloadMs = 3 * 60 * 1000;

std::wstring cacheDir() { return paths::routingDir() + L"\\cache"; }
std::wstring cacheFile(const std::string& url) { return cacheDir() + L"\\" + text::wide(text::sha1Short(url)) + L".dat"; }
std::wstring markerFile(const std::string& name) { return paths::routingProfileDir(name) + L"\\profile.json"; }

long long now() { return static_cast<long long>(std::time(nullptr)); }

// Возраст файла в секундах; -1 — файла нет.
long long ageOf(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)) return -1;
    ULARGE_INTEGER written{};
    written.LowPart = info.ftLastWriteTime.dwLowDateTime;
    written.HighPart = info.ftLastWriteTime.dwHighDateTime;
    FILETIME current{};
    GetSystemTimeAsFileTime(&current);
    ULARGE_INTEGER nowTime{};
    nowTime.LowPart = current.dwLowDateTime;
    nowTime.HighPart = current.dwHighDateTime;
    if (nowTime.QuadPart <= written.QuadPart) return 0;
    return static_cast<long long>((nowTime.QuadPart - written.QuadPart) / 10000000ull);
}

bool readFile(const std::wstring& path, std::string& out) {
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in) return false;
    std::ostringstream buffer;
    buffer << in.rdbuf();
    out = buffer.str();
    return static_cast<bool>(in) || in.eof();
}

// Сначала во временный файл, потом подмена: ядро не увидит набор наполовину.
bool writeAtomic(const std::wstring& path, const std::string& content) {
    const std::wstring partial = path + L".tmp";
    {
        std::ofstream out(partial.c_str(), std::ios::binary | std::ios::trunc);
        out << content;
        out.close();
        if (!out) {
            DeleteFileW(partial.c_str());
            return false;
        }
    }
    if (!MoveFileExW(partial.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(partial.c_str());
        return false;
    }
    return true;
}

std::string shortUrl(const std::string& url) {
    const std::string tail = text::afterLast(url, '/');
    return tail.empty() ? url : tail;
}

// База из кеша, если свежая; иначе скачать. Не скачалась, но есть старая — работаем со старой.
bool fetch(const std::string& url, bool force, const std::atomic<bool>* cancel, std::string& data, std::string& error) {
    const std::wstring path = cacheFile(url);
    const long long age = ageOf(path);
    if (force || age < 0 || age > kWeek) {
        const std::wstring partial = path + L".part";
        const http::Response response = http::download(url, partial, cancel, kDownloadMs, kMaxDat);
        if (response.ok && MoveFileExW(partial.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            applog::line("маршруты: база " + shortUrl(url) + " обновлена");
        } else {
            DeleteFileW(partial.c_str());
            if (cancel && cancel->load()) {
                error = "Отменено";
                return false;
            }
            const std::string reason = response.error.empty() ? "код " + std::to_string(response.status) : response.error;
            if (age < 0) {
                error = "Не скачалась база " + shortUrl(url) + ": " + reason;
                return false;
            }
            applog::line("маршруты: база " + shortUrl(url) + " не обновилась (" + reason + "), берём прежнюю");
        }
    }
    if (!readFile(path, data) || data.empty()) {
        error = "Не прочитать базу " + shortUrl(url);
        return false;
    }
    return true;
}

} // namespace

bool fresh(const RoutingProfile& profile) {
    std::string raw;
    if (!readFile(markerFile(profile.name), raw)) return false;
    const Json marker = Json::parse(raw, nullptr, false);
    if (!marker.is_object()) return false;
    if (marker.value("lastUpdated", 0ll) < profile.lastUpdated) return false;
    if (marker.value("geosite", std::string()) != profile.geositeUrl || marker.value("geoip", std::string()) != profile.geoipUrl) {
        return false;
    }
    const long long preparedAt = marker.value("preparedAt", 0ll);
    if (preparedAt <= 0 || now() - preparedAt > kWeek) return false;
    auto has = [&marker](const char* key, const std::set<std::string>& needed) {
        auto list = marker.find(key);
        if (list == marker.end() || !list->is_array()) return needed.empty();
        std::set<std::string> done;
        for (const Json& item : *list) if (item.is_string()) done.insert(item.get<std::string>());
        return std::includes(done.begin(), done.end(), needed.begin(), needed.end());
    };
    return has("sites", routing::geositeCategories(profile)) && has("ips", routing::geoipCodes(profile));
}

Result prepare(const RoutingProfile& profile, bool force, const std::atomic<bool>* cancel) {
    Result result;
    const std::wstring dir = paths::routingProfileDir(profile.name);
    std::error_code ignored;
    std::filesystem::create_directories(cacheDir(), ignored);
    std::filesystem::create_directories(dir, ignored);

    const std::set<std::string> sites = routing::geositeCategories(profile);
    const std::set<std::string> ips = routing::geoipCodes(profile);

    if (!sites.empty()) {
        std::string data;
        if (!fetch(profile.geositeUrl, force, cancel, data, result.error)) return result;
        std::map<std::string, geodat::Domains> found;
        if (!geodat::sites(data, sites, found)) {
            result.error = "База сайтов " + shortUrl(profile.geositeUrl) + " повреждена или это не geosite.dat";
            return result;
        }
        for (const std::string& category : sites) {
            const std::wstring path = dir + L"\\" + text::wide(geodat::fileName("geosite", category));
            auto it = found.find(category);
            if (it == found.end() || it->second.size() == 0) {
                DeleteFileW(path.c_str());
                result.missing.push_back("geosite:" + category);
                continue;
            }
            if (!writeAtomic(path, geodat::ruleSet(it->second))) {
                result.error = "Не удалось записать списки маршрутов в папку data";
                return result;
            }
        }
    }
    if (!ips.empty()) {
        std::string data;
        if (!fetch(profile.geoipUrl, force, cancel, data, result.error)) return result;
        std::map<std::string, std::vector<std::string>> found;
        if (!geodat::ips(data, ips, found)) {
            result.error = "База адресов " + shortUrl(profile.geoipUrl) + " повреждена или это не geoip.dat";
            return result;
        }
        for (const std::string& code : ips) {
            const std::wstring path = dir + L"\\" + text::wide(geodat::fileName("geoip", code));
            auto it = found.find(code);
            if (it == found.end() || it->second.empty()) {
                DeleteFileW(path.c_str());
                result.missing.push_back("geoip:" + code);
                continue;
            }
            if (!writeAtomic(path, geodat::ruleSet(it->second))) {
                result.error = "Не удалось записать списки маршрутов в папку data";
                return result;
            }
        }
    }

    Json marker = Json::object();
    marker["lastUpdated"] = profile.lastUpdated;
    marker["geosite"] = profile.geositeUrl;
    marker["geoip"] = profile.geoipUrl;
    marker["preparedAt"] = now();
    marker["sites"] = std::vector<std::string>(sites.begin(), sites.end());
    marker["ips"] = std::vector<std::string>(ips.begin(), ips.end());
    marker["missing"] = result.missing;
    if (!writeAtomic(markerFile(profile.name), marker.dump(2))) {
        result.error = "Не удалось записать списки маршрутов в папку data";
        return result;
    }
    result.ok = true;
    return result;
}

void remove(const std::string& profileName) {
    std::error_code ignored;
    std::filesystem::remove_all(paths::routingProfileDir(profileName), ignored);
}

} // namespace geofiles
