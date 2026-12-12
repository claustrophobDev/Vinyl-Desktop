#include "app/Wifi.h"

#include <algorithm>
#include <roapi.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Networking.Connectivity.h>

namespace wifi {
namespace {

using namespace winrt::Windows::Networking::Connectivity;

struct Apartment {
    HRESULT status = RoInitialize(RO_INIT_SINGLETHREADED);
    ~Apartment() { if (SUCCEEDED(status)) RoUninitialize(); }
};

std::string ssid(const ConnectionProfile& profile) {
    if (!profile || !profile.IsWlanConnectionProfile() ||
        profile.GetNetworkConnectivityLevel() == NetworkConnectivityLevel::None) return {};
    const auto details = profile.WlanConnectionProfileDetails();
    return details ? winrt::to_string(details.GetConnectedSsid()) : std::string();
}

} // namespace

Network current() {
    const Apartment apartment;
    if (FAILED(apartment.status) && apartment.status != RPC_E_CHANGED_MODE) return {{}, true};
    try {
        if (auto name = ssid(NetworkInformation::GetInternetConnectionProfile()); !name.empty())
            return {std::move(name), false};
        for (const auto& profile : NetworkInformation::GetConnectionProfiles()) {
            if (auto name = ssid(profile); !name.empty()) return {std::move(name), false};
        }
    } catch (const winrt::hresult_error&) {
        return {{}, true};
    }
    return {};
}

bool Arrival::observe(const Network& network, const std::vector<std::string>& saved) {
    if (network.unavailable || network.ssid == seen_) return false;
    seen_ = network.ssid;
    return !seen_.empty() && std::find(saved.begin(), saved.end(), seen_) != saved.end();
}

} // namespace wifi
