#include "net/Update.h"

#include <windows.h>
#include <array>
#include <charconv>

#include "app/Log.h"
#include "core/Json.h"
#include "core/Text.h"
#include "net/Http.h"

namespace update {
namespace {

bool parseVersion(const std::string& source, std::array<unsigned, 3>& out, bool requirePatch = false) {
    std::string clean = text::trim(source);
    if (!clean.empty() && (clean.front() == 'v' || clean.front() == 'V')) clean.erase(clean.begin());
    const auto pieces = text::split(clean, '.');
    if (pieces.size() < (requirePatch ? 3u : 2u) || pieces.size() > 3) return false;
    out = {};
    for (size_t i = 0; i < pieces.size(); ++i) {
        const auto& piece = pieces[i];
        if (piece.empty() || (piece.size() > 1 && piece.front() == '0')) return false;
        const char* end = piece.data() + piece.size();
        const auto result = std::from_chars(piece.data(), end, out[i]);
        if (result.ec != std::errc{} || result.ptr != end) return false;
    }
    return true;
}

} // namespace

bool isNewer(const std::string& candidate, const std::string& current) {
    std::array<unsigned, 3> left{}, right{};
    return parseVersion(candidate, left) && parseVersion(current, right) && left > right;
}

Info parseRelease(const std::string& body, const std::string& currentVersion, Architecture architecture) {
    const Json root = Json::parse(body, nullptr, false);
    if (!root.is_object()) return {};
    for (const char* key : {"draft", "prerelease"}) {
        const auto flag = root.find(key);
        if (flag == root.end() || !flag->is_boolean() || flag->get<bool>()) return {};
    }

    const auto tagField = root.find("tag_name");
    const auto assets = root.find("assets");
    if (tagField == root.end() || !tagField->is_string()) return {};
    if (assets == root.end() || !assets->is_array()) return {};

    const auto& tag = tagField->get_ref<const std::string&>();
    std::array<unsigned, 3> candidate{}, current{};
    if (tag != text::trim(tag) || !parseVersion(tag, candidate, true) ||
        !parseVersion(currentVersion, current) || candidate <= current) return {};

    const std::string version = std::to_string(candidate[0]) + "." +
                                std::to_string(candidate[1]) + "." + std::to_string(candidate[2]);
    const std::string archive = "Vinyl-" + version + (architecture == Architecture::Arm64 ? "-arm64.zip" : ".zip");
    const std::string release = "https://github.com/" + std::string(kRepository) + "/releases/";
    const std::string expected = release + "download/" + tag + "/" + archive;
    for (const auto& asset : *assets) {
        if (!asset.is_object()) continue;
        const auto name = asset.find("name");
        const auto url = asset.find("browser_download_url");
        const auto state = asset.find("state");
        const auto size = asset.find("size");
        if (name == asset.end() || *name != archive) continue;
        if (url == asset.end() || *url != expected) continue;
        if (state == asset.end() || *state != "uploaded") continue;
        if (size == asset.end() || !size->is_number_integer() || size->get<int64_t>() <= 0) continue;
        return {true, version, release + "tag/" + tag};
    }
    return {};
}

Info check(const std::string& currentVersion, const std::atomic<bool>* cancel) {
    const http::Response response = http::get(kLatestUrl, cancel, 10000);
    if (!response.ok) {
        applog::line("проверка обновлений не удалась: " +
                     (response.error.empty() ? "код " + std::to_string(response.status) : response.error));
        return {};
    }
    // На ARM Windows даже эмулируемому x64-клиенту нужен родной архив с ARM-драйвером.
    SYSTEM_INFO system{};
    GetNativeSystemInfo(&system);
    const auto architecture = system.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64
        ? Architecture::Arm64 : Architecture::X64;
    Info info = parseRelease(response.body, currentVersion, architecture);
    if (info.found) applog::line("вышла версия " + info.version);
    return info;
}

} // namespace update
