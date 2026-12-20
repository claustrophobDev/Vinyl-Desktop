#pragma once

#include "core/LinkParser.h"
#include "vpn/Stats.h"

inline ConnectionRoute connectionRoute(const Json& item) {
    const auto chains = item.find("chains");
    if (chains == item.end() || !chains->is_array() || chains->empty()) return ConnectionRoute::Unknown;
    for (const auto& tag : *chains) {
        if (!tag.is_string() || tag.get_ref<const std::string&>().empty()) return ConnectionRoute::Unknown;
    }

    // У группы в начале цепочки сервер, а тег самой группы стоит в конце.
    if (chains->front() == "direct") return ConnectionRoute::Direct;
    if (chains->front() == LinkParser::kProxyTag || chains->back() == LinkParser::kProxyTag) {
        return ConnectionRoute::Vpn;
    }
    return ConnectionRoute::Unknown;
}
