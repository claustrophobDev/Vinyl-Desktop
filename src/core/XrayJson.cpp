#include "core/XrayJson.h"

#include "core/Json.h"
#include "core/Text.h"

namespace XrayJson {
namespace {

std::string str(const Json& node, const char* key) {
    if (!node.is_object()) return std::string();
    auto it = node.find(key);
    if (it == node.end()) return std::string();
    if (it->is_string()) return it->get<std::string>();
    if (it->is_number_integer()) return std::to_string(it->get<long long>());
    if (it->is_boolean()) return it->get<bool>() ? "1" : "0";
    return std::string();
}

int num(const Json& node, const char* key) {
    if (!node.is_object()) return 0;
    auto it = node.find(key);
    if (it == node.end()) return 0;
    if (it->is_number()) return (int)it->get<long long>();
    if (it->is_string()) return text::toInt(it->get<std::string>(), 0);
    return 0;
}

const Json& at(const Json& node, const char* key) {
    static const Json empty;
    if (!node.is_object()) return empty;
    auto it = node.find(key);
    return it == node.end() ? empty : *it;
}

// первый элемент массива, если это массив и он не пустой
const Json& first(const Json& node) {
    static const Json empty;
    if (!node.is_array() || node.empty()) return empty;
    return node[0];
}

// в xray host и alpn бывают и строкой и списком строк
std::string list(const Json& node) {
    if (node.is_string()) return node.get<std::string>();
    if (!node.is_array()) return std::string();
    std::string out;
    for (const Json& item : node) {
        if (!item.is_string()) continue;
        if (!out.empty()) out += ",";
        out += item.get<std::string>();
    }
    return out;
}

// собираем строку запроса, пустые значения не пишем
struct Query {
    std::string line;
    void add(const char* key, const std::string& value) {
        if (value.empty()) return;
        line += line.empty() ? "?" : "&";
        line += key;
        line += "=";
        line += text::urlEncode(value);
    }
    std::string get(const char* key) const {
        std::string needle = std::string(key) + "=";
        size_t at = line.find(needle);
        if (at == std::string::npos) return std::string();
        if (at > 0 && line[at - 1] != '?' && line[at - 1] != '&') return std::string();
        size_t from = at + needle.size();
        size_t to = line.find('&', from);
        return text::urlDecode(line.substr(from, to == std::string::npos ? to : to - from));
    }
};

// streamSettings у xray и параметры ссылки это одно и то же, только разложено по-другому
void stream(const Json& settings, Query& q) {
    std::string network = text::lower(str(settings, "network"));
    if (network.empty()) network = "tcp";
    if (network == "raw") network = "tcp";
    q.add("type", network);

    std::string security = text::lower(str(settings, "security"));
    if (security.empty()) security = "none";
    q.add("security", security);

    const Json& tls = security == "reality" ? at(settings, "realitySettings") : at(settings, "tlsSettings");
    if (tls.is_object()) {
        q.add("sni", str(tls, "serverName"));
        q.add("fp", str(tls, "fingerprint"));
        q.add("alpn", list(at(tls, "alpn")));
        if (at(tls, "allowInsecure").is_boolean() && at(tls, "allowInsecure").get<bool>()) q.add("allowInsecure", "1");
        // в новых Xray ключ REALITY называется password, publicKey — старое имя
        std::string key = str(tls, "password");
        if (key.empty()) key = str(tls, "publicKey");
        q.add("pbk", key);
        q.add("sid", str(tls, "shortId"));
        q.add("spx", str(tls, "spiderX"));
        q.add("pqv", str(tls, "mldsa65Verify"));
        q.add("pcs", str(tls, "pinnedPeerCertSha256"));
        q.add("vcn", str(tls, "verifyPeerCertByName"));
    }
    // маскировка целиком, как её делятся в ссылках: параметром fm
    const Json& finalmask = at(settings, "finalmask");
    if (finalmask.is_object() && !finalmask.empty()) q.add("fm", finalmask.dump());

    if (network == "ws" || network == "httpupgrade") {
        const Json& ws = at(settings, network == "ws" ? "wsSettings" : "httpupgradeSettings");
        q.add("path", str(ws, "path"));
        std::string host = str(ws, "host");
        if (host.empty()) host = str(at(ws, "headers"), "Host");
        q.add("host", host);
    } else if (network == "grpc") {
        const Json& grpc = at(settings, "grpcSettings");
        q.add("serviceName", str(grpc, "serviceName"));
    } else if (network == "http" || network == "h2") {
        const Json& h2 = at(settings, "httpSettings");
        q.add("path", str(h2, "path"));
        q.add("host", list(at(h2, "host")));
    } else if (network == "xhttp" || network == "splithttp") {
        const Json& xh = at(settings, network == "xhttp" ? "xhttpSettings" : "splithttpSettings");
        q.add("path", str(xh, "path"));
        q.add("host", str(xh, "host"));
        q.add("mode", str(xh, "mode"));
        const Json& extra = at(xh, "extra");
        if (extra.is_object() && !extra.empty()) q.add("extra", extra.dump());
    } else if (network == "kcp" || network == "mkcp") {
        // Старый mKCP: заголовок и seed прямо в kcpSettings. Новый держит их в finalmask, он выше.
        const Json& kcp = at(settings, "kcpSettings");
        const std::string header = str(at(kcp, "header"), "type");
        if (!header.empty()) q.add("headerType", header);
        q.add("seed", str(kcp, "seed"));
        if (num(kcp, "mtu") > 0) q.add("mtu", std::to_string(num(kcp, "mtu")));
        if (num(kcp, "tti") > 0) q.add("tti", std::to_string(num(kcp, "tti")));
    } else if (network == "tcp") {
        // маскировка под http прячется глубоко: tcpSettings.header.request
        const Json& header = at(at(settings, "tcpSettings"), "header");
        if (text::lower(str(header, "type")) == "http") {
            q.add("headerType", "http");
            const Json& request = at(header, "request");
            q.add("path", list(at(request, "path")));
            q.add("host", list(at(at(request, "headers"), "Host")));
        }
    }
}

std::string name(const Json& config, const Json& out) {
    std::string label = str(config, "remarks");
    if (label.empty()) label = str(config, "ps");
    if (label.empty()) label = str(out, "tag");
    return label;
}

std::string link(const Json& config, const Json& out) {
    std::string protocol = text::lower(str(out, "protocol"));
    const Json& settings = at(out, "settings");
    const Json& streamSettings = at(out, "streamSettings");
    std::string tail = "#" + text::urlEncode(name(config, out));

    if (protocol == "vless" || protocol == "vmess") {
        // Старый вид: settings.vnext[0].users[0]. Xray 26 пишет то же плоско, прямо в
        // settings: address, port, id, encryption, flow — так отдают свежие панели.
        const Json& vnext = first(at(settings, "vnext"));
        const Json& node = vnext.is_object() ? vnext : settings;
        const Json& user = vnext.is_object() ? first(at(node, "users")) : settings;
        std::string host = str(node, "address");
        int port = num(node, "port");
        std::string id = str(user, "id");
        if (host.empty() || port <= 0 || id.empty()) return std::string();

        Query q;
        stream(streamSettings, q);
        // Мультиплексирование провайдер включает вместе с маскировкой (XMC): много
        // потоков в одном соединении, чтобы оно жило долго, как игровая сессия.
        const Json& mux = at(out, "mux");
        if (mux.is_object() && at(mux, "enabled").is_boolean() && at(mux, "enabled").get<bool>()) q.add("mux", mux.dump());
        if (protocol == "vless") {
            std::string encryption = str(user, "encryption");
            q.add("encryption", encryption.empty() ? "none" : encryption);
            q.add("flow", str(user, "flow"));
            return "vless://" + id + "@" + host + ":" + std::to_string(port) + q.line + tail;
        }

        // vmess-ссылка это не адрес с параметрами, а base64 от json, так уж повелось
        Json v = Json::object();
        v["v"] = "2";
        v["ps"] = name(config, out);
        v["add"] = host;
        v["port"] = std::to_string(port);
        v["id"] = id;
        v["aid"] = std::to_string(num(user, "alterId"));
        std::string security = str(user, "security");
        v["scy"] = security.empty() ? "auto" : security;
        std::string net = q.get("type");
        v["net"] = net.empty() ? "tcp" : net;
        v["type"] = q.get("headerType");
        v["host"] = q.get("host");
        v["path"] = net == "grpc" ? q.get("serviceName") : q.get("path");
        v["tls"] = q.get("security") == "none" ? "" : q.get("security");
        v["sni"] = q.get("sni");
        v["alpn"] = q.get("alpn");
        v["fp"] = q.get("fp");
        // поля для Xray: XHTTP, mKCP и маскировка; пустые не пишем
        for (const char* key : { "mode", "extra", "fm", "seed", "mtu", "tti", "pcs", "vcn" }) {
            const std::string value = q.get(key);
            if (!value.empty()) v[key] = value;
        }
        return "vmess://" + text::toBase64(v.dump());
    }

    // hysteria у xray лежит боком: адрес в settings, а пароль в настройках транспорта
    if (protocol == "hysteria" || protocol == "hysteria2") {
        const Json& quic = at(streamSettings, "hysteriaSettings");
        std::string host = str(settings, "address");
        int port = num(settings, "port");
        if (host.empty() || port <= 0) return std::string();

        std::string auth = str(quic, "auth");
        if (auth.empty()) auth = str(quic, "auth_str");
        if (auth.empty()) auth = str(settings, "auth");

        int version = num(quic, "version");
        if (version == 0) version = num(settings, "version");

        Query q;
        const Json& tls = at(streamSettings, "tlsSettings");
        q.add("sni", str(tls, "serverName"));
        q.add("alpn", list(at(tls, "alpn")));
        if (at(tls, "allowInsecure").is_boolean() && at(tls, "allowInsecure").get<bool>()) q.add("insecure", "1");
        // обфускация salamander у Xray лежит маской в finalmask.udp, в ссылке это obfs
        const Json& udpMasks = at(at(streamSettings, "finalmask"), "udp");
        if (udpMasks.is_array()) {
            for (const Json& mask : udpMasks) {
                if (text::lower(str(mask, "type")) != "salamander") continue;
                q.add("obfs", "salamander");
                q.add("obfs-password", str(at(mask, "settings"), "password"));
                break;
            }
        }

        std::string scheme = version == 1 ? "hysteria" : "hysteria2";
        return scheme + "://" + text::urlEncode(auth) + "@" + host + ":" + std::to_string(port) + q.line + tail;
    }

    if (protocol == "trojan") {
        const Json& server = first(at(settings, "servers"));
        const Json& node = server.is_object() ? server : settings;
        std::string host = str(node, "address");
        int port = num(node, "port");
        std::string password = str(node, "password");
        if (host.empty() || port <= 0 || password.empty()) return std::string();

        Query q;
        stream(streamSettings, q);
        return "trojan://" + text::urlEncode(password) + "@" + host + ":" + std::to_string(port) + q.line + tail;
    }

    if (protocol == "shadowsocks") {
        const Json& server = first(at(settings, "servers"));
        const Json& node = server.is_object() ? server : settings;
        std::string host = str(node, "address");
        int port = num(node, "port");
        std::string method = str(node, "method");
        std::string password = str(node, "password");
        if (host.empty() || port <= 0 || method.empty()) return std::string();

        // ss-ссылка ждет метод и пароль вместе, наш парсер понимает и такой вид
        return "ss://" + text::urlEncode(method + ":" + password) + "@" + host + ":" + std::to_string(port) + tail;
    }

    return std::string();
}

void collect(const Json& config, std::vector<std::string>& out) {
    if (!config.is_object()) return;
    const Json& outbounds = at(config, "outbounds");
    if (!outbounds.is_array()) return;

    for (const Json& item : outbounds) {
        std::string made = link(config, item);
        if (made.empty()) continue;
        out.push_back(made);
        // в одном конфиге рабочий сервер всегда один, остальное это direct и block
        return;
    }
}

} // namespace

std::vector<std::string> toLinks(const std::string& body) {
    std::vector<std::string> out;
    std::string raw = text::trim(body);
    if (raw.empty() || (raw.front() != '[' && raw.front() != '{')) return out;

    Json root = Json::parse(raw, nullptr, false);
    if (root.is_discarded()) return out;

    if (root.is_array()) {
        for (const Json& item : root) collect(item, out);
    } else {
        collect(root, out);
    }
    return out;
}

} // namespace XrayJson
