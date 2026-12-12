#include "core/LinkParser.h"

#include <cstring>
#include <set>

#include "core/Errors.h"
#include "core/Flags.h"
#include "core/Provider.h"
#include "core/ProxyUri.h"
#include "core/Text.h"
#include "core/XrayConfig.h"
#include "core/XrayJson.h"

namespace LinkParser {
namespace {

struct Scheme {
    const char* name;
    Protocol protocol;
};

const Scheme kSchemes[] = {
    { "vless",     Protocol::Vless },
    { "vmess",     Protocol::Vmess },
    { "trojan",    Protocol::Trojan },
    { "ss",        Protocol::Shadowsocks },
    { "hysteria2", Protocol::Hysteria2 },
    { "hy2",       Protocol::Hysteria2 },
    { "tuic",      Protocol::Tuic },
    { "wireguard", Protocol::WireGuard },
    { "wg",        Protocol::WireGuard },
    { "anytls",    Protocol::AnyTls },
    { "hysteria",  Protocol::Hysteria },
    { "hy",        Protocol::Hysteria },
};

bool schemeOf(const std::string& link, Protocol& out) {
    std::string scheme = text::lower(text::before(link, "://", ""));
    if (scheme.empty()) return false;
    for (const Scheme& s : kSchemes) {
        if (scheme == s.name) {
            out = s.protocol;
            return true;
        }
    }
    return false;
}

bool knownFingerprint(const std::string& fp) {
    static const char* list[] = {
        "chrome", "firefox", "edge", "safari", "360", "qq", "ios", "android", "random", "randomized"
    };
    for (const char* item : list) {
        if (fp == item) return true;
    }
    return false;
}

void checkAddress(const std::string& host, int port) {
    if (text::trim(host).empty()) throw LinkError("В ссылке не указан адрес сервера");
    if (port < 1 || port > 65535) throw LinkError("В ссылке не указан порт");
}

Json outbound(const char* type, const std::string& host, int port) {
    Json out = Json::object();
    out["type"] = type;
    out["tag"] = kProxyTag;
    out["server"] = host;
    out["server_port"] = port;
    return out;
}

// если внутри кинули "не поддерживается", сервер все равно показываем но серым
template <class Build>
ParsedLink make(Protocol protocol, const std::string& name, const std::string& host, int port,
                bool endpoint, Build build) {
    ParsedLink link;
    link.protocol = protocol;
    link.name = name;
    link.host = host;
    link.port = port;
    link.isEndpoint = endpoint;
    try {
        link.outbound = build();
    } catch (const NotSupportedError& e) {
        link.unsupported = e.what();
    }
    return link;
}

// То же для серверов, которые поднимает Xray: выход кладём в xray, outbound остаётся пустым.
template <class Build>
ParsedLink makeXray(Protocol protocol, const std::string& name, const std::string& host, int port,
                    const Params& p, Build build) {
    ParsedLink link;
    link.protocol = protocol;
    link.name = name;
    link.host = host;
    link.port = port;
    link.transport = XrayConfig::transportLabel(p);
    try {
        link.xray = build();
    } catch (const NotSupportedError& e) {
        link.unsupported = e.what();
    }
    return link;
}

Json xrayServer(const std::string& host, int port, const char* listKey, const Json& entry) {
    Json node = Json::object();
    node["address"] = host;
    node["port"] = port;
    Json settings = Json::object();
    if (std::string(listKey) == "vnext") {
        node["users"] = Json::array({ entry });
    } else {
        for (auto& [key, value] : entry.items()) node[key] = value;
    }
    settings[listKey] = Json::array({ node });
    return settings;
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
    if (!p.empty() && p[0] == '/') return p;
    return "/" + p;
}

Json http(const Params& p) {
    Json t = Json::object();
    t["type"] = "http";
    std::vector<std::string> hosts = commaList(p.q("host"));
    if (!hosts.empty()) t["host"] = hosts;
    std::string path = p.q("path");
    if (!path.empty()) t["path"] = fixPath(path);
    return t;
}

Json ws(const Params& p) {
    // в path бывает ?ed=2048, это early data, в sing-box оно отдельным полем
    std::string fullPath = p.qOr({ "path" }, "/");
    std::string path = fullPath;
    int earlyData = 0;

    size_t question = fullPath.find('?');
    if (question != std::string::npos) {
        std::vector<std::string> rest;
        for (const std::string& param : text::split(fullPath.substr(question + 1), '&')) {
            if (text::startsWith(param, "ed=")) {
                int ed = text::toInt(param.substr(3), -1);
                if (ed >= 0) {
                    earlyData = ed;
                    continue;
                }
            }
            if (!param.empty()) rest.push_back(param);
        }
        path = fullPath.substr(0, question);
        for (size_t i = 0; i < rest.size(); i++) {
            path += (i == 0 ? "?" : "&") + rest[i];
        }
    }

    Json t = Json::object();
    t["type"] = "ws";
    t["path"] = fixPath(path);
    std::string host = p.q("host");
    if (!host.empty()) {
        Json headers = Json::object();
        headers["Host"] = host;
        t["headers"] = headers;
    }
    if (earlyData > 0) {
        t["max_early_data"] = earlyData;
        t["early_data_header_name"] = "Sec-WebSocket-Protocol";
    }
    return t;
}

// null значит транспорта нет, это обычный tcp
Json transport(const Params& p) {
    std::string type = text::lower(p.qOr({ "type", "net" }, "tcp"));

    if (type == "tcp" || type == "raw" || type == "none") {
        if (text::lower(p.q("headerType")) == "http") return http(p);
        return Json();
    }
    if (type == "ws" || type == "websocket") return ws(p);
    if (type == "grpc" || type == "gun") {
        Json t = Json::object();
        t["type"] = "grpc";
        t["service_name"] = p.q({ "serviceName", "path" });
        return t;
    }
    if (type == "httpupgrade") {
        Json t = Json::object();
        t["type"] = "httpupgrade";
        t["path"] = fixPath(p.q("path"));
        std::string host = p.q("host");
        if (!host.empty()) t["host"] = host;
        return t;
    }
    if (type == "http" || type == "h2") return http(p);
    if (type == "quic") {
        Json t = Json::object();
        t["type"] = "quic";
        return t;
    }
    // REALITY, XHTTP и mKCP сюда не доходят: такие ссылки целиком уходят в Xray, см. XrayConfig::needed.
    throw NotSupportedError("Транспорт " + type + " не поддерживается");
}

Json quicTls(const Params& p, const std::string& host, const char* defaultAlpn) {
    Json tls = Json::object();
    tls["enabled"] = true;

    std::string sni = p.q({ "sni", "peer" });
    if (sni.empty() && !text::isIp(host)) sni = host;
    if (!sni.empty()) tls["server_name"] = sni;

    if (p.flag({ "insecure", "allowInsecure", "allow_insecure" })) tls["insecure"] = true;

    std::vector<std::string> alpn = commaList(p.q("alpn"));
    if (alpn.empty() && defaultAlpn != nullptr) alpn.push_back(defaultAlpn);
    if (!alpn.empty()) tls["alpn"] = alpn;
    return tls;
}

// null значит tls не нужен
Json tls(const Params& p, const std::string& host, bool forceTls) {
    std::string security = text::lower(p.q("security"));
    bool enabled = forceTls;
    if (security == "tls" || security == "reality" || security == "xtls") enabled = true;
    else if (security == "none") enabled = false;
    if (!enabled) return Json();

    Json out = Json::object();
    out["enabled"] = true;

    std::string sni = p.q({ "sni", "peer", "serverName" });
    if (sni.empty()) {
        std::string hostHeader = p.q("host");
        sni = text::trim(text::before(hostHeader, ",", hostHeader));
    }
    if (sni.empty() && !text::isIp(host)) sni = host;
    if (!sni.empty()) out["server_name"] = sni;

    if (p.flag({ "allowInsecure", "insecure", "allow_insecure" })) out["insecure"] = true;

    std::vector<std::string> alpn = commaList(p.q("alpn"));
    if (!alpn.empty()) out["alpn"] = alpn;

    // fp=none значит без utls, всякие непонятные значения заменяем на chrome
    std::string rawFp = text::lower(p.q({ "fp", "fingerprint" }));
    std::string fp;
    if (!rawFp.empty() && rawFp != "none") fp = knownFingerprint(rawFp) ? rawFp : "chrome";

    if (security == "reality") {
        std::string pbk = p.q({ "pbk", "publicKey" });
        if (pbk.empty()) throw LinkError("В Reality-ссылке нет публичного ключа");

        // reality без utls ядро не запускает
        Json utls = Json::object();
        utls["enabled"] = true;
        utls["fingerprint"] = fp.empty() ? "chrome" : fp;
        out["utls"] = utls;

        Json reality = Json::object();
        reality["enabled"] = true;
        reality["public_key"] = pbk;
        std::string shortId = p.q({ "sid", "shortId" });
        if (!shortId.empty()) reality["short_id"] = shortId;
        out["reality"] = reality;
    } else if (!fp.empty()) {
        Json utls = Json::object();
        utls["enabled"] = true;
        utls["fingerprint"] = fp;
        out["utls"] = utls;
    }
    return out;
}

ParsedLink vless(const std::string& link) {
    ProxyUri u = ProxyUri::parse(link);
    std::string uuid = text::trim(text::urlDecode(u.userInfo));
    checkAddress(u.host, u.port);
    if (uuid.empty()) throw LinkError("В ссылке нет UUID");

    if (XrayConfig::needed(u) || XrayConfig::vlessEncrypted(u)) {
        return makeXray(Protocol::Vless, u.name, u.host, u.port, u, [&] {
            Json user = Json::object();
            user["id"] = uuid;
            const std::string encryption = u.q("encryption");
            user["encryption"] = encryption.empty() ? "none" : encryption;
            const std::string flow = text::lower(u.q("flow"));
            if (text::startsWith(flow, "xtls-rprx-vision")) user["flow"] = flow;
            return XrayConfig::outbound("vless", xrayServer(u.host, u.port, "vnext", user), u, u.host);
        });
    }

    return make(Protocol::Vless, u.name, u.host, u.port, false, [&] {
        Json out = outbound("vless", u.host, u.port);
        out["uuid"] = uuid;
        if (text::startsWith(u.q("flow"), "xtls-rprx-vision")) out["flow"] = "xtls-rprx-vision";
        out["packet_encoding"] = "xudp";
        Json t = transport(u);
        if (!t.is_null()) out["transport"] = t;
        Json s = tls(u, u.host, false);
        if (!s.is_null()) out["tls"] = s;
        return out;
    });
}

// у vmess все лежит в json и значения бывают то строкой то числом
std::string field(const Json& json, const char* key) {
    auto it = json.find(key);
    if (it == json.end() || it->is_null()) return std::string();
    if (it->is_string()) return it->get<std::string>();
    if (it->is_boolean()) return it->get<bool>() ? "true" : "false";
    if (it->is_number_integer()) return std::to_string(it->get<long long>());
    if (it->is_number()) return std::to_string((long long)it->get<double>());
    return std::string();
}

ParsedLink vmess(const std::string& link) {
    std::string rest = text::after(link, "://", "");
    std::string encoded = text::trim(text::before(rest, "#", rest));

    std::string decoded;
    if (!text::fromBase64(encoded, decoded)) throw LinkError("Некорректная VMess-ссылка");
    Json json;
    try {
        json = Json::parse(decoded);
    } catch (const std::exception&) {
        throw LinkError("Некорректная VMess-ссылка");
    }
    if (!json.is_object()) throw LinkError("Некорректная VMess-ссылка");

    std::string host = text::trim(field(json, "add"));
    int port = text::toInt(field(json, "port"), -1);
    std::string uuid = text::trim(field(json, "id"));
    checkAddress(host, port);
    if (uuid.empty()) throw LinkError("В ссылке нет UUID");

    // перекладываем в такие же параметры как у vless и дальше общий код
    std::string net = text::lower(field(json, "net"));
    if (net.empty()) net = "tcp";

    Params p;
    p.map["security"] = text::lower(field(json, "tls")) == "tls" ? "tls" : "";
    p.map["sni"] = field(json, "sni");
    p.map["alpn"] = field(json, "alpn");
    p.map["fp"] = field(json, "fp");
    p.map["type"] = (net == "h2") ? "http" : net;
    p.map["host"] = field(json, "host");
    p.map["path"] = field(json, "path");
    p.map["servicename"] = field(json, "path");
    p.map["headertype"] = field(json, "type");
    p.map["allowinsecure"] = field(json, "allowInsecure");
    // Для Xray: у mKCP пароль по обычаю v2rayN лежит в path, XHTTP кладёт режим в
    // mode, а сложные блоки (extra, fm) бывают и строкой, и вложенным объектом.
    auto nested = [&json](const char* key) {
        auto it = json.find(key);
        if (it == json.end()) return std::string();
        return it->is_object() ? it->dump() : field(json, key);
    };
    p.map["mode"] = field(json, "mode");
    if (p.map["mode"].empty() && (net == "xhttp" || net == "splithttp")) p.map["mode"] = field(json, "type");
    if (text::lower(field(json, "tls")) == "reality") {
        p.map["security"] = "reality";
        p.map["pbk"] = field(json, "pbk");
        p.map["sid"] = field(json, "sid");
        p.map["spx"] = field(json, "spx");
    }
    p.map["extra"] = nested("extra");
    p.map["fm"] = nested("fm");
    p.map["seed"] = field(json, "seed");
    if (p.map["seed"].empty() && (net == "kcp" || net == "mkcp")) p.map["seed"] = field(json, "path");
    p.map["pcs"] = field(json, "pcs");
    p.map["vcn"] = field(json, "vcn");
    p.map["mtu"] = field(json, "mtu");
    p.map["tti"] = field(json, "tti");

    const std::string name = text::trim(field(json, "ps"));
    if (XrayConfig::needed(p)) {
        return makeXray(Protocol::Vmess, name, host, port, p, [&] {
            Json user = Json::object();
            user["id"] = uuid;
            user["alterId"] = text::toInt(field(json, "aid"), 0);
            const std::string scy = text::trim(field(json, "scy"));
            user["security"] = scy.empty() ? "auto" : scy;
            return XrayConfig::outbound("vmess", xrayServer(host, port, "vnext", user), p, host);
        });
    }

    return make(Protocol::Vmess, name, host, port, false, [&] {
        Json out = outbound("vmess", host, port);
        out["uuid"] = uuid;
        std::string scy = text::trim(field(json, "scy"));
        out["security"] = scy.empty() ? "auto" : scy;
        out["alter_id"] = text::toInt(field(json, "aid"), 0);
        Json t = transport(p);
        if (!t.is_null()) out["transport"] = t;
        Json s = tls(p, host, false);
        if (!s.is_null()) out["tls"] = s;
        return out;
    });
}

ParsedLink trojan(const std::string& link) {
    ProxyUri u = ProxyUri::parse(link);
    std::string password = text::urlDecode(u.userInfo);
    checkAddress(u.host, u.port);
    if (password.empty()) throw LinkError("В ссылке нет пароля");

    if (XrayConfig::needed(u)) {
        return makeXray(Protocol::Trojan, u.name, u.host, u.port, u, [&] {
            Json entry = Json::object();
            entry["password"] = password;
            return XrayConfig::outbound("trojan", xrayServer(u.host, u.port, "servers", entry), u, u.host);
        });
    }

    return make(Protocol::Trojan, u.name, u.host, u.port, false, [&] {
        Json out = outbound("trojan", u.host, u.port);
        out["password"] = password;
        Json t = transport(u);
        if (!t.is_null()) out["transport"] = t;
        Json s = tls(u, u.host, true);
        if (!s.is_null()) out["tls"] = s;
        return out;
    });
}

ParsedLink shadowsocks(const std::string& link) {
    ProxyUri u = ProxyUri::parse(link);
    std::string host = u.host;
    int port = u.port;
    std::string creds;

    if (!u.userInfo.empty()) {
        // ss://method:pass@host:port или ss://base64(method:pass)@host:port
        std::string info = text::urlDecode(u.userInfo);
        if (text::contains(info, ':')) creds = info;
        else if (!text::fromBase64(info, creds)) throw LinkError("Некорректная Shadowsocks-ссылка");
    } else {
        // старый формат, вообще все в base64
        std::string rest = text::after(link, "://", "");
        rest = text::before(rest, "#", rest);
        rest = text::before(rest, "?", rest);
        while (!rest.empty() && rest.back() == '/') rest.pop_back();

        std::string decoded;
        if (!text::fromBase64(rest, decoded)) throw LinkError("Некорректная Shadowsocks-ссылка");
        creds = text::beforeLast(decoded, '@');
        ProxyUri::splitHostPort(text::afterLast(decoded, '@'), host, port);
    }

    std::string method = text::trim(text::before(creds, ":", creds));
    std::string password = text::after(creds, ":", "");
    checkAddress(host, port);
    if (method.empty() || password.empty()) throw LinkError("Некорректная Shadowsocks-ссылка");

    return make(Protocol::Shadowsocks, u.name, host, port, false, [&] {
        Json out = outbound("shadowsocks", host, port);
        out["method"] = method;
        out["password"] = password;

        std::string plugin = u.q("plugin");
        if (!plugin.empty()) {
            std::string name = text::trim(text::before(plugin, ";", plugin));
            if (name == "simple-obfs") name = "obfs-local";
            if (name != "obfs-local" && name != "v2ray-plugin") {
                throw NotSupportedError("Плагин " + name + " не поддерживается");
            }
            out["plugin"] = name;
            out["plugin_opts"] = text::after(plugin, ";", "");
        }
        return out;
    });
}

ParsedLink hysteria2(const std::string& link) {
    ProxyUri u = ProxyUri::parse(link);
    int port = (u.port >= 1 && u.port <= 65535) ? u.port : 443;
    checkAddress(u.host, port);
    std::string password = text::urlDecode(u.userInfo);

    return make(Protocol::Hysteria2, u.name, u.host, port, false, [&] {
        Json out = outbound("hysteria2", u.host, port);
        if (!password.empty()) out["password"] = password;

        // port hopping, mport=20000-30000 надо превратить в "20000:30000"
        std::vector<std::string> ports;
        for (const std::string& item : text::split(u.q("mport"), ',')) {
            std::string range = text::trim(item);
            for (char& c : range) {
                if (c == '-') c = ':';
            }
            if (range.empty()) continue;
            if (!text::contains(range, ':')) range = range + ":" + range;
            ports.push_back(range);
        }
        if (!ports.empty()) {
            out.erase("server_port");
            out["server_ports"] = ports;
        }

        if (text::lower(u.q("obfs")) == "salamander") {
            Json obfs = Json::object();
            obfs["type"] = "salamander";
            obfs["password"] = u.q({ "obfs-password", "obfsPassword" });
            out["obfs"] = obfs;
        }
        out["tls"] = quicTls(u, u.host, nullptr);
        return out;
    });
}

ParsedLink tuic(const std::string& link) {
    ProxyUri u = ProxyUri::parse(link);
    checkAddress(u.host, u.port);
    std::string info = text::urlDecode(u.userInfo);
    std::string uuid = text::trim(text::before(info, ":", info));
    if (uuid.empty()) throw LinkError("В ссылке нет UUID");

    return make(Protocol::Tuic, u.name, u.host, u.port, false, [&] {
        Json out = outbound("tuic", u.host, u.port);
        out["uuid"] = uuid;
        std::string password = text::after(info, ":", "");
        if (!password.empty()) out["password"] = password;
        out["congestion_control"] = text::lower(u.qOr({ "congestion_control", "congestion" }, "bbr"));
        std::string relay = text::lower(u.q("udp_relay_mode"));
        if (relay == "native" || relay == "quic") out["udp_relay_mode"] = relay;
        out["tls"] = quicTls(u, u.host, "h3");
        return out;
    });
}

// anytls://<пароль>@<хост>:<порт>?sni=..&insecure=1
ParsedLink anytls(const std::string& link) {
    ProxyUri u = ProxyUri::parse(link);
    checkAddress(u.host, u.port);
    std::string password = text::urlDecode(u.userInfo);
    if (password.empty()) throw LinkError("В ссылке нет пароля");

    return make(Protocol::AnyTls, u.name, u.host, u.port, false, [&] {
        Json out = outbound("anytls", u.host, u.port);
        out["password"] = password;
        // anytls без tls не бывает, поэтому включаем его всегда
        out["tls"] = tls(u, u.host, true);
        return out;
    });
}

// старая первая hysteria, у нее пароль лежит в auth, а скорость обязательна
ParsedLink hysteria(const std::string& link) {
    ProxyUri u = ProxyUri::parse(link);
    int port = (u.port >= 1 && u.port <= 65535) ? u.port : 443;
    checkAddress(u.host, port);

    return make(Protocol::Hysteria, u.name, u.host, port, false, [&] {
        Json out = outbound("hysteria", u.host, port);
        std::string auth = text::urlDecode(u.q({ "auth", "auth_str", "authStr" }));
        if (auth.empty()) auth = text::urlDecode(u.userInfo);
        if (!auth.empty()) out["auth_str"] = auth;

        // в ссылке скорость в мбитах, иногда с буквами вида "50 mbps"
        int up = text::toInt(u.q({ "upmbps", "up_mbps", "up" }), 0);
        int down = text::toInt(u.q({ "downmbps", "down_mbps", "down" }), 0);
        out["up_mbps"] = up > 0 ? up : 50;
        out["down_mbps"] = down > 0 ? down : 200;

        std::string obfs = u.q("obfs");
        if (!obfs.empty() && text::lower(obfs) != "none") out["obfs"] = obfs;
        out["tls"] = quicTls(u, u.host, nullptr);
        return out;
    });
}

// reserved бывает как "1,2,3" или как base64 из 3 байт
Json reservedOf(const std::string& value) {
    if (value.empty()) return Json();

    std::vector<int> nums;
    for (const std::string& part : text::split(value, ',')) {
        int n = text::toInt(part, -1);
        if (n >= 0) nums.push_back(n);
    }
    if (nums.size() == 3) return Json(nums);

    std::string bytes;
    if (text::fromBase64(text::trim(value), bytes) && bytes.size() == 3) {
        Json out = Json::array();
        for (int i = 0; i < 3; i++) {
            out.push_back((int)(unsigned char)bytes[(size_t)i]);
        }
        return out;
    }
    return Json();
}

// формат wireguard://<приватный ключ>@<хост>:<порт>?publickey=..&address=..&reserved=..
ParsedLink wireguard(const std::string& link) {
    ProxyUri u = ProxyUri::parse(link);
    checkAddress(u.host, u.port);

    std::string privateKey = text::trim(text::urlDecode(u.userInfo));
    if (privateKey.empty()) throw LinkError("В ссылке нет приватного ключа");
    std::string publicKey = u.q({ "publickey", "public_key", "peerpublickey", "pubkey" });
    if (publicKey.empty()) throw LinkError("В ссылке нет публичного ключа пира");
    std::vector<std::string> addresses = commaList(u.q({ "address", "ip", "addresses" }));
    if (addresses.empty()) throw LinkError("В ссылке нет адреса интерфейса");

    return make(Protocol::WireGuard, u.name, u.host, u.port, true, [&] {
        Json allowed = Json::array();
        allowed.push_back("0.0.0.0/0");
        allowed.push_back("::/0");

        Json peer = Json::object();
        peer["address"] = u.host;
        peer["port"] = u.port;
        peer["public_key"] = publicKey;
        peer["allowed_ips"] = allowed;

        std::string psk = u.q({ "presharedkey", "pre_shared_key", "psk" });
        if (!psk.empty()) peer["pre_shared_key"] = psk;
        Json reserved = reservedOf(u.q("reserved"));
        if (!reserved.is_null()) peer["reserved"] = reserved;
        int keepalive = text::toInt(u.q({ "keepalive", "persistent_keepalive" }), 0);
        if (keepalive > 0) peer["persistent_keepalive_interval"] = keepalive;

        Json peers = Json::array();
        peers.push_back(peer);

        Json out = Json::object();
        out["type"] = "wireguard";
        out["tag"] = kProxyTag;
        out["mtu"] = text::toInt(u.q("mtu"), 1408);
        out["address"] = addresses;
        out["private_key"] = privateKey;
        out["peers"] = peers;
        return out;
    });
}

// вытаскиваем ссылки из произвольного текста: конец ищем по пробелу и кавычкам,
// внутри самих ссылок такие символы всегда закодированы процентами
std::vector<std::string> scanLinks(const std::string& body) {
    std::vector<std::string> out;
    for (size_t at = body.find("://"); at != std::string::npos; at = body.find("://", at + 3)) {
        size_t start = at;
        while (start > 0) {
            char c = body[start - 1];
            if (!isalnum((unsigned char)c) && c != '+' && c != '-' && c != '.') break;
            start--;
        }
        size_t end = at + 3;
        while (end < body.size()) {
            unsigned char c = (unsigned char)body[end];
            if (c <= ' ' || c == '"' || c == '\'' || c == '`' || c == '<' || c == '>' || c == '\\') break;
            end++;
        }
        // хвостовые запятые и скобки это уже разметка вокруг ссылки, а не ее часть
        while (end > at && strchr(",;)]}", body[end - 1]) != nullptr) end--;

        std::string item = body.substr(start, end - start);
        if (isProxyLink(item)) out.push_back(item);
    }
    return out;
}

} // namespace

bool isProxyLink(const std::string& s) {
    Protocol protocol;
    return schemeOf(s, protocol);
}

bool fromDeepLink(const std::string& link, std::string& payload) {
    payload.clear();
    std::string s = text::trim(link);
    if (s.size() > 64 * 1024 || !text::isValidUtf8(s)) return false;
    const std::string lower = text::lower(s.substr(0, std::min<size_t>(s.size(), 32)));
    if (!text::startsWith(lower, "vinyl://")) return false;
    s = s.substr(8);
    std::string rest = text::lower(s.substr(0, std::min<size_t>(s.size(), 16)));
    // Профиль маршрутов той же формы, что у Happ: vinyl://routing/add|onadd/<base64>, vinyl://routing/off.
    if (text::startsWith(rest, "routing/")) {
        for (unsigned char c : s) if (c < 0x20 || c == 0x7F) return false;
        payload = "happ://" + s;
        return true;
    }
    if (text::startsWith(rest, "import/")) s = s.substr(7);
    else if (text::startsWith(rest, "add/")) s = s.substr(4);
    else if (text::startsWith(rest, "import?url=")) s = s.substr(11);
    else if (text::startsWith(rest, "import/?url=")) s = s.substr(12);
    else return false;
    // Кнопки панелей кодируют ссылку целиком: https%3A%2F%2F... Раскодированная
    // осталась бы как есть: в ней уже есть "://".
    if (s.find("://") == std::string::npos) s = text::urlDecode(s);
    s = text::trim(s);
    const std::string head = text::lower(s.substr(0, std::min<size_t>(s.size(), 16)));
    if (!text::startsWith(head, "https://") && !text::startsWith(head, "http://") && !isProxyLink(s) &&
        !text::startsWith(head, "happ://routing/")) return false;
    // Управляющие символы в ссылке — признак склейки, а не адреса.
    for (unsigned char c : s) if (c < 0x20 || c == 0x7F) return false;
    payload = s;
    return true;
}

ParsedLink parse(const std::string& link) {
    std::string s = text::trim(link);
    Protocol protocol;
    if (!schemeOf(s, protocol)) throw LinkError("Неизвестный тип ссылки");

    switch (protocol) {
    case Protocol::Vless:       return vless(s);
    case Protocol::Vmess:       return vmess(s);
    case Protocol::Trojan:      return trojan(s);
    case Protocol::Shadowsocks: return shadowsocks(s);
    case Protocol::Hysteria2:   return hysteria2(s);
    case Protocol::Tuic:        return tuic(s);
    case Protocol::WireGuard:   return wireguard(s);
    case Protocol::AnyTls:      return anytls(s);
    case Protocol::Hysteria:    return hysteria(s);
    }
    throw LinkError("Неизвестный тип ссылки");
}

Proxy toProxy(const std::string& link, const std::string& tag) {
    ParsedLink parsed = parse(link);
    if (!parsed.xray.is_null()) {
        Proxy proxy;
        proxy.xray = parsed.xray;
        if (!tag.empty()) proxy.xray["tag"] = tag;
        return proxy;
    }
    if (parsed.outbound.is_null()) {
        throw NotSupportedError(parsed.unsupported.empty() ? "Сервер не поддерживается" : parsed.unsupported);
    }
    Proxy proxy;
    proxy.json = parsed.outbound;
    if (!tag.empty()) proxy.json["tag"] = tag;
    proxy.isEndpoint = parsed.isEndpoint;
    return proxy;
}

bool toServer(const std::string& link, const std::string& subId, Server& out) {
    // Исходную ссылку сохраняем без изменений. Поврежденные байты в ней нельзя
    // молча заменять: это мог бы быть пароль или адрес, а JSON их не сохранит.
    if (!text::isValidUtf8(link)) return false;
    ParsedLink parsed;
    try {
        parsed = parse(link);
    } catch (const std::exception&) {
        return false;
    }
    if (!text::isValidUtf8(parsed.host)) return false;

    std::string name = text::trim(text::sanitizeUtf8(parsed.name));
    if (name.empty()) name = std::string(protocolLabel(parsed.protocol)) + " " + parsed.host;

    std::string flag;
    std::string clean;
    Flags::split(name, flag, clean);

    out.id = text::sha1Short((subId.empty() ? std::string("manual") : subId) + "|" + text::trim(link));
    out.name = clean;
    out.protocol = parsed.protocol;
    out.host = parsed.host;
    out.port = parsed.port;
    out.link = text::trim(link);
    out.flag = flag;
    out.subscriptionId = subId;
    out.unsupported = text::sanitizeUtf8(parsed.unsupported);
    out.xray = parsed.xray.is_null() ? std::string() : parsed.transport;
    // Подпись провайдера под названием: ?serverDescription=..., как у Happ. Бывает и в base64.
    out.description.clear();
    try {
        std::string description = provider::decodeText(ProxyUri::parse(out.link).q("serverDescription"));
        std::erase_if(description, [](char c) { return static_cast<unsigned char>(c) < 0x20; });
        if (description.size() > 60) description = text::sanitizeUtf8(description.substr(0, 60)) + "…";
        out.description = description;
    } catch (const std::exception&) {
        // у ссылки нет привычного вида адреса — значит, и подписи нет
    }
    return true;
}

bool isSubscriptionNotice(const Server& server) {
    // Панель кладёт текст предупреждения в имя ссылки с адресом из TEST-NET.
    return !server.subscriptionId.empty() && server.host == "192.0.2.0";
}

std::vector<Server> parseSubscription(const std::string& body, const std::string& subId, bool* hasNotice) {
    if (hasNotice) *hasNotice = false;
    std::string raw = text::trim(body);
    const std::string bom = "\xEF\xBB\xBF";
    if (text::startsWith(raw, bom)) raw = raw.substr(bom.size());

    bool hasLinks = false;
    for (const std::string& line : text::split(raw, '\n')) {
        if (isProxyLink(text::trim(line))) {
            hasLinks = true;
            break;
        }
    }

    std::string content = raw;
    if (!hasLinks) {
        std::string decoded;
        if (text::fromBase64(raw, decoded)) content = decoded;
    }

    std::vector<Server> servers;
    std::set<std::string> seen;
    auto take = [&](const std::string& item) {
        Server server;
        if (!toServer(item, subId, server)) return;
        if (isSubscriptionNotice(server)) {
            if (hasNotice) *hasNotice = true;
            return;
        }
        if (!seen.insert(server.id).second) return;
        servers.push_back(server);
    };

    for (const std::string& line : text::split(content, '\n')) {
        std::string item = text::trim(line);
        if (isProxyLink(item)) take(item);
    }

    // Панель может отдать не столбик ссылок, а json-конфиги xray, так делает v2rayN.
    if (servers.empty()) {
        for (const std::string& item : XrayJson::toLinks(content)) take(item);
    }
    // Ну или что-то свое, где ссылки просто лежат внутри кавычек. Тогда идем по всему
    // тексту и вынимаем все, что на ссылку похоже.
    if (servers.empty()) {
        for (const std::string& item : scanLinks(content)) take(item);
    }
    return servers;
}

std::shared_ptr<const Proxy> directTransport(const Server& selected, const Server& candidate,
                                             const ServerAddresses& addresses) {
    if (selected.subscriptionId.empty() || selected.subscriptionId != candidate.subscriptionId ||
        selected.protocol != Protocol::Vless || candidate.protocol != Protocol::Vless ||
        candidate.xray != "XHTTP" || !candidate.unsupported.empty()) return {};
    const std::string name = serverBaseName(selected.name);
    if (name.empty() || name != serverBaseName(candidate.name)) return {};

    auto singleAddress = [&](const std::string& host) -> std::string {
        if (text::isIp(host)) return host;
        const auto it = addresses.find(text::lower(host));
        if (it == addresses.end() || it->second.size() != 1 || !text::isIp(it->second.front())) return {};
        return it->second.front();
    };
    try {
        const auto first = ProxyUri::parse(selected.link);
        const auto next = ProxyUri::parse(candidate.link);
        const std::string transport = first.q("type");
        if (first.scheme != "vless" || next.scheme != "vless" || first.userInfo.empty() ||
            first.userInfo != next.userInfo || first.q("security") != "reality" || next.q("security") != "reality" ||
            (!transport.empty() && transport != "tcp" && transport != "raw") || next.q("type") != "xhttp") return {};
        const auto ip = singleAddress(first.host);
        if (ip.empty() || singleAddress(next.host) != ip) return {};

        Proxy proxy = toProxy(candidate.link);
        const auto download = XrayConfig::downloadAddress(proxy.xray);
        if (!download.empty() && singleAddress(download) != ip) return {};
        XrayConfig::pinAddress(proxy.xray, addresses);
        if (proxy.xray.at("settings").at("vnext").at(0).at("address") != ip ||
            (!download.empty() && XrayConfig::downloadAddress(proxy.xray) != ip)) return {};
        return std::make_shared<Proxy>(std::move(proxy));
    } catch (const std::exception&) {
        return {};
    }
}

} // namespace LinkParser
