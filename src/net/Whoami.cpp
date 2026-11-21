#include "net/Whoami.h"

#include <utility>

#include "app/Log.h"
#include "core/Json.h"
#include "core/Text.h"
#include "net/Http.h"

namespace whoami {
namespace {

constexpr const char* kSources[] = {
    "https://ipwho.is/",
    "https://ifconfig.co/json",
};

std::string field(const Json& json, const char* key) {
    auto it = json.find(key);
    if (it == json.end() || !it->is_string()) return std::string();
    return text::sanitizeUtf8(it->get<std::string>());
}

} // namespace

bool parse(const std::string& body, Where& out) {
    const Json json = Json::parse(body, nullptr, false);
    if (!json.is_object()) return false;

    // ipwho.is может вернуть HTTP 200 при ошибке.
    const auto success = json.find("success");
    if (success != json.end() && success->is_boolean() && *success == false) return false;

    std::string ip = field(json, "ip");
    if (ip.empty()) return false;
    std::string country;
    for (const char* key : {"country", "country_name", "country_iso"}) {
        country = field(json, key);
        if (!country.empty()) break;
    }
    out = {true, std::move(ip), std::move(country), {}};
    return true;
}

Where check(const std::atomic<bool>* cancel) {
    for (const char* url : kSources) {
        if (cancel && cancel->load()) return {false, {}, {}, "Проверка отменена"};
        const http::Response response = http::get(url, cancel, 8000);
        Where out;
        if (response.ok && parse(response.body, out)) {
            applog::line("проверка соединения: " + out.ip + " " + out.country);
            return out;
        }
    }
    applog::line("проверка соединения не удалась");
    return {false, {}, {}, "Не удалось проверить"};
}

} // namespace whoami
