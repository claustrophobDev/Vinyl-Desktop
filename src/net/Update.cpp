#include "net/Update.h"

#include <windows.h>
#include <array>
#include <limits>

#include "app/Log.h"
#include "core/Json.h"
#include "core/Text.h"
#include "net/Http.h"

namespace update {
namespace {

bool parts(const std::string& source, std::array<unsigned, 3>& out, bool requirePatch = false) {
    std::string clean = text::trim(source);
    if (!clean.empty() && (clean.front() == 'v' || clean.front() == 'V')) clean.erase(clean.begin());
    const auto pieces = text::split(clean, '.');
    if (pieces.size() < (requirePatch ? 3u : 2u) || pieces.size() > 3) return false;
    out = {};
    for (size_t i = 0; i < pieces.size(); ++i) {
        const auto& piece = pieces[i];
        if (piece.empty() || (piece.size() > 1 && piece.front() == '0')) return false;
        unsigned value = 0;
        for (char c : piece) {
            if (c < '0' || c > '9') return false;
            const unsigned digit = static_cast<unsigned>(c - '0');
            if (value > (std::numeric_limits<unsigned>::max() - digit) / 10) return false;
            value = value * 10 + digit;
        }
        out[i] = value;
    }
    return true;
}

} // namespace

std::string releaseNotes(const std::string& markdown) {
    // Описание выпуска собирает release-notes.ps1: анонс, список изменений, потом таблица
    // хешей. Человеку в окне нужны первые два, без решёток, звёздочек и ссылок.
    std::string out;
    for (std::string line : text::split(text::sanitizeUtf8(markdown), '\n')) {
        line = text::trim(line);
        if (line.find("SHA256") != std::string::npos || line.find("sha256") != std::string::npos ||
            text::startsWith(line, "|") || text::startsWith(line, "```")) break;
        const bool heading = text::startsWith(line, "#");
        while (!line.empty() && (line.front() == '#' || line.front() == '>')) line.erase(line.begin());
        line = text::trim(line);
        // дальше в описании инструкции по скачиванию: в окне программы они ни к чему
        if (heading && (line == "Скачать" || line == "Проверить")) break;
        if (heading && line == "Что изменилось") continue;
        if (text::startsWith(line, "- ") || text::startsWith(line, "* ")) line = "• " + line.substr(2);
        std::string clean;
        for (char c : line) if (c != '*' && c != '`' && c != '_') clean.push_back(c);
        if (clean.empty() && (out.empty() || out.back() == '\n')) continue;
        out += clean + "\n";
        if (out.size() > 1200) {
            out = text::sanitizeUtf8(out.substr(0, 1200)) + "…";
            break;
        }
    }
    return text::trim(out);
}

bool isNewer(const std::string& candidate, const std::string& current) {
    std::array<unsigned, 3> left{}, right{};
    return parts(candidate, left) && parts(current, right) && left > right;
}

Info parseRelease(const std::string& body, const std::string& currentVersion, Architecture architecture) {
    try {
        const Json root = Json::parse(body);
        if (!root.is_object() || !root.contains("draft") || !root["draft"].is_boolean() ||
            root["draft"].get<bool>() || !root.contains("prerelease") ||
            !root["prerelease"].is_boolean() || root["prerelease"].get<bool>() ||
            !root.contains("tag_name") || !root["tag_name"].is_string()) return {};
        const std::string tag = root["tag_name"].get<std::string>();
        std::array<unsigned, 3> numbers{};
        std::array<unsigned, 3> current{};
        if (tag != text::trim(tag) || !parts(tag, numbers, true) || !parts(currentVersion, current)) return {};
        const std::string version = std::to_string(numbers[0]) + "." + std::to_string(numbers[1]) + "." + std::to_string(numbers[2]);
        const std::string archive = "Vinyl-" + version + (architecture == Architecture::Arm64 ? "-arm64.zip" : ".zip");
        const std::string release = "https://github.com/" + std::string(kRepository) + "/releases/";
        const std::string expected = release + "download/" + tag + "/" + archive;
        if (!root.contains("assets") || !root["assets"].is_array()) return {};
        const std::string sumsExpected = release + "download/" + tag + "/SHA256SUMS.txt";
        auto uploaded = [](const Json& asset, const std::string& name, const std::string& url) {
            return asset.is_object() && asset.contains("name") && asset["name"].is_string() &&
                   asset["name"].get<std::string>() == name && asset.contains("browser_download_url") &&
                   asset["browser_download_url"].is_string() && asset["browser_download_url"].get<std::string>() == url &&
                   asset.contains("state") && asset["state"].is_string() && asset["state"].get<std::string>() == "uploaded" &&
                   asset.contains("size") && asset["size"].is_number_integer() && asset["size"].get<int64_t>() > 0;
        };
        Info out;
        for (const auto& asset : root["assets"]) {
            if (uploaded(asset, archive, expected)) {
                out.found = true;
                out.archiveSize = asset["size"].get<int64_t>();
            }
            if (uploaded(asset, "SHA256SUMS.txt", sumsExpected)) out.sumsUrl = sumsExpected;
        }
        if (numbers <= current) {
            // Пустой или неподтверждённый выпуск не доказывает, что обновлений нет.
            Info checked;
            if (out.found) checked.state = CheckState::Current;
            return checked;
        }
        if (!out.found) {
            out.state = CheckState::NoPackage;
            return out;
        }
        out.state = CheckState::Available;
        out.version = version;
        out.url = release + "tag/" + tag;
        out.archiveName = archive;
        out.archiveUrl = expected;
        if (root.contains("body") && root["body"].is_string()) out.notes = releaseNotes(root["body"].get<std::string>());
        return out;
    } catch (const std::exception&) {
        // Неполный или неожиданный ответ не должен превращаться в предложение обновиться.
    }
    return {};
}

bool recordCheck(Info& offer, const Info& observation) {
    if (observation.found) {
        const bool changed = !offer.found || observation.version != offer.version ||
            observation.archiveUrl != offer.archiveUrl || observation.archiveSize != offer.archiveSize ||
            observation.sumsUrl != offer.sumsUrl;
        offer = observation;
        return changed;
    }
    if (offer.found && (observation.state == CheckState::Current || observation.state == CheckState::NoPackage)) {
        offer = {};
        return true;
    }
    return false;
}

const char* manualCheckMessage(CheckState state) {
    switch (state) {
    case CheckState::Current: return "Новых версий нет";
    case CheckState::Unavailable: return "Не удалось проверить обновления. Попробуйте ещё раз";
    case CheckState::NoPackage: return "Есть новый выпуск, но нет подходящего архива для этой Windows";
    case CheckState::Available:
    case CheckState::Cancelled: return nullptr;
    }
    return nullptr;
}

Info check(const std::string& currentVersion, const std::atomic<bool>* cancel) {
    Info cancelled;
    cancelled.state = CheckState::Cancelled;
    if (cancel && cancel->load()) return cancelled;
    const http::Response response = http::get(kLatestUrl, cancel, 10000);
    if (cancel && cancel->load()) return cancelled;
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
