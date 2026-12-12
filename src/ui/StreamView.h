#pragma once

#include "data/Models.h"
#include "vpn/Stats.h"

namespace streamview {
AppState mask(const AppState& state);
std::vector<LiveConnection> mask(std::vector<LiveConnection> connections);
} // namespace streamview
