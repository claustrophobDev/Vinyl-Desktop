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
};

// готовый прокси для конфига: json и в какую секцию его класть
struct Proxy {
    Json json;
    bool isEndpoint = false;
};

// ссылки vless/vmess/trojan/ss/hy2/tuic/wireguard -> outbound для sing-box
namespace LinkParser {

inline const char* kProxyTag = "proxy";

bool isProxyLink(const std::string& s);
ParsedLink parse(const std::string& link);

// бросает NotSupportedError если сервер ядру не по зубам.
// tag пустой — обычный одиночный прокси; для участников группы автовыбора
// передаем свой тег, чтобы ядро могло их различать
Proxy toProxy(const std::string& link, const std::string& tag = std::string());

// false если ссылку вообще не разобрать
bool toServer(const std::string& link, const std::string& subId, Server& out);

// тело подписки: base64 или просто текст, одна ссылка на строку
std::vector<Server> parseSubscription(const std::string& body, const std::string& subId);

} // namespace LinkParser
