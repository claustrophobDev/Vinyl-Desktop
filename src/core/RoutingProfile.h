#pragma once

#include <set>
#include <string>
#include <vector>

#include "core/Json.h"
#include "data/Models.h"

// Профили маршрутов в формате Happ. Провайдеры в РФ раздают через них "российское —
// напрямую, заблокированное — через VPN": ссылкой happ://routing/add|onadd/<base64 JSON>,
// заголовком routing в ответе подписки или строкой в её теле.
namespace routing {

enum class LinkAction { None, Add, Activate, Off };

struct Link {
    LinkAction action = LinkAction::None;
    RoutingProfile profile;   // для Add и Activate
};

// По умолчанию Happ: туда, где провайдер не указал свои базы, берём эти.
inline const char* kDefaultGeosite = "https://github.com/Loyalsoldier/v2ray-rules-dat/releases/latest/download/geosite.dat";
inline const char* kDefaultGeoip = "https://github.com/Loyalsoldier/v2ray-rules-dat/releases/latest/download/geoip.dat";

// happ://routing/add/<base64>, happ://routing/onadd/<base64>, happ://routing/off.
// false — это не ссылка на профиль или профиль в ней не разобрать.
bool parseLink(const std::string& text, Link& out);
bool isLink(const std::string& text);

// Ссылки на профили в тексте подписки: строки целиком, тело может быть и в base64.
std::vector<std::string> findLinks(const std::string& body);

// Профиль из JSON Happ. Недостающее и кривое берём из профиля Happ по умолчанию.
// false — это вообще не профиль.
bool fromJson(const std::string& json, RoutingProfile& out);
bool fromValue(const Json& json, RoutingProfile& out);
// Для файла состояния: тот же формат Happ плюс подписка, из которой пришёл.
Json toJson(const RoutingProfile& profile);

// Категории из баз, которые профиль использует: geosite:<категория> и geoip:<код>.
// В нижнем регистре, с @атрибутом, если он был. geoip:private базы не требует.
std::set<std::string> geositeCategories(const RoutingProfile& profile);
std::set<std::string> geoipCodes(const RoutingProfile& profile);

// Порядок групп правил: "block", "proxy", "direct" в той последовательности, что задал профиль.
std::vector<std::string> order(const RoutingProfile& profile);

// Для экрана: "Всё через VPN, напрямую — 3 правила, блокировка — 1"
std::string summary(const RoutingProfile& profile);

} // namespace routing
