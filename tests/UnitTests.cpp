// тесты на логику: строки, ссылки, конфиг, флаги, состояние

#include <cstdio>
#include <limits>
#include <stdexcept>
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
#include "ui/Pace.h"
#include "ui/TextInput.h"
#include "ui/Tray.h"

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

void testCustomDns() {
    group("свой DNS-over-HTTPS");
    HttpsEndpoint endpoint;
    CHECK(HttpsEndpoint::parse(" HTTPS://DNS.Example:8443/profile%2Fid ", endpoint));
    EQ(endpoint.host, "dns.example");
    EQ(endpoint.port, 8443);
    EQ(endpoint.path, "/profile%2Fid");
    EQ(endpoint.url, "https://dns.example:8443/profile%2Fid");
    CHECK(!endpoint.ipLiteral);
    CHECK(HttpsEndpoint::parse("https://1.1.1.1", endpoint));
    EQ(endpoint.path, "/dns-query");
    CHECK(endpoint.ipLiteral);
    CHECK(HttpsEndpoint::parse("https://[2606:4700:4700::1111]:443/dns-query", endpoint));
    EQ(endpoint.host, "2606:4700:4700::1111");
    EQ(endpoint.url, "https://[2606:4700:4700::1111]/dns-query");
    for (const std::string& invalid : {"", "http://dns.example/query", "https://", "https://user:pass@dns.example/",
        "https://dns.example/#fragment", "https://dns.example/query?key=1", "https://dns.example:0/",
        "https://dns.example:65536/", "https://dns.example:bad/", "https://dns.example:/",
        "https://dns.example\\query", "https://dns.example/\r\nfoo", "https://dns.example/%GG",
        "https://.example/", "https://dns..example/", "https://-dns.example/", "https://256.1.1.1/",
        "https://[::1:::2]/", "https://[1:2:3]/", "https://[::gg]/", "https://[::1]evil/",
        "https://[:1::2]/", "https://[1::2:]/"}) {
        const auto old = endpoint.url;
        CHECK(!HttpsEndpoint::parse(invalid, endpoint));
        EQ(endpoint.url, old);
    }
    const Proxy proxy = LinkParser::toProxy("trojan://password@example.com:443");
    Settings custom;
    custom.dns = RemoteDns::Custom;
    custom.customDnsUrl = "https://resolver.example:8443/profile";
    const auto config = Json::parse(SingBoxConfig::build(proxy, Routing{}, custom));
    const auto& remote = config["dns"]["servers"][0];
    EQ(remote["server"].get<std::string>(), "resolver.example");
    EQ(remote["server_port"].get<int>(), 8443);
    EQ(remote["path"].get<std::string>(), "/profile");
    EQ(remote["detour"].get<std::string>(), "proxy");
    EQ(remote["domain_resolver"].get<std::string>(), "dns-local");
    AppState state;
    state.settings = custom;
    const auto back = Storage::fromJson(Storage::toJson(state));
    CHECK(back.settings.dns == RemoteDns::Custom);
    EQ(back.settings.customDnsUrl, custom.customDnsUrl);
    CHECK(Storage::fromJson(R"({"settings":{"dns":"GOOGLE"}})").settings.customDnsUrl.empty());
    custom.customDnsUrl = "http://resolver.example/";
    bool refused = false;
    try { SingBoxConfig::build(proxy, Routing{}, custom); }
    catch (const LinkError&) { refused = true; }
    CHECK(refused);
}

void testInterfaceAndGuardConfig() {
    group("сетевой интерфейс и DNS защиты");
    const Proxy proxy = LinkParser::toProxy("trojan://password@example.com:443");
    AppState state;
    state.settings.outboundInterface = "vEthernet (External)";
    SingBoxConfig::Ports runtime;
    runtime.tunName = "Vinyl-test";
    auto config = Json::parse(SingBoxConfig::build(proxy, Routing{}, state.settings, runtime));
    CHECK(!config["route"].contains("auto_detect_interface"));
    EQ(config["route"]["default_interface"].get<std::string>(), state.settings.outboundInterface);
    EQ(config["inbounds"][0]["interface_name"].get<std::string>(), "Vinyl-test");
    EQ(Storage::fromJson(Storage::toJson(state)).settings.outboundInterface, state.settings.outboundInterface);
    CHECK(Storage::fromJson(R"({"settings":{}})").settings.outboundInterface.empty());
    state.settings.outboundInterface.clear();
    state.settings.killSwitch = true;
    state.settings.dns = RemoteDns::Quad9;
    config = Json::parse(SingBoxConfig::build(proxy, Routing{}, state.settings));
    CHECK(config["route"]["auto_detect_interface"].get<bool>());
    CHECK(!config["route"].contains("default_interface"));
    EQ(config["dns"]["servers"][1]["type"].get<std::string>(), "https");
    EQ(config["dns"]["servers"][1]["server"].get<std::string>(), "9.9.9.9");
    EQ(config["dns"]["servers"][1]["detour"].get<std::string>(), "direct");
    state.settings.dns = RemoteDns::Custom;
    state.settings.customDnsUrl = "https://resolver.example/query";
    config = Json::parse(SingBoxConfig::build(proxy, Routing{}, state.settings));
    EQ(config["dns"]["servers"][1]["server"].get<std::string>(), "1.1.1.1");
    state.settings.transport = Transport::Proxy;
    config = Json::parse(SingBoxConfig::build(proxy, Routing{}, state.settings));
    EQ(config["dns"]["servers"][1]["type"].get<std::string>(), "local");

    env::Snapshot snapshot;
    snapshot.ipv4 = true;
    env::Adapter adapter;
    adapter.name = L"Hyper-V Virtual Ethernet Adapter";
    adapter.alias = L"vEthernet (External)";
    adapter.link = env::Link::Virtual;
    adapter.up = true;
    snapshot.adapters.push_back(adapter);
    CHECK(env::preflight(snapshot, true, true, true, adapter.alias).empty());
    snapshot.adapters[0].up = false;
    auto checks = env::preflight(snapshot, true, true, true, adapter.alias);
    CHECK(checks.front().code == "interface_unavailable" && checks.front().severity == env::Severity::Error);
    snapshot.adapters[0].up = true;
    checks = env::preflight(snapshot, true, true, true, L"Wi-Fi");
    CHECK(checks.front().code == "interface_unavailable");
    snapshot.adapters[0].alias = L"Vinyl-123";
    checks = env::preflight(snapshot, true, true, true, L"Vinyl-123");
    CHECK(checks.front().code == "interface_is_vinyl");
}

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
    // Windows переключает Vinyl только после подтверждённой готовности ядра
    Settings proxyMode;
    proxyMode.transport = Transport::Proxy;
    Json proxyConfig = Json::parse(SingBoxConfig::build(proxy, all, proxyMode));
    EQ(proxyConfig["inbounds"][0]["type"].get<std::string>(), "mixed");
    CHECK(!proxyConfig["inbounds"][0]["set_system_proxy"].get<bool>());
    EQ(proxyConfig["inbounds"][0]["listen"].get<std::string>(), "127.0.0.1");
    EQ((long long)proxyConfig["inbounds"][0]["listen_port"].get<int>(), SingBoxConfig::kProxyPort);
    // маршруты от режима не зависят, иначе в прокси пропал бы обход рф-сайтов
    EQ(proxyConfig["route"]["final"].get<std::string>(), "proxy");

    // защита при обрыве в этом режиме тоже держит прокси, иначе браузер уйдет мимо
    Json proxyBlocking = Json::parse(SingBoxConfig::buildBlocking(proxyMode));
    EQ(proxyBlocking["inbounds"][0]["type"].get<std::string>(), "mixed");
    EQ(proxyBlocking["route"]["rules"][0]["action"].get<std::string>(), "reject");
    CHECK(!proxyBlocking["inbounds"][0]["set_system_proxy"].get<bool>());
    EQ(proxyBlocking["experimental"]["clash_api"]["external_controller"].get<std::string>(),
       "127.0.0.1:" + std::to_string(SingBoxConfig::kClashApiPort));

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
    CHECK(!whoami::parse(R"({"country":"Japan"})", where));
    CHECK(where.ok && where.ip == "1.2.3.4" && where.country == "Japan");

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
    for (const auto* invalid : {"3.0.0-beta", "3.0.0junk", "3.0.0.1", "03.0.0", "3..0", "3.0.", "3", "42949672960.0.0", "3.0.0+meta"})
        CHECK(!update::isNewer(invalid, "2.2.0"));
    CHECK(!update::isNewer("3.0.0", "broken"));

    const std::string base = "https://github.com/claustrophobDev/Vinyl-Releases/releases/";
    Json release = {{"tag_name", "v1.11.0"}, {"draft", false}, {"prerelease", false},
        {"html_url", "file:///unexpected.exe"}, {"assets", Json::array({
            {{"name", "Vinyl-1.11.0.zip"}, {"browser_download_url", base + "download/v1.11.0/Vinyl-1.11.0.zip"}, {"size", 1024}, {"state", "uploaded"}}
        })}};
    const auto parse = [&](const Json& payload, update::Architecture arch = update::Architecture::X64) {
        return update::parseRelease(payload.dump(), "1.10.0", arch);
    };
    const auto result = parse(release);
    CHECK(result.found && result.version == "1.11.0");
    CHECK(result.url == base + "tag/v1.11.0");
    CHECK(!parse(release, update::Architecture::Arm64).found);
    release["assets"].push_back({{"name", "Vinyl-1.11.0-arm64.zip"},
        {"browser_download_url", base + "download/v1.11.0/Vinyl-1.11.0-arm64.zip"}, {"size", 512}, {"state", "uploaded"}});
    CHECK(parse(release, update::Architecture::Arm64).found);
    CHECK(!update::parseRelease(release.dump(), "1.11.0", update::Architecture::X64).found);
    for (const auto* flag : {"draft", "prerelease"}) {
        Json bad = release; bad[flag] = true; CHECK(!parse(bad).found);
        bad[flag] = "false"; CHECK(!parse(bad).found);
        bad.erase(flag); CHECK(!parse(bad).found);
    }
    for (const auto* tag : {"v3.0.0-beta", "v3.0.0/trap", " v1.11.0", "v1.11", "v01.11.0"}) {
        Json bad = release; bad["tag_name"] = tag; CHECK(!parse(bad).found);
    }
    for (const auto* url : {"file:///archive.zip", "https://evil.example/Vinyl-1.11.0.zip", "http://github.com/claustrophobDev/Vinyl-Releases/releases/download/v1.11.0/Vinyl-1.11.0.zip"}) {
        Json bad = release; bad["assets"][0]["browser_download_url"] = url; CHECK(!parse(bad).found);
    }
    for (const auto& size : {Json(0), Json(-1), Json("1024"), Json(1.5)}) {
        Json bad = release; bad["assets"][0]["size"] = size; CHECK(!parse(bad).found);
    }
    Json incomplete = release; incomplete["assets"][0]["state"] = "new"; CHECK(!parse(incomplete).found);
    incomplete["assets"] = Json::array(); CHECK(!parse(incomplete).found);
    CHECK(!update::parseRelease("not json", "1.10.0", update::Architecture::X64).found);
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

// --- проверка перед подключением ---

void testPreflight() {
    group("проверка перед подключением");

    const auto find = [](const std::vector<env::Check>& checks, const char* code) -> const env::Check* {
        for (const env::Check& item : checks) {
            if (item.code == code) return &item;
        }
        return nullptr;
    };
    const auto blocks = [](const std::vector<env::Check>& checks) {
        for (const env::Check& item : checks) {
            if (item.severity == env::Severity::Error) return true;
        }
        return false;
    };

    env::Snapshot healthy;
    healthy.arch = L"x64";
    healthy.ipv4 = true;
    CHECK(env::preflight(healthy, true, true, true).empty());
    CHECK(env::preflight(healthy, false, true, true).empty());

    // Без ядра не работает ни один транспорт, переключение режима не поможет.
    for (bool tunnel : { false, true }) {
        const auto checks = env::preflight(healthy, tunnel, false, true);
        EQ(checks.size(), 1);
        const env::Check* missing = find(checks, "core_missing");
        CHECK(missing != nullptr);
        if (missing) {
            CHECK(missing->severity == env::Severity::Error);
            CHECK(missing->action == env::Action::None);
            CHECK(!missing->title.empty());
            CHECK(!missing->detail.empty());
        }
    }

    const auto noDriver = env::preflight(healthy, true, true, false);
    const env::Check* driver = find(noDriver, "wintun_missing");
    CHECK(driver != nullptr);
    if (driver) {
        CHECK(driver->severity == env::Severity::Error);
        CHECK(driver->action == env::Action::UseProxy);
    }
    CHECK(env::preflight(healthy, false, true, false).empty());

    env::Snapshot arm = healthy;
    arm.arch = L"ARM64";
    arm.emulated = true;
    const auto emulated = env::preflight(arm, true, true, true);
    const env::Check* architecture = find(emulated, "tunnel_emulated");
    CHECK(architecture != nullptr);
    if (architecture) {
        CHECK(architecture->severity == env::Severity::Error);
        CHECK(architecture->action == env::Action::UseProxy);
    }
    CHECK(env::preflight(arm, false, true, false).empty());
    arm.emulated = false;
    CHECK(env::preflight(arm, true, true, true).empty());
    arm.arch = L"x64";
    arm.emulated = true;
    CHECK(env::preflight(arm, true, true, true).empty());

    // Когда пропали оба файла, не предлагаем заведомо неработающий режим прокси.
    arm.arch = L"arm64";
    const auto missingFiles = env::preflight(arm, true, false, false);
    CHECK(blocks(missingFiles));
    EQ(missingFiles.size(), 3);
    for (const env::Check& item : missingFiles) CHECK(item.action == env::Action::None);

    // Другой клиент и даже активный туннель — повод проверить сеть, не запрет.
    env::Snapshot busy = healthy;
    busy.rivals.push_back(L"Happ");
    for (bool tunnel : { false, true }) {
        const auto checks = env::preflight(busy, tunnel, true, true);
        CHECK(find(checks, "vpn_running") != nullptr);
        CHECK(!blocks(checks));
    }
    busy.rivals.clear();
    env::Adapter adapter;
    adapter.name = L"sing-tun Tunnel";
    adapter.link = env::Link::Tunnel;
    adapter.up = true;
    busy.adapters.push_back(adapter);
    const auto previousTunnel = env::preflight(busy, true, true, true);
    CHECK(find(previousTunnel, "tunnel_active") != nullptr);
    CHECK(!blocks(previousTunnel));
    busy.adapters[0].up = false;
    busy.adapters[0].gateway = true;
    CHECK(env::preflight(busy, true, true, true).empty());
    busy.adapters[0].up = true;
    busy.adapters[0].link = env::Link::Virtual;
    CHECK(env::preflight(busy, true, true, true).empty());

    // Неполный снимок не доказывает, что интернета нет.
    env::Snapshot unknown;
    CHECK(env::preflight(unknown, true, true, true).empty());
    env::Snapshot ipv6Only = healthy;
    ipv6Only.ipv4 = false;
    ipv6Only.ipv6 = true;
    const auto ipv6 = env::preflight(ipv6Only, true, true, true);
    CHECK(find(ipv6, "ipv4_unavailable") != nullptr);
    CHECK(!blocks(ipv6));
    ipv6Only.ipv6 = false;
    adapter.link = env::Link::Physical;
    ipv6Only.adapters.push_back(adapter);
    const auto noAddress = env::preflight(ipv6Only, true, true, true);
    CHECK(find(noAddress, "ipv4_unavailable") != nullptr);
    CHECK(!blocks(noAddress));

    env::Snapshot proxy = healthy;
    proxy.systemProxy = true;
    proxy.systemProxyServer = L"private-proxy.example.invalid:3128";
    const auto externalProxy = env::preflight(proxy, false, true, true);
    CHECK(find(externalProxy, "system_proxy") != nullptr);
    CHECK(!blocks(externalProxy));
    CHECK(env::preflight(proxy, true, true, true).empty());
    proxy.systemProxy = false;
    CHECK(env::preflight(proxy, false, true, true).empty());
    proxy.systemProxy = true;
    proxy.systemProxyServer = L"127.0.0.1:12081";
    CHECK(env::preflight(proxy, false, true, true).empty());
    proxy.systemProxyServer = L"http=127.0.0.1:12080;https=127.0.0.1:12080";
    CHECK(env::preflight(proxy, false, true, true).empty());
    proxy.systemProxyServer.clear();
    CHECK(env::preflight(proxy, false, true, true).empty());

    // Сообщение для интерфейса и код для журнала не раскрывают данные снимка.
    env::Snapshot privateNetwork = arm;
    const std::wstring secret = L"private-value-must-not-leak";
    privateNetwork.ipv4 = false;
    privateNetwork.systemProxy = true;
    privateNetwork.systemProxyServer = secret;
    privateNetwork.dns.push_back(secret);
    privateNetwork.rivals.push_back(secret);
    adapter.name = secret;
    adapter.link = env::Link::Tunnel;
    privateNetwork.adapters.push_back(adapter);
    for (bool tunnel : { false, true }) {
        const auto checks = env::preflight(privateNetwork, tunnel, false, false);
        bool warningSeen = false;
        for (const env::Check& item : checks) {
            CHECK(item.title.find(secret) == std::wstring::npos);
            CHECK(item.detail.find(secret) == std::wstring::npos);
            CHECK(item.code.find(text::narrow(secret)) == std::string::npos);
            if (item.severity == env::Severity::Warning) warningSeen = true;
            if (item.severity == env::Severity::Error) CHECK(!warningSeen);
        }
        CHECK(warningSeen);
    }
}

void testTray() {
    group("модель трея");
    AppState state;
    state.selectedId = kAutoServerId;
    std::map<std::string, int> pings;
    const auto empty = tray::makeMenu(state, pings, false, false, nullptr);
    CHECK(!empty.toggleEnabled);
    EQ(empty.toggleLabel, std::wstring(L"Подключить"));
    EQ(static_cast<long long>(empty.servers.size()), 1);
    EQ(empty.servers.front().id, kAutoServerId);
    CHECK(empty.servers.front().selected);
    CHECK(empty.fallbackServer.empty());
    CHECK(tray::makeMenu(state, pings, true, false, nullptr).toggleEnabled);

    for (int i = 0; i < 11; ++i) {
        Server server;
        server.id = "tray-" + std::to_string(i);
        server.name = "Server " + std::to_string(i);
        pings[server.id] = 100 - i;
        state.servers.push_back(server);
    }
    state.servers.back().unsupported = "unsupported transport";
    state.favorites.insert("tray-1");
    state.selectedId = "tray-4";
    const auto menu = tray::makeMenu(state, pings, true, false, &state.servers.front());
    CHECK(menu.toggleEnabled);
    EQ(menu.toggleLabel, std::wstring(L"Отключить"));
    EQ(static_cast<long long>(menu.servers.size()), 9); // автовыбор и восемь серверов
    EQ(menu.servers[1].id, std::string("tray-1")); // избранное сохраняет приоритет
    EQ(menu.servers[2].id, std::string("tray-9")); // дальше лучшие по пингу
    CHECK(menu.servers[2].label.find(L"91 мс") != std::wstring::npos);
    int selected = 0;
    for (const auto& item : menu.servers) {
        CHECK(item.id != "tray-10");
        if (item.selected) { ++selected; EQ(item.id, std::string("tray-4")); }
    }
    EQ(static_cast<long long>(selected), 1);
    const auto busy = tray::makeMenu(state, pings, true, true, &state.servers.front());
    CHECK(!busy.toggleEnabled);
    EQ(busy.toggleLabel, std::wstring(L"Подождите…"));
    EQ(state.servers.front().id, std::string("tray-0")); // меню не переставляет подписку

    // Меню держит собственный снимок, пока в фоне обновляется подписка.
    state.servers[1].name = "Renamed";
    CHECK(menu.servers[1].label.find(L"Server 1") != std::wstring::npos);
    state.servers.resize(1);
    pings[state.servers.front().id] = -1;
    const auto noPing = tray::makeMenu(state, pings, false, false, &state.servers.front());
    CHECK(noPing.servers[1].label.find(L"мс") == std::wstring::npos);
}

// --- уборка системного прокси ---

// Политика проверяется без Windows, полный цикл записи — в отдельной ветке
// реестра, которая не является Internet Settings и не уведомляет WinINet.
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
    CHECK(sysproxy::ours(L"http://127.0.0.1:12080", 12080));
    CHECK(sysproxy::ours(L" http=127.0.0.1:12081 ; https=127.0.0.1:12081 ", 12081));
    CHECK(!sysproxy::ours(L"127.0.0.1:12081", 12080));
    CHECK(!sysproxy::ours(L"proxy127.0.0.1:12080"));
    CHECK(!sysproxy::ours(L"127.0.0.1:120800"));
    CHECK(!sysproxy::ours(L"127.0.0.1:12080.example.org"));
    CHECK(!sysproxy::ours(L"http=127.0.0.1:12080;https=proxy.company.local:3128"));
    CHECK(!sysproxy::ours(L"http=127.0.0.1:12080;https=127.0.0.1:12081", 12080));

    sysproxy::Saved nothing;

    // Прокси выключен — не наше дело.
    CHECK(sysproxy::plan(false, L"127.0.0.1:12080", nothing).action == sysproxy::Plan::Action::Leave);

    // Чужой прокси не трогаем никогда, даже если запись о старом у нас есть.
    sysproxy::Saved corporate;
    corporate.valid = true;
    corporate.enabled = true;
    corporate.port = 12080;
    corporate.session = L"unit-session";
    corporate.activated = true;
    corporate.server = L"proxy.company.local:3128";
    CHECK(sysproxy::plan(true, L"proxy.company.local:3128", corporate).action == sysproxy::Plan::Action::Leave);
    CHECK(sysproxy::plan(true, L"10.0.0.1:8080", nothing).action == sysproxy::Plan::Action::Leave);

    // Без снимка нет доказательства владения: чужой клиент мог занять тот же порт.
    CHECK(sysproxy::plan(true, L"127.0.0.1:12080", nothing).action == sysproxy::Plan::Action::Leave);

    // Остался наш адрес, а до нас стоял корпоративный — возвращаем корпоративный.
    corporate.skip = L"*.company.local;<local>";
    const sysproxy::Plan back = sysproxy::plan(true, L"127.0.0.1:12080", corporate);
    CHECK(back.action == sysproxy::Plan::Action::Restore);
    EQ(back.server, std::wstring(L"proxy.company.local:3128"));
    EQ(back.skip, std::wstring(L"*.company.local;<local>"));
    CHECK(back.enabled);
    CHECK(sysproxy::plan(true, L"127.0.0.1:12081", corporate).action == sysproxy::Plan::Action::Leave);
    CHECK(sysproxy::plan(true, L"127.0.0.1:12080", corporate, 12081).action == sysproxy::Plan::Action::Leave);
    CHECK(sysproxy::plan(true, L"http=127.0.0.1:12080;https=proxy.company.local:3128", corporate).action == sysproxy::Plan::Action::Leave);
    sysproxy::Saved legacy = corporate;
    legacy.port = 0;
    CHECK(sysproxy::plan(true, L"127.0.0.1:12080", legacy).action == sysproxy::Plan::Action::Leave);
    CHECK(sysproxy::plan(true, L"127.0.0.1:12081", legacy).action == sysproxy::Plan::Action::Leave);
    legacy.port = -1;
    CHECK(sysproxy::plan(true, L"127.0.0.1:12080", legacy).action == sysproxy::Plan::Action::Leave);
    CHECK(sysproxy::plan(true, L"127.0.0.1:12080", legacy, 12080).action == sysproxy::Plan::Action::Leave);
    legacy.port = 65535;
    CHECK(sysproxy::plan(true, L"127.0.0.1:12080", legacy).action == sysproxy::Plan::Action::Leave);

    // Выключенный корпоративный адрес тоже сохраняем: пользователь мог оставить
    // его на случай рабочей сети. Включать его при восстановлении нельзя.
    sysproxy::Saved wasOff;
    wasOff.valid = true;
    wasOff.enabled = false;
    wasOff.port = 12080;
    wasOff.session = L"unit-session";
    wasOff.activated = true;
    wasOff.server = L"proxy.company.local:3128";
    wasOff.skip = L"<local>";
    const auto disabled = sysproxy::plan(true, L"127.0.0.1:12080", wasOff);
    CHECK(disabled.action == sysproxy::Plan::Action::Restore);
    CHECK(!disabled.enabled);
    EQ(disabled.server, wasOff.server);
    EQ(disabled.skip, wasOff.skip);

    // Ядро больше не меняет Windows. Выключенный флаг означает ручное действие;
    // отключение Vinyl не должно заново включать прежний корпоративный прокси.
    CHECK(sysproxy::plan(false, L"http://127.0.0.1:12080", corporate, 12080).action == sysproxy::Plan::Action::Leave);
    CHECK(sysproxy::plan(false, L"proxy.company.local:3128", corporate, 12080).action == sysproxy::Plan::Action::Leave);
    CHECK(sysproxy::plan(false, L"", corporate, 12080).action == sysproxy::Plan::Action::Leave);
    sysproxy::Saved prepared = corporate;
    prepared.activated = false;
    CHECK(sysproxy::plan(true, L"127.0.0.1:12080", prepared).action == sysproxy::Plan::Action::Leave);
    prepared.activating = true;
    CHECK(sysproxy::plan(false, L"127.0.0.1:12080", prepared).action == sysproxy::Plan::Action::Restore);

    // Адрес уже записан, а завершающий флаг или исключения записать не удалось.
    // Сохранённый этап отката разрешает завершение, но не отменяет новую ручную
    // настройку на совсем другой адрес.
    sysproxy::Saved partial = corporate;
    partial.restoring = true;
    CHECK(sysproxy::plan(false, L"127.0.0.1:12080", partial).action == sysproxy::Plan::Action::Restore);
    const auto resume = sysproxy::plan(false, corporate.server, partial);
    CHECK(resume.action == sysproxy::Plan::Action::Restore);
    CHECK(resume.enabled);
    CHECK(sysproxy::plan(true, L"another.company.local:8080", partial).action == sysproxy::Plan::Action::Leave);
    partial.enabled = false;
    const auto resumeDisabled = sysproxy::plan(true, corporate.server, partial);
    CHECK(resumeDisabled.action == sysproxy::Plan::Action::Restore);
    CHECK(!resumeDisabled.enabled);
    partial.port = 0;
    CHECK(sysproxy::plan(false, corporate.server, partial).action == sysproxy::Plan::Action::Leave);

    // Прежний выключенный localhost — тоже выключенный. Его нельзя оживить при
    // импорте старых настроек или после ручного переключения режима Windows.
    wasOff.server = L"127.0.0.1:12080";
    const auto inherited = sysproxy::plan(true, L"127.0.0.1:12080", wasOff);
    CHECK(inherited.action == sysproxy::Plan::Action::Restore);
    CHECK(!inherited.enabled);
    EQ(inherited.server, wasOff.server);

    // Битая запись: включено, а адреса нет. Включать пустой прокси нельзя, это и есть
    // "интернет пропал", только нашими руками.
    sysproxy::Saved broken;
    broken.valid = true;
    broken.enabled = true;
    broken.port = 12080;
    broken.session = L"unit-session";
    broken.activated = true;
    CHECK(sysproxy::plan(true, L"127.0.0.1:12080", broken).action == sysproxy::Plan::Action::Clear);
    broken.server = L"127.0.0.1:12080";
    CHECK(sysproxy::plan(true, L"127.0.0.1:12080", broken).action == sysproxy::Plan::Action::Clear);

    // Настоящий backend реестра, но все пути замкнуты на одноразовую ветку.
    const std::wstring root = L"Software\\Vinyl\\Tests\\proxy-" + std::to_wstring(GetCurrentProcessId()) +
                              L"-" + std::to_wstring(GetTickCount64());
    auto store = sysproxy::RegistryStore::sandbox(root);
    const std::wstring currentPath = root + L"\\Settings";
    const std::wstring backupPath = root + L"\\Session";
    struct Cleanup {
        std::wstring path;
        ~Cleanup() { RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str()); }
    } cleanup{ root };
    auto putString = [&](const std::wstring& path, const wchar_t* name, const std::wstring& value) {
        CHECK(RegSetKeyValueW(HKEY_CURRENT_USER, path.c_str(), name, REG_SZ, value.c_str(),
              static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS);
    };
    auto putNumber = [&](const std::wstring& path, const wchar_t* name, DWORD value) {
        CHECK(RegSetKeyValueW(HKEY_CURRENT_USER, path.c_str(), name, REG_DWORD, &value, sizeof(value)) == ERROR_SUCCESS);
    };
    auto getString = [&](const std::wstring& path, const wchar_t* name) {
        wchar_t value[512] = {};
        DWORD size = sizeof(value);
        CHECK(RegGetValueW(HKEY_CURRENT_USER, path.c_str(), name, RRF_RT_REG_SZ, nullptr, value, &size) == ERROR_SUCCESS);
        return std::wstring(value);
    };
    auto getNumber = [&](const std::wstring& path, const wchar_t* name) {
        DWORD value = 0, size = sizeof(value);
        const LONG result = RegGetValueW(HKEY_CURRENT_USER, path.c_str(), name, RRF_RT_REG_DWORD, nullptr, &value, &size);
        CHECK(result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND);
        return value;
    };
    HKEY created = nullptr;
    CHECK(RegCreateKeyExW(HKEY_CURRENT_USER, currentPath.c_str(), 0, nullptr, 0, KEY_READ | KEY_SET_VALUE,
                         nullptr, &created, nullptr) == ERROR_SUCCESS);
    if (created) RegCloseKey(created);
    putNumber(currentPath, L"ProxyEnable", 1);
    putString(currentPath, L"ProxyServer", corporate.server);
    putString(currentPath, L"ProxyOverride", corporate.skip);

    auto session = store.begin(12080);
    CHECK(static_cast<bool>(session));
    CHECK(!store.begin(12081)); // живой снимок нельзя заменить другим
    EQ(getString(currentPath, L"ProxyServer"), corporate.server);
    auto wrong = session;
    wrong.id = L"another-session";
    CHECK(!store.activate(wrong));
    CHECK(!store.restore(sysproxy::Session{ 12080, L"" }));
    CHECK(store.activate(session));
    EQ(getString(currentPath, L"ProxyServer"), std::wstring(L"127.0.0.1:12080"));
    EQ(getString(currentPath, L"ProxyOverride"), std::wstring(L"<local>"));
    CHECK(getNumber(currentPath, L"ProxyEnable") == 1);
    CHECK(store.restore(session));
    EQ(getString(currentPath, L"ProxyServer"), corporate.server);
    EQ(getString(currentPath, L"ProxyOverride"), corporate.skip);
    CHECK(getNumber(currentPath, L"ProxyEnable") == 1);
    CHECK(getNumber(backupPath, L"ProxySaved") == 0);

    // Ошибка ядра до readiness не успевает изменить прокси.
    session = store.begin(12080);
    CHECK(static_cast<bool>(session));
    CHECK(store.restore(session));
    EQ(getString(currentPath, L"ProxyServer"), corporate.server);

    // Ручная замена во время подключения отменяет activate; после подключения
    // такой адрес переживает stop, потому что ядро больше его не выключает.
    session = store.begin(12080);
    putString(currentPath, L"ProxyServer", L"new.company.local:8080");
    CHECK(!store.activate(session));
    CHECK(store.restore(session));
    EQ(getString(currentPath, L"ProxyServer"), std::wstring(L"new.company.local:8080"));
    session = store.begin(12080);
    CHECK(store.activate(session));
    putString(currentPath, L"ProxyServer", L"manual.company.local:8080");
    CHECK(store.restore(session));
    EQ(getString(currentPath, L"ProxyServer"), std::wstring(L"manual.company.local:8080"));
    CHECK(getNumber(currentPath, L"ProxyEnable") == 1);

    // Отложенный cleanup предыдущей сессии не выключает следующую на том же порту.
    const auto previousSession = session;
    session = store.begin(12080);
    CHECK(store.activate(session));
    CHECK(!store.restore(previousSession));
    EQ(getString(currentPath, L"ProxyServer"), std::wstring(L"127.0.0.1:12080"));
    // Потеряли процесс приложения: startup восстанавливает по сохранённой сессии.
    CHECK(store.restore());
    EQ(getString(currentPath, L"ProxyServer"), std::wstring(L"manual.company.local:8080"));

    // Выключенный прежде адрес возвращается выключенным, с исходными исключениями.
    putNumber(currentPath, L"ProxyEnable", 0);
    session = store.begin(12081);
    CHECK(store.activate(session));
    CHECK(store.restore(session));
    CHECK(getNumber(currentPath, L"ProxyEnable") == 0);
    EQ(getString(currentPath, L"ProxyServer"), std::wstring(L"manual.company.local:8080"));

    // Прерывание между отдельными записями activate и restore. Стадии на диске
    // позволяют штатному коду завершить откат даже после перезапуска приложения.
    session = store.begin(12081);
    putNumber(backupPath, L"ProxyActivating", 1);
    putString(currentPath, L"ProxyServer", L"127.0.0.1:12081");
    CHECK(store.restore());
    CHECK(getNumber(currentPath, L"ProxyEnable") == 0);
    EQ(getString(currentPath, L"ProxyServer"), std::wstring(L"manual.company.local:8080"));
    session = store.begin(12081);
    CHECK(store.activate(session));
    putNumber(backupPath, L"ProxyRestoring", 1);
    putNumber(currentPath, L"ProxyEnable", 0);
    putString(currentPath, L"ProxyServer", L"manual.company.local:8080");
    CHECK(store.restore(session));
    CHECK(getNumber(currentPath, L"ProxyEnable") == 0);
    CHECK(getNumber(backupPath, L"ProxySaved") == 0);

    bool rejected = false;
    try { (void)sysproxy::RegistryStore::sandbox(L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings"); }
    catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected);
}

// --- частота кадров фоновой анимации ---

void testPace() {
    group("частота кадров пластинки");
    pace::Window front;
    EQ((long long)pace::ambientInterval(false, front), 33);

    // закрыто браузером: окно «видимое», но не в фокусе. Раньше тут было 165 кадров
    pace::Window behind;
    behind.foreground = false;
    EQ((long long)pace::ambientInterval(false, behind), 66);
    CHECK(pace::ambientDraws(behind));

    // пока поднимаемся, крутится быстро — на короткое время можно и чаще
    EQ((long long)pace::ambientInterval(true, front), 16);
    EQ((long long)pace::ambientInterval(true, behind), 16);

    // спрятано в трей или свёрнуто: ни кадров, ни проверок — вернут показ и смена размера
    pace::Window hidden;
    hidden.visible = false;
    EQ((long long)pace::ambientInterval(false, hidden), 0);
    CHECK(!pace::ambientDraws(hidden));
    pace::Window minimized;
    minimized.minimized = true;
    EQ((long long)pace::ambientInterval(true, minimized), 0);
    CHECK(!pace::ambientDraws(minimized));

    // не видно, но может показаться само: проверяем редко и не рисуем
    pace::Window locked;
    locked.occluded = true;
    EQ((long long)pace::ambientInterval(false, locked), (long long)pace::kRecheckMs);
    CHECK(!pace::ambientDraws(locked));
    pace::Window desktop;
    desktop.cloaked = true;
    EQ((long long)pace::ambientInterval(true, desktop), (long long)pace::kRecheckMs);
    CHECK(!pace::ambientDraws(desktop));

    // никакое состояние не возвращает частоту монитора: меньше 16 мс не бывает
    for (int bits = 0; bits < 32; ++bits) {
        pace::Window any;
        any.visible = bits & 1;
        any.minimized = bits & 2;
        any.cloaked = bits & 4;
        any.occluded = bits & 8;
        any.foreground = bits & 16;
        for (bool starting : { false, true }) {
            const unsigned ms = pace::ambientInterval(starting, any);
            CHECK(ms == 0 || ms >= 16);
        }
    }
}

} // namespace

int main() {
    testCustomDns();
    testInterfaceAndGuardConfig();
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
    testPace();
    testEnv();
    testPreflight();
    testTray();
    testSystemProxy();

    printf("\n----------------------------------------\n");
    if (gFailed == 0) {
        printf("всё хорошо: %d проверок\n", gChecks);
        return 0;
    }
    printf("провалено %d из %d проверок\n", gFailed, gChecks);
    return 1;
}
