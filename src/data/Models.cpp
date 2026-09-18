#include "data/Models.h"

const char* protocolLabel(Protocol p) {
    switch (p) {
    case Protocol::Vless:       return "VLESS";
    case Protocol::Vmess:       return "VMess";
    case Protocol::Trojan:      return "Trojan";
    case Protocol::Shadowsocks: return "Shadowsocks";
    case Protocol::Hysteria2:   return "Hysteria2";
    case Protocol::Tuic:        return "TUIC";
    case Protocol::WireGuard:   return "WireGuard";
    case Protocol::AnyTls:      return "AnyTLS";
    case Protocol::Hysteria:    return "Hysteria";
    }
    return "VLESS";
}

const char* protocolKey(Protocol p) {
    switch (p) {
    case Protocol::Vless:       return "VLESS";
    case Protocol::Vmess:       return "VMESS";
    case Protocol::Trojan:      return "TROJAN";
    case Protocol::Shadowsocks: return "SHADOWSOCKS";
    case Protocol::Hysteria2:   return "HYSTERIA2";
    case Protocol::Tuic:        return "TUIC";
    case Protocol::WireGuard:   return "WIREGUARD";
    case Protocol::AnyTls:      return "ANYTLS";
    case Protocol::Hysteria:    return "HYSTERIA";
    }
    return "VLESS";
}

bool protocolFromKey(const std::string& key, Protocol& out) {
    static const Protocol all[] = {
        Protocol::Vless, Protocol::Vmess, Protocol::Trojan, Protocol::Shadowsocks,
        Protocol::Hysteria2, Protocol::Tuic, Protocol::WireGuard,
        Protocol::AnyTls, Protocol::Hysteria
    };
    for (Protocol p : all) {
        if (key == protocolKey(p)) {
            out = p;
            return true;
        }
    }
    return false;
}

bool protocolIsUdp(Protocol p) {
    return p == Protocol::Hysteria2 || p == Protocol::Tuic || p == Protocol::WireGuard ||
           p == Protocol::Hysteria;
}

const char* appModeKey(AppMode m) {
    switch (m) {
    case AppMode::All:    return "ALL";
    case AppMode::Only:   return "ONLY";
    case AppMode::Except: return "EXCEPT";
    }
    return "ALL";
}

bool appModeFromKey(const std::string& key, AppMode& out) {
    if (key == "ALL")    { out = AppMode::All;    return true; }
    if (key == "ONLY")   { out = AppMode::Only;   return true; }
    if (key == "EXCEPT") { out = AppMode::Except; return true; }
    return false;
}

const char* dnsTitle(RemoteDns d) {
    switch (d) {
    case RemoteDns::Cloudflare: return "Cloudflare";
    case RemoteDns::Google:     return "Google";
    case RemoteDns::Quad9:      return "Quad9";
    }
    return "Cloudflare";
}

const char* dnsAddress(RemoteDns d) {
    switch (d) {
    case RemoteDns::Cloudflare: return "1.1.1.1";
    case RemoteDns::Google:     return "8.8.8.8";
    case RemoteDns::Quad9:      return "9.9.9.9";
    }
    return "1.1.1.1";
}

const char* dnsKey(RemoteDns d) {
    switch (d) {
    case RemoteDns::Cloudflare: return "CLOUDFLARE";
    case RemoteDns::Google:     return "GOOGLE";
    case RemoteDns::Quad9:      return "QUAD9";
    }
    return "CLOUDFLARE";
}

bool dnsFromKey(const std::string& key, RemoteDns& out) {
    if (key == "CLOUDFLARE") { out = RemoteDns::Cloudflare; return true; }
    if (key == "GOOGLE")     { out = RemoteDns::Google;     return true; }
    if (key == "QUAD9")      { out = RemoteDns::Quad9;      return true; }
    return false;
}
