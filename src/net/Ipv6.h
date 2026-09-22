#pragma once

namespace net {

// Есть ли у машины настоящий ipv6 от провайдера.
// Свой туннель (fd00::/8), link-local (fe80::/10) и переходные штуки вроде teredo не в счет:
// с них наружу все равно не выйти.
bool hasGlobalIpv6();

} // namespace net
