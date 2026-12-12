#include "core/XrayConfig.h"

#include "core/Errors.h"
#include "core/Text.h"

namespace XrayConfig {
namespace {

// Выход Xray, через который он сам ходит в сеть: socks-вход sing-box.
const char* kEgressOut = "egress";
const char* kRelayOut = "egress-relay";

// Маски Xray 26.10.21 (infra/conf/transport_finalmask.go). Маски новых версий не
// выбрасываем молча: без них сервер не ответит, и человек долго гадал бы, в чём дело.
const char* const kUdpMasks[] = {
    "filter", "header-custom", "mkcp-legacy", "noise", "realm", "salamander", "sudoku", "udphop", "xdns", "xicmp",
};
const char* const kTcpMasks[] = { "filter", "header-custom", "fragment", "sudoku", "xmc" };

template <size_t N>
bool listed(const char* const (&list)[N], const std::string& value) {
    for (const char* item : list) {
        if (value == item) return true;
    }
    return false;
}

std::string networkOf(const Params& p) {
    return text::lower(p.qOr({ "type", "net" }, "tcp"));
}

bool isXhttp(const std::string& network) { return network == "xhttp" || network == "splithttp"; }
bool isKcp(const std::string& network) { return network == "kcp" || network == "mkcp"; }

std::string str(const Json& node, const char* key) {
    if (!node.is_object()) return std::string();
    auto it = node.find(key);
    return it != node.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::vector<std::string> commaList(const std::string& value) {
    std::vector<std::string> out;
    for (const std::string& part : text::split(value, ',')) {
        std::string item = text::trim(part);
        if (!item.empty()) out.push_back(item);
    }
    return out;
}

std::string fixPath(const std::string& path) {
    std::string p = text::trim(path);
    if (p.empty()) return "/";
    return p[0] == '/' ? p : "/" + p;
}

bool knownFingerprint(const std::string& fp) {
    static const char* const list[] = {
        "chrome", "firefox", "edge", "safari", "360", "qq", "ios", "android", "random", "randomized"
    };
    for (const char* item : list) {
        if (fp == item) return true;
    }
    return false;
}

// Частный адрес, как его понимает Xray: к нему VLESS и Trojan без TLS ходить можно.
// Сомнительное считаем частным — тогда решает сам Xray, а сервер, который он не
// примет, Vinyl уберёт из запуска и не уронит остальные.
bool privateHost(const std::string& rawHost) {
    std::string host = text::lower(rawHost);
    if (!host.empty() && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
    if (!host.empty() && host.back() == '.') host.pop_back();
    if (host.find(':') != std::string::npos) {
        return host == "::1" || host == "::" || text::startsWith(host, "fc") || text::startsWith(host, "fd") ||
               text::startsWith(host, "fe8") || text::startsWith(host, "fe9") || text::startsWith(host, "fea") ||
               text::startsWith(host, "feb");
    }
    if (text::isIp(host)) {
        const std::vector<std::string> parts = text::split(host, '.');
        if (parts.size() != 4) return true;
        const int a = text::toInt(parts[0], -1);
        const int b = text::toInt(parts[1], -1);
        return a == 0 || a == 10 || a == 127 || a >= 224 || (a == 100 && b >= 64 && b <= 127) || (a == 169 && b == 254) ||
               (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) || (a == 198 && (b == 18 || b == 19));
    }
    for (const char* zone : { "localhost", "local", "lan", "internal", "home.arpa", "localdomain" }) {
        const std::string suffix = std::string(".") + zone;
        if (host == zone || (host.size() > suffix.size() && host.compare(host.size() - suffix.size(), suffix.size(), suffix) == 0)) {
            return true;
        }
    }
    return false;
}

// Сервер REALITY на Xray 26.9.8+ пускает только рукопожатие с гибридным ключом
// X25519MLKEM768, а из отпечатков Xray он есть у chrome, firefox и safari. С ios, edge,
// 360, qq и random новый сервер отдаёт настоящий сертификат сайта-маски, android не
// умеет TLS 1.3 вовсе. Старым серверам годится любой из трёх, поэтому остальные —
// на chrome: проверено на Xray 26.3.27 и 26.10.21 с обеих сторон.
std::string realityFingerprint(const std::string& fp) {
    if (fp == "chrome" || fp == "firefox" || fp == "safari") return fp;
    return "chrome";
}

Json mask(const std::string& type) {
    Json out = Json::object();
    out["type"] = type;
    return out;
}

// В Xray 26.10 весь старый mKCP — одна маска mkcp-legacy: пустой header — шифрование
// пакетов (value — пароль, без него простая XOR-обфускация), иначе подделка заголовка
// из header (для dns value — домен).
Json legacyMask(const std::string& header, const std::string& value) {
    Json out = mask("mkcp-legacy");
    out["settings"] = Json::object();
    if (!header.empty()) out["settings"]["header"] = header;
    if (!value.empty()) out["settings"]["value"] = value;
    return out;
}

// Подделка под чужой протокол. wechat-video — имя из старых ссылок, в Xray это wechat.
Json headerMask(const std::string& header, const std::string& domain) {
    const std::string name = header == "wechat-video" ? "wechat" : header;
    if (name == "dns") return legacyMask("dns", domain);
    if (name == "dtls" || name == "srtp" || name == "utp" || name == "wechat" || name == "wireguard") {
        return legacyMask(name, "");
    }
    throw NotSupportedError("Маскировка mKCP " + header + " не поддерживается");
}

// Панели под Xray 26.3–26.9 отдают маски mKCP по отдельности: mkcp-original,
// mkcp-aes128gcm, header-dns и прочие header-*. Xray 26.10 их не знает — переводим в
// mkcp-legacy с тем же смыслом. Пусто — маска не из этого набора.
Json toLegacy(const std::string& type, const Json& settings) {
    if (type == "mkcp-original") return legacyMask("", "");
    if (type == "mkcp-aes128gcm") return legacyMask("", str(settings, "password"));
    if (type == "header-dns") return legacyMask("dns", str(settings, "domain"));
    for (const char* name : { "dtls", "srtp", "utp", "wechat", "wireguard" }) {
        if (type == std::string("header-") + name) return legacyMask(name, "");
    }
    return Json();
}

// Маскировка из параметра fm: готовый блок finalmask из конфига сервера.
Json finalmask(const std::string& raw) {
    const Json in = Json::parse(raw, nullptr, false);
    if (in.is_discarded() || !in.is_object()) throw NotSupportedError("Не разобрать маскировку из параметра fm");
    Json out = Json::object();
    for (const char* layer : { "tcp", "udp" }) {
        auto it = in.find(layer);
        if (it == in.end() || it->is_null()) continue;
        if (!it->is_array()) throw NotSupportedError("Не разобрать маскировку из параметра fm");
        const bool udp = std::string(layer) == "udp";
        Json masks = Json::array();
        for (const Json& item : *it) {
            const std::string type = str(item, "type");
            if (udp) {
                auto settings = item.find("settings");
                Json legacy = toLegacy(type, settings == item.end() ? Json::object() : *settings);
                if (!legacy.is_null()) {
                    masks.push_back(legacy);
                    continue;
                }
            }
            if (udp ? !listed(kUdpMasks, type) : !listed(kTcpMasks, type)) {
                throw NotSupportedError(type.empty() ? std::string("Не разобрать маскировку из параметра fm")
                                                     : "Маскировке " + type + " нужна версия Xray новее встроенной");
            }
            masks.push_back(item);
        }
        if (!masks.empty()) out[layer] = masks;
    }
    auto quic = in.find("quicParams");
    if (quic != in.end() && quic->is_object()) out["quicParams"] = *quic;
    return out;
}

// Старые параметры mKCP: seed и headerType. Первая маска — внутренний слой: сначала
// пакет шифруется, поверх приклеивается поддельный заголовок, как в mKCP до finalmask.
Json legacyKcpMask(const Params& p) {
    Json udp = Json::array();
    // seed — пароль шифрования пакетов; без него простая обфускация, как в старом mKCP
    udp.push_back(legacyMask("", p.q("seed")));
    const std::string header = text::lower(p.q("headerType"));
    if (!header.empty() && header != "none") udp.push_back(headerMask(header, p.q("host")));
    Json out = Json::object();
    out["udp"] = udp;
    return out;
}

// Xray переименовал эти ключи XHTTP, а прежних имён встроенный 26.10.21 не знает и молча
// пропускает: номер сессии ушёл бы в путь, и сервер не узнал бы клиента. Панели под
// старый Xray ещё отдают прежние имена — переводим их в новые.
void renameSessionKeys(Json& settings) {
    const std::pair<const char*, const char*> renamed[] = {
        { "sessionPlacement", "sessionIDPlacement" }, { "sessionKey", "sessionIDKey" },
    };
    for (const auto& [before, now] : renamed) {
        auto it = settings.find(before);
        if (it == settings.end()) continue;
        if (settings.find(now) == settings.end()) settings[now] = *it;
        settings.erase(before);
    }
}

Json xhttp(const Params& p) {
    Json out = Json::object();
    out["path"] = fixPath(p.q("path"));
    const std::string host = p.q("host");
    if (!host.empty()) out["host"] = host;
    const std::string mode = text::lower(p.q("mode"));
    if (mode == "auto" || mode == "packet-up" || mode == "stream-up" || mode == "stream-one") out["mode"] = mode;

    const std::string raw = p.q("extra");
    if (!raw.empty()) {
        Json extra = Json::parse(raw, nullptr, false);
        if (extra.is_discarded() || !extra.is_object()) {
            throw NotSupportedError("Не разобрать настройки XHTTP из параметра extra");
        }
        renameSessionKeys(extra);
        auto download = extra.find("downloadSettings");
        if (download != extra.end() && download->is_object()) {
            auto settings = download->find("xhttpSettings");
            if (settings != download->end() && settings->is_object()) renameSessionKeys(*settings);
            // у загрузки свой REALITY, и отпечаток ей нужен тот же, что основному соединению
            auto reality = download->find("realitySettings");
            if (str(*download, "security") == "reality" && reality != download->end() && reality->is_object()) {
                (*reality)["fingerprint"] = realityFingerprint(text::lower(str(*reality, "fingerprint")));
            }
        }
        out["extra"] = extra;
    }
    return out;
}

Json kcp(const Params& p) {
    Json out = Json::object();
    const int mtu = text::toInt(p.q("mtu"), 0);
    if (mtu >= 576 && mtu <= 1460) out["mtu"] = mtu;
    const int tti = text::toInt(p.q("tti"), 0);
    if (tti >= 10 && tti <= 5000) out["tti"] = tti;
    return out;
}

// маскировка tcp под http: заголовок запроса лежит глубоко, rawSettings.header.request
Json rawHttp(const Params& p) {
    Json request = Json::object();
    std::vector<std::string> paths = commaList(p.q("path"));
    for (std::string& path : paths) path = fixPath(path);
    if (!paths.empty()) request["path"] = paths;
    std::vector<std::string> hosts = commaList(p.q("host"));
    if (!hosts.empty()) request["headers"]["Host"] = hosts;
    Json header = Json::object();
    header["type"] = "http";
    header["request"] = request;
    Json out = Json::object();
    out["header"] = header;
    return out;
}

// Мультиплексирование из параметра mux: много потоков в одном соединении с сервером.
// Провайдеры включают его вместе с маскировкой под долгую сессию (XMC). Берём только
// известные Xray ключи; выключенное или кривое — как будто параметра нет.
Json mux(const std::string& raw) {
    if (raw.empty()) return Json();
    const Json in = Json::parse(raw, nullptr, false);
    if (!in.is_object()) return Json();
    auto enabled = in.find("enabled");
    if (enabled == in.end() || !enabled->is_boolean() || !enabled->get<bool>()) return Json();
    Json out = Json::object();
    out["enabled"] = true;
    for (const char* key : { "concurrency", "xudpConcurrency" }) {
        auto it = in.find(key);
        if (it != in.end() && it->is_number_integer()) out[key] = it->get<long long>();
    }
    const std::string udp443 = text::lower(str(in, "xudpProxyUDP443"));
    if (udp443 == "reject" || udp443 == "allow" || udp443 == "skip") out["xudpProxyUDP443"] = udp443;
    return out;
}

// Выход Xray сам себе выбирает путь наружу только через нас.
void detour(Json& stream, const char* tag) {
    stream["sockopt"]["dialerProxy"] = tag;
    // У XHTTP загрузка может идти отдельным соединением на другой адрес; ему тот же путь.
    auto xh = stream.find("xhttpSettings");
    if (xh == stream.end() || !xh->is_object()) return;
    auto extra = xh->find("extra");
    if (extra == xh->end() || !extra->is_object()) return;
    auto download = extra->find("downloadSettings");
    if (download == extra->end() || !download->is_object()) return;
    (*download)["sockopt"]["dialerProxy"] = tag;
}

} // namespace

bool needed(const Params& p) {
    const std::string network = networkOf(p);
    if (isXhttp(network) || isKcp(network)) return true;
    // REALITY — только через Xray. С 8 сентября 2026 (Xray-core 26.9.8, новая библиотека
    // reality) сервер молча отвергает ClientHello без гибридного ключа X25519MLKEM768 и
    // отдаёт сайт-маскировку, а sing-box любой версии вырезает этот ключ из рукопожатия
    // REALITY. Снаружи это выглядело как «серверы падают, а в других клиентах работают»:
    // reality verification failed на каждом обновлённом сервере (SagerNet/sing-box#4520).
    if (text::lower(p.q("security")) == "reality") return true;
    const std::string raw = p.q("fm");
    if (raw.empty()) return false;
    // Фрагментация tcp — забота только клиента, сервер о ней не знает. Остальные маски
    // сервер ждёт, и без Xray соединение не сложится.
    const Json fm = Json::parse(raw, nullptr, false);
    auto tcp = fm.is_object() ? fm.find("tcp") : fm.end();
    if (!fm.is_object() || tcp == fm.end() || !tcp->is_array()) return false;
    for (const Json& item : *tcp) {
        if (str(item, "type") != "fragment") return true;
    }
    return false;
}

bool vlessEncrypted(const Params& p) {
    const std::string encryption = text::lower(p.q("encryption"));
    return !encryption.empty() && encryption != "none";
}

std::string transportLabel(const Params& p) {
    const std::string network = networkOf(p);
    if (isXhttp(network)) return "XHTTP";
    if (isKcp(network)) return "mKCP";
    if (network == "ws" || network == "websocket") return "WS";
    if (network == "grpc" || network == "gun") return "gRPC";
    if (network == "httpupgrade") return "HTTPUpgrade";
    // обычный VLESS по TCP с REALITY: в списке так и подписываем
    if (text::lower(p.q("security")) == "reality") return "REALITY";
    // маскировка под игровой трафик Minecraft: резервный транспорт, его ищут по имени
    const Json fm = Json::parse(p.q("fm"), nullptr, false);
    auto tcp = fm.is_object() ? fm.find("tcp") : fm.end();
    if (fm.is_object() && tcp != fm.end() && tcp->is_array()) {
        for (const Json& item : *tcp) {
            if (str(item, "type") == "xmc") return "XMC";
        }
    }
    return "RAW";
}

Json outbound(const std::string& protocol, const Json& settings, const Params& p, const std::string& host) {
    const std::string network = networkOf(p);
    Json stream = Json::object();
    if (isXhttp(network)) {
        stream["network"] = "xhttp";
        stream["xhttpSettings"] = xhttp(p);
    } else if (isKcp(network)) {
        stream["network"] = "kcp";
        Json settingsKcp = kcp(p);
        if (!settingsKcp.empty()) stream["kcpSettings"] = settingsKcp;
    } else if (network == "tcp" || network == "raw" || network == "none") {
        stream["network"] = "raw";
        if (text::lower(p.q("headerType")) == "http") stream["rawSettings"] = rawHttp(p);
    } else if (network == "ws" || network == "websocket") {
        stream["network"] = "ws";
        Json ws = Json::object();
        ws["path"] = fixPath(p.q("path"));
        const std::string wsHost = p.q("host");
        if (!wsHost.empty()) ws["host"] = wsHost;
        stream["wsSettings"] = ws;
    } else if (network == "grpc" || network == "gun") {
        stream["network"] = "grpc";
        Json grpc = Json::object();
        grpc["serviceName"] = p.q({ "serviceName", "path" });
        if (text::lower(p.q("mode")) == "multi") grpc["multiMode"] = true;
        stream["grpcSettings"] = grpc;
    } else if (network == "httpupgrade") {
        stream["network"] = "httpupgrade";
        Json upgrade = Json::object();
        upgrade["path"] = fixPath(p.q("path"));
        const std::string upgradeHost = p.q("host");
        if (!upgradeHost.empty()) upgrade["host"] = upgradeHost;
        stream["httpupgradeSettings"] = upgrade;
    } else {
        throw NotSupportedError("Транспорт " + network + " не поддерживается");
    }

    std::string security = text::lower(p.q("security"));
    if (security == "xtls") security = "tls";
    if (security.empty() && protocol == "trojan") security = "tls";
    // Xray 26.10 не пускает VLESS и Trojan без TLS к публичному адресу. Такой сервер —
    // сразу серый и с причиной: в общем запуске он уронил бы Xray вместе с остальными.
    const bool exposed = protocol == "trojan" || (protocol == "vless" && !vlessEncrypted(p));
    if (exposed && security != "tls" && security != "reality" && !privateHost(host)) {
        throw NotSupportedError(protocol == "trojan" ? "Trojan без TLS: новый Xray такое запрещает"
                                                     : "VLESS без TLS и шифрования: новый Xray такое запрещает");
    }

    std::string sni = p.q({ "sni", "peer", "serverName" });
    if (sni.empty() && security == "tls") {
        const std::string hostHeader = p.q("host");
        sni = text::trim(text::before(hostHeader, ",", hostHeader));
    }
    if (sni.empty() && !text::isIp(host)) sni = host;

    // По стандарту ссылок отпечаток по умолчанию chrome; fp=none — обычный TLS Go.
    const std::string rawFp = text::lower(p.q({ "fp", "fingerprint" }));
    std::string fp = "chrome";
    if (rawFp == "none") fp.clear();
    else if (knownFingerprint(rawFp)) fp = rawFp;

    if (security == "tls") {
        Json tls = Json::object();
        if (!sni.empty()) tls["serverName"] = sni;
        if (!fp.empty()) tls["fingerprint"] = fp;
        const std::vector<std::string> alpn = commaList(p.q("alpn"));
        if (!alpn.empty()) tls["alpn"] = alpn;
        // allowInsecure Xray больше не принимает; вместо него закрепление сертификата.
        const std::string pinned = p.q({ "pcs", "pinnedPeerCertSha256" });
        if (!pinned.empty()) tls["pinnedPeerCertSha256"] = pinned;
        const std::string verifyName = p.q({ "vcn", "verifyPeerCertByName" });
        if (!verifyName.empty()) tls["verifyPeerCertByName"] = verifyName;
        const std::string ech = p.q({ "ech", "echConfigList" });
        if (!ech.empty()) tls["echConfigList"] = ech;
        stream["security"] = "tls";
        stream["tlsSettings"] = tls;
    } else if (security == "reality") {
        const std::string key = p.q({ "pbk", "publicKey", "password" });
        if (key.empty()) throw LinkError("В Reality-ссылке нет публичного ключа");
        Json reality = Json::object();
        if (!sni.empty()) reality["serverName"] = sni;
        reality["fingerprint"] = realityFingerprint(fp);
        reality["password"] = key;
        const std::string shortId = p.q({ "sid", "shortId" });
        if (!shortId.empty()) reality["shortId"] = shortId;
        const std::string spider = p.q({ "spx", "spiderX" });
        if (!spider.empty()) reality["spiderX"] = spider;
        const std::string mldsa = p.q({ "pqv", "mldsa65Verify" });
        if (!mldsa.empty()) reality["mldsa65Verify"] = mldsa;
        stream["security"] = "reality";
        stream["realitySettings"] = reality;
    }

    // Маскировка. fm из ссылки главнее всего. Без него старые параметры mKCP: если в
    // ссылке есть headerType или seed, сервер из времён до finalmask, а там пакеты
    // всегда шифровались. Голый kcp без них — новый сервер без маскировки вовсе.
    Json masks;
    const std::string fm = p.q("fm");
    if (!fm.empty()) masks = finalmask(fm);
    else if (isKcp(network) && (!p.q("headerType").empty() || !p.q("seed").empty())) masks = legacyKcpMask(p);
    if (masks.is_object() && !masks.empty()) stream["finalmask"] = masks;

    Json out = Json::object();
    out["tag"] = LinkParser::kProxyTag;
    out["protocol"] = protocol;
    out["settings"] = settings;
    out["streamSettings"] = stream;
    const Json muxSettings = mux(p.q("mux"));
    if (!muxSettings.is_null()) out["mux"] = muxSettings;
    return out;
}

namespace {

bool usesTcp(const Json& stream) {
    const std::string network = str(stream, "network");
    if (isXhttp(network)) {
        if (str(stream, "security") != "tls") return true;
        const auto tls = stream.find("tlsSettings");
        if (tls == stream.end() || !tls->is_object()) return true;
        const auto alpn = tls->find("alpn");
        return alpn == tls->end() || !alpn->is_array() || alpn->size() != 1 || (*alpn)[0] != "h3";
    }
    return network.empty() || network == "raw" || network == "tcp" ||
           network == "ws" || network == "httpupgrade" || network == "grpc";
}

bool pinNode(Json& node, Json& stream, const std::map<std::string, std::vector<std::string>>& addresses) {
    const std::string host = str(node, "address");
    if (host.empty() || text::isIp(host)) return false;
    auto found = addresses.find(text::lower(host));
    if (found == addresses.end() || found->second.empty()) return false;
    if (!stream.is_object()) return false;
    // Для TCP список адресов перебирает sing-box на входе xray-egress.
    if (found->second.size() > 1 && usesTcp(stream)) return false;

    const std::string security = str(stream, "security");
    const char* namesKey = security == "reality" ? "realitySettings" : security == "tls" ? "tlsSettings" : nullptr;
    auto names = namesKey ? stream.find(namesKey) : stream.end();
    if (namesKey && names != stream.end() && !names->is_object() && !names->is_null()) return false;
    const std::string sni = namesKey && names != stream.end() ? str(*names, "serverName") : std::string();
    const std::string network = str(stream, "network");
    const bool xhttp = isXhttp(network);
    const char* httpKey = xhttp ? "xhttpSettings" : network == "ws" ? "wsSettings"
                        : network == "httpupgrade" ? "httpupgradeSettings" : network == "grpc" ? "grpcSettings" : nullptr;
    const char* field = network == "grpc" ? "authority" : "host";
    auto transport = httpKey ? stream.find(httpKey) : stream.end();
    if (httpKey && transport != stream.end() && !transport->is_object() && !transport->is_null()) return false;
    const bool needsHost = httpKey && (transport == stream.end() || str(*transport, field).empty());
    if (needsHost && !xhttp && !sni.empty() && text::lower(sni) != text::lower(host)) return false;

    // При пустом Host XHTTP берёт имя из TLS или REALITY, затем из адреса.
    if (namesKey && sni.empty()) stream[namesKey]["serverName"] = host;
    if (needsHost) stream[httpKey][field] = xhttp && !sni.empty() ? sni : host;
    node["address"] = found->second.front();
    return true;
}

// Отдельное соединение для загрузки у XHTTP: свой адрес и свой поток.
Json* downloadOf(Json& outbound) {
    auto stream = outbound.find("streamSettings");
    if (stream == outbound.end() || !stream->is_object()) return nullptr;
    auto xh = stream->find("xhttpSettings");
    if (xh == stream->end() || !xh->is_object()) return nullptr;
    auto extra = xh->find("extra");
    if (extra == xh->end() || !extra->is_object()) return nullptr;
    auto download = extra->find("downloadSettings");
    return download != extra->end() && download->is_object() ? &*download : nullptr;
}

} // namespace

std::string downloadAddress(const Json& outbound) {
    const Json* node = &outbound;
    for (const char* key : { "streamSettings", "xhttpSettings", "extra", "downloadSettings" }) {
        if (!node->is_object()) return std::string();
        auto it = node->find(key);
        if (it == node->end()) return std::string();
        node = &*it;
    }
    return str(*node, "address");
}

bool pinAddress(Json& outbound, const std::map<std::string, std::vector<std::string>>& addresses) {
    bool pinned = false;
    auto settings = outbound.find("settings");
    if (settings != outbound.end() && settings->is_object()) {
        for (const char* list : { "vnext", "servers" }) {
            auto it = settings->find(list);
            if (it == settings->end() || !it->is_array() || it->empty() || !(*it)[0].is_object()) continue;
            auto stream = outbound.find("streamSettings");
            if (stream != outbound.end()) pinned = pinNode((*it)[0], *stream, addresses);
            break;
        }
    }
    // У XHTTP загрузка может идти отдельным соединением на свой адрес — часто на имя
    // самого сервера, которое DNS провайдера тоже не отдаёт.
    if (Json* download = downloadOf(outbound)) pinned = pinNode(*download, *download, addresses) || pinned;
    return pinned;
}

bool Bridge::attach(Proxy& proxy, const std::string& tag, bool throughRelay) {
    if (spare.empty() || proxy.xray.is_null() || (throughRelay && relayEgressPort == 0)) return false;
    Member member;
    member.tag = tag;
    member.throughRelay = throughRelay;
    member.outbound = proxy.xray;
    member.port = spare.front();
    spare.erase(spare.begin());

    Json socks = Json::object();
    socks["type"] = "socks";
    socks["tag"] = tag;
    socks["server"] = "127.0.0.1";
    socks["server_port"] = member.port;
    socks["version"] = "5";
    socks["username"] = user;
    socks["password"] = password;
    proxy.json = socks;
    proxy.isEndpoint = false;
    members.push_back(std::move(member));
    return true;
}

Json egressInbound(const Bridge& bridge, bool throughRelay) {
    Json account = Json::object();
    account["username"] = bridge.user;
    account["password"] = bridge.password;
    Json out = Json::object();
    out["type"] = "socks";
    out["tag"] = throughRelay ? kRelayEgressTag : kEgressTag;
    out["listen"] = "127.0.0.1";
    out["listen_port"] = throughRelay ? bridge.relayEgressPort : bridge.egressPort;
    out["users"] = Json::array({ account });
    return out;
}

Json egressRule() {
    // Сюда приходит только сам Xray, и только к своим серверам: им прямая дорога,
    // ни списки сайтов, ни правила программ их не касаются.
    Json out = Json::object();
    out["inbound"] = Json::array({ kEgressTag });
    out["outbound"] = "direct";
    return out;
}

std::string build(const Bridge& bridge) {
    Json account = Json::object();
    account["user"] = bridge.user;
    account["pass"] = bridge.password;

    Json inbounds = Json::array();
    Json outbounds = Json::array();
    Json rules = Json::array();

    // Первый выход Xray берёт всё, что не попало под правила. Таких соединений быть
    // не должно, и если вдруг будут, пусть никуда не уходят.
    Json block = Json::object();
    block["tag"] = "block";
    block["protocol"] = "blackhole";
    outbounds.push_back(block);

    for (size_t i = 0; i < bridge.members.size(); ++i) {
        const Member& member = bridge.members[i];
        const std::string in = "in-" + std::to_string(i);
        const std::string out = "out-" + std::to_string(i);

        Json settings = Json::object();
        settings["auth"] = "password";
        settings["accounts"] = Json::array({ account });
        settings["udp"] = true;
        settings["ip"] = "127.0.0.1";
        Json inbound = Json::object();
        inbound["tag"] = in;
        inbound["listen"] = "127.0.0.1";
        inbound["port"] = member.port;
        inbound["protocol"] = "socks";
        inbound["settings"] = settings;
        inbounds.push_back(inbound);

        Json outbound = member.outbound;
        outbound["tag"] = out;
        if (!outbound["streamSettings"].is_object()) outbound["streamSettings"] = Json::object();
        detour(outbound["streamSettings"], member.throughRelay ? kRelayOut : kEgressOut);
        outbounds.push_back(outbound);

        Json rule = Json::object();
        rule["type"] = "field";
        rule["inboundTag"] = Json::array({ in });
        rule["outboundTag"] = out;
        rules.push_back(rule);
    }

    Json user = Json::object();
    user["user"] = bridge.user;
    user["pass"] = bridge.password;
    Json server = Json::object();
    server["address"] = "127.0.0.1";
    server["port"] = bridge.egressPort;
    server["users"] = Json::array({ user });
    Json egressSettings = Json::object();
    egressSettings["servers"] = Json::array({ server });
    Json egress = Json::object();
    egress["tag"] = kEgressOut;
    egress["protocol"] = "socks";
    egress["settings"] = egressSettings;
    outbounds.push_back(egress);
    if (bridge.relayEgressPort != 0) {
        egress["tag"] = kRelayOut;
        egress["settings"]["servers"][0]["port"] = bridge.relayEgressPort;
        outbounds.push_back(egress);
    }

    Json log = Json::object();
    log["loglevel"] = "warning";
    log["access"] = "none";

    Json routing = Json::object();
    routing["domainStrategy"] = "AsIs";
    routing["rules"] = rules;

    Json config = Json::object();
    config["log"] = log;
    config["inbounds"] = inbounds;
    config["outbounds"] = outbounds;
    config["routing"] = routing;
    return config.dump(2);
}

} // namespace XrayConfig
