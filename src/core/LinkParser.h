#pragma once

#include <string>
#include <vector>

#include "core/Json.h"
#include "data/Models.h"

struct ParsedLink {
    Protocol protocol = Protocol::Vless;
    std::string name;
    std::string host;
    int port = 0;
    Json outbound;              // null если ядро такой сервер не умеет
    std::string unsupported;    // и тогда тут написано почему
    // wireguard в sing-box 1.14 это endpoint, а не обычный outbound, кладется в другую секцию
    bool isEndpoint = false;
    // Не null — сервер поднимает Xray (REALITY, XHTTP, mKCP и подобное): тут его выход, а
    // outbound пустой. В transport подпись для списка: XHTTP, mKCP, REALITY.
    Json xray;
    std::string transport;
};

// готовый прокси для конфига: json и в какую секцию его класть
struct Proxy {
    Json json;
    bool isEndpoint = false;
    // Не null — сервер идёт через Xray: json пустой, пока XrayConfig::Bridge::attach
    // не подставит вместо него socks-выход к Xray.
    Json xray;
};

// ссылки vless/vmess/trojan/ss/hy2/tuic/wireguard -> outbound для sing-box
namespace LinkParser {

inline const char* kProxyTag = "proxy";

bool isProxyLink(const std::string& s);
ParsedLink parse(const std::string& link);

// бросает NotSupportedError если сервер ядру не по зубам.
// tag пустой — обычный одиночный прокси; для участников группы автовыбора
// передаем свой тег, чтобы ядро могло их различать.
// Для сервера через Xray json пустой, а xray заполнен: такой надо пристроить к мосту.
Proxy toProxy(const std::string& link, const std::string& tag = std::string());

std::shared_ptr<const Proxy> directTransport(const Server& selected, const Server& candidate,
                                             const ServerAddresses& addresses);

// false если ссылку вообще не разобрать
bool toServer(const std::string& link, const std::string& subId, Server& out);

// тело подписки: base64 или просто текст, одна ссылка на строку
bool isSubscriptionNotice(const Server& server);
std::vector<Server> parseSubscription(const std::string& body, const std::string& subId,
                                      bool* hasNotice = nullptr);

// Ссылка с кнопки "Добавить в Vinyl": vinyl://import/<подписка или ключ>,
// vinyl://add/..., vinyl://import?url=<закодированная>. Достаёт то, что надо добавить.
// false — не наша ссылка или внутри ни подписки, ни ключа.
bool fromDeepLink(const std::string& link, std::string& payload);

} // namespace LinkParser
