#include "net/Update.h"

#include <vector>

#include "app/Log.h"
#include "core/Json.h"
#include "core/Text.h"
#include "net/Http.h"

namespace update {
namespace {

const char* kLatestUrl = "https://api.github.com/repos/claustrophobDev/Vinyl-Desktop/releases/latest";

// "v2.3.0-beta" -> 2, 3, 0
std::vector<int> parts(const std::string& version) {
    std::string clean = text::trim(version);
    if (!clean.empty() && (clean.front() == 'v' || clean.front() == 'V')) clean.erase(clean.begin());
    clean = text::before(clean, "-", clean);
    clean = text::before(clean, "+", clean);

    std::vector<int> out;
    for (const std::string& piece : text::split(clean, '.')) {
        const int value = text::toInt(text::trim(piece), -1);
        if (value < 0) break;
        out.push_back(value);
    }
    return out;
}

} // namespace

bool isNewer(const std::string& candidate, const std::string& current) {
    const std::vector<int> left = parts(candidate);
    const std::vector<int> right = parts(current);
    if (left.empty()) return false;

    const size_t count = left.size() > right.size() ? left.size() : right.size();
    for (size_t i = 0; i < count; i++) {
        const int a = i < left.size() ? left[i] : 0;
        const int b = i < right.size() ? right[i] : 0;
        if (a != b) return a > b;
    }
    return false;
}

Info check(const std::string& currentVersion, const std::atomic<bool>* cancel) {
    Info info;
    http::Response response = http::get(kLatestUrl, cancel, 10000);
    if (!response.ok) {
        // гитхаб мог быть недоступен, это не повод шуметь на всю программу
        applog::line("проверка обновлений не удалась: " +
                     (response.error.empty() ? "код " + std::to_string(response.status) : response.error));
        return info;
    }

    try {
        Json root = Json::parse(response.body);
        if (!root.is_object()) return info;

        auto tag = root.find("tag_name");
        if (tag == root.end() || !tag->is_string()) return info;
        const std::string version = tag->get<std::string>();
        if (!isNewer(version, currentVersion)) return info;

        auto page = root.find("html_url");
        info.url = (page != root.end() && page->is_string()) ? page->get<std::string>() : std::string();
        // на странице релиза есть и архив, и описание — этого достаточно
        info.version = text::trim(version);
        if (!info.version.empty() && info.version.front() == 'v') info.version.erase(info.version.begin());
        info.found = !info.version.empty();
        if (info.found) applog::line("вышла версия " + info.version);
    } catch (const std::exception&) {
        // формат ответа поменялся или пришел мусор, живем дальше на своей версии
        return Info();
    }
    return info;
}

} // namespace update
