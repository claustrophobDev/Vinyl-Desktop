// тесты на логику: строки, ссылки, конфиг, флаги, состояние

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <regex>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/Errors.h"
#include "core/Flags.h"
#include "core/Json.h"
#include "core/GeoDat.h"
#include "core/LinkParser.h"
#include "core/Provider.h"
#include "core/RoutingProfile.h"
#include "core/ProxyUri.h"
#include "core/Qr.h"
#include "core/SingBoxConfig.h"
#include "core/Text.h"
#include "core/XrayConfig.h"
#include "app/Env.h"
#include "app/Report.h"
#include "app/Diagnostics.h"
#include "app/Wifi.h"
#include "data/FeatureSettings.h"
#include "data/Storage.h"
#include "net/Resolve.h"
#include "net/Update.h"
#include "net/Whoami.h"
#include "ui/Format.h"
#include "vpn/Groove.h"
#include "vpn/ServerAddresses.h"
#include "vpn/Stats.h"
#include "vpn/SystemProxy.h"
#include "ui/Pace.h"
#include "ui/TextInput.h"
#include "ui/StreamView.h"
#include "ui/Theme.h"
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

// Сработает ли правило программы sing-box на этом пути. В Go флаг (?i) стоит в начале
// выражения; std::regex его не знает, поэтому снимаем его и включаем icase сами.
bool processMatches(const Json& rule, const std::string& path) {
    if (!rule.contains("process_path_regex")) return false;
    for (const Json& item : rule["process_path_regex"]) {
        std::string pattern = item.get<std::string>();
        auto flags = std::regex::ECMAScript;
        if (pattern.rfind("(?i)", 0) == 0) {
            pattern.erase(0, 4);
            flags |= std::regex::icase;
        }
        if (std::regex_search(path, std::regex(pattern, flags))) return true;
    }
    return false;
}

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

    // REALITY — только через Xray: sing-box вырезает из рукопожатия гибридный ключ
    // X25519MLKEM768, без которого сервер на Xray 26.9.8+ отдаёт сайт-маскировку
    // (reality verification failed), а клиенты на Xray подключаются.
    const std::string realityLink =
        "vless://11111111-2222-3333-4444-555555555555@example.com:443"
        "?type=tcp&security=reality&flow=xtls-rprx-vision&fp=firefox"
        "&pbk=0123456789abcdefghijklmnopqrstuvwxyzABCDEFG&sid=abcd&sni=www.microsoft.com&spx=%2Fwatch#DE";
    const Proxy viaXray = LinkParser::toProxy(realityLink);
    CHECK(viaXray.json.is_null());
    CHECK(!viaXray.xray.is_null());
    EQ(viaXray.xray.value("protocol", ""), "vless");
    const Json& realityUser = viaXray.xray["settings"]["vnext"][0]["users"][0];
    EQ(realityUser.value("id", ""), "11111111-2222-3333-4444-555555555555");
    EQ(realityUser.value("flow", ""), "xtls-rprx-vision");
    EQ(realityUser.value("encryption", ""), "none");
    const Json& realityStream = viaXray.xray["streamSettings"];
    EQ(realityStream.value("network", ""), "raw");
    EQ(realityStream.value("security", ""), "reality");
    const Json& realitySettings = realityStream["realitySettings"];
    EQ(realitySettings.value("serverName", ""), "www.microsoft.com");
    EQ(realitySettings.value("shortId", ""), "abcd");
    // отпечаток из ссылки: firefox у Xray 26.10 тоже несёт гибридный ключ
    EQ(realitySettings.value("fingerprint", ""), "firefox");
    EQ(realitySettings.value("password", ""), "0123456789abcdefghijklmnopqrstuvwxyzABCDEFG");
    EQ(realitySettings.value("spiderX", ""), "/watch");
    {
        Server listed;
        CHECK(LinkParser::toServer(realityLink, "", listed));
        EQ(listed.xray, "REALITY");
        CHECK(listed.unsupported.empty());
        // REALITY поверх XHTTP подписан транспортом, как раньше
        Server overXhttp;
        CHECK(LinkParser::toServer("vless://id@example.com:443?type=xhttp&security=reality&pbk=KEY&sni=a.example", "", overXhttp));
        EQ(overXhttp.xray, "XHTTP");
        // обычный TLS без REALITY остаётся в sing-box
        CHECK(!outboundOf("vless://id@example.com:443?security=tls&sni=a.example").is_null());
    }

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

    // XHTTP и mKCP sing-box не умеет: такие серверы поднимает Xray рядом с ним
    ParsedLink xhttp = LinkParser::parse("vless://id@example.com:443?type=xhttp&security=tls");
    CHECK(xhttp.outbound.is_null());
    CHECK(xhttp.unsupported.empty());
    EQ(xhttp.transport, "XHTTP");
    EQ(xhttp.xray["streamSettings"]["network"].get<std::string>(), "xhttp");
    ParsedLink kcp = LinkParser::parse("vless://id@10.0.0.7:443?type=kcp");
    CHECK(kcp.unsupported.empty());
    EQ(kcp.transport, "mKCP");
    // Xray 26.10 не пускает VLESS и Trojan без TLS к публичному адресу: сервер серый с
    // причиной, а не падение всего Xray, на котором живут остальные серверы
    for (const char* plain : { "vless://id@example.com:443?type=kcp", "vless://id@1.2.3.4:443?type=xhttp&security=none",
                               "trojan://pw@example.com:443?type=kcp&security=none" }) {
        ParsedLink exposed = LinkParser::parse(plain);
        CHECK(exposed.xray.is_null());
        CHECK(exposed.unsupported.find("без TLS") != std::string::npos);
        EQ(exposed.transport, text::startsWith(plain, "vless://id@1.2.3.4") ? "XHTTP" : "mKCP");
    }
    // с шифрованием VLESS, с TLS, к частному адресу и для VMess — можно
    for (const char* allowed : { "vless://id@example.com:443?type=kcp&encryption=mlkem768x25519plus.native.0rtt.abc",
                                 "vless://id@example.com:443?type=kcp&security=tls", "vless://id@192.168.1.10:443?type=kcp",
                                 "vless://id@nas.lan:443?type=xhttp", "vless://id@[fd00::5]:443?type=kcp" }) {
        ParsedLink fine = LinkParser::parse(allowed);
        CHECK(fine.unsupported.empty());
        CHECK(!fine.xray.is_null());
    }
    // транспорт, которого нет нигде, по-прежнему серый
    CHECK(!LinkParser::parse("vless://id@example.com:443?type=quantum").unsupported.empty());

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
    // Локальная сеть мимо туннеля: принтеры и NAS напрямую, без тысяч таймаутов в журнале
    // от службы обновлений Windows, что стучится к несуществующим соседям.
    {
        const Json& exclude = config["inbounds"][0]["route_exclude_address"];
        CHECK(exclude.is_array());
        std::vector<std::string> ranges;
        for (const Json& item : exclude) ranges.push_back(item.get<std::string>());
        for (const char* lan : { "10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16", "169.254.0.0/16" }) {
            CHECK(std::find(ranges.begin(), ranges.end(), lan) != ranges.end());
        }
        // без ipv6 на туннеле его диапазоны не трогаем
        CHECK(std::find(ranges.begin(), ranges.end(), "fc00::/7") == ranges.end());
        Settings withV6 = settings;
        withV6.ipv6 = true;
        const Json v6 = Json::parse(SingBoxConfig::build(proxy, all, withV6));
        bool ula = false;
        for (const Json& item : v6["inbounds"][0]["route_exclude_address"]) ula |= item.get<std::string>() == "fc00::/7";
        CHECK(ula);
        // С блокировкой при обрыве всё идёт через туннель: фильтры Windows выпускают в
        // сеть только его и ядро, и локалка мимо туннеля была бы отрезана.
        Settings guarded = settings;
        guarded.killSwitch = true;
        const Json strict = Json::parse(SingBoxConfig::build(proxy, all, guarded));
        CHECK(!strict["inbounds"][0].contains("route_exclude_address"));
    }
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
        if (rule.find("process_path_regex") == rule.end()) continue;
        if (processMatches(rule, "C:\\Users\\me\\AppData\\Roaming\\Telegram Desktop\\Telegram.exe") &&
            rule.value("outbound", "") == "proxy") {
            hasProcessRule = true;
        }
    }
    CHECK(hasProcessRule);

    // Имя программы сверяется без учёта регистра: Windows к нему равнодушна, а sing-box
    // в process_name сравнивает точно — VALORANT-Win64-Shipping.exe уходил через VPN.
    Routing games;
    games.appMode = AppMode::Except;
    games.apps = { "VALORANT-Win64-Shipping.exe", "riot client.exe", "cs2.exe", "my.game+(1).exe" };
    const Json gamesConfig = Json::parse(SingBoxConfig::build(proxy, games, settings));
    Json gameRule;
    for (const Json& rule : gamesConfig["route"]["rules"]) {
        if (rule.contains("process_path_regex")) gameRule = rule;
    }
    CHECK(!gameRule.is_null() && !gameRule.contains("process_name"));
    EQ(gameRule.value("outbound", ""), "direct");
    CHECK(processMatches(gameRule, "D:\\Riot Games\\VALORANT\\live\\ShooterGame\\Binaries\\Win64\\VALORANT-Win64-Shipping.exe"));
    CHECK(processMatches(gameRule, "D:\\Riot Games\\Riot Client\\Riot Client.exe"));
    CHECK(processMatches(gameRule, "C:\\Steam\\steamapps\\common\\cs2\\CS2.EXE"));
    CHECK(processMatches(gameRule, "C:/Games/My.Game+(1).exe"));
    // только имя целиком: чужие программы с похожим хвостом мимо правила
    CHECK(!processMatches(gameRule, "C:\\Tools\\notcs2.exe"));
    CHECK(!processMatches(gameRule, "C:\\Tools\\cs2.exe.bak"));
    CHECK(!processMatches(gameRule, "C:\\Games\\myXgame+(1).exe"));
    // У process-правила нет ограничения на network: это важно для игровых UDP-пакетов,
    // которые часто идут сразу к IP и не имеют доменного имени для sniff.
    CHECK(!gameRule.contains("network"));

    // EXCEPT имеет приоритет над доменными правилами: игровой сервер выбирается
    // динамически, поэтому исключать его IP нельзя. Проверяем именно порядок, по
    // которому sing-box выбирает первый подходящий rule.
    int cs2Rule = -1;
    int yamikoRule = -1;
    for (size_t i = 0; i < gamesConfig["route"]["rules"].size(); ++i) {
        const Json& rule = gamesConfig["route"]["rules"][i];
        if (rule.contains("process_path_regex")) cs2Rule = static_cast<int>(i);
        if (rule.contains("domain_suffix") && rule["domain_suffix"][0] == "yamiko.ru") yamikoRule = static_cast<int>(i);
    }
    CHECK(cs2Rule >= 0 && yamikoRule >= 0 && cs2Rule < yamikoRule);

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
    onlySites.proxyDomains = { "rutracker.org", "https://Youtube.com/watch" };
    // список обычного режима тут не действует: иначе сайт "мимо VPN" ушёл бы в туннель
    onlySites.directDomains = { "sberbank.ru" };
    onlySites.directRuSites = true;   // наборы рф-сайтов в этом режиме не нужны
    Json onlyConfig2 = Json::parse(SingBoxConfig::build(proxy, onlySites, settings,
                                                        SingBoxConfig::Ports(), "C:\\vinyl\\geo"));
    EQ(onlyConfig2["route"]["final"].get<std::string>(), "direct");
    EQ(onlyConfig2["dns"]["final"].get<std::string>(), "dns-local");
    CHECK(onlyConfig2["route"].find("rule_set") == onlyConfig2["route"].end());

    bool listedGoesToProxy = false;
    bool otherListLeaked = false;
    for (const Json& rule : onlyConfig2["route"]["rules"]) {
        if (rule.find("domain_suffix") == rule.end()) continue;
        for (const Json& item : rule["domain_suffix"]) {
            if (item.get<std::string>() == "sberbank.ru") otherListLeaked = true;
        }
        if (rule.value("outbound", "") != "proxy") continue;
        for (const Json& item : rule["domain_suffix"]) {
            if (item.get<std::string>() == "rutracker.org") listedGoesToProxy = true;
        }
    }
    CHECK(listedGoesToProxy);
    CHECK(!otherListLeaked);

    // Старый файл с общим списком: в режиме Only строки значили "через VPN" и туда же уезжают.
    AppState migrated = Storage::fromJson(
        R"({"routing":{"siteMode":"ONLY","directDomains":["rutracker.org"]}})");
    EQ((long long)migrated.routing.proxyDomains.size(), 1);
    CHECK(migrated.routing.directDomains.empty());
    AppState untouched = Storage::fromJson(
        R"({"routing":{"siteMode":"BYPASS","directDomains":["sber.ru"]}})");
    EQ((long long)untouched.routing.directDomains.size(), 1);
    CHECK(untouched.routing.proxyDomains.empty());
    AppState both;
    both.routing.directDomains = { "a.ru" };
    both.routing.proxyDomains = { "b.org" };
    both.routing.siteMode = SiteMode::Only;
    AppState bothBack = Storage::fromJson(Storage::toJson(both));
    EQ((long long)bothBack.routing.directDomains.size(), 1);
    EQ((long long)bothBack.routing.proxyDomains.size(), 1);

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

    // Оформление: тема и движение переживают перезапуск. Ключ от будущей версии
    // храним как есть, мусор из правленого руками файла — нет.
    CHECK(AppState().settings.theme == "original");
    CHECK(AppState().settings.themeMotion);
    state.settings.theme = "winter";
    state.settings.themeMotion = false;
    AppState themed = Storage::fromJson(Storage::toJson(state));
    EQ(themed.settings.theme, "winter");
    CHECK(!themed.settings.themeMotion);
    EQ(Storage::fromJson(R"({"settings":{"theme":"spring-2027"}})").settings.theme, "spring-2027");
    EQ(Storage::fromJson(R"({"settings":{"theme":"../../evil"}})").settings.theme, "original");
    EQ(Storage::fromJson(R"({"settings":{"theme":""}})").settings.theme, "original");
    EQ(Storage::fromJson(R"({"settings":{"theme":42}})").settings.theme, "original");
    CHECK(Storage::fromJson(R"({"settings":{}})").settings.themeMotion);

    // Файл настроек после Блокнота: с меткой UTF-8, в «Юникоде» (UTF-16) обоих порядков.
    const std::string plain = "{\"servers\":[],\"settings\":{\"theme\":\"winter\"},\"note\":\"Привет\"}";
    EQ(Storage::decodeText(plain), plain);
    EQ(Storage::decodeText("\xEF\xBB\xBF" + plain), plain);
    const std::wstring wide = text::wide(plain);
    std::string little = "\xFF\xFE", big = "\xFE\xFF";
    for (wchar_t ch : wide) {
        little.push_back(static_cast<char>(ch & 0xFF));
        little.push_back(static_cast<char>((ch >> 8) & 0xFF));
        big.push_back(static_cast<char>((ch >> 8) & 0xFF));
        big.push_back(static_cast<char>(ch & 0xFF));
    }
    EQ(Storage::decodeText(little), plain);
    EQ(Storage::decodeText(big), plain);
    AppState decoded;
    CHECK(Storage::parse(Storage::decodeText(little), decoded));
    EQ(decoded.settings.theme, "winter");
    EQ(Storage::decodeText(""), "");
}

// --- темы ---

// Относительная яркость и контраст по WCAG 2: так же, как их считают проверялки доступности.
double luminance(const D2D1_COLOR_F& c) {
    auto channel = [](float v) {
        return v <= 0.03928f ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * channel(c.r) + 0.7152 * channel(c.g) + 0.0722 * channel(c.b);
}

double contrast(const D2D1_COLOR_F& a, const D2D1_COLOR_F& b) {
    const double la = luminance(a), lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

void testThemes() {
    group("темы");
    EQ(theme::paletteCount(), 2);
    EQ(std::string(theme::palette(0).key), "original");
    EQ(theme::indexOf("sakura"), 1);
    for (const auto* old : {"winter", "halloween", "custom"}) {
        EQ(theme::indexOf(old), 0);
        CHECK(!theme::apply(old));
    }
    // незнакомая тема — первая, а не мимо массива
    EQ(theme::indexOf("spring-2027"), 0);
    EQ(std::string(theme::palette(99).key), "original");
    EQ(std::string(theme::palette(-1).key), "original");

    for (int i = 0; i < theme::paletteCount(); ++i) {
        const theme::Palette& pal = theme::palette(i);
        const std::string name = pal.key;
        CHECK(!name.empty() && pal.title[0] != L'\0' && pal.subtitle[0] != L'\0');
        for (int j = 0; j < i; ++j) CHECK(name != theme::palette(j).key);
        EQ(theme::indexOf(name), i);
        // Каждый токен задан. Пропущенный остался бы нулём — прозрачным чёрным, и новая
        // кнопка в этой теме пропала бы с экрана.
        for (int t = 0; t < theme::Count; ++t) {
            const D2D1_COLOR_F& c = pal.colors[t];
            if (c.a <= 0.f || c.a > 1.f || c.r < 0.f || c.r > 1.f || c.g < 0.f || c.g > 1.f || c.b < 0.f || c.b > 1.f) {
                fail(("токен " + std::to_string(t) + " темы " + name + " не задан").c_str(), __LINE__, "", "");
            }
            gChecks++;
        }
        const auto& col = pal.colors;
        auto readable = [&](theme::Token fg, theme::Token bg, double need, const char* what) {
            const double got = contrast(col[fg], col[bg]);
            gChecks++;
            if (got < need) {
                fail((name + ": " + what).c_str(), __LINE__, std::to_string(got), ">= " + std::to_string(need));
            }
        };
        // Основной текст — AAA, второстепенный и приглушённый — AA на всех поверхностях,
        // где их пишут. Кнопки и знаки состояния — не меньше 4.5 и 3.
        for (theme::Token bg : { theme::Background, theme::BackgroundDeep, theme::Sidebar, theme::Surface,
                                 theme::SurfaceTop, theme::HeroTop, theme::HeroBottom }) {
            readable(theme::Text, bg, 7.0, "основной текст");
            readable(theme::TextSecond, bg, 4.5, "второстепенный текст");
            readable(theme::TextMuted, bg, 4.5, "приглушённый текст");
            readable(theme::Accent, bg, 4.5, "акцент как текст");
            readable(theme::AccentBright, bg, 4.5, "яркий акцент");
            for (theme::Token state : { theme::Success, theme::Warning, theme::Danger, theme::Direct }) {
                readable(state, bg, 3.0, "цвет состояния");
            }
        }
        readable(theme::Text, theme::SurfaceHigh, 7.0, "текст на поднятой поверхности");
        readable(theme::Text, theme::SurfaceHover, 4.5, "текст под мышкой");
        readable(theme::OnPrimary, theme::Primary, 4.5, "надпись на главной кнопке");
        readable(theme::Light, theme::CloseBottom, 3.0, "крестик на красном");
        readable(theme::AccentBright, theme::RecordLabelBottom, 3.0, "надпись на лейбле пластинки");
        // карточки отделяются от фона, иначе экран сливается в одно пятно
        gChecks++;
        if (contrast(col[theme::SurfaceTop], col[theme::Background]) < 1.1) {
            fail((name + ": карточка сливается с фоном").c_str(), __LINE__, "", "");
        }
        CHECK(pal.stroke > 0.f && pal.strokeStrong > pal.stroke && pal.hover > 0.f && pal.sheen > 0.f && pal.shadow > 0.f);
    }

    // Имена токенов смотрят в активную палитру: смена темы перекрашивает всё сразу,
    // в том числе ссылки, взятые до смены.
    const D2D1_COLOR_F& accent = theme::accent;
    CHECK(theme::apply("sakura"));
    CHECK(accent.r == theme::palette(1).colors[theme::Accent].r && accent.b == theme::palette(1).colors[theme::Accent].b);
    CHECK(theme::active().atmosphere == theme::Atmosphere::Sakura);
    CHECK(!theme::apply("spring-2027"));
    EQ(std::string(theme::active().key), "sakura");
    theme::setMotion(false);
    CHECK(!theme::motion());
    theme::setMotion(true);
    CHECK(theme::apply("original"));
    CHECK(accent.r == theme::palette(0).colors[theme::Accent].r);
    CHECK(theme::active().atmosphere == theme::Atmosphere::None);
    // производные цвета следуют за палитрой
    CHECK(theme::stroke().a == theme::active().stroke);
}

// --- форматирование ---

void testFormat() {
    group("форматирование");

    EQ(fmt::bytes(512), L"512 Б");
    EQ(fmt::bytes(2048), L"2 КБ");
    EQ(fmt::bytes(5 * 1024 * 1024), L"5,0 МБ");
    EQ(fmt::speed(1024), L"1 КБ/с");
    EQ(fmt::bitRate(0), L"0 бит/с");
    EQ(fmt::bitRate(1550000), L"12,4 Мбит/с");
    EQ(fmt::duration(59), L"00:59");
    EQ(fmt::duration(61), L"01:01");
    EQ(fmt::duration(3661), L"1:01:01");

    EQ(fmt::serversWord(1), L"сервер");
    EQ(fmt::serversWord(2), L"сервера");
    EQ(fmt::serversWord(5), L"серверов");
    EQ(fmt::serversWord(11), L"серверов");
    EQ(fmt::serversWord(21), L"сервер");
    EQ(fmt::serversWord(122), L"сервера");

    // буква для значка не режет эмодзи пополам и не берёт кавычку
    EQ(fmt::initial(L"vpn"), L"V");
    EQ(fmt::initial(L"«Быстрый»"), L"Б");
    EQ(fmt::initial(L"\xD83D\xDE80 Ракета"), std::wstring(L"\xD83D\xDE80"));
    CHECK(fmt::initial(L"").empty());
}

void testSites() {
    group("сайты с экрана трафика");
    EQ(SingBoxConfig::siteOf("rr3---sn-abc.googlevideo.com"), "googlevideo.com");
    EQ(SingBoxConfig::siteOf("WWW.Kinopoisk.RU"), "kinopoisk.ru");
    EQ(SingBoxConfig::siteOf("news.bbc.co.uk"), "bbc.co.uk");
    EQ(SingBoxConfig::siteOf("shop.example.com.ru"), "example.com.ru");
    EQ(SingBoxConfig::siteOf("example.org"), "example.org");
    // адрес без имени правилом по сайту не поймать
    CHECK(SingBoxConfig::siteOf("192.0.2.10").empty());
    CHECK(SingBoxConfig::siteOf("2001:db8::1").empty());
    CHECK(SingBoxConfig::siteOf("localhost").empty());

    CHECK(SingBoxConfig::coveredBy("www.youtube.com", "youtube.com"));
    CHECK(SingBoxConfig::coveredBy("youtube.com", "youtube.com"));
    // похожий хвост — не поддомен
    CHECK(!SingBoxConfig::coveredBy("notyoutube.com", "youtube.com"));
    CHECK(!SingBoxConfig::coveredBy("youtube.com", "www.youtube.com"));
}

void testQr() {
    group("QR-код");
    // Эталон проверен сторонним декодером (jsQR): любой сдвиг бита в кодировщике
    // сломает чтение камерой, и этот тест его поймает.
    const qr::Code hello = qr::encode("HELLO");
    EQ((long long)hello.size, 21);
    std::string rows;
    for (int y = 0; y < hello.size; ++y)
        for (int x = 0; x < hello.size; ++x) rows.push_back(hello.dark(x, y) ? '1' : '0');
    EQ(rows, "111111101000101111111100000101010001000001101110101110001011101101110100100101011101101110100010101011101"
             "100000101010001000001111111101010101111111000000001101000000000001110101000111100111110010000000000001100"
             "010000110101000101110111110001000001001100100000100011011100101000000001010011101000111111100011011010110"
             "100000100100111111110101110101101011010110101110101001010101000101110101110110100100100000100010111011100"
             "111111100001111010110");

    // Длинная ссылка: версия с блоком номера версии и шестнадцатибитной длиной.
    const std::string link = "vless://0f1e2d3c-4b5a-6978-8796-a5b4c3d2e1f0@nl1.example.net:443?security=reality&pbk=" +
                             std::string(200, 'k') + "#Amsterdam";
    const qr::Code big = qr::encode(link);
    CHECK(big.version >= 10 && big.size == big.version * 4 + 17);
    // поисковые узоры в трёх углах: центр тёмный, кольцо вокруг светлое
    for (const auto& [cx, cy] : { std::pair{ 3, 3 }, std::pair{ big.size - 4, 3 }, std::pair{ 3, big.size - 4 } }) {
        CHECK(big.dark(cx, cy) && !big.dark(cx + 2, cy) && big.dark(cx + 3, cy));
    }
    // полосы синхронизации чередуются, тёмный модуль на месте
    for (int i = 8; i < big.size - 8; ++i) CHECK(big.dark(i, 6) == (i % 2 == 0));
    CHECK(big.dark(8, big.size - 8));
    // одинаковый текст — одинаковый код: камера и тесты видят одно и то же
    CHECK(qr::encode(link).modules == big.modules);
    // больше, чем вмещает версия 40, не кодируем, а не режем молча
    CHECK(qr::encode(std::string(3000, 'a'), qr::Ecc::Low).size == 0);
    CHECK(qr::encode(std::string(2900, 'a'), qr::Ecc::Low).size == 177);
}

void testReport() {
    group("отчёт для поддержки");
    // ключи, ссылки, адреса и сайты не уходят в отчёт
    const std::string line = "dial tcp 203.0.113.7:443: vless://0f1e2d3c-4b5a-6978-8796-a5b4c3d2e1f0@srv.example.net:443 "
                             "uuid 0f1e2d3c-4b5a-6978-8796-a5b4c3d2e1f0 site www.youtube.com, ipv6 [2001:db8::1]:443 "
                             "https://panel.example/sub/secret-token";
    const std::string clean = report::scrub(line);
    for (const char* leak : { "203.0.113.7", "0f1e2d3c", "srv.example.net", "youtube", "2001:db8", "secret-token", "panel.example" }) {
        if (clean.find(leak) != std::string::npos) {
            CHECK(false);
            printf("          утечка в отчёте: %s\n          %s\n", leak, clean.c_str());
        }
    }
    // имена наших файлов и обычные слова остаются читаемыми
    EQ(report::scrub("смотри data\\core.log и sing-box.exe"), "смотри data\\core.log и sing-box.exe");
    EQ(report::scrub("ядро поднялось за 1.5 с"), "ядро поднялось за 1.5 с");

    report::Input input;
    input.version = "1.12.0";
    Server server;
    server.id = "s";
    server.link = "vless://secret@host.example:443";
    server.host = "host.example";
    server.name = "Мой сервер";
    input.state.servers.push_back(server);
    Subscription sub;
    sub.id = "x";
    sub.url = "https://panel.example/sub/very-secret";
    input.state.subscriptions.push_back(sub);
    input.connection = VpnState::Running;
    input.hadError = true;
    input.machine.arch = L"x64";
    input.machine.systemProxyServer = L"hidden-proxy";
    input.machine.windows = L"private-machine";
    input.machine.dns = { L"private-dns" };
    input.checks = { { "core_missing", env::Severity::Error, env::Action::None, L"private-title", L"private-detail" },
                     { "private-code", env::Severity::Warning, env::Action::None, L"private-check", L"" } };
    input.appLog = { "timeout https://test.invalid/path?token=secret-query",
                     "Authorization: Bearer secret-bearer", R"(can't read C:\Users\private-person\private.log)",
                     "server [2001:db8::1]:443", "dns 198.51.100.4 server host.example" };
    const auto shortReport = report::build(input);
    const auto extraReport = report::build(input, true);
    CHECK(shortReport.find("Сводка по последним строкам") == std::string::npos);
    CHECK(extraReport.find("тайм-аут/обрыв 1, DNS 1, прочее 3") != std::string::npos);
    CHECK(shortReport.find("Не найдено ядро подключения") != std::string::npos);
    for (const auto* output : { &shortReport, &extraReport }) {
        for (const auto* excluded : { "very-secret", "host.example", "198.51.100.4", "2001:db8",
                                      "Мой сервер", "test.invalid", "secret-query", "secret-bearer",
                                      "private-", "hidden-proxy" }) {
            CHECK(output->find(excluded) == std::string::npos);
        }
        CHECK(output->find("Серверы: 1") != std::string::npos && output->find("1.12.0") != std::string::npos);
    }
}

void testDeepLinks() {
    group("ссылки vinyl://");
    std::string payload;
    CHECK(LinkParser::fromDeepLink("vinyl://import/https://panel.example/sub/abc", payload));
    EQ(payload, "https://panel.example/sub/abc");
    CHECK(LinkParser::fromDeepLink("vinyl://import/https%3A%2F%2Fpanel.example%2Fsub%2Fabc%3Fx%3D1", payload));
    EQ(payload, "https://panel.example/sub/abc?x=1");
    CHECK(LinkParser::fromDeepLink("VINYL://add/https://panel.example/s#Мой%20VPN", payload));
    CHECK(LinkParser::fromDeepLink("vinyl://import?url=https%3A%2F%2Fpanel.example%2Fs", payload));
    EQ(payload, "https://panel.example/s");
    CHECK(LinkParser::fromDeepLink("vinyl://import/trojan://pass@host.example:443#Ключ", payload));
    // не наша схема, пустая ссылка и произвольные схемы внутри не проходят
    CHECK(!LinkParser::fromDeepLink("happ://add/https://panel.example/s", payload));
    CHECK(!LinkParser::fromDeepLink("vinyl://import/", payload));
    CHECK(!LinkParser::fromDeepLink("vinyl://import/file:///C:/Windows/calc.exe", payload));
    CHECK(!LinkParser::fromDeepLink("vinyl://import/javascript%3Aalert(1)", payload));
    CHECK(!LinkParser::fromDeepLink("vinyl://import/https%3A%2F%2Fa.example%0D%0AHost:%20b", payload));
    CHECK(!LinkParser::fromDeepLink("vinyl://settings/reset", payload));
}

void testOpenableLinks() {
    group("ссылки из ответа панели");
    CHECK(isOpenableLink("https://t.me/support_bot"));
    CHECK(isOpenableLink("tg://resolve?domain=support"));
    CHECK(isOpenableLink("HTTP://panel.example/sub"));
    // чужой заголовок не должен запускать программы и открывать файлы
    CHECK(!isOpenableLink("file:///C:/Windows/System32/calc.exe"));
    CHECK(!isOpenableLink("ms-settings:network"));
    CHECK(!isOpenableLink("javascript:alert(1)"));
    CHECK(!isOpenableLink("https://"));
    CHECK(!isOpenableLink("https://example.com/a b"));
    CHECK(!isOpenableLink("https://example.com/\"onload"));

    // свои поля подписки переживают сохранение
    AppState state;
    Subscription sub;
    sub.id = "s";
    sub.url = "https://example.invalid";
    sub.name = "Моя";
    sub.customName = true;
    sub.updateHours = 12;
    sub.supportUrl = "https://t.me/help";
    sub.webPageUrl = "https://panel.example";
    sub.announce = "Технические работы в 3:00";
    state.subscriptions.push_back(sub);
    const AppState back = Storage::fromJson(Storage::toJson(state));
    CHECK(back.subscriptions.size() == 1);
    if (!back.subscriptions.empty()) {
        const Subscription& got = back.subscriptions.front();
        CHECK(got.customName && got.updateHours == 12);
        EQ(got.supportUrl, sub.supportUrl);
        EQ(got.webPageUrl, sub.webPageUrl);
        EQ(got.announce, sub.announce);
    }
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
    CHECK(result.found && result.state == update::CheckState::Available && result.version == "1.11.0");
    CHECK(result.url == base + "tag/v1.11.0");
    // Для установки в один клик нужен адрес архива и файл сумм того же выпуска.
    // Без сумм обновляем только вручную: нечем проверить, что скачалось то самое.
    CHECK(result.archiveUrl == base + "download/v1.11.0/Vinyl-1.11.0.zip" && result.archiveSize == 1024);
    CHECK(result.sumsUrl.empty());
    {
        Json withSums = release;
        withSums["assets"].push_back({{"name", "SHA256SUMS.txt"},
            {"browser_download_url", base + "download/v1.11.0/SHA256SUMS.txt"}, {"size", 90}, {"state", "uploaded"}});
        withSums["body"] = "Анонс выпуска.\n\n## Что нового\n- **быстрее** подключение\n\n| SHA256 | файл |\n|---|---|";
        const auto full = parse(withSums);
        CHECK(full.sumsUrl == base + "download/v1.11.0/SHA256SUMS.txt");
        // в окне "что нового" нет таблицы хешей и разметки
        CHECK(full.notes.find("SHA256") == std::string::npos && full.notes.find("**") == std::string::npos);
        CHECK(full.notes.find("быстрее подключение") != std::string::npos);
        // суммы с чужого адреса не берём
        Json foreign = withSums;
        foreign["assets"].back()["browser_download_url"] = "https://evil.example/SHA256SUMS.txt";
        CHECK(parse(foreign).sumsUrl.empty());
    }
    CHECK(parse(release, update::Architecture::Arm64).state == update::CheckState::NoPackage);
    release["assets"].push_back({{"name", "Vinyl-1.11.0-arm64.zip"},
        {"browser_download_url", base + "download/v1.11.0/Vinyl-1.11.0-arm64.zip"}, {"size", 512}, {"state", "uploaded"}});
    CHECK(parse(release, update::Architecture::Arm64).found);
    const auto same = update::parseRelease(release.dump(), "1.11.0", update::Architecture::X64);
    CHECK(!same.found && same.state == update::CheckState::Current);
    CHECK(update::parseRelease(release.dump(), "1.12.0", update::Architecture::X64).state == update::CheckState::Current);
    Json noArchives = release;
    noArchives["assets"] = Json::array();
    CHECK(update::parseRelease(noArchives.dump(), "1.11.0", update::Architecture::X64).state == update::CheckState::Unavailable);
    EQ(std::string(update::manualCheckMessage(update::CheckState::Current)), "Новых версий нет");
    EQ(std::string(update::manualCheckMessage(update::CheckState::Unavailable)),
       "Не удалось проверить обновления. Попробуйте ещё раз");
    CHECK(update::manualCheckMessage(update::CheckState::Available) == nullptr);
    CHECK(update::manualCheckMessage(update::CheckState::Cancelled) == nullptr);
    CHECK(update::manualCheckMessage(update::CheckState::NoPackage) != nullptr);
    const std::atomic<bool> cancel{true};
    CHECK(update::check("1.11.0", &cancel).state == update::CheckState::Cancelled);

    update::Info offer;
    CHECK(update::recordCheck(offer, result) && offer.found);
    CHECK(!update::recordCheck(offer, result));
    CHECK(!update::recordCheck(offer, {}) && offer.found);
    CHECK(update::recordCheck(offer, same) && !offer.found);
    CHECK(update::recordCheck(offer, result) && offer.found);
    CHECK(update::recordCheck(offer, parse(noArchives)) && !offer.found);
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
    CHECK(update::parseRelease("not json", "1.10.0", update::Architecture::X64).state == update::CheckState::Unavailable);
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

void testFeatures() {
    group("инструменты");
    FeatureSettings settings;
    settings.stream = true;
    settings.wifi = {"Кофейня", "Office"};
    settings.theme = ThemeColors{0x112233, 0x00ffbb, 0x7040b0};
    const auto directory = std::filesystem::temp_directory_path() /
        (L"Vinyl-Features-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    CHECK(std::filesystem::create_directory(directory));
    const auto prefs = (directory / L"features.json").native();
    const auto palette = (directory / L"theme.json").native();
    CHECK(features::save(prefs, settings));
    const auto loaded = features::load(prefs);
    CHECK(loaded.stream && loaded.wifi == settings.wifi && loaded.theme == settings.theme);
    CHECK(features::exportTheme(palette, *settings.theme));
    CHECK(features::importTheme(palette) == settings.theme);
    CHECK(!features::importTheme(prefs));
    std::filesystem::remove(prefs);
    std::filesystem::remove(palette);
    std::filesystem::remove(directory);

    wifi::Arrival arrival;
    CHECK(arrival.observe({"Кофейня"}, settings.wifi));
    CHECK(!arrival.observe({"Кофейня"}, settings.wifi));
    CHECK(!arrival.observe({{}, true}, settings.wifi));
    CHECK(!arrival.observe({"Кофейня"}, settings.wifi));
    CHECK(!arrival.observe({}, settings.wifi));
    CHECK(arrival.observe({"Кофейня"}, settings.wifi));
    CHECK(!arrival.observe({"OFFICE"}, settings.wifi));

    AppState raw;
    raw.servers.resize(1);
    raw.subscriptions.resize(1);
    raw.servers[0].id = "test";
    raw.servers[0].name = raw.servers[0].host = raw.servers[0].link = "example.invalid";
    raw.subscriptions[0].name = raw.subscriptions[0].url = raw.subscriptions[0].infoText = "example.invalid";
    const auto masked = streamview::mask(raw);
    CHECK(masked.servers[0].id == "test" && masked.servers[0].host != raw.servers[0].host);
    CHECK(masked.servers[0].link.empty() && masked.subscriptions[0].url.empty());
    CHECK(masked.subscriptions[0].name != raw.subscriptions[0].name && masked.subscriptions[0].infoText.empty());
    const auto traffic = streamview::mask(std::vector<LiveConnection>{{"example.invalid", "private.exe", ConnectionRoute::Vpn, "private", 17, 9}});
    CHECK(traffic[0].host != "example.invalid" && traffic[0].process.empty() && traffic[0].rule.empty());
    CHECK(traffic[0].route == ConnectionRoute::Vpn && traffic[0].download == 17);
}

void testDiagnostics() {
    group("диагностика");
    diagnostics::Samples samples;
    samples.add(20);
    samples.add(-1);
    CHECK(!samples.lastReply);
    samples.add(10);
    CHECK(samples.lastReply && samples.attempts == 3 && samples.replies == 2 && samples.averageMs() == 15);

    diagnostics::Scan scan;
    diagnostics::ScanOptions options;
    options.extended = true;
    CHECK(scan.start(options, {}));
    CHECK(!scan.start(options, {}));
    scan.stop();
    CHECK(scan.report().state == diagnostics::State::Cancelled);
    CHECK(scan.start(options, {}));
    scan.stop();
    CHECK(scan.report().state == diagnostics::State::Cancelled);
}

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

    // Темп по развёрткам: около 60 кадров на виду и 30 за другими окнами на мониторе
    // любой частоты, всегда целое число развёрток — отсюда ровность без рывков.
    EQ((long long)pace::ambientSync(60.0, front), 1);
    EQ((long long)pace::ambientSync(59.94, front), 1);
    EQ((long long)pace::ambientSync(120.0, front), 2);
    EQ((long long)pace::ambientSync(144.0, front), 2);
    EQ((long long)pace::ambientSync(165.0, front), 3);
    EQ((long long)pace::ambientSync(240.0, front), 4);
    EQ((long long)pace::ambientSync(360.0, front), 4);   // больше четырёх DXGI не умеет
    EQ((long long)pace::ambientSync(60.0, behind), 2);
    EQ((long long)pace::ambientSync(144.0, behind), 4);
    EQ((long long)pace::ambientSync(0.0, front), 1);     // частоту не узнали — считаем 60
    EQ((long long)pace::ambientSync(60.0, hidden), 0);
    EQ((long long)pace::ambientSync(60.0, locked), 0);
    EQ((long long)pace::ambientSync(60.0, desktop), 0);
    // закрытое окно проверяем изредка, видимое таймер не будит вовсе
    EQ((long long)pace::recheckInterval(front), 0);
    EQ((long long)pace::recheckInterval(locked), (long long)pace::kRecheckMs);
    EQ((long long)pace::recheckInterval(desktop), (long long)pace::kRecheckMs);
    EQ((long long)pace::recheckInterval(hidden), 0);
    EQ((long long)pace::recheckInterval(minimized), 0);
    // Шаг анимации прилипает к целому числу развёрток, если замер гуляет рядом
    const float period = 1.f / 60.f;
    CHECK(pace::snapToVsync(.0172f, period) == period);
    CHECK(pace::snapToVsync(.0161f, period) == period);
    CHECK(pace::snapToVsync(.0338f, period) == 2.f * period);
    // а настоящая пауза остаётся паузой
    CHECK(std::abs(pace::snapToVsync(.025f, period) - .025f) < 1e-6f);
    CHECK(pace::snapToVsync(0.f, period) == 0.f);
    CHECK(pace::snapToVsync(.02f, 0.f) == .02f);
}

// --- профили маршрутов в формате Happ ---

// Кодировщик protobuf на коленке: базы Xray для тестов собираем сами, без сети.
std::string pbVarint(uint64_t value) {
    std::string out;
    do {
        unsigned char byte = static_cast<unsigned char>(value & 0x7F);
        value >>= 7;
        if (value) byte |= 0x80;
        out.push_back(static_cast<char>(byte));
    } while (value);
    return out;
}
std::string pbBytes(uint32_t number, const std::string& bytes) {
    return pbVarint((static_cast<uint64_t>(number) << 3) | 2) + pbVarint(bytes.size()) + bytes;
}
std::string pbNumber(uint32_t number, uint64_t value) {
    return pbVarint(static_cast<uint64_t>(number) << 3) + pbVarint(value);
}
std::string pbDomain(int type, const std::string& value, const std::string& attribute = "") {
    std::string out = pbNumber(1, static_cast<uint64_t>(type)) + pbBytes(2, value);
    if (!attribute.empty()) out += pbBytes(3, pbBytes(1, attribute) + pbNumber(2, 1));
    return out;
}

std::string sampleGeosite() {
    std::string ru = pbBytes(1, "RU");
    ru += pbBytes(2, pbDomain(2, "yandex.ru"));
    ru += pbBytes(2, pbDomain(3, "full.example.ru"));
    ru += pbBytes(2, pbDomain(0, "kw"));
    ru += pbBytes(2, pbDomain(1, "^re.*$"));
    ru += pbBytes(2, pbDomain(2, "vk.com", "cn"));
    std::string other = pbBytes(1, "CATEGORY-ADS-ALL") + pbBytes(2, pbDomain(2, "ads.example"));
    return pbBytes(1, ru) + pbBytes(1, other);
}

std::string sampleGeoip() {
    std::string v4 = std::string("\x0A\x01\x02\x00", 4);
    std::string v6(16, '\0');
    v6[0] = 0x20; v6[1] = 0x01; v6[2] = 0x0d; v6[3] = '\xb8';
    std::string ru = pbBytes(1, "RU") + pbBytes(2, pbBytes(1, v4) + pbNumber(2, 24)) + pbBytes(2, pbBytes(1, v6) + pbNumber(2, 32));
    std::string reverse = pbBytes(1, "XX") + pbBytes(2, pbBytes(1, v4) + pbNumber(2, 8)) + pbNumber(3, 1);
    return pbBytes(1, ru) + pbBytes(1, reverse);
}

void testRoutingProfiles() {
    group("профили маршрутов (Happ)");

    // ссылки: add, onadd, off; base64 как есть и закодированный процентами
    const std::string json = R"({"Name":"РФ напрямую","GlobalProxy":"true","RouteOrder":"block-proxy-direct",)"
                             R"("DirectSites":["geosite:category-ru","domain:gosuslugi.ru"],"DirectIp":["geoip:ru","10.0.0.0/8"],)"
                             R"("ProxySites":["geosite:youtube"],"BlockSites":["geosite:category-ads-all"],)"
                             R"("DnsHosts":{"dns.google":"8.8.8.8","bad":"not-an-ip"},"DomainStrategy":"IPIfNonMatch","LastUpdated":"1700000000"})";
    routing::Link link;
    CHECK(routing::parseLink("happ://routing/add/" + text::toBase64(json), link));
    CHECK(link.action == routing::LinkAction::Add);
    EQ(link.profile.name, "РФ напрямую");
    CHECK(link.profile.globalProxy);
    EQ(link.profile.lastUpdated, 1700000000);
    EQ((long long)link.profile.directSites.size(), 2);
    EQ((long long)link.profile.dnsHosts.size(), 1);   // кривой адрес отброшен
    EQ(link.profile.geositeUrl, routing::kDefaultGeosite);   // не указан — как у Happ по умолчанию
    CHECK(routing::parseLink("HAPP://routing/onadd/" + text::urlEncode(text::toBase64(json)), link));
    CHECK(link.action == routing::LinkAction::Activate);
    CHECK(routing::parseLink("happ://routing/off", link));
    CHECK(link.action == routing::LinkAction::Off);
    CHECK(!routing::parseLink("happ://routing/add/не-base64", link));
    CHECK(!routing::parseLink("happ://routing/add/" + text::toBase64(R"({"просто":"json"})"), link));
    CHECK(!routing::parseLink("happ://add/something", link));

    // значения по умолчанию и проверка полей
    RoutingProfile bare;
    CHECK(routing::fromJson(R"({"GlobalProxy":false,"RouteOrder":"чепуха","DomainStrategy":"Wrong","Geositeurl":"ftp://x"})", bare));
    EQ(bare.name, "Маршруты");
    CHECK(!bare.globalProxy);
    EQ(bare.routeOrder, "block-proxy-direct");
    EQ(bare.domainStrategy, "IPIfNonMatch");
    EQ(bare.geositeUrl, routing::kDefaultGeosite);
    EQ((long long)bare.directIp.size(), 6);   // нет DirectIp — локальные сети напрямую
    RoutingProfile ordered;
    CHECK(routing::fromJson(R"({"GlobalProxy":"false","RouteOrder":"direct-proxy-block"})", ordered));
    EQ(routing::order(ordered)[0], "direct");
    EQ(routing::order(ordered)[2], "block");

    // в теле подписки — и простом, и base64
    const std::string body = "vless://id@a.tld:443#A\nhapp://routing/onadd/" + text::toBase64(json) + "\n";
    EQ((long long)routing::findLinks(body).size(), 1);
    EQ((long long)routing::findLinks(text::toBase64(body)).size(), 1);

    CHECK(routing::parseLink("happ://routing/add/" + text::toBase64(json), link));
    const auto sites = routing::geositeCategories(link.profile);
    CHECK(sites.count("category-ru") && sites.count("youtube") && sites.count("category-ads-all"));
    CHECK(routing::geoipCodes(link.profile).count("ru"));
    CHECK(routing::summary(link.profile).find("Всё через VPN") == 0);

    // vinyl://routing/... — та же ссылка для кнопок провайдера
    std::string payload;
    CHECK(LinkParser::fromDeepLink("vinyl://routing/onadd/" + text::toBase64(json), payload));
    CHECK(routing::isLink(payload));

    // базы Xray: категории, атрибуты, обратные подсети, мусор
    std::map<std::string, geodat::Domains> found;
    CHECK(geodat::sites(sampleGeosite(), { "ru", "ru@cn", "category-ads-all", "missing" }, found));
    EQ((long long)found["ru"].suffix.size(), 2);
    EQ(found["ru"].full[0], "full.example.ru");
    EQ(found["ru"].keyword[0], "kw");
    EQ(found["ru"].regex[0], "^re.*$");
    EQ((long long)found["ru@cn"].size(), 1);             // только с атрибутом cn
    EQ(found["ru@cn"].suffix[0], "vk.com");
    CHECK(found.find("missing") == found.end());
    std::map<std::string, std::vector<std::string>> nets;
    CHECK(geodat::ips(sampleGeoip(), { "ru", "xx" }, nets));
    EQ((long long)nets["ru"].size(), 2);
    EQ(nets["ru"][0], "10.1.2.0/24");
    EQ(nets["ru"][1], "2001:db8:0:0:0:0:0:0/32");
    CHECK(nets.find("xx") == nets.end());                 // "всё, кроме" не берём
    std::map<std::string, geodat::Domains> junk;
    CHECK(!geodat::sites("это не protobuf", { "ru" }, junk));
    const Json set = Json::parse(geodat::ruleSet(found["ru"]));
    EQ(set["rules"][0]["domain_suffix"][0].get<std::string>(), "yandex.ru");
    EQ(geodat::fileName("geosite", "geolocation-!cn"), "geosite-geolocation-!cn.json");
    EQ(geodat::fileName("geosite", "../../evil"), "geosite-.._.._evil.json");

    // конфиг ядра с профилем
    RoutingProfile profile;
    profile.name = "Тест";
    profile.blockSites = { "geosite:category-ads-all" };          // базы под него нет — правила не будет
    profile.proxySites = { "domain:youtube.com", "full:x.com", "keyword:tg", "regexp:^a.*$", "plain.ru", "ext:x.dat:y" };
    profile.directSites = { "geosite:ru" };
    profile.directIp = { "geoip:ru", "10.0.0.0/8", "1.2.3.4", "мусор" };
    profile.proxyIp = { "91.108.4.0/22" };
    profile.dnsHosts = { { "dns.google", "8.8.8.8" } };
    Routing withProfile;
    withProfile.directRuSites = true;   // свои наборы с профилем отдыхают
    withProfile.profiles = { profile };
    withProfile.activeProfile = profile.name;
    SingBoxConfig::ProfileFiles files;
    files.dir = "C:\\vinyl\\data\\routing\\abc";
    files.ready = { "geosite:ru", "geoip:ru" };
    Proxy proxy = LinkParser::toProxy("vless://id@example.com:443?security=tls");
    Settings settings;
    const Json config = Json::parse(SingBoxConfig::build(proxy, withProfile, settings, SingBoxConfig::Ports(), "C:\\geo", files));
    const Json& rules = config["route"]["rules"];
    int yamiko = -1, proxyDomains = -1, directSet = -1, proxyIp = -1, directIp = -1, directSetIp = -1;
    bool reject = false, ownRuSet = false;
    for (size_t i = 0; i < rules.size(); ++i) {
        const Json& rule = rules[i];
        if (rule.contains("domain_suffix") && rule["domain_suffix"][0] == "yamiko.ru") yamiko = (int)i;
        if (rule.contains("domain_suffix") && rule["domain_suffix"][0] == "youtube.com") {
            proxyDomains = (int)i;
            EQ(rule["outbound"].get<std::string>(), "proxy");
            EQ(rule["domain"][0].get<std::string>(), "x.com");
            EQ((long long)rule["domain_keyword"].size(), 2);   // keyword:tg и просто plain.ru
            EQ(rule["domain_regex"][0].get<std::string>(), "^a.*$");
        }
        if (rule.contains("rule_set") && rule["rule_set"][0] == "profile-geosite-ru") {
            directSet = (int)i;
            EQ(rule["outbound"].get<std::string>(), "direct");
        }
        if (rule.contains("rule_set") && rule["rule_set"][0] == "profile-geoip-ru") directSetIp = (int)i;
        if (rule.contains("rule_set") && rule["rule_set"][0] == "geosite-ru") ownRuSet = true;
        if (rule.contains("ip_cidr") && rule["ip_cidr"][0] == "91.108.4.0/22") proxyIp = (int)i;
        if (rule.contains("ip_cidr") && rule["ip_cidr"][0] == "10.0.0.0/8") {
            directIp = (int)i;
            EQ((long long)rule["ip_cidr"].size(), 2);       // 1.2.3.4/32 добавился, мусор нет
            EQ(rule["ip_cidr"][1].get<std::string>(), "1.2.3.4/32");
        }
        if (rule.value("action", "") == "reject" && !rule.contains("ip_version")) reject = true;
        CHECK(rule.value("action", "") != "resolve");       // туннель: адрес и так известен
    }
    CHECK(yamiko >= 0 && yamiko < proxyDomains);
    CHECK(proxyDomains >= 0 && proxyDomains < directSet);   // block-proxy-direct
    CHECK(directSet < proxyIp && proxyIp < directSetIp);     // адреса — после всех имён
    CHECK(directIp >= 0);
    CHECK(!reject);
    CHECK(!ownRuSet);
    EQ(config["route"]["final"].get<std::string>(), "proxy");
    bool localSet = false;
    for (const Json& item : config["route"]["rule_set"]) {
        if (item["tag"] == "profile-geosite-ru") {
            localSet = item["type"] == "local" && item["format"] == "source" &&
                       item["path"] == "C:\\vinyl\\data\\routing\\abc\\geosite-ru.json";
        }
    }
    CHECK(localSet);
    // DNS: hosts первым, сайты через VPN — туннельным DNS, прямые — местным
    const Json& dnsRules = config["dns"]["rules"];
    EQ(dnsRules[0]["server"].get<std::string>(), "dns-hosts");
    bool remoteForProxy = false, localForDirect = false;
    for (const Json& rule : dnsRules) {
        if (rule.contains("domain_suffix") && rule["domain_suffix"][0] == "youtube.com" && rule.value("server", "") == "dns-remote") {
            remoteForProxy = true;
        }
        if (rule.contains("rule_set") && rule["rule_set"][0] == "profile-geosite-ru" && rule.value("server", "") == "dns-local") {
            localForDirect = true;
        }
    }
    CHECK(remoteForProxy && localForDirect);
    EQ(config["dns"]["final"].get<std::string>(), "dns-remote");

    // системный прокси: имя разрешаем туннельным DNS перед правилами по адресам
    Settings proxyMode;
    proxyMode.transport = Transport::Proxy;
    const Json viaProxy = Json::parse(SingBoxConfig::build(proxy, withProfile, proxyMode, SingBoxConfig::Ports(), "", files));
    bool resolves = false;
    for (const Json& rule : viaProxy["route"]["rules"]) {
        if (rule.value("action", "") == "resolve") resolves = rule.value("server", "") == "dns-remote";
    }
    CHECK(resolves);

    // GlobalProxy=false: всё напрямую, и DNS по умолчанию местный
    withProfile.profiles[0].globalProxy = false;
    const Json direct = Json::parse(SingBoxConfig::build(proxy, withProfile, settings, SingBoxConfig::Ports(), "", files));
    EQ(direct["route"]["final"].get<std::string>(), "direct");
    EQ(direct["dns"]["final"].get<std::string>(), "dns-local");

    // хранение: профили и какой включён; включённый без профиля не выживает
    AppState state;
    state.routing = withProfile;
    const AppState back = Storage::fromJson(Storage::toJson(state));
    EQ((long long)back.routing.profiles.size(), 1);
    EQ(back.routing.activeProfile, "Тест");
    EQ(back.routing.profiles[0].proxySites[1], "full:x.com");
    CHECK(!back.routing.profiles[0].globalProxy);
    CHECK(Storage::fromJson(R"({"routing":{"activeProfile":"нет такого"}})").routing.activeProfile.empty());
}

// --- параметры провайдера в подписке ---

void testProvider() {
    group("параметры провайдера");

    // строки "#имя: значение" в теле, и в простом, и в base64
    const std::string plain = "#profile-title: base64:" + text::toBase64("Мой VPN") + "\n"
                              "#announce: Техработы ночью\n"
                              "# просто комментарий без двоеточия\n"
                              "#Fallback-URL: https://backup.example.com/sub/abc\n"
                              "vless://id@a.tld:443?security=tls#A\n";
    auto params = provider::bodyParams(plain);
    EQ(params["profile-title"], "base64:" + text::toBase64("Мой VPN"));
    EQ(params["fallback-url"], "https://backup.example.com/sub/abc");
    EQ((long long)params.count("просто"), 0);
    auto fromBase64 = provider::bodyParams(text::toBase64(plain));
    EQ(fromBase64["announce"], "Техработы ночью");

    const std::string current = "https://panel.example.com/sub/token?x=1";
    std::map<std::string, std::string> headers = {
        { "profile-title", "Из заголовка" },
        { "subscription-userinfo", "upload=10; download=20; total=100; expire=1900000000" },
        { "support-url", "javascript:alert(1)" },
        { "profile-web-page-url", "https://t.me/provider" },
        { "profile-update-interval", "12" },
        { "new-domain", "panel2.example.com" },
        { "sub-expire-button-link", "https://pay.example.com/renew" },
        { "sub-info-text", "base64:" + text::toBase64("Скидка 50%") },
        { "sub-info-color", "purple" },
        { "sub-info-button-text", "Купить" },
        { "sub-info-button-link", "https://pay.example.com" },
    };
    provider::Info info = provider::parse(headers, plain, current);
    EQ(info.title, "Из заголовка");                 // заголовок главнее строки в теле
    EQ(info.announce, "Техработы ночью");           // а чего нет в заголовках — из тела
    EQ(info.supportUrl, "");                        // не веб и не Telegram — не открываем
    EQ(info.webPageUrl, "https://t.me/provider");
    EQ((long long)info.updateHours, 12);
    EQ(info.total, 100);
    EQ(info.expireAt, 1900000000);
    EQ(info.fallbackUrl, "https://backup.example.com/sub/abc");
    EQ(info.newUrl, "https://panel2.example.com/sub/token?x=1");  // путь и запрос на месте
    EQ(info.renewUrl, "https://pay.example.com/renew");
    EQ(info.info.text, "Скидка 50%");
    EQ(info.info.color, "blue");                    // незнакомый цвет — синий
    EQ(info.info.buttonText, "Купить");

    // с https на http подписку не переносим и запасной такой не берём
    headers = { { "new-url", "http://panel.example.com/sub/token" }, { "fallback-url", "http://b.example.com/x" } };
    info = provider::parse(headers, "", current);
    EQ(info.newUrl, "");
    EQ(info.fallbackUrl, "");
    // тот же адрес — не переезд; управляющие символы и чужие схемы — мимо
    headers = { { "new-url", current } };
    EQ(provider::parse(headers, "", current).newUrl, "");
    EQ(provider::safeUrl("https://a.example.com/x y", current), "");
    EQ(provider::safeUrl("file:///C:/Windows", current), "");
    EQ(provider::safeUrl("https://user@a.example.com/", current), "");
    // инфоблок выключается нулём; кнопка без ссылки не показывается
    headers = { { "sub-info-text", "0" } };
    CHECK(provider::parse(headers, "", current).info.empty());
    headers = { { "sub-info-text", "Привет" }, { "sub-info-color", "red" }, { "sub-info-button-text", "Жми" } };
    info = provider::parse(headers, "", current);
    EQ(info.info.color, "red");
    EQ(info.info.buttonText, "");

    // подпись сервера от провайдера: обычным текстом и в base64
    Server described;
    CHECK(LinkParser::toServer("vless://id@a.tld:443?security=tls&serverDescription=%D0%94%D0%BB%D1%8F%20%D0%B8%D0%B3%D1%80#A",
                               "", described));
    EQ(described.description, "Для игр");
    CHECK(LinkParser::toServer("trojan://p@b.tld:443?serverDescription=base64:" + text::urlEncode(text::toBase64("Без рекламы")) + "#B",
                               "", described));
    EQ(described.description, "Без рекламы");
    CHECK(LinkParser::toServer("vless://id@c.tld:443?security=tls#C", "", described));
    EQ(described.description, "");

    // всё это переживает сохранение
    AppState state;
    Subscription sub;
    sub.id = "s1";
    sub.url = "https://panel.example.com/sub";
    sub.fallbackUrl = "https://backup.example.com/sub";
    sub.renewUrl = "https://pay.example.com";
    sub.infoText = "Скидка";
    sub.infoColor = "green";
    sub.infoButtonText = "Купить";
    sub.infoButtonLink = "https://pay.example.com";
    state.subscriptions.push_back(sub);
    Server server;
    CHECK(LinkParser::toServer("vless://id@a.tld:443?security=tls&serverDescription=Fast#A", "s1", server));
    state.servers.push_back(server);
    const AppState back = Storage::fromJson(Storage::toJson(state));
    EQ(back.subscriptions[0].fallbackUrl, "https://backup.example.com/sub");
    EQ(back.subscriptions[0].renewUrl, "https://pay.example.com");
    EQ(back.subscriptions[0].infoColor, "green");
    EQ(back.subscriptions[0].infoButtonLink, "https://pay.example.com");
    EQ(back.servers[0].description, "Fast");
}

// --- yamiko.ru всегда через VPN ---

// номер первого правила маршрута, где в domain_suffix есть этот домен; -1 — нет такого
int ruleIndex(const Json& config, const std::string& domain, std::string* outbound = nullptr) {
    const Json& rules = config["route"]["rules"];
    for (size_t i = 0; i < rules.size(); ++i) {
        auto suffix = rules[i].find("domain_suffix");
        if (suffix == rules[i].end()) continue;
        for (const Json& item : *suffix) {
            if (item.get<std::string>() != domain) continue;
            if (outbound) *outbound = rules[i].value("outbound", std::string());
            return static_cast<int>(i);
        }
    }
    return -1;
}

void testYamiko() {
    group("yamiko.ru через VPN");

    Proxy proxy = LinkParser::toProxy("vless://id@example.com:443?security=tls");
    Settings settings;

    // по умолчанию включено, и правило стоит раньше прямых списков: иначе "ru — напрямую"
    // из набора российских сайтов забрало бы сайт первым
    Routing ru;
    CHECK(ru.yamikoViaVpn);
    ru.directRuSites = true;
    ru.directDomains = { "yamiko.ru" };  // даже явное исключение не перебивает переключатель
    Json config = Json::parse(SingBoxConfig::build(proxy, ru, settings));
    std::string outbound;
    const int pinned = ruleIndex(config, "yamiko.ru", &outbound);
    CHECK(pinned >= 0);
    EQ(outbound, "proxy");
    const int direct = ruleIndex(config, "ru");
    CHECK(direct > pinned);
    // адрес спрашиваем через туннель, и это первое dns-правило
    const Json& dnsFirst = config["dns"]["rules"][0];
    EQ(dnsFirst["domain_suffix"][0].get<std::string>(), "yamiko.ru");
    EQ(dnsFirst["server"].get<std::string>(), "dns-remote");

    // режим "только выбранные сайты" и "только выбранные программы": финал напрямую.
    // Выбранная программа имеет приоритет над правилом сайта, чтобы её трафик целиком
    // сохранял выбранный маршрут, включая UDP к IP без доменного имени.
    Routing only;
    only.siteMode = SiteMode::Only;
    only.proxyDomains = { "example.org" };
    only.appMode = AppMode::Only;
    only.apps = { "telegram.exe" };
    Json onlyConfig = Json::parse(SingBoxConfig::build(proxy, only, settings));
    EQ(onlyConfig["route"]["final"].get<std::string>(), "direct");
    outbound.clear();
    const int onlyPinned = ruleIndex(onlyConfig, "yamiko.ru", &outbound);
    CHECK(onlyPinned >= 0);
    EQ(outbound, "proxy");
    int processRule = -1;
    for (size_t i = 0; i < onlyConfig["route"]["rules"].size(); ++i) {
        if (onlyConfig["route"]["rules"][i].contains("process_path_regex")) processRule = static_cast<int>(i);
    }
    CHECK(processRule >= 0 && processRule < onlyPinned);

    // выключено — ни правила, ни dns
    Routing off;
    off.yamikoViaVpn = false;
    off.directRuSites = true;
    Json offConfig = Json::parse(SingBoxConfig::build(proxy, off, settings));
    EQ((long long)ruleIndex(offConfig, "yamiko.ru"), -1);
    for (const Json& rule : offConfig["dns"]["rules"]) {
        CHECK(!(rule.contains("domain_suffix") && rule["domain_suffix"][0].get<std::string>() == "yamiko.ru"));
    }

    // и поддомены: правило по суффиксу
    CHECK(SingBoxConfig::coveredBy("staff.yamiko.ru", SingBoxConfig::yamikoDomains()[0]));
    CHECK(!SingBoxConfig::coveredBy("notyamiko.ru", SingBoxConfig::yamikoDomains()[0]));

    // состояние помнит выключенный переключатель, а старый файл без ключа — включённый
    AppState state;
    state.routing.yamikoViaVpn = false;
    CHECK(!Storage::fromJson(Storage::toJson(state)).routing.yamikoViaVpn);
    CHECK(Storage::fromJson(R"({"routing":{"appMode":"all"}})").routing.yamikoViaVpn);
}

// --- Xray рядом с sing-box ---

std::string s(const Json& node) { return node.is_string() ? node.get<std::string>() : node.dump(); }

void testXray() {
    group("xray: xhttp, mkcp и мост");

    // XHTTP с REALITY: ключ в password, отпечаток по умолчанию chrome, имена ключей extra —
    // как у Xray 26.10, у загрузки отдельным соединением свой путь наружу
    const std::string extra = text::urlEncode(
        R"({"xPaddingBytes":"100-1000","sessionIDPlacement":"query","downloadSettings":{"address":"dl.example.com",)"
        R"("port":443,"network":"xhttp","security":"tls","tlsSettings":{"serverName":"dl.example.com"},"xhttpSettings":{"path":"/dl"}}})");
    const std::string realityLink = "vless://0f1e2d3c-4b5a-6978-8796-a5b4c3d2e1f0@example.com:443?type=xhttp&security=reality"
                                    "&pbk=KEY&sid=ab12&sni=www.microsoft.com&path=x&mode=stream-one&flow=xtls-rprx-vision&extra=" +
                                    extra + "#%D0%A0%D0%B8%D0%B3%D0%B0";
    Server selected, alternate;
    CHECK(LinkParser::toServer("vless://0f1e2d3c-4b5a-6978-8796-a5b4c3d2e1f0@primary.example:443?security=reality&pbk=KEY#Japan", "sub", selected));
    CHECK(LinkParser::toServer(realityLink, "sub", alternate));
    alternate.name = "Japan XHTTP";
    ServerAddresses addresses;
    for (const char* host : { "primary.example", "example.com", "dl.example.com" }) addresses[host] = { "192.0.2.1" };
    auto direct = LinkParser::directTransport(selected, alternate, addresses);
    CHECK(direct != nullptr);
    if (direct) {
        EQ(s(direct->xray.at("settings").at("vnext").at(0).at("address")), "192.0.2.1");
        EQ(XrayConfig::downloadAddress(direct->xray), "192.0.2.1");
    }
    addresses["dl.example.com"] = { "192.0.2.2" };
    CHECK(!LinkParser::directTransport(selected, alternate, addresses));
    addresses["dl.example.com"] = { "192.0.2.1" };
    addresses["example.com"].push_back("192.0.2.2");
    CHECK(!LinkParser::directTransport(selected, alternate, addresses));
    addresses["example.com"].pop_back();
    auto otherUser = selected;
    otherUser.link.replace(otherUser.link.find("0f1e"), 4, "abcd");
    CHECK(!LinkParser::directTransport(otherUser, alternate, addresses));
    alternate.subscriptionId = "other";
    CHECK(!LinkParser::directTransport(selected, alternate, addresses));
    ParsedLink reality = LinkParser::parse(realityLink);
    CHECK(reality.unsupported.empty());
    EQ(s(reality.xray["protocol"]), "vless");
    const Json& user = reality.xray["settings"]["vnext"][0]["users"][0];
    EQ(s(user["id"]), "0f1e2d3c-4b5a-6978-8796-a5b4c3d2e1f0");
    EQ(s(user["encryption"]), "none");
    EQ(s(user["flow"]), "xtls-rprx-vision");
    EQ(s(reality.xray["settings"]["vnext"][0]["address"]), "example.com");
    const Json& rs = reality.xray["streamSettings"];
    EQ(s(rs["network"]), "xhttp");
    EQ(s(rs["security"]), "reality");
    EQ(s(rs["realitySettings"]["password"]), "KEY");
    EQ(s(rs["realitySettings"]["fingerprint"]), "chrome");
    EQ(s(rs["realitySettings"]["serverName"]), "www.microsoft.com");
    EQ(s(rs["realitySettings"]["shortId"]), "ab12");
    EQ(s(rs["xhttpSettings"]["path"]), "/x");
    EQ(s(rs["xhttpSettings"]["mode"]), "stream-one");
    EQ(s(rs["xhttpSettings"]["extra"]["sessionIDPlacement"]), "query");
    CHECK(rs["xhttpSettings"]["extra"].find("sessionPlacement") == rs["xhttpSettings"]["extra"].end());
    CHECK(rs.find("finalmask") == rs.end());
    // панели под старый Xray отдают прежние имена, а встроенный 26.10 их молча пропускает
    ParsedLink oldNames = LinkParser::parse(
        "vless://id@example.com:443?type=xhttp&security=tls&extra=" +
        text::urlEncode(R"({"sessionPlacement":"cookie","sessionKey":"sid","downloadSettings":{"xhttpSettings":{"sessionPlacement":"header"}}})"));
    const Json& oldExtra = oldNames.xray["streamSettings"]["xhttpSettings"]["extra"];
    EQ(s(oldExtra["sessionIDPlacement"]), "cookie");
    EQ(s(oldExtra["sessionIDKey"]), "sid");
    CHECK(oldExtra.find("sessionPlacement") == oldExtra.end());
    CHECK(oldExtra.find("sessionKey") == oldExtra.end());
    EQ(s(oldExtra["downloadSettings"]["xhttpSettings"]["sessionIDPlacement"]), "header");
    // отпечатки без гибридного ключа новый сервер REALITY не пускает — их заменяем на chrome
    for (const char* fp : { "edge", "ios", "random", "randomized", "360", "qq", "android" }) {
        ParsedLink weak = LinkParser::parse("vless://id@example.com:443?type=tcp&security=reality&pbk=KEY&sni=a.example&fp=" +
                                            std::string(fp));
        EQ(s(weak.xray["streamSettings"]["realitySettings"]["fingerprint"]), "chrome");
    }
    for (const char* fp : { "firefox", "safari", "chrome" }) {
        ParsedLink strong = LinkParser::parse("vless://id@example.com:443?type=tcp&security=reality&pbk=KEY&sni=a.example&fp=" +
                                              std::string(fp));
        EQ(s(strong.xray["streamSettings"]["realitySettings"]["fingerprint"]), fp);
    }
    // обычному TLS отпечаток оставляем как в ссылке: там сервер его не проверяет
    ParsedLink edgeTls = LinkParser::parse("vless://id@example.com:443?type=xhttp&security=tls&fp=edge");
    EQ(s(edgeTls.xray["streamSettings"]["tlsSettings"]["fingerprint"]), "edge");

    // TLS: allowInsecure Xray больше не принимает, закрепление сертификата — из pcs
    ParsedLink tls = LinkParser::parse("vless://id@1.2.3.4:443?type=xhttp&security=tls&host=cdn.example.com"
                                       "&allowInsecure=1&pcs=AB%3ACD&alpn=h2,http/1.1");
    const Json& ts = tls.xray["streamSettings"]["tlsSettings"];
    EQ(s(ts["serverName"]), "cdn.example.com");
    CHECK(ts.find("allowInsecure") == ts.end());
    EQ(s(ts["pinnedPeerCertSha256"]), "AB:CD");
    EQ(s(ts["alpn"][1]), "http/1.1");
    EQ(s(tls.xray["streamSettings"]["xhttpSettings"]["host"]), "cdn.example.com");

    // старый mKCP: seed и заголовок становятся масками, шифрование — внутренним слоем.
    // Адреса частные: VLESS без TLS к публичному Xray 26.10 не пускает, это проверено выше.
    ParsedLink legacy = LinkParser::parse("vless://id@10.0.0.9:9000?type=kcp&headerType=wechat-video&seed=s3cret&mtu=1350&tti=20");
    const Json& udp = legacy.xray["streamSettings"]["finalmask"]["udp"];
    EQ((long long)udp.size(), 2);
    // Xray 26.10: весь старый mKCP — маска mkcp-legacy; пустой header — шифрование с паролем
    EQ(s(udp[0]["type"]), "mkcp-legacy");
    EQ(s(udp[0]["settings"]["value"]), "s3cret");
    CHECK(udp[0]["settings"].find("header") == udp[0]["settings"].end());
    EQ(s(udp[1]["type"]), "mkcp-legacy");
    EQ(s(udp[1]["settings"]["header"]), "wechat");
    EQ(legacy.xray["streamSettings"]["kcpSettings"]["mtu"].get<long long>(), 1350);
    EQ(legacy.xray["streamSettings"]["kcpSettings"]["tti"].get<long long>(), 20);
    // headerType=none без seed: сервер из времён до finalmask, у него простая обфускация
    ParsedLink none = LinkParser::parse("vless://id@10.0.0.9:9000?type=kcp&headerType=none");
    EQ((long long)none.xray["streamSettings"]["finalmask"]["udp"].size(), 1);
    EQ(s(none.xray["streamSettings"]["finalmask"]["udp"][0]["type"]), "mkcp-legacy");
    CHECK(none.xray["streamSettings"]["finalmask"]["udp"][0]["settings"].empty());
    // голый kcp — новый сервер без маскировки вовсе
    ParsedLink bare = LinkParser::parse("vless://id@10.0.0.9:9000?type=kcp");
    CHECK(bare.xray["streamSettings"].find("finalmask") == bare.xray["streamSettings"].end());

    // fm главнее старых параметров; mkcp-legacy Xray 26.10 уходит как есть
    const std::string fm = text::urlEncode(R"({"udp":[{"type":"mkcp-legacy","settings":{"header":"","value":"pw"}},)"
                                           R"({"type":"mkcp-legacy","settings":{"header":"dns","value":"a.example"}}]})");
    ParsedLink modern = LinkParser::parse("vless://id@10.0.0.9:9000?type=kcp&headerType=srtp&fm=" + fm);
    const Json& udp2 = modern.xray["streamSettings"]["finalmask"]["udp"];
    EQ((long long)udp2.size(), 2);
    EQ(s(udp2[0]["type"]), "mkcp-legacy");
    EQ(s(udp2[0]["settings"]["value"]), "pw");
    EQ(s(udp2[1]["settings"]["header"]), "dns");
    EQ(s(udp2[1]["settings"]["value"]), "a.example");
    // панели под Xray 26.3–26.9 отдают маски по отдельности — переводим с тем же смыслом
    const std::string older = text::urlEncode(R"({"udp":[{"type":"mkcp-aes128gcm","settings":{"password":"pw"}},)"
                                              R"({"type":"header-dns","settings":{"domain":"b.example"}},{"type":"header-utp"}]})");
    ParsedLink olderPanel = LinkParser::parse("vless://id@10.0.0.9:9000?type=kcp&fm=" + older);
    const Json& udp3 = olderPanel.xray["streamSettings"]["finalmask"]["udp"];
    EQ((long long)udp3.size(), 3);
    EQ(s(udp3[0]["type"]), "mkcp-legacy");
    EQ(s(udp3[0]["settings"]["value"]), "pw");
    EQ(s(udp3[1]["settings"]["header"]), "dns");
    EQ(s(udp3[1]["settings"]["value"]), "b.example");
    EQ(s(udp3[2]["settings"]["header"]), "utp");
    ParsedLink original = LinkParser::parse("vless://id@10.0.0.9:9000?type=kcp&fm=" + text::urlEncode(R"({"udp":[{"type":"mkcp-original"}]})"));
    EQ(s(original.xray["streamSettings"]["finalmask"]["udp"][0]["type"]), "mkcp-legacy");
    // маски Xray 26.10, которых не знал 26.3: теперь сервер живой
    ParsedLink realm = LinkParser::parse("vless://id@10.0.0.9:9000?type=kcp&fm=" + text::urlEncode(R"({"udp":[{"type":"realm"}]})"));
    CHECK(!realm.xray.is_null());
    CHECK(realm.unsupported.empty());
    // маски, которой у встроенного Xray нет: сервер серый и с понятной причиной
    ParsedLink future = LinkParser::parse("vless://id@10.0.0.9:9000?type=kcp&fm=" + text::urlEncode(R"({"udp":[{"type":"quantum-foam"}]})"));
    CHECK(future.xray.is_null());
    CHECK(future.unsupported.find("quantum-foam") != std::string::npos);
    // кривой extra: сервер остаётся в списке серым, а не пропадает
    Server badExtra;
    CHECK(LinkParser::toServer("vless://id@example.com:443?type=xhttp&extra=%7Bbroken", "", badExtra));
    CHECK(!badExtra.unsupported.empty());

    // tcp с маскировкой, которую ждёт сервер, тоже уходит в Xray; фрагментация — забота клиента
    ParsedLink masked = LinkParser::parse("vless://id@example.com:443?type=tcp&security=tls&fm=" +
                                          text::urlEncode(R"({"tcp":[{"type":"sudoku","settings":{"password":"x"}}]})"));
    CHECK(!masked.xray.is_null());
    EQ(masked.transport, "RAW");
    EQ(s(masked.xray["streamSettings"]["network"]), "raw");
    ParsedLink fragment = LinkParser::parse("vless://id@example.com:443?type=tcp&security=tls&fm=" +
                                            text::urlEncode(R"({"tcp":[{"type":"fragment","settings":{"packets":"tlshello"}}]})"));
    CHECK(fragment.xray.is_null());
    CHECK(!fragment.outbound.is_null());

    // VLESS Encryption sing-box не знает
    ParsedLink encrypted = LinkParser::parse("vless://id@example.com:443?type=tcp&encryption=mlkem768x25519plus.native.0rtt.abc");
    CHECK(!encrypted.xray.is_null());
    EQ(s(encrypted.xray["settings"]["vnext"][0]["users"][0]["encryption"]), "mlkem768x25519plus.native.0rtt.abc");

    // vmess и trojan идут той же дорогой
    Json vm = Json::object();
    vm["v"] = "2";
    vm["ps"] = "VM";
    vm["add"] = "example.com";
    vm["port"] = "443";
    vm["id"] = "uuid-vm";
    vm["aid"] = "0";
    vm["net"] = "xhttp";
    vm["path"] = "/vm";
    vm["host"] = "cdn.example.com";
    vm["tls"] = "tls";
    vm["mode"] = "packet-up";
    ParsedLink vmess = LinkParser::parse("vmess://" + text::toBase64(vm.dump()));
    EQ(s(vmess.xray["protocol"]), "vmess");
    EQ(s(vmess.xray["settings"]["vnext"][0]["users"][0]["id"]), "uuid-vm");
    EQ(s(vmess.xray["settings"]["vnext"][0]["users"][0]["security"]), "auto");
    EQ(s(vmess.xray["streamSettings"]["xhttpSettings"]["mode"]), "packet-up");
    EQ(s(vmess.xray["streamSettings"]["tlsSettings"]["serverName"]), "cdn.example.com");
    ParsedLink trojan = LinkParser::parse("trojan://pass@example.com:443?type=kcp&seed=x");
    EQ(s(trojan.xray["settings"]["servers"][0]["password"]), "pass");
    EQ(s(trojan.xray["streamSettings"]["security"]), "tls");
    EQ(s(trojan.xray["streamSettings"]["tlsSettings"]["serverName"]), "example.com");

    // toServer помечает такие серверы, хранилище это помнит
    Server server;
    CHECK(LinkParser::toServer(realityLink, "", server));
    EQ(server.xray, "XHTTP");
    CHECK(server.unsupported.empty());
    AppState state;
    state.servers.push_back(server);
    AppState back = Storage::fromJson(Storage::toJson(state));
    EQ(back.servers[0].xray, "XHTTP");

    // мост: socks-выход sing-box к своему входу Xray, а Xray выходит наружу через sing-box
    XrayConfig::Bridge bridge;
    bridge.password = "pw";
    bridge.egressPort = 30000;
    bridge.spare = { 30001 };
    Proxy proxy = LinkParser::toProxy(realityLink);
    CHECK(proxy.json.is_null());
    CHECK(bridge.attach(proxy, LinkParser::kProxyTag));
    EQ(s(proxy.json["type"]), "socks");
    EQ(s(proxy.json["tag"]), "proxy");
    EQ(proxy.json["server_port"].get<long long>(), 30001);
    EQ(s(proxy.json["password"]), "pw");
    Proxy second = LinkParser::toProxy("vless://id@10.0.0.9:9000?type=kcp", "srv-2");
    CHECK(!bridge.attach(second, "srv-2"));
    CHECK(second.json.is_null());

    const Json xcfg = Json::parse(XrayConfig::build(bridge));
    EQ(s(xcfg["outbounds"][0]["protocol"]), "blackhole");
    EQ(xcfg["inbounds"][0]["port"].get<long long>(), 30001);
    EQ(s(xcfg["inbounds"][0]["settings"]["accounts"][0]["pass"]), "pw");
    CHECK(xcfg["inbounds"][0]["settings"]["udp"].get<bool>());
    const Json& out = xcfg["outbounds"][1];
    EQ(s(out["tag"]), "out-0");
    EQ(s(out["streamSettings"]["sockopt"]["dialerProxy"]), "egress");
    EQ(s(out["streamSettings"]["xhttpSettings"]["extra"]["downloadSettings"]["sockopt"]["dialerProxy"]), "egress");
    EQ(xcfg["outbounds"][2]["settings"]["servers"][0]["port"].get<long long>(), 30000);
    EQ(s(xcfg["outbounds"][2]["settings"]["servers"][0]["users"][0]["pass"]), "pw");
    EQ(s(xcfg["routing"]["rules"][0]["inboundTag"][0]), "in-0");
    EQ(s(xcfg["routing"]["rules"][0]["outboundTag"]), "out-0");

    // sing-box: вход для Xray и правило "напрямую" раньше всех остальных
    SingBoxConfig::Target target;
    target.single = proxy;
    target.xrayEgress = XrayConfig::egressInbound(bridge);
    const Json sb = Json::parse(SingBoxConfig::build(target, Routing(), Settings()));
    bool hasEgress = false;
    for (const Json& inbound : sb["inbounds"]) {
        if (inbound.value("tag", "") != XrayConfig::kEgressTag) continue;
        hasEgress = inbound["listen_port"].get<long long>() == 30000 && s(inbound["users"][0]["password"]) == "pw" &&
                    s(inbound["listen"]) == "127.0.0.1";
    }
    CHECK(hasEgress);
    EQ(s(sb["route"]["rules"][0]["inbound"][0]), XrayConfig::kEgressTag);
    EQ(s(sb["route"]["rules"][0]["outbound"]), "direct");
    EQ(s(sb["outbounds"][0]["type"]), "socks");
    // сервер для Xray без моста молча в конфиг не попадает
    bool threw = false;
    try {
        SingBoxConfig::build(LinkParser::toProxy(realityLink), Routing(), Settings());
    } catch (const NotSupportedError&) {
        threw = true;
    }
    CHECK(threw);
    // в группе такой участник пропускается, а не роняет её пустым выходом
    SingBoxConfig::Target mixed;
    mixed.group.push_back({ "srv-x", LinkParser::toProxy(realityLink, "srv-x") });
    mixed.group.push_back({ "srv-t", LinkParser::toProxy("trojan://pw@example.com:443", "srv-t") });
    const Json mixedConfig = Json::parse(SingBoxConfig::build(mixed, Routing(), Settings()));
    EQ((long long)mixedConfig["outbounds"][0]["outbounds"].size(), 1);
    EQ(s(mixedConfig["outbounds"][0]["outbounds"][0]), "srv-t");
    for (const Json& outbound : mixedConfig["outbounds"]) CHECK(outbound.contains("type"));

    // xray-конфиги в подписке: старый mKCP и XHTTP с REALITY и маскировкой собираются обратно в ссылки
    const std::string sub =
        R"([{"remarks":"Кипр","outbounds":[{"tag":"proxy","protocol":"vless","settings":{"vnext":[{"address":"10.0.0.11","port":9000,)"
        R"("users":[{"id":"u1","encryption":"none"}]}]},"streamSettings":{"network":"kcp","kcpSettings":{"header":{"type":"wechat-video"},"seed":"s1"}}}]},)"
        R"({"remarks":"Рига","outbounds":[{"tag":"proxy","protocol":"vless","settings":{"vnext":[{"address":"x.tld","port":443,)"
        R"("users":[{"id":"u2","encryption":"none"}]}]},"streamSettings":{"network":"xhttp","security":"reality",)"
        R"("realitySettings":{"serverName":"www.microsoft.com","password":"KEY","shortId":"ab"},)"
        R"("xhttpSettings":{"path":"/p","extra":{"xPaddingBytes":"1-2"}},"finalmask":{"tcp":[{"type":"fragment","settings":{"packets":"tlshello"}}]}}}]}])";
    std::vector<Server> fromXray = LinkParser::parseSubscription(sub, "sub-x");
    EQ((long long)fromXray.size(), 2);
    if (fromXray.size() == 2) {
        EQ(fromXray[0].xray, "mKCP");
        const ParsedLink kcpBack = LinkParser::parse(fromXray[0].link);
        EQ(s(kcpBack.xray["streamSettings"]["finalmask"]["udp"][0]["settings"]["value"]), "s1");
        EQ(s(kcpBack.xray["streamSettings"]["finalmask"]["udp"][1]["settings"]["header"]), "wechat");
        EQ(fromXray[1].xray, "XHTTP");
        const ParsedLink xhBack = LinkParser::parse(fromXray[1].link);
        EQ(s(xhBack.xray["streamSettings"]["realitySettings"]["password"]), "KEY");
        EQ(s(xhBack.xray["streamSettings"]["xhttpSettings"]["extra"]["xPaddingBytes"]), "1-2");
        EQ(s(xhBack.xray["streamSettings"]["finalmask"]["tcp"][0]["type"]), "fragment");
    }

    // JSON-подписка под Xray 26: настройки vless плоско в settings, резервные транспорты
    // провайдера — XMC (маскировка под Minecraft с мультиплексированием) и Hysteria2 с
    // обфускацией в finalmask
    const std::string modernSub =
        R"([{"remarks":"DE XMC","outbounds":[{"tag":"proxy","protocol":"vless","mux":{"enabled":true,"concurrency":24,)"
        R"("xudpConcurrency":72,"xudpProxyUDP443":"reject","junk":1},"settings":{"address":"mc.example.net","port":25565,)"
        R"("id":"u-xmc","encryption":"mlkem768x25519plus.native.0rtt.abc"},"streamSettings":{"network":"tcp","security":"none",)"
        R"("tcpSettings":{"header":{"type":"none"}},"finalmask":{"tcp":[{"type":"xmc","settings":{"hostname":"mc.example.net",)"
        R"("password":"pw","profiles":[{"username":"Steve","uuid":"p-1"}]}}]}}},{"tag":"direct","protocol":"freedom"}]},)"
        R"({"remarks":"DE Hy2s","outbounds":[{"tag":"proxy","protocol":"hysteria","settings":{"address":"hy.example.net","port":27015,)"
        R"("version":2},"streamSettings":{"network":"hysteria","security":"tls","hysteriaSettings":{"auth":"secret","version":2},)"
        R"("tlsSettings":{"serverName":"hy.example.net","alpn":["h3"]},"finalmask":{"udp":[{"type":"salamander","settings":{"password":"obfs-pw"}}]}}}]},)"
        R"({"remarks":"FI","outbounds":[{"tag":"proxy","protocol":"vless","settings":{"address":"fi.example.net","port":443,"id":"u-fi",)"
        R"("encryption":"none","flow":"xtls-rprx-vision"},"streamSettings":{"network":"tcp","security":"reality",)"
        R"("realitySettings":{"serverName":"fi.example.net","publicKey":"KEY","shortId":"ab","fingerprint":"firefox"}}}]}])";
    std::vector<Server> fromModern = LinkParser::parseSubscription(modernSub, "sub-m");
    EQ((long long)fromModern.size(), 3);
    if (fromModern.size() == 3) {
        EQ(fromModern[0].name, "DE XMC");
        EQ(fromModern[0].xray, "XMC");
        CHECK(fromModern[0].unsupported.empty());
        EQ(fromModern[0].host, "mc.example.net");
        EQ((long long)fromModern[0].port, 25565);
        const ParsedLink xmc = LinkParser::parse(fromModern[0].link);
        EQ(s(xmc.xray["settings"]["vnext"][0]["users"][0]["id"]), "u-xmc");
        EQ(s(xmc.xray["settings"]["vnext"][0]["users"][0]["encryption"]), "mlkem768x25519plus.native.0rtt.abc");
        EQ(s(xmc.xray["streamSettings"]["finalmask"]["tcp"][0]["type"]), "xmc");
        EQ(s(xmc.xray["streamSettings"]["finalmask"]["tcp"][0]["settings"]["profiles"][0]["username"]), "Steve");
        CHECK(xmc.xray["streamSettings"].find("security") == xmc.xray["streamSettings"].end());
        CHECK(xmc.xray["mux"]["enabled"].get<bool>());
        EQ(xmc.xray["mux"]["concurrency"].get<long long>(), 24);
        EQ(xmc.xray["mux"]["xudpConcurrency"].get<long long>(), 72);
        EQ(s(xmc.xray["mux"]["xudpProxyUDP443"]), "reject");
        CHECK(xmc.xray["mux"].find("junk") == xmc.xray["mux"].end());

        EQ(fromModern[1].name, "DE Hy2s");
        CHECK(fromModern[1].xray.empty());
        const Json hy = outboundOf(fromModern[1].link);
        EQ(s(hy["type"]), "hysteria2");
        EQ(s(hy["password"]), "secret");
        EQ(s(hy["obfs"]["type"]), "salamander");
        EQ(s(hy["obfs"]["password"]), "obfs-pw");
        EQ(s(hy["tls"]["server_name"]), "hy.example.net");

        EQ(fromModern[2].xray, "REALITY");
        const ParsedLink fi = LinkParser::parse(fromModern[2].link);
        EQ(s(fi.xray["settings"]["vnext"][0]["users"][0]["flow"]), "xtls-rprx-vision");
        EQ(s(fi.xray["streamSettings"]["realitySettings"]["password"]), "KEY");
    }
    // выключенный и кривой mux — как будто его нет
    CHECK(!LinkParser::parse("vless://id@10.0.0.9:443?type=kcp&mux=" + text::urlEncode(R"({"enabled":false,"concurrency":8})"))
               .xray.contains("mux"));
    CHECK(!LinkParser::parse("vless://id@10.0.0.9:443?type=kcp&mux=%7Bbroken").xray.contains("mux"));
}

void testFailover() {
    group("страховка: запасные серверы и переключение");

    // имя узла без транспорта и пометки резерва
    EQ(serverBaseName("Japan #3 XHTTP"), "Japan #3");
    EQ(serverBaseName("Japan #3"), "Japan #3");
    EQ(serverBaseName("DE #1 🚀⚡XHTTP"), "DE #1 🚀⚡");
    EQ(serverBaseName("DE #1 🚀⚡Hy2s"), "DE #1 🚀⚡");
    EQ(serverBaseName("NL #2 🚀 🤖 XMC Torrent✅"), "NL #2 🚀 🤖 Torrent✅");
    EQ(serverBaseName("Sweden #4 🛟 Резерв"), "Sweden #4");
    // слово целиком, а не кусок чужого
    EQ(serverBaseName("NEWS #1"), "NEWS #1");
    EQ(serverBaseName("Warsaw WS"), "Warsaw");

    auto make = [](const char* id, const char* name, Protocol protocol = Protocol::Vless) {
        Server s;
        s.id = id;
        s.name = name;
        s.protocol = protocol;
        s.subscriptionId = "sub";
        return s;
    };
    std::vector<Server> servers = {
        make("jp3", "Japan #3"), make("jp3x", "Japan #3 XHTTP"), make("jp2", "Japan #2"), make("jp2x", "Japan #2 XHTTP"),
        make("tw", "Taiwan"), make("de", "Germany"), make("fr", "France"), make("wg", "Tokyo WG", Protocol::WireGuard),
        make("hy", "Japan #3 Hy2s", Protocol::Hysteria2), make("stub", "TG @Provider"),
    };
    servers[5].unsupported = "не поддерживается";
    const std::map<std::string, int> measured = {
        { "jp3", 200 }, { "jp3x", 330 }, { "jp2", 160 }, { "jp2x", 260 }, { "tw", 500 }, { "fr", 730 }, { "wg", 90 },
        { "hy", -1 }, { "stub", -1 },
    };
    auto ids = [&](const std::vector<size_t>& order) {
        std::string out;
        for (size_t i : order) out += servers[i].id + " ";
        return out;
    };
    EQ(ids(failoverOrder(servers, servers[1], measured, 4)), "jp2 tw fr jp3 ");
    EQ(ids(failoverOrder(servers, servers[0], measured, 4)), "jp2 tw fr jp3x ");
    EQ(ids(failoverOrder(servers, servers[1], measured, 2)), "jp2 tw ");
    EQ(ids(failoverOrder(servers, servers[1], {}, 4)), "jp3 hy ");
    EQ(ids(failoverOrder(servers, servers[4], {}, 4)), "");
    EQ(ids(failoverOrder(servers, servers[4], measured, 0)), "");

    servers[0].host = "first.example.com";
    servers[1].host = "FIRST.example.com.";
    servers[2].host = "alias.example.com";
    servers[3].host = "203.0.113.8";
    servers[4].host = "backup.example.com";
    servers[6].host = "other.example.com";
    const ServerAddresses addresses = {
        { "first.example.com", { "203.0.113.8", "203.0.113.9" } },
        { "alias.example.com", { "203.0.113.9" } },
    };
    EQ(ids(failoverOrder(servers, servers[1], measured, 2, addresses)), "tw fr ");
    EQ(ids(failoverOrder(servers, servers[1], measured, 4, addresses)), "tw fr jp2 jp3 ");
    EQ(ids(failoverOrder(servers, servers[1], {}, 2, addresses)), "tw fr ");

    // кого держать: первый по порядку из ответивших
    const std::vector<std::string> tags = { "main", "sibling", "far" };
    EQ(failoverChoice(tags, { { "far", 700 }, { "sibling", 300 } }), "sibling");
    EQ(failoverChoice(tags, { { "main", 150 }, { "far", 90 } }), "main");
    EQ(failoverChoice(tags, { { "main", 0 }, { "sibling", -1 } }), "");
    EQ(failoverChoice(tags, {}), "");

    // конфиг: не автовыбор, а selector с выбранным сервером по умолчанию
    SingBoxConfig::Target target;
    target.failover = true;
    target.group.push_back({ "main", LinkParser::toProxy("trojan://pw@a.example.com:443", "main") });
    target.group.push_back({ "spare", LinkParser::toProxy("hysteria2://pw@b.example.com:443?obfs=salamander&obfs-password=x", "spare") });
    const Json config = Json::parse(SingBoxConfig::build(target, Routing(), Settings()));
    EQ(s(config["outbounds"][0]["type"]), "selector");
    EQ(s(config["outbounds"][0]["tag"]), "proxy");
    EQ(s(config["outbounds"][0]["default"]), "main");
    EQ((long long)config["outbounds"][0]["outbounds"].size(), 2);
    CHECK(config["outbounds"][0]["interrupt_exist_connections"].get<bool>());
    CHECK(config["outbounds"][0].find("url") == config["outbounds"][0].end());
    EQ(s(config["outbounds"][1]["tag"]), "main");
    EQ(s(config["outbounds"][2]["type"]), "hysteria2");
    // без флага та же группа — обычный автовыбор
    target.failover = false;
    EQ(s(Json::parse(SingBoxConfig::build(target, Routing(), Settings()))["outbounds"][0]["type"]), "urltest");

    // настройка переживает сохранение, по умолчанию включена
    AppState state;
    CHECK(state.settings.failover);
    state.settings.failover = false;
    state.settings.relays["final"] = "relay";
    const Settings stored = Storage::fromJson(Storage::toJson(state)).settings;
    CHECK(!stored.failover);
    CHECK(stored.relays == state.settings.relays);
    CHECK(Storage::fromJson(Storage::toJson(AppState())).settings.failover);
}

void testServerAddresses() {
    group("адреса серверов: DoH и подстановка в ядро");

    // заглушки фильтра и служебные сети адресом сервера не считаются
    CHECK(net::publicIpv4("8.8.8.8"));
    CHECK(net::publicIpv4("172.32.0.1"));
    CHECK(net::publicIpv4("100.128.0.1"));
    CHECK(!net::publicIpv4("0.0.0.0"));
    CHECK(!net::publicIpv4("127.0.0.1"));
    CHECK(!net::publicIpv4("10.1.2.3"));
    CHECK(!net::publicIpv4("172.16.0.1"));
    CHECK(!net::publicIpv4("192.168.1.1"));
    CHECK(!net::publicIpv4("100.64.0.1"));
    CHECK(!net::publicIpv4("169.254.1.1"));
    CHECK(!net::publicIpv4("198.18.0.1"));
    CHECK(!net::publicIpv4("224.0.0.1"));
    CHECK(!net::publicIpv4("255.255.255.255"));
    CHECK(!net::publicIpv4("1.2.3"));
    CHECK(!net::publicIpv4("1.2.3.256"));
    CHECK(!net::publicIpv4("example.com"));
    CHECK(!net::publicIpv4("2001:4860::8888"));

    // ответ DoH: только записи A, без заглушек и повторов, в порядке ответа
    const std::vector<std::string> doh = net::parseDohJson(
        R"({"Status":0,"Answer":[{"name":"vpn.example.","type":5,"data":"edge.example."},)"
        R"({"name":"edge.example.","type":1,"data":"93.184.216.34"},{"name":"edge.example.","type":1,"data":"127.0.0.1"},)"
        R"({"name":"edge.example.","type":1,"data":"93.184.216.35"},{"name":"edge.example.","type":1,"data":"93.184.216.34"}]})");
    EQ((long long)doh.size(), 2);
    if (doh.size() == 2) {
        EQ(doh[0], "93.184.216.34");
        EQ(doh[1], "93.184.216.35");
    }
    CHECK(net::parseDohJson(R"({"Status":3})").empty());
    CHECK(net::parseDohJson("<html>blocked</html>").empty());
    CHECK(net::parseDohJson(R"({"Answer":[{"type":1,"data":5}]})").empty());

    const std::map<std::string, std::vector<std::string>> addresses = {
        { "vpn.example.com", { "93.184.216.34", "93.184.216.35" } },
        { "cdn.example.com", { "104.16.1.1" } },
    };

    // имя сервера для поиска адреса: из выхода sing-box и из выхода Xray
    EQ(serveraddr::hostOf(LinkParser::toProxy("trojan://pw@VPN.Example.com:443?sni=vpn.example.com")), "vpn.example.com");
    EQ(serveraddr::hostOf(LinkParser::toProxy(
           "vless://id@vpn.example.com:443?type=tcp&security=reality&pbk=KEY&sni=www.microsoft.com")), "vpn.example.com");
    EQ(serveraddr::hostOf(LinkParser::toProxy("trojan://pw@93.184.216.34:443?sni=vpn.example.com")), "");

    // TCP через Xray сохраняет имя: sing-box получает оба адреса.
    Proxy reality = LinkParser::toProxy(
        "vless://id@VPN.example.com:443?type=tcp&security=reality&flow=xtls-rprx-vision&pbk=KEY&sni=www.microsoft.com");
    CHECK(!XrayConfig::pinAddress(reality.xray, addresses));
    EQ(text::lower(s(reality.xray["settings"]["vnext"][0]["address"])), "vpn.example.com");
    EQ(s(reality.xray["streamSettings"]["realitySettings"]["serverName"]), "www.microsoft.com");

    // XHTTP через TLS без явных имён: SNI и Host берут прежний домен, иначе Xray подставил бы IP
    Proxy xhttp = LinkParser::toProxy("vless://id@cdn.example.com:443?type=xhttp&security=tls&path=%2Fx");
    xhttp.xray["streamSettings"]["tlsSettings"].erase("serverName");
    xhttp.xray["streamSettings"]["xhttpSettings"].erase("host");
    CHECK(XrayConfig::pinAddress(xhttp.xray, addresses));
    EQ(s(xhttp.xray["settings"]["vnext"][0]["address"]), "104.16.1.1");
    EQ(s(xhttp.xray["streamSettings"]["tlsSettings"]["serverName"]), "cdn.example.com");
    EQ(s(xhttp.xray["streamSettings"]["xhttpSettings"]["host"]), "cdn.example.com");

    // XHTTP с загрузкой отдельным соединением на имя сервера (self-steal): его DNS
    // провайдера тоже не отдаёт, адрес подставляем и туда; отпечаток — как у основного
    const std::string splitExtra = text::urlEncode(
        R"({"downloadSettings":{"address":"CDN.example.com","port":443,"network":"xhttp","security":"reality",)"
        R"("realitySettings":{"serverName":"cdn.example.com","fingerprint":"edge","password":"KEY"},)"
        R"("xhttpSettings":{"path":"/dl","host":"cdn.example.com"}}})");
    Proxy split = LinkParser::toProxy("vless://id@vpn.example.com:443?type=xhttp&security=reality&pbk=KEY&sni=cdn.example.com"
                                      "&host=cdn.example.com&mode=packet-up&extra=" + splitExtra);
    const std::vector<std::string> splitNames = serveraddr::namesOf(split);
    EQ((long long)splitNames.size(), 2);
    if (splitNames.size() == 2) EQ(splitNames[1], "cdn.example.com");
    EQ(XrayConfig::downloadAddress(split.xray), "CDN.example.com");
    const Json& splitDownload = split.xray["streamSettings"]["xhttpSettings"]["extra"]["downloadSettings"];
    EQ(s(splitDownload["realitySettings"]["fingerprint"]), "chrome");
    CHECK(XrayConfig::pinAddress(split.xray, addresses));
    EQ(s(split.xray["settings"]["vnext"][0]["address"]), "vpn.example.com");
    EQ(s(splitDownload["address"]), "104.16.1.1");
    EQ(s(splitDownload["realitySettings"]["serverName"]), "cdn.example.com");
    EQ(s(splitDownload["xhttpSettings"]["host"]), "cdn.example.com");
    // у сервера без загрузки отдельным соединением имя одно
    EQ((long long)serveraddr::namesOf(LinkParser::toProxy("trojan://pw@vpn.example.com:443")).size(), 1);

    // XHTTP без явного Host использует заданный SNI.
    Proxy ambiguous = LinkParser::toProxy("vless://id@cdn.example.com:443?type=xhttp&security=tls&sni=front.example&path=%2Fx");
    ambiguous.xray["streamSettings"]["xhttpSettings"].erase("host");
    CHECK(XrayConfig::pinAddress(ambiguous.xray, addresses));
    EQ(s(ambiguous.xray["settings"]["vnext"][0]["address"]), "104.16.1.1");
    const auto& stream = ambiguous.xray["streamSettings"];
    EQ(s(stream["xhttpSettings"]["host"]), s(stream["tlsSettings"]["serverName"]));

    Proxy http3 = LinkParser::toProxy("vless://id@vpn.example.com:443?type=xhttp&security=tls&alpn=h3");
    CHECK(XrayConfig::pinAddress(http3.xray, addresses));
    EQ(s(http3.xray["settings"]["vnext"][0]["address"]), "93.184.216.34");

    // mKCP остаётся на одном IP: доступность UDP так не проверяется.
    Proxy trojanX = LinkParser::toProxy("trojan://pw@vpn.example.com:9000?type=kcp&seed=x");
    CHECK(XrayConfig::pinAddress(trojanX.xray, addresses));
    EQ(s(trojanX.xray["settings"]["servers"][0]["address"]), "93.184.216.34");
    EQ(s(trojanX.xray["streamSettings"]["tlsSettings"]["serverName"]), "vpn.example.com");
    Proxy unknown = LinkParser::toProxy("vless://id@other.example:443?type=tcp&security=reality&pbk=KEY&sni=a.example");
    CHECK(!XrayConfig::pinAddress(unknown.xray, addresses));
    EQ(s(unknown.xray["settings"]["vnext"][0]["address"]), "other.example");

    // sing-box: свой hosts-сервер с адресами и domain_resolver у выхода с этим именем
    SingBoxConfig::Ports pinned;
    pinned.serverAddresses = addresses;
    const Json sb = Json::parse(SingBoxConfig::build(LinkParser::toProxy("trojan://pw@vpn.example.com:443"), Routing(),
                                                     Settings(), pinned));
    EQ(s(sb["outbounds"][0]["server"]), "vpn.example.com");
    EQ(s(sb["outbounds"][0]["domain_resolver"]), "dns-servers");
    bool hosts = false;
    for (const Json& server : sb["dns"]["servers"]) {
        if (server.value("tag", "") != "dns-servers") continue;
        hosts = s(server["type"]) == "hosts" && server["predefined"]["vpn.example.com"].size() == 2 &&
                server["predefined"].find("cdn.example.com") == server["predefined"].end();
    }
    CHECK(hosts);
    // сервер по IP и пустой список конфиг не меняют
    const Json byIp = Json::parse(SingBoxConfig::build(LinkParser::toProxy("trojan://pw@93.184.216.34:443"), Routing(),
                                                       Settings(), pinned));
    CHECK(byIp["outbounds"][0].find("domain_resolver") == byIp["outbounds"][0].end());
    for (const Json& server : byIp["dns"]["servers"]) CHECK(server.value("tag", "") != "dns-servers");
    const Json plain = Json::parse(SingBoxConfig::build(LinkParser::toProxy("trojan://pw@vpn.example.com:443"), Routing(), Settings()));
    CHECK(plain["outbounds"][0].find("domain_resolver") == plain["outbounds"][0].end());
}

void testGroove() {
    group("Vinyl Groove");
    using namespace groove;

    Session client(Role::Client), server(Role::Server);
    CHECK(!server.begin() && !client.ping(0));
    CHECK(client.receive({Kind::Ping, 4}).event == Event::Unexpected);
    const auto hello = client.begin();
    CHECK(hello && !client.begin());
    if (!hello) return;
    const auto ack = server.receive(*hello);
    CHECK(ack.event == Event::Ready && ack.reply && server.ready());
    if (!ack.reply) return;
    CHECK(client.receive(*ack.reply).event == Event::Ready && client.ready());
    CHECK(server.receive(*hello).event == Event::Unexpected);

    constexpr uint64_t token = 0x0123456789abcdefull;
    const auto ping = client.ping(token);
    CHECK(ping && !client.ping(0));
    if (!ping) return;
    const auto pong = server.receive(*ping);
    CHECK(pong.event == Event::Reply && pong.reply);
    if (!pong.reply) return;
    CHECK(client.receive({Kind::Pong, token + 1}).event == Event::Unexpected);
    CHECK(client.receive(*pong.reply).event == Event::Pong);
    CHECK(client.receive(*pong.reply).event == Event::Unexpected);
    CHECK(client.ping(0).has_value());

    const auto wire = encode(*ping);
    CHECK(wire && wire->size == kMaxFrameSize);
    if (!wire) return;
    CHECK(wire->bytes[kHeaderSize] == 0x01 && wire->bytes[kMaxFrameSize - 1] == 0xef);
    Frame decoded{Kind::Hello};
    size_t count = 1;
    for (size_t i = 0; i < wire->size; ++i) {
        CHECK(decode(wire->view().first(i), decoded, count) == Decode::Incomplete);
        CHECK(count == 0 && decoded.kind == Kind::Hello);
    }
    std::vector<uint8_t> joined(wire->view().begin(), wire->view().end());
    joined.insert(joined.end(), wire->view().begin(), wire->view().end());
    CHECK(decode(joined, decoded, count) == Decode::Ready && count == wire->size && decoded == *ping);
    auto invalid = *wire;
    invalid.bytes[4] = 2;
    CHECK(decode(invalid.view(), decoded, count) == Decode::UnsupportedVersion && count == 0);
    invalid = *wire;
    invalid.bytes[6] = 1;
    CHECK(decode(invalid.view(), decoded, count) == Decode::Invalid);
    invalid = *wire;
    invalid.bytes[8] = 1;
    CHECK(decode(invalid.view(), decoded, count) == Decode::Invalid);
    invalid = *wire;
    invalid.bytes[5] = 99;
    CHECK(decode(invalid.view(), decoded, count) == Decode::Invalid);
    CHECK(!encode({Kind::Hello, 1}));
}

} // namespace

int main() {
    testGroove();
    testFeatures();
    testCustomDns();
    testInterfaceAndGuardConfig();
    testText();
    testProxyUri();
    testFlags();
    testLinkParser();
    testXray();
    testServerAddresses();
    testFailover();
    testYamiko();
    testProvider();
    testRoutingProfiles();
    testSubscription();
    testConfig();
    testStorage();
    testThemes();
    testFormat();
    testSites();
    testDeepLinks();
    testQr();
    testReport();
    testOpenableLinks();
    testServerSort();
    testWhoami();
    testUpdate();
    testTextInput();
    testPace();
    testDiagnostics();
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
