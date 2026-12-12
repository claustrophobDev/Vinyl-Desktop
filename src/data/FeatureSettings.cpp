#include "data/FeatureSettings.h"

#include <windows.h>
#include <algorithm>
#include <filesystem>
#include <fstream>

#include "core/Json.h"
#include "core/Text.h"

namespace features {
namespace {

Json loadJson(const std::wstring& path) {
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    std::string body(16385, '\0');
    if (!in) return {};
    in.read(body.data(), static_cast<std::streamsize>(body.size()));
    if (in.bad() || in.gcount() > 16384) return {};
    body.resize(static_cast<size_t>(in.gcount()));
    return Json::parse(body, nullptr, false);
}

bool writeJson(const std::wstring& path, const Json& doc) {
    const std::wstring temp = path + L".tmp";
    std::ofstream out(std::filesystem::path(temp), std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << doc.dump(2, ' ', false, Json::error_handler_t::replace) << '\n';
    out.close();
    if (out && MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(temp.c_str());
    return false;
}

std::optional<ThemeColors> readColors(const Json& doc) {
    if (!doc.is_object()) return std::nullopt;
    ThemeColors colors;
    const auto readColor = [&](const char* name, std::uint32_t& out) {
        const auto value = doc.find(name);
        if (value == doc.end() || !value->is_number_unsigned() || *value > 0xffffffu) return false;
        out = value->get<std::uint32_t>();
        return true;
    };
    if (!readColor("background", colors.background) || !readColor("accent", colors.accent) ||
        !readColor("record", colors.record)) return std::nullopt;
    return colors;
}

Json writeColors(const ThemeColors& colors) {
    return {{"background", colors.background}, {"accent", colors.accent}, {"record", colors.record}};
}

} // namespace

FeatureSettings load(const std::wstring& path) {
    const auto root = loadJson(path);
    FeatureSettings settings;
    if (!root.is_object()) return settings;
    const auto stream = root.find("stream");
    if (stream != root.end() && stream->is_boolean()) settings.stream = stream->get<bool>();
    const auto theme = root.find("theme");
    if (theme != root.end()) settings.theme = readColors(*theme);
    const auto list = root.find("wifi");
    if (list != root.end() && list->is_array()) {
        for (const auto& item : *list) {
            if (settings.wifi.size() >= kWifiLimit) break;
            if (!item.is_string()) continue;
            const auto& value = item.get_ref<const std::string&>();
            if (value.empty() || value.size() > 128 || value.find('\0') != std::string::npos ||
                !text::isValidUtf8(value)) continue;
            if (std::find(settings.wifi.begin(), settings.wifi.end(), value) == settings.wifi.end()) {
                settings.wifi.push_back(value);
            }
        }
    }
    return settings;
}

bool save(const std::wstring& path, const FeatureSettings& settings) {
    Json root = {{"stream", settings.stream}, {"wifi", settings.wifi}};
    if (settings.theme) root["theme"] = writeColors(*settings.theme);
    return writeJson(path, root);
}

std::optional<ThemeColors> importTheme(const std::wstring& path) {
    const auto root = loadJson(path);
    if (!root.is_object() || !root.contains("format") || root["format"] != "vinyl-theme/1") return std::nullopt;
    const auto theme = root.find("colors");
    return theme != root.end() ? readColors(*theme) : std::nullopt;
}

bool exportTheme(const std::wstring& path, const ThemeColors& theme) {
    return writeJson(path, {{"format", "vinyl-theme/1"}, {"colors", writeColors(theme)}});
}

} // namespace features
