// тесты на логику: строки, ссылки, конфиг, флаги, состояние

#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include "core/Errors.h"
#include "core/Flags.h"
#include "core/Json.h"
#include "core/LinkParser.h"
#include "core/ProxyUri.h"
#include "core/SingBoxConfig.h"
#include "core/Text.h"
#include "app/Env.h"
#include "data/Storage.h"
#include "net/Update.h"
#include "net/Whoami.h"
#include "ui/Format.h"
#include "vpn/SystemProxy.h"
#include "ui/TextInput.h"

namespace {

int gChecks = 0;
int gFailed = 0;
const char* gGroup = "";

void group(const char* name) {
    gGroup = name;
    printf("\n%s\n", name);
}

void fail(const char* what, int line, const std::string& got, const std::string& want) {
    gFailed++;
    printf("  ПРОВАЛ  %s (строка %d)\n", what, line);
    if (!want.empty()) printf("          ждали:   %s\n", want.c_str());
    if (!got.empty()) printf("          вышло:   %s\n", got.c_str());
}

void check(bool ok, const char* what, int line) {
    gChecks++;
    if (!ok) fail(what, line, "", "");
}

void equal(const std::string& got, const std::string& want, const char* what, int line) {
    gChecks++;
    if (got != want) fail(what, line, "\"" + got + "\"", "\"" + want + "\"");
}

void equal(long long got, long long want, const char* what, int line) {
    gChecks++;
    if (got != want) fail(what, line, std::to_string(got), std::to_string(want));
}

void equal(const std::wstring& got, const std::wstring& want, const char* what, int line) {
    gChecks++;
    if (got != want) fail(what, line, text::narrow(got), text::narrow(want));
}

#define CHECK(cond) check((cond), #cond, __LINE__)
#define EQ(got, want) equal((got), (want), #got, __LINE__)

// --- строки ---

void testText() {
    group("строки");

    EQ(text::urlDecode("a%20b"), "a b");
    // плюс должен остаться плюсом, иначе ломаются пароли
    EQ(text::urlDecode("a+b"), "a+b");
    EQ(text::urlDecode("%D0%9F%D1%80%D0%B8%D0%B2%D0%B5%D1%82"), "Привет");
    EQ(text::urlDecode("100%"), "100%");
    EQ(text::urlDecode("%zz"), "%zz");
    CHECK(text::isValidUtf8(""));
    CHECK(text::isValidUtf8("Привет 🌍"));
    CHECK(!text::isValidUtf8("bad\xFF"));
    CHECK(!text::isValidUtf8("\xED\xA0\x80"));
    EQ(text::sanitizeUtf8("Привет 🌍"), "Привет 🌍");
    EQ(text::sanitizeUtf8("bad\xFF"), "bad\xEF\xBF\xBD");

    std::string decoded;
    CHECK(text::fromBase64("aGVsbG8=", decoded));
    EQ(decoded, "hello");
    CHECK(text::fromBase64("aGVsbG8", decoded));
    EQ(decoded, "hello");
    CHECK(text::fromBase64("YS1iX2M=", decoded));
    CHECK(text::fromBase64("a GVsb G8=", decoded));
    EQ(decoded, "hello");
    CHECK(!text::fromBase64("###", decoded));
    CHECK(!text::fromBase64("", decoded));
    // пять символов это четыре плюс один, такого в base64 не бывает
    CHECK(!text::fromBase64("aGVsb", decoded));

    EQ(text::sha1Short("abc"), "a9993e364706816aba3e");
    EQ(text::sha1Short("abc").size(), 20);

    CHECK(text::isIp("1.2.3.4"));
    CHECK(text::isIp("255.255.255.255"));
    CHECK(!text::isIp("1.2.3"));
    CHECK(!text::isIp("example.com"));
    CHECK(text::isIp("2001:db8::1"));
    CHECK(!text::isIp("a.b.c.d"));

    EQ(text::trim("  привет \t\r\n"), "привет");
    EQ(text::lower("ABC-def"), "abc-def");
    EQ(text::before("a=b", "=", "нет"), "a");
    EQ(text::before("ab", "=", "весь"), "весь");
    EQ(text::after("a=b=c", "=", ""), "b=c");
    EQ(text::beforeLast("a@b@c", '@'), "a@b");
    EQ(text::afterLast("a@b@c", '@'), "c");
    EQ(text::afterLast("нет собаки", '@'), "нет собаки");

    std::vector<std::string> parts = text::split("a,,b", ',');
    EQ((long long)parts.size(), 3);
    EQ(parts[1], "");
    parts = text::split("a,,b", ',', true);
    EQ((long long)parts.size(), 2);

    EQ(text::toInt("42", -1), 42);
    EQ(text::toInt("-7", 0), -7);
    EQ(text::toInt("", 5), 5);
    EQ(text::toInt("12abc", 5), 5);
    EQ(text::toLong("999999999999999999999", 5), 5);
    EQ(text::toLong("9223372036854775807", 5), (std::numeric_limits<long long>::max)());
    EQ(text::toLong("-9223372036854775808", 5), (std::numeric_limits<long long>::min)());
    EQ(text::toLong("9223372036854775808", 5), 5);
    EQ(text::toLong("-9223372036854775809", 5), 5);
    EQ(text::toLong("18446744073709551616", 5), 5);
    EQ(text::toLong("18446744073709551617", 5), 5);
    EQ(text::toInt("18446744073709552059", -1), -1);
    EQ(text::toLong(" +42 ", 5), 42);
    EQ(text::toLong("+-42", 5), 5);
    EQ(text::toLong("+", 5), 5);
}

// --- разбор ссылки ---

void testProxyUri() {
    group("разбор ссылки");

    ProxyUri u = ProxyUri::parse(
        "vless://uuid-1@example.com:443?type=ws&Security=tls&path=%2Fa%20b#%F0%9F%87%A9%F0%9F%87%AA%20Germany");
    EQ(u.scheme, "vless");
    EQ(u.userInfo, "uuid-1");
    EQ(u.host, "example.com");
    EQ((long long)u.port, 443);
    EQ(u.q("type"), "ws");
    // регистр ключа не должен иметь значения
    EQ(u.q("security"), "tls");
    EQ(u.q("path"), "/a b");
    CHECK(u.name.find("Germany") != std::string::npos);

    // пароль с собакой внутри: берем последнюю
    ProxyUri withAt = ProxyUri::parse("trojan://pa@ss@host.tld:8443");
    EQ(withAt.userInfo, "pa@ss");
    EQ(withAt.host, "host.tld");
    EQ((long long)withAt.port, 8443);

    ProxyUri v6 = ProxyUri::parse("vless://id@[2001:db8::1]:443");
    EQ(v6.host, "2001:db8::1");
    EQ((long long)v6.port, 443);

    ProxyUri noPort = ProxyUri::parse("hysteria2://pass@host.tld");
    EQ((long long)noPort.port, -1);

    EQ(u.qOr({ "нетутакого" }, "по умолчанию"), "по умолчанию");
    CHECK(!u.flag({ "insecure" }));
    CHECK(ProxyUri::parse("x://a@b:1?insecure=1").flag({ "insecure" }));
    CHECK(ProxyUri::parse("x://a@b:1?insecure=true").flag({ "insecure" }));

    bool threw = false;
    try {
        ProxyUri::parse("просто текст");
    } catch (const LinkError&) {
        threw = true;
    }
    CHECK(threw);
}

// --- флаги ---

void testFlags() {
    group("флаги");

    std::string flag;
    std::string clean;
    Flags::split("🇩🇪 Germany #1", flag, clean);
    EQ(flag, Flags::flagOf("DE"));
    EQ(clean, "Germany #1");

    // флага нет, но страна угадывается по слову
    Flags::split("Frankfurt 10G", flag, clean);
    EQ(flag, Flags::flagOf("DE"));
    EQ(clean, "Frankfurt 10G");

    Flags::split("Москва", flag, clean);
    EQ(flag, Flags::flagOf("RU"));

    // отдельно стоящий код страны
    Flags::split("Fast NL server", flag, clean);
    EQ(flag, Flags::flagOf("NL"));

    // NLx это не код страны, а кусок слова
    Flags::split("NLxxx", flag, clean);
    EQ(flag, "\xF0\x9F\x8C\x90");

    // такие коды это обычные английские слова, по ним не угадываем
    Flags::split("Come IN now", flag, clean);
    EQ(flag, "\xF0\x9F\x8C\x90");

    // обратный разбор эмодзи в код страны
    EQ(Flags::codeOf(Flags::flagOf("NL")), "NL");
    EQ(Flags::codeOf(Flags::flagOf("KZ")), "KZ");
    EQ(Flags::codeOf("\xF0\x9F\x8C\x90"), "");
    EQ(Flags::codeOf(""), "");
}

// --- ссылки в конфиг ---

Json outboundOf(const std::string& link) {
    Proxy proxy = LinkParser::toProxy(link);
    return proxy.json;
}

void testLinkParser() {
    group("ссылки в outbound");

    Json vless = outboundOf(
        "vless://11111111-2222-3333-4444-555555555555@example.com:443"
        "?type=tcp&security=reality&flow=xtls-rprx-vision&fp=chrome"
        "&pbk=0123456789abcdefghijklmnopqrstuvwxyzABCDEFG&sid=abcd&sni=www.microsoft.com#DE");
    EQ(vless["type"].get<std::string>(), "vless");
    EQ(vless["tag"].get<std::string>(), "proxy");
    EQ(vless["uuid"].get<std::string>(), "11111111-2222-3333-4444-555555555555");
    EQ(vless["flow"].get<std::string>(), "xtls-rprx-vision");
    EQ(vless["packet_encoding"].get<std::string>(), "xudp");
    EQ(vless["tls"]["server_name"].get<std::string>(), "www.microsoft.com");
    EQ(vless["tls"]["reality"]["short_id"].get<std::string>(), "abcd");
    // reality без utls ядро не запускает
    CHECK(vless["tls"]["utls"]["enabled"].get<bool>());
    EQ(vless["tls"]["utls"]["fingerprint"].get<std::string>(), "chrome");

    // ?ed=2048 внутри path это early data, у sing-box это отдельное поле
    Json ws = outboundOf("vless://id@example.com:443?type=ws&security=tls&path=%2Fvinyl%3Fed%3D2048&host=cdn.tld");
    EQ(ws["transport"]["type"].get<std::string>(), "ws");
    EQ(ws["transport"]["path"].get<std::string>(), "/vinyl");
    EQ(ws["transport"]["max_early_data"].get<long long>(), 2048);
    EQ(ws["transport"]["headers"]["Host"].get<std::string>(), "cdn.tld");

    // непонятный отпечаток заменяем на chrome, none значит utls не нужен
    Json oddFp = outboundOf("vless://id@example.com:443?security=tls&fp=нечто");
    EQ(oddFp["tls"]["utls"]["fingerprint"].get<std::string>(), "chrome");
    Json noFp = outboundOf("vless://id@example.com:443?security=tls&fp=none");
    CHECK(noFp["tls"].find("utls") == noFp["tls"].end());

    Json vmess = outboundOf(
        "vmess://eyJ2IjoiMiIsInBzIjoiVG9reW8iLCJhZGQiOiJleGFtcGxlLmNvbSIsInBvcnQiOiI0NDMiLCJpZCI6IjExMTExMTEx"
        "LTIyMjItMzMzMy00NDQ0LTU1NTU1NTU1NTU1NSIsImFpZCI6IjAiLCJuZXQiOiJ3cyIsImhvc3QiOiJjZG4uZXhhbXBsZS5jb20i"
        "LCJwYXRoIjoiL3ZtIiwidGxzIjoidGxzIn0=");
    EQ(vmess["type"].get<std::string>(), "vmess");
    EQ(vmess["alter_id"].get<long long>(), 0);
    EQ(vmess["security"].get<std::string>(), "auto");
    EQ(vmess["transport"]["type"].get<std::string>(), "ws");
    CHECK(vmess["tls"]["enabled"].get<bool>());

    // у trojan tls включен даже если про него не написали
    Json trojan = outboundOf("trojan://secret@example.com:443");
    EQ(trojan["password"].get<std::string>(), "secret");
    CHECK(trojan["tls"]["enabled"].get<bool>());

    Json ss = outboundOf("ss://aes-256-gcm:pass@example.com:8388");
    EQ(ss["method"].get<std::string>(), "aes-256-gcm");
    EQ(ss["password"].get<std::string>(), "pass");

    Json ssBase64 = outboundOf("ss://YWVzLTI1Ni1nY206c2VjcmV0@example.com:8388");
    EQ(ssBase64["password"].get<std::string>(), "secret");

    // mport=20000-30000 превращается в диапазон, обычный порт при этом убирается
    Json hy2 = outboundOf("hysteria2://pass@example.com:443?mport=20000-30000&obfs=salamander&obfs-password=q");
    CHECK(hy2.find("server_port") == hy2.end());
    EQ(hy2["server_ports"][0].get<std::string>(), "20000:30000");
    EQ(hy2["obfs"]["type"].get<std::string>(), "salamander");
    EQ(hy2["obfs"]["password"].get<std::string>(), "q");

    Json tuic = outboundOf("tuic://uuid-1:pass@example.com:443?udp_relay_mode=native");
    EQ(tuic["uuid"].get<std::string>(), "uuid-1");
    EQ(tuic["password"].get<std::string>(), "pass");
    EQ(tuic["congestion_control"].get<std::string>(), "bbr");
    EQ(tuic["udp_relay_mode"].get<std::string>(), "native");
    EQ(tuic["tls"]["alpn"][0].get<std::string>(), "h3");

    // wireguard в 1.14 живет в endpoints, а не в outbounds
    ParsedLink wg = LinkParser::parse(
        "wireguard://aGVsbG8td29ybGQtcHJpdmF0ZS1rZXktc3RyaW5nMTI%3D@example.com:51820"
        "?publickey=aGVsbG8td29ybGQtcHVibGljLWtleS1zdHJpbmcxMjM%3D&address=10.7.0.2%2F32&reserved=1,2,3&mtu=1400");
    CHECK(wg.isEndpoint);
    EQ(wg.outbound["type"].get<std::string>(), "wireguard");
    EQ(wg.outbound["mtu"].get<long long>(), 1400);
    EQ(wg.outbound["address"][0].get<std::string>(), "10.7.0.2/32");
    EQ(wg.outbound["peers"][0]["reserved"][1].get<long long>(), 2);

    // такое ядро не умеет: сервер показываем, но подключиться нельзя
    ParsedLink xhttp = LinkParser::parse("vless://id@example.com:443?type=xhttp&security=tls");
    CHECK(xhttp.outbound.is_null());
    CHECK(!xhttp.unsupported.empty());
    ParsedLink kcp = LinkParser::parse("vless://id@example.com:443?type=kcp");
    CHECK(!kcp.unsupported.empty());

    ParsedLink anytls = LinkParser::parse("anytls://pass@example.com:443?sni=example.com#Осло");
    EQ(anytls.outbound["type"].get<std::string>(), "anytls");
    EQ(anytls.outbound["password"].get<std::string>(), "pass");
    CHECK(anytls.outbound["tls"]["enabled"].get<bool>());

    // у первой hysteria пароль лежит в auth, а не перед собакой
    ParsedLink hy1 = LinkParser::parse("hysteria://example.com:443?auth=pass&upmbps=50&downmbps=200#Мадрид");
    EQ(hy1.outbound["type"].get<std::string>(), "hysteria");
    EQ(hy1.outbound["auth_str"].get<std::string>(), "pass");
    EQ((long long)hy1.outbound["up_mbps"].get<int>(), 50);

    bool threw = false;
    try {
        LinkParser::parse("vless://@example.com:443");
    } catch (const LinkError&) {
        threw = true;
    }
    CHECK(threw);
}

void testSubscription() {
    group("подписка");

    std::string plain =
        "vless://id@a.tld:443?security=tls#Первый\n"
        "мусор\n"
        "trojan://pass@b.tld:443#Второй\n"
        "vless://id@a.tld:443?security=tls#Первый\n";

    std::vector<Server> servers = LinkParser::parseSubscription(plain, "sub-1");
    // третья строка это повтор первой, он должен отвалиться
    EQ((long long)servers.size(), 2);
    EQ(servers[0].name, "Первый");
    EQ(servers[0].subscriptionId, "sub-1");
    EQ(servers[1].protocol == Protocol::Trojan ? "trojan" : "нет", "trojan");

    // то же самое, но телом в base64
    std::string encoded = "dmxlc3M6Ly9pZEBhLnRsZDo0NDM/c2VjdXJpdHk9dGxzI0E=";
    std::vector<Server> fromBase64 = LinkParser::parseSubscription(encoded, "sub-2");
    EQ((long long)fromBase64.size(), 1);
    EQ(fromBase64[0].host, "a.tld");

    // id должен зависеть от подписки, иначе один сервер в двух подписках схлопнется
    Server one;
    Server two;
    CHECK(LinkParser::toServer("vless://id@a.tld:443?security=tls#A", "sub-1", one));
    CHECK(LinkParser::toServer("vless://id@a.tld:443?security=tls#A", "sub-2", two));
    CHECK(one.id != two.id);

    Server broken;
    CHECK(!LinkParser::toServer("вообще не ссылка", "", broken));
    CHECK(!LinkParser::toServer("vless://id@a.tld:18446744073709552059", "", broken));
    CHECK(!LinkParser::toServer("ss://" + text::toBase64("aes-128-gcm:pass@bad\xFF:443"), "", broken));
    Server unsupported;
    CHECK(LinkParser::toServer("vless://id@a.tld:443?type=%FF", "", unsupported));
    AppState unsupportedState;
    unsupportedState.servers.push_back(unsupported);
    CHECK(Json::accept(Storage::toJson(unsupportedState)));

    // панель может завернуть ссылки в json, столбиком их там нет
    std::string wrapped = R"({"subscription":{"links":["vless://id@a.tld:443?security=tls#A",)"
                          R"("trojan://pass@b.tld:443#B"],"note":"привет"}})";
    std::vector<Server> inJson = LinkParser::parseSubscription(wrapped, "sub-3");
    EQ((long long)inJson.size(), 2);
    EQ(inJson[0].host, "a.tld");
    EQ(inJson[1].host, "b.tld");

    // а v2rayN отдает готовые конфиги xray, ссылку надо собрать обратно самим
    std::string xray = R"([{"remarks":"Токио","outbounds":[)"
                       R"({"tag":"proxy","protocol":"vless","settings":{"vnext":[{"address":"c.tld","port":8443,)"
                       R"("users":[{"id":"11111111-2222-3333-4444-555555555555","encryption":"none","flow":"xtls-rprx-vision"}]}]},)"
                       R"("streamSettings":{"network":"ws","security":"tls","wsSettings":{"path":"/vinyl","headers":{"Host":"cdn.c.tld"}},)"
                       R"("tlsSettings":{"serverName":"cdn.c.tld","fingerprint":"chrome"}}},)"
                       R"({"tag":"direct","protocol":"freedom"}]}])";
    std::vector<Server> fromXray = LinkParser::parseSubscription(xray, "sub-4");
    EQ((long long)fromXray.size(), 1);
    EQ(fromXray[0].name, "Токио");
    EQ(fromXray[0].host, "c.tld");
    EQ((long long)fromXray[0].port, 8443);
    Proxy proxy = LinkParser::toProxy(fromXray[0].link);
    EQ(proxy.json["transport"]["path"].get<std::string>(), "/vinyl");
    EQ(proxy.json["transport"]["headers"]["Host"].get<std::string>(), "cdn.c.tld");
    EQ(proxy.json["tls"]["server_name"].get<std::string>(), "cdn.c.tld");
}

// --- конфиг для ядра ---

void testConfig() {
    group("конфиг");

    std::string domain;
    CHECK(SingBoxConfig::cleanDomain("https://Site.RU/path?x=1", domain));
    EQ(domain, "site.ru");
    CHECK(SingBoxConfig::cleanDomain("*.example.com", domain));
    EQ(domain, "example.com");
    CHECK(SingBoxConfig::cleanDomain("  Example.COM:443  ", domain));
    EQ(domain, "example.com");
    CHECK(!SingBoxConfig::cleanDomain("две слова", domain));
    CHECK(!SingBoxConfig::cleanDomain("   ", domain));

    Routing routing;
    routing.apps = { "Chrome.exe", "telegram.exe", "chrome.exe" };
    std::vector<std::string> viaProxy;
    std::vector<std::string> viaDirect;

    routing.appMode = AppMode::All;
    SingBoxConfig::splitByProcess(routing, viaProxy, viaDirect);
    CHECK(viaProxy.empty() && viaDirect.empty());

    routing.appMode = AppMode::Only;
    SingBoxConfig::splitByProcess(routing, viaProxy, viaDirect);
    // регистр приводим к нижнему и повторы убираем
    EQ((long long)viaProxy.size(), 2);
    EQ(viaProxy[0], "chrome.exe");
    CHECK(viaDirect.empty());

    routing.appMode = AppMode::Except;
    SingBoxConfig::splitByProcess(routing, viaProxy, viaDirect);
    EQ((long long)viaDirect.size(), 2);
    CHECK(viaProxy.empty());

    Proxy proxy = LinkParser::toProxy("vless://id@example.com:443?security=tls");
    Settings settings;

    Routing all;
    Json config = Json::parse(SingBoxConfig::build(proxy, all, settings));
    EQ(config["route"]["final"].get<std::string>(), "proxy");
    EQ(config["inbounds"][0]["type"].get<std::string>(), "tun");
    CHECK(config["inbounds"][0]["auto_route"].get<bool>());
    CHECK(config["inbounds"][0]["strict_route"].get<bool>());
    EQ(config["dns"]["servers"][0]["detour"].get<std::string>(), "proxy");
    EQ(config["dns"]["strategy"].get<std::string>(), "ipv4_only");
    // в 1.14 это поле обязательное, без него ядро не стартует
    CHECK(config["route"].find("default_domain_resolver") != config["route"].end());
    CHECK(config["experimental"]["clash_api"].find("external_controller") !=
          config["experimental"]["clash_api"].end());

    bool rejectsIpv6 = false;
    bool sniffs = false;
    for (const Json& rule : config["route"]["rules"]) {
        if (rule.value("ip_version", 0) == 6 && rule.value("action", "") == "reject") rejectsIpv6 = true;
        if (rule.value("action", "") == "sniff") sniffs = true;
    }
    CHECK(rejectsIpv6);
    CHECK(sniffs);

    // с включенным ipv6 резать его не надо
    Settings withIpv6;
    withIpv6.ipv6 = true;
    Json ipv6Config = Json::parse(SingBoxConfig::build(proxy, all, withIpv6));
    EQ(ipv6Config["dns"]["strategy"].get<std::string>(), "prefer_ipv4");
    for (const Json& rule : ipv6Config["route"]["rules"]) {
        CHECK(!(rule.value("ip_version", 0) == 6 && rule.value("action", "") == "reject"));
    }

    // "только выбранные": остальное идет мимо впн, значит финал уже direct
    Routing only;
    only.appMode = AppMode::Only;
    only.apps = { "telegram.exe" };
    Json onlyConfig = Json::parse(SingBoxConfig::build(proxy, only, settings));
    EQ(onlyConfig["route"]["final"].get<std::string>(), "direct");

    bool hasProcessRule = false;
    for (const Json& rule : onlyConfig["route"]["rules"]) {
        if (rule.find("process_name") == rule.end()) continue;
        if (rule["process_name"][0].get<std::string>() == "telegram.exe" &&
            rule.value("outbound", "") == "proxy") {
            hasProcessRule = true;
        }
    }
    CHECK(hasProcessRule);

    // wireguard уезжает в endpoints, а в outbounds остается только direct
    Proxy wg = LinkParser::toProxy(
        "wireguard://aGVsbG8td29ybGQtcHJpdmF0ZS1rZXktc3RyaW5nMTI%3D@example.com:51820"
        "?publickey=aGVsbG8td29ybGQtcHVibGljLWtleS1zdHJpbmcxMjM%3D&address=10.7.0.2%2F32");
    Json wgConfig = Json::parse(SingBoxConfig::build(wg, all, settings));
    CHECK(wgConfig.find("endpoints") != wgConfig.end());
    EQ((long long)wgConfig["outbounds"].size(), 1);
    EQ(wgConfig["outbounds"][0]["type"].get<std::string>(), "direct");

    // домены пользователя и готовые наборы попадают и в маршруты, и в dns
    Routing withDomains;
    withDomains.directRuSites = true;
    withDomains.directDomains = { "https://KinoPoisk.ru/film" };
    Json domainsConfig = Json::parse(SingBoxConfig::build(proxy, withDomains, settings));
    bool hasDomain = false;
    for (const Json& rule : domainsConfig["route"]["rules"]) {
        if (rule.find("domain_suffix") == rule.end()) continue;
        for (const Json& item : rule["domain_suffix"]) {
            if (item.get<std::string>() == "kinopoisk.ru") hasDomain = true;
        }
    }
    CHECK(hasDomain);
    CHECK(domainsConfig["dns"].find("rules") != domainsConfig["dns"].end());

    // прямым доменам AAAA не отдаем: наружу они идут мимо туннеля, а ipv6 там обычно нет
    bool dropsAaaa = false;
    bool asksLocal = false;
    for (const Json& rule : domainsConfig["dns"]["rules"]) {
        if (rule.value("action", "") == "predefined" &&
            rule.find("query_type") != rule.end() &&
            rule["query_type"][0].get<std::string>() == "AAAA" &&
            rule.value("rcode", "") == "NOERROR") {
            dropsAaaa = true;
        }
        if (rule.value("server", "") == "dns-local") asksLocal = true;
    }
    CHECK(dropsAaaa);
    CHECK(asksLocal);

    // готовые списки от sing-box качаются через туннель и ложатся в кеш
    Json geoConfig = Json::parse(SingBoxConfig::build(proxy, withDomains, settings,
                                                      SingBoxConfig::Ports(), "C:\\vinyl\\geo"));
    CHECK(geoConfig["route"].find("rule_set") != geoConfig["route"].end());
    bool geoThroughProxy = false;
    for (const Json& source : geoConfig["route"]["rule_set"]) {
        if (source.value("tag", "") != "geosite-ru") continue;
        geoThroughProxy = source.value("type", "") == "remote" &&
                          source["http_client"].value("detour", "") == "proxy" &&
                          source.value("update_interval", "") == "7d";
    }
    CHECK(geoThroughProxy);
    CHECK(geoConfig["experimental"]["cache_file"]["enabled"].get<bool>());

    bool geoGoesDirect = false;
    for (const Json& rule : geoConfig["route"]["rules"]) {
        if (rule.find("rule_set") == rule.end()) continue;
        if (rule.value("outbound", "") == "direct") geoGoesDirect = true;
    }
    CHECK(geoGoesDirect);

    // без галок наборы не качаем вовсе, незачем ходить в сеть
    Routing bare;
    bare.bypassBanks = false;
    Json bareConfig = Json::parse(SingBoxConfig::build(proxy, bare, settings,
                                                       SingBoxConfig::Ports(), "C:\\vinyl\\geo"));
    CHECK(bareConfig["route"].find("rule_set") == bareConfig["route"].end());
    CHECK(bareConfig["experimental"].find("cache_file") == bareConfig["experimental"].end());

    // режим без прав администратора: вместо адаптера обычный локальный прокси,
    // адрес которого ядро само прописывает в настройки винды
    Settings proxyMode;
    proxyMode.transport = Transport::Proxy;
    Json proxyConfig = Json::parse(SingBoxConfig::build(proxy, all, proxyMode));
    EQ(proxyConfig["inbounds"][0]["type"].get<std::string>(), "mixed");
    CHECK(proxyConfig["inbounds"][0]["set_system_proxy"].get<bool>());
    EQ(proxyConfig["inbounds"][0]["listen"].get<std::string>(), "127.0.0.1");
    EQ((long long)proxyConfig["inbounds"][0]["listen_port"].get<int>(), SingBoxConfig::kProxyPort);
    // маршруты от режима не зависят, иначе в прокси пропал бы обход рф-сайтов
    EQ(proxyConfig["route"]["final"].get<std::string>(), "proxy");

    // защита при обрыве в этом режиме тоже держит прокси, иначе браузер уйдет мимо
    Json proxyBlocking = Json::parse(SingBoxConfig::buildBlocking(proxyMode));
    EQ(proxyBlocking["inbounds"][0]["type"].get<std::string>(), "mixed");
    EQ(proxyBlocking["route"]["rules"][0]["action"].get<std::string>(), "reject");

    // режим переживает перезапуск вместе с остальными настройками
    AppState withProxy;
    withProxy.settings.transport = Transport::Proxy;
    AppState reloaded = Storage::fromJson(Storage::toJson(withProxy));
    CHECK(reloaded.settings.transport == Transport::Proxy);

    // Режим "только выбранные сайты": все идет напрямую, список — через туннель.
    Routing onlySites;
    onlySites.siteMode = SiteMode::Only;
    onlySites.directDomains = { "rutracker.org", "https://Youtube.com/watch" };
    onlySites.directRuSites = true;   // наборы рф-сайтов в этом режиме не нужны
    Json onlyConfig2 = Json::parse(SingBoxConfig::build(proxy, onlySites, settings,
                                                        SingBoxConfig::Ports(), "C:\\vinyl\\geo"));
    EQ(onlyConfig2["route"]["final"].get<std::string>(), "direct");
    EQ(onlyConfig2["dns"]["final"].get<std::string>(), "dns-local");
    CHECK(onlyConfig2["route"].find("rule_set") == onlyConfig2["route"].end());

    bool listedGoesToProxy = false;
    for (const Json& rule : onlyConfig2["route"]["rules"]) {
        if (rule.find("domain_suffix") == rule.end()) continue;
        if (rule.value("outbound", "") != "proxy") continue;
        for (const Json& item : rule["domain_suffix"]) {
            if (item.get<std::string>() == "rutracker.org") listedGoesToProxy = true;
        }
    }
    CHECK(listedGoesToProxy);

    // адреса для этих сайтов спрашиваем через туннель: местный резолвер врет на блокировках
    bool listedAsksRemote = false;
    for (const Json& rule : onlyConfig2["dns"]["rules"]) {
        if (rule.value("server", "") == "dns-remote") listedAsksRemote = true;
        // подавление AAAA тут ни к чему: список идет в туннель
        CHECK(rule.value("action", "") != "predefined");
    }
    CHECK(listedAsksRemote);

    // режим переживает перезапуск
    AppState withSiteMode;
    withSiteMode.routing.siteMode = SiteMode::Only;
    CHECK(Storage::fromJson(Storage::toJson(withSiteMode)).routing.siteMode == SiteMode::Only);

    // Группа автовыбора: ядро само меряет задержку и держит лучший сервер.
    SingBoxConfig::Target target;
    target.group.push_back({ "srv-a", LinkParser::toProxy("trojan://p@a.tld:443", "srv-a") });
    target.group.push_back({ "srv-b", LinkParser::toProxy("trojan://p@b.tld:443", "srv-b") });
    Json groupConfig = Json::parse(SingBoxConfig::build(target, all, settings));
    const Json& urltest = groupConfig["outbounds"][0];
    EQ(urltest["type"].get<std::string>(), "urltest");
    // группа должна называться так же, как одиночный прокси, иначе маршруты не найдут ее
    EQ(urltest["tag"].get<std::string>(), "proxy");
    EQ((long long)urltest["outbounds"].size(), 2);
    EQ(urltest["outbounds"][0].get<std::string>(), "srv-a");
    CHECK(!urltest["interrupt_exist_connections"].get<bool>());
    // участники лежат рядом со своими тегами, плюс direct
    EQ((long long)groupConfig["outbounds"].size(), 4);
    EQ(groupConfig["outbounds"][1]["tag"].get<std::string>(), "srv-a");
    EQ(groupConfig["route"]["final"].get<std::string>(), "proxy");

    // Без локальных файлов наборы не подключаем вовсе: ядро отказывается стартовать,
    // если не смогло их скачать, и человек остается вообще без связи.
    CHECK(domainsConfig["route"].find("rule_set") == domainsConfig["route"].end());
    const std::string geoDir = "C:\\vinyl\\geo";
    Json withGeo = Json::parse(SingBoxConfig::build(proxy, withDomains, settings,
                                                    SingBoxConfig::Ports(), geoDir));
    CHECK(withGeo["route"].find("rule_set") != withGeo["route"].end());
    bool hasInitial = false;
    for (const Json& source : withGeo["route"]["rule_set"]) {
        if (source.value("tag", "") != "geosite-ru") continue;
        hasInitial = source.value("initial_path", "") == geoDir + "\\geosite-category-ru.srs";
    }
    CHECK(hasInitial);
    CHECK((long long)SingBoxConfig::geoFileNames().size() == 4);

    // глухой туннель: адаптер поднят, наружу не уходит ничего
    Json blocking = Json::parse(SingBoxConfig::buildBlocking(settings));
    EQ(blocking["inbounds"][0]["type"].get<std::string>(), "tun");
    CHECK(blocking["inbounds"][0]["strict_route"].get<bool>());
    EQ((long long)blocking["route"]["rules"].size(), 1);
    EQ(blocking["route"]["rules"][0]["action"].get<std::string>(), "reject");
    // условий у правила быть не должно: иначе часть трафика пройдет мимо защиты
    EQ((long long)blocking["route"]["rules"][0].size(), 1);
}

// --- файл состояния ---

void testStorage() {
    group("состояние");

    AppState state;
    Server server;
    server.id = "abc";
    server.name = "Тест";
    server.protocol = Protocol::Hysteria2;
    server.host = "h.tld";
    server.port = 443;
    server.link = "hysteria2://pass@h.tld:443";
    server.flag = Flags::flagOf("NL");
    server.subscriptionId = "sub-1";
    state.servers.push_back(server);

    Subscription sub;
    sub.id = "sub-1";
    sub.name = "Моя подписка";
    sub.url = "https://example.com/sub";
    sub.totalBytes = 1024;
    state.subscriptions.push_back(sub);

    state.selectedId = "abc";
    state.routing.appMode = AppMode::Except;
    state.routing.apps = { "chrome.exe" };
    state.routing.directDomains = { "sber.ru" };
    state.routing.directRuSites = true;
    state.settings.dns = RemoteDns::Quad9;
    state.settings.ipv6 = true;
    state.settings.autoConnect = true;

    AppState back = Storage::fromJson(Storage::toJson(state));
    EQ((long long)back.servers.size(), 1);
    EQ(back.servers[0].name, "Тест");
    EQ(back.servers[0].flag, Flags::flagOf("NL"));
    CHECK(back.servers[0].protocol == Protocol::Hysteria2);
    EQ(back.servers[0].subscriptionId, "sub-1");
    EQ((long long)back.subscriptions.size(), 1);
    EQ(back.subscriptions[0].name, "Моя подписка");
    EQ(back.selectedId, "abc");
    CHECK(back.routing.appMode == AppMode::Except);
    EQ((long long)back.routing.apps.size(), 1);
    CHECK(back.routing.directRuSites);
    CHECK(back.settings.dns == RemoteDns::Quad9);
    CHECK(back.settings.ipv6);
    CHECK(back.settings.autoConnect);

    // битый файл не должен ронять программу, просто пустое состояние
    AppState broken = Storage::fromJson("{ это не json");
    CHECK(broken.servers.empty());
    EQ(broken.selectedId, "auto");

    // сервер без обязательных полей пропускаем, остальные читаем
    AppState partial = Storage::fromJson(
        R"({"servers":[{"id":"1"},{"id":"2","protocol":"VLESS","link":"vless://x@h:1"}]})");
    EQ((long long)partial.servers.size(), 1);
    EQ(partial.servers[0].id, "2");

    AppState numbers = Storage::fromJson(R"({"subscriptions":[{"id":"s","url":"https://example.invalid",
        "upload":-5,"download":1e100,"total":18446744073709551615}],"selectedId":"missing"})");
    EQ(numbers.subscriptions[0].uploadBytes, 0);
    EQ(numbers.subscriptions[0].downloadBytes, 0);
    CHECK(numbers.subscriptions[0].totalBytes > 0);
    EQ(numbers.selectedId, "auto");
    state.servers.push_back(server);
    state.subscriptions.push_back(sub);
    AppState duplicates = Storage::fromJson(Storage::toJson(state));
    EQ(duplicates.servers.size(), 1);
    EQ(duplicates.subscriptions.size(), 1);
    EQ(fmt::date(9223372036854775807ll), L"");
}

// --- форматирование ---

void testFormat() {
    group("форматирование");

    EQ(fmt::bytes(512), L"512 Б");
    EQ(fmt::bytes(2048), L"2 КБ");
    EQ(fmt::bytes(5 * 1024 * 1024), L"5,0 МБ");
    EQ(fmt::speed(1024), L"1 КБ/с");
    EQ(fmt::duration(59), L"00:59");
    EQ(fmt::duration(61), L"01:01");
    EQ(fmt::duration(3661), L"1:01:01");

    EQ(fmt::serversWord(1), L"сервер");
    EQ(fmt::serversWord(2), L"сервера");
    EQ(fmt::serversWord(5), L"серверов");
    EQ(fmt::serversWord(11), L"серверов");
    EQ(fmt::serversWord(21), L"сервер");
    EQ(fmt::serversWord(122), L"сервера");
}

// --- порядок серверов в списке ---

void testServerSort() {
    group("сортировка серверов");

    std::vector<Server> servers(4);
    servers[0].id = "a"; servers[0].name = "Berlin";    servers[0].flag = Flags::flagOf("DE");
    servers[1].id = "b"; servers[1].name = "Amsterdam"; servers[1].flag = Flags::flagOf("NL");
    servers[2].id = "c"; servers[2].name = "Tokyo";     servers[2].flag = Flags::flagOf("JP");
    servers[3].id = "d"; servers[3].name = "Paris";     servers[3].flag = "";

    // c не ответил, d вообще не пинговали — оба должны оказаться в конце
    const std::map<std::string, int> pings = { { "a", 120 }, { "b", 40 }, { "c", -1 } };

    auto order = [&](ServerSort mode, const std::set<std::string>& favorites) {
        std::vector<size_t> indexes = { 0, 1, 2, 3 };
        sortServers(servers, indexes, mode, pings, favorites);
        std::string out;
        for (size_t i : indexes) out += servers[i].id;
        return out;
    };

    // порядок панели не трогаем
    EQ(order(ServerSort::Default, {}), "abcd");
    EQ(order(ServerSort::Ping, {}), "bacd");
    EQ(order(ServerSort::Name, {}), "badc");
    // без флага страна неизвестна, такие уходят вниз
    EQ(order(ServerSort::Country, {}), "acbd");

    // избранное всегда сверху, внутри избранных работает тот же признак
    EQ(order(ServerSort::Default, { "c" }), "cabd");
    EQ(order(ServerSort::Ping, { "c" }), "cbad");
    EQ(order(ServerSort::Ping, { "c", "d" }), "cdba");

    // пустой список не должен падать
    std::vector<size_t> empty;
    sortServers(servers, empty, ServerSort::Ping, pings, {});
    CHECK(empty.empty());

    EQ(serverSortKey(ServerSort::Country), "COUNTRY");
    ServerSort back = ServerSort::Default;
    CHECK(serverSortFromKey("PING", back));
    CHECK(back == ServerSort::Ping);
    CHECK(!serverSortFromKey("ЧУШЬ", back));
    CHECK(back == ServerSort::Ping);
}

// --- проверка соединения ---

void testWhoami() {
    group("проверка соединения");

    whoami::Where where;
    CHECK(whoami::parse(R"({"ip":"1.2.3.4","success":true,"country":"Japan"})", where));
    EQ(where.ip, "1.2.3.4");
    EQ(where.country, "Japan");
    CHECK(where.ok);

    // второй сервис называет страну иначе
    whoami::Where other;
    CHECK(whoami::parse(R"({"ip":"5.6.7.8","country_iso":"NL"})", other));
    EQ(other.country, "NL");

    // ipwho.is на ошибке отвечает двухсотым, но с success: false
    whoami::Where failed;
    CHECK(!whoami::parse(R"({"success":false,"message":"Invalid IP"})", failed));
    CHECK(!failed.ok);

    // мусор и обрезанный ответ не должны ронять программу
    whoami::Where broken;
    CHECK(!whoami::parse("не json вовсе", broken));
    CHECK(!whoami::parse("{\"ip\":", broken));
    CHECK(!whoami::parse("[]", broken));
    CHECK(!whoami::parse(R"({"country":"Japan"})", broken));

    // битую кодировку от сервиса чиним, а не тащим в интерфейс
    whoami::Where dirty;
    CHECK(whoami::parse("{\"ip\":\"9.9.9.9\",\"country\":\"badÿ\"}", dirty));
    CHECK(text::isValidUtf8(dirty.country));
}

// --- сравнение версий ---

void testUpdate() {
    group("версии");
    CHECK(update::isNewer("2.3.0", "2.2.0"));
    CHECK(update::isNewer("v2.3.0", "2.2.9"));
    // по строкам 2.10 меньше 2.9, поэтому сравниваем числами
    CHECK(update::isNewer("2.10.0", "2.9.3"));
    CHECK(update::isNewer("3.0.0", "2.99.99"));
    CHECK(update::isNewer("2.2.1", "2.2"));
    CHECK(!update::isNewer("2.2.0", "2.2.0"));
    CHECK(!update::isNewer("2.1.9", "2.2.0"));
    CHECK(!update::isNewer("2.2", "2.2.0"));
    // предрелизы и мусор за номером не считаем поводом обновляться
    CHECK(!update::isNewer("2.2.0-beta", "2.2.0"));
    CHECK(!update::isNewer("", "2.2.0"));
    CHECK(!update::isNewer("никакая", "2.2.0"));
}

// --- поле ввода ---

// буфер обмена в тестах не трогаем: ctrl+c/v уйдут в систему и утащат чужой текст
void testTextInput() {
    group("поле ввода");

    TextInput in;
    CHECK(!in.active());
    // закрытое поле клавиши не ест, иначе окно перестанет слышать пробел и F5
    CHECK(in.key(VK_LEFT, false, false, nullptr) == TextInput::Key::Ignored);

    in.open(L"старое", 512, true);
    CHECK(in.active());
    // открыли - весь текст выделен, первый символ его заменит
    EQ((long long)in.state().selFrom, 0);
    EQ((long long)in.state().selTo, 6);
    in.insert(L"н");
    EQ(in.value(), std::wstring(L"н"));
    EQ((long long)in.state().caret, 1);

    in.insert(L"овое");
    EQ(in.value(), std::wstring(L"новое"));

    // каретка ходит и упирается в края, а не улетает в минус
    in.moveCaret(-100, false);
    EQ((long long)in.state().caret, 0);
    in.moveCaret(100, false);
    EQ((long long)in.state().caret, 5);

    // shift тянет выделение от неподвижного края
    in.moveCaret(-2, true);
    EQ((long long)in.state().selFrom, 3);
    EQ((long long)in.state().selTo, 5);
    in.moveCaret(-1, true);
    EQ((long long)in.state().selFrom, 2);
    EQ((long long)in.state().selTo, 5);
    // и схлопывается, когда идем обратно без shift
    in.moveCaret(1, false);
    EQ((long long)in.state().selFrom, (long long)in.state().selTo);

    // home и end
    CHECK(in.key(VK_HOME, false, false, nullptr) == TextInput::Key::Handled);
    EQ((long long)in.state().caret, 0);
    CHECK(in.key(VK_END, false, false, nullptr) == TextInput::Key::Handled);
    EQ((long long)in.state().caret, 5);

    // backspace на пустом месте ничего не ломает
    in.key(VK_HOME, false, false, nullptr);
    CHECK(in.key(VK_BACK, false, false, nullptr) == TextInput::Key::Handled);
    EQ(in.value(), std::wstring(L"новое"));
    CHECK(in.key(VK_DELETE, false, false, nullptr) == TextInput::Key::Handled);
    EQ(in.value(), std::wstring(L"овое"));

    // вставка поверх выделения заменяет его
    in.selectAll();
    in.insert(L"текст");
    EQ(in.value(), std::wstring(L"текст"));
    // delete с выделением убирает кусок целиком
    in.selectAll();
    CHECK(in.key(VK_DELETE, false, false, nullptr) == TextInput::Key::Handled);
    EQ(in.value(), std::wstring(L""));

    // enter и escape поле не решает само: что делать, знает окно
    CHECK(in.key(VK_RETURN, false, false, nullptr) == TextInput::Key::Commit);
    CHECK(in.key(VK_ESCAPE, false, false, nullptr) == TextInput::Key::Cancel);
    // буква без ctrl уходит в WM_CHAR, ловить ее тут нельзя
    CHECK(in.key('A', false, false, nullptr) == TextInput::Key::Ignored);
    CHECK(in.key('V', false, false, nullptr) == TextInput::Key::Ignored);

    // потолок длины: лишнее не лезет и не обрезается на полпути
    TextInput tight;
    tight.open(L"", 5, true);
    tight.insert(L"абв");
    tight.insert(L"гдеё");
    EQ(tight.value(), std::wstring(L"абв"));
    tight.insert(L"гд");
    EQ(tight.value(), std::wstring(L"абвгд"));

    // счетчик правок: по нему окно понимает, что текст изменился и пора фильтровать
    TextInput counted;
    counted.open(L"аб", 512, true);
    const unsigned before = counted.revision();
    counted.moveCaret(-1, false);
    counted.moveCaret(1, true);
    EQ((long long)counted.revision(), (long long)before);
    counted.insert(L"в");
    CHECK(counted.revision() != before);

    // клик мимо конца строки ставит каретку в конец, а не за него
    counted.placeCaret(9999);
    EQ((long long)counted.state().caret, (long long)counted.value().size());

    // закрытое поле пустое: черновик держит окно, а не поле
    counted.close();
    CHECK(!counted.active());
    EQ(counted.value(), std::wstring(L""));

    // каретка мигает от последней активности, полпериода - 530 мс
    TextInput blinking;
    blinking.open(L"", 512, true);
    blinking.wake(100000);
    CHECK(blinking.state().caretOn);
    CHECK(!blinking.blink(100100));
    CHECK(blinking.blink(100700));
    CHECK(!blinking.state().caretOn);
    CHECK(blinking.blink(101200));
    CHECK(blinking.state().caretOn);
}

// --- разбор машины ---

void testEnv() {
    group("машина");

    // hyper-v, wsl и docker поднимают свои адаптеры и путают автовыбор интерфейса
    CHECK(env::classify(L"Hyper-V Virtual Ethernet Adapter", 6) == env::Link::Virtual);
    CHECK(env::classify(L"Hyper-V Virtual Ethernet Adapter #2", 6) == env::Link::Virtual);
    CHECK(env::classify(L"VMware Virtual Ethernet Adapter for VMnet8", 6) == env::Link::Virtual);
    CHECK(env::classify(L"VirtualBox Host-Only Ethernet Adapter", 6) == env::Link::Virtual);
    CHECK(env::classify(L"Microsoft KM-TEST Loopback Adapter", 6) == env::Link::Virtual);

    // чужие туннели: из-за них дерутся маршруты по умолчанию
    CHECK(env::classify(L"WireGuard Tunnel", 6) == env::Link::Tunnel);
    CHECK(env::classify(L"TAP-Windows Adapter V9", 6) == env::Link::Tunnel);
    CHECK(env::classify(L"Wintun Userspace Tunnel", 6) == env::Link::Tunnel);
    CHECK(env::classify(L"Cloudflare WARP", 6) == env::Link::Tunnel);
    CHECK(env::classify(L"Cisco AnyConnect Virtual Miniport Adapter", 6) == env::Link::Tunnel);
    // на sing-box работаем не только мы: такой адаптер оставляют и соседние клиенты
    CHECK(env::classify(L"sing-tun Tunnel", 6) == env::Link::Tunnel);
    CHECK(env::classify(L"Tailscale Tunnel", 6) == env::Link::Tunnel);
    // teredo и isatap приходят с типом туннеля и без говорящего имени
    CHECK(env::classify(L"Teredo Tunneling Pseudo-Interface", 131) == env::Link::Tunnel);

    // обычные сетевые карты
    CHECK(env::classify(L"Realtek PCIe GbE Family Controller", 6) == env::Link::Physical);
    CHECK(env::classify(L"Intel(R) Wi-Fi 6 AX201 160MHz", 71) == env::Link::Physical);
    CHECK(env::classify(L"MediaTek Wi-Fi 6 MT7921 Wireless LAN Card", 71) == env::Link::Physical);

    CHECK(env::classify(L"Software Loopback Interface 1", 24) == env::Link::Loopback);
    // петлю определяем по типу: имя у нее в разных локалях свое
    CHECK(env::classify(L"Интерфейс замыкания на себя", 24) == env::Link::Loopback);

    // регистр в описаниях адаптеров какой угодно
    CHECK(env::classify(L"HYPER-V VIRTUAL ETHERNET ADAPTER", 6) == env::Link::Virtual);

    // соседи по машине: антивирусы и другие клиенты
    CHECK(env::knownSecurity("avp.exe") != nullptr);
    CHECK(env::knownSecurity("ekrn.exe") != nullptr);
    CHECK(env::knownSecurity("chrome.exe") == nullptr);
    CHECK(env::knownRival("nekobox.exe") != nullptr);
    CHECK(env::knownRival("wireguard.exe") != nullptr);
    CHECK(env::knownRival("happ.exe") != nullptr);
    // себя соперником не считаем, иначе будем ругаться на собственное ядро
    CHECK(env::knownRival("sing-box.exe") == nullptr);
    CHECK(env::knownRival("vinyl.exe") == nullptr);

    EQ(text::lowerW(L"Hyper-V ADAPTER"), std::wstring(L"hyper-v adapter"));
    // русские буквы латинским правилом не трогаем
    EQ(text::lowerW(L"Сеть"), std::wstring(L"Сеть"));
}

// --- уборка системного прокси ---

// Живьем это не проверить: чтобы увидеть ошибку, надо сначала сломать человеку
// интернет. Поэтому решение отделено от реестра и проверяется тут.
void testSystemProxy() {
    group("системный прокси");

    CHECK(sysproxy::ours(L"127.0.0.1:12080"));
    // порт мог сдвинуться, если основной был занят
    CHECK(sysproxy::ours(L"127.0.0.1:12081"));
    // винда умеет хранить разные адреса по протоколам, наш может быть в середине строки
    CHECK(sysproxy::ours(L"http=127.0.0.1:12080;https=127.0.0.1:12080"));
    CHECK(!sysproxy::ours(L"proxy.company.local:3128"));
    CHECK(!sysproxy::ours(L"127.0.0.1:8080"));
    CHECK(!sysproxy::ours(L""));

    sysproxy::Saved nothing;

    // Прокси выключен — не наше дело.
    CHECK(sysproxy::plan(false, L"127.0.0.1:12080", nothing).action == sysproxy::Plan::Action::Leave);

    // Чужой прокси не трогаем никогда, даже если запись о старом у нас есть.
    sysproxy::Saved corporate;
    corporate.valid = true;
    corporate.enabled = true;
    corporate.server = L"proxy.company.local:3128";
    CHECK(sysproxy::plan(true, L"proxy.company.local:3128", corporate).action == sysproxy::Plan::Action::Leave);
    CHECK(sysproxy::plan(true, L"10.0.0.1:8080", nothing).action == sysproxy::Plan::Action::Leave);

    // Остался наш адрес, а до нас было пусто — просто убираем.
    CHECK(sysproxy::plan(true, L"127.0.0.1:12080", nothing).action == sysproxy::Plan::Action::Clear);

    // Остался наш адрес, а до нас стоял корпоративный — возвращаем корпоративный.
    corporate.skip = L"*.company.local;<local>";
    const sysproxy::Plan back = sysproxy::plan(true, L"127.0.0.1:12080", corporate);
    CHECK(back.action == sysproxy::Plan::Action::Restore);
    EQ(back.server, std::wstring(L"proxy.company.local:3128"));
    EQ(back.skip, std::wstring(L"*.company.local;<local>"));

    // Запись есть, но прокси до нас был выключен — возвращать нечего, убираем.
    sysproxy::Saved wasOff;
    wasOff.valid = true;
    wasOff.enabled = false;
    CHECK(sysproxy::plan(true, L"127.0.0.1:12080", wasOff).action == sysproxy::Plan::Action::Clear);

    // Битая запись: включено, а адреса нет. Включать пустой прокси нельзя, это и есть
    // "интернет пропал", только нашими руками.
    sysproxy::Saved broken;
    broken.valid = true;
    broken.enabled = true;
    CHECK(sysproxy::plan(true, L"127.0.0.1:12080", broken).action == sysproxy::Plan::Action::Clear);
}

} // namespace

int main() {
    testText();
    testProxyUri();
    testFlags();
    testLinkParser();
    testSubscription();
    testConfig();
    testStorage();
    testFormat();
    testServerSort();
    testWhoami();
    testUpdate();
    testTextInput();
    testEnv();
    testSystemProxy();

    printf("\n----------------------------------------\n");
    if (gFailed == 0) {
        printf("всё хорошо: %d проверок\n", gChecks);
        return 0;
    }
    printf("провалено %d из %d проверок\n", gFailed, gChecks);
    return 1;
}
