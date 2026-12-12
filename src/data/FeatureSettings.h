#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct ThemeColors {
    std::uint32_t background = 0x0B0A12;
    std::uint32_t accent = 0xA17CFF;
    std::uint32_t record = 0x6C46C2;
    bool operator==(const ThemeColors&) const = default;
};

struct FeatureSettings {
    bool stream = false;
    std::optional<ThemeColors> theme;
    std::vector<std::string> wifi;
};

namespace features {
inline constexpr size_t kWifiLimit = 12;
FeatureSettings load(const std::wstring& path);
bool save(const std::wstring& path, const FeatureSettings& settings);
std::optional<ThemeColors> importTheme(const std::wstring& path);
bool exportTheme(const std::wstring& path, const ThemeColors& theme);
} // namespace features
