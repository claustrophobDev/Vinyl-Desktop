#include "vpn/ServerAddresses.h"

#include <set>

#include "app/Log.h"
#include "core/Text.h"
#include "core/XrayConfig.h"
#include "net/Resolve.h"

namespace serveraddr {

std::string hostOf(const Proxy& proxy) {
    std::string host;
    if (!proxy.xray.is_null()) {
        auto settings = proxy.xray.find("settings");
        if (settings != proxy.xray.end() && settings->is_object()) {
            for (const char* list : { "vnext", "servers" }) {
                auto it = settings->find(list);
                if (it == settings->end() || !it->is_array() || it->empty() || !(*it)[0].is_object()) continue;
                host = (*it)[0].value("address", "");
                break;
            }
        }
    } else if (!proxy.isEndpoint && proxy.json.is_object()) {
        host = proxy.json.value("server", "");
    }
    host = text::trim(host);
    return host.empty() || text::isIp(host) ? std::string() : text::lower(host);
}

std::vector<std::string> namesOf(const Proxy& proxy) {
    std::vector<std::string> out;
    const std::string host = hostOf(proxy);
    if (!host.empty()) out.push_back(host);
    const std::string download = text::lower(text::trim(XrayConfig::downloadAddress(proxy.xray)));
    if (!download.empty() && !text::isIp(download) && download != host) out.push_back(download);
    return out;
}

std::map<std::string, std::vector<std::string>> resolve(const std::vector<const Proxy*>& proxies, int deadlineMs) {
    std::vector<std::string> names;
    std::set<std::string> seen;
    for (const Proxy* proxy : proxies) {
        if (!proxy) continue;
        for (const std::string& name : namesOf(*proxy)) {
            if (seen.insert(name).second) names.push_back(name);
        }
    }
    if (names.empty()) return {};
    auto found = net::resolveServers(names, deadlineMs);
    // В журнал только счёт: имена серверов и адреса туда не пишем.
    if (found.size() < names.size()) {
        applog::line("адреса серверов: нашлись для " + std::to_string(found.size()) + " из " +
                     std::to_string(names.size()) + ", остальные спросит ядро");
    }
    return found;
}

} // namespace serveraddr
