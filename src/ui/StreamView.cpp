#include "ui/StreamView.h"

#include <utility>

namespace streamview {

AppState mask(const AppState& state) {
    AppState out;
    out.selectedId = state.selectedId;
    out.favorites = state.favorites;
    out.settings.sort = state.settings.sort;
    out.servers.reserve(state.servers.size());
    for (const auto& source : state.servers) {
        Server server;
        server.id = source.id;
        server.name = "Сервер " + std::to_string(out.servers.size() + 1);
        server.host = "Адрес скрыт";
        server.protocol = source.protocol;
        server.subscriptionId = source.subscriptionId;
        if (!source.unsupported.empty()) server.unsupported = "Не поддерживается";
        out.servers.push_back(std::move(server));
    }
    for (const auto& source : state.subscriptions) {
        Subscription sub;
        sub.id = source.id;
        sub.name = "Подписка " + std::to_string(out.subscriptions.size() + 1);
        sub.updatedAt = source.updatedAt;
        sub.totalBytes = source.totalBytes;
        sub.uploadBytes = source.uploadBytes;
        sub.downloadBytes = source.downloadBytes;
        sub.expireAt = source.expireAt;
        out.subscriptions.push_back(std::move(sub));
    }
    return out;
}

std::vector<LiveConnection> mask(std::vector<LiveConnection> items) {
    for (auto& item : items) {
        item.host = "Адрес скрыт";
        item.process = "";
        item.outbound = item.outbound == "proxy" ? "proxy" : "direct";
        item.rule.clear();
    }
    return items;
}

} // namespace streamview
