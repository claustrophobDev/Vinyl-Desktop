#include "net/Whoami.h"

#include "app/Log.h"
#include "core/Json.h"
#include "core/Text.h"
#include "net/Http.h"

namespace whoami {
namespace {

// Два сервиса, оба отдают json и оба бесплатны без ключей. Второй нужен потому,
// что первый иногда лежит, а вопрос «работает ли VPN» ответа ждать не любит.
const char* kSources[] = {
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
    try {
        Json json = Json::parse(body);
        if (!json.is_object()) return false;

        // ipwho.is на ошибке отвечает двухсотым с success: false
        auto success = json.find("success");
        if (success != json.end() && success->is_boolean() && !success->get<bool>()) return false;

        out.ip = field(json, "ip");
        if (out.ip.empty()) return false;

        // у разных сервисов страна лежит под разными именами
        out.country = field(json, "country");
        if (out.country.empty()) out.country = field(json, "country_name");
        if (out.country.empty()) out.country = field(json, "country_iso");
        out.ok = true;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

Where check(const std::atomic<bool>* cancel) {
    Where out;
    for (const char* url : kSources) {
        if (cancel && cancel->load()) {
            out.error = "Проверка отменена";
            return out;
        }
        http::Response response = http::get(url, cancel, 8000);
        if (response.ok && parse(response.body, out)) {
            applog::line("проверка соединения: " + out.ip + " " + out.country);
            return out;
        }
    }
    applog::line("проверка соединения не удалась");
    out.ok = false;
    out.error = "Не удалось проверить";
    return out;
}

} // namespace whoami
