#include <winsock2.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <netioapi.h>

#include "app/NetWatch.h"

#include "app/Env.h"

namespace {

// Маршрут по умолчанию через туннель или виртуальный адаптер — не смена сети. Наш же
// TUN ставит такой при каждом подъёме ядра, и раньше каждое подключение и смена сервера
// через пару секунд отзывались в журнале «сменилась сеть» и лишней проверкой связи.
bool ownOrVirtual(const NET_LUID& luid) {
    MIB_IF_ROW2 row = {};
    row.InterfaceLuid = luid;
    // адаптера уже нет — судить не по чему; настоящую смену выдаст новый маршрут
    if (GetIfEntry2(&row) != NO_ERROR) return true;
    const env::Link link = env::classify(row.Description, row.Type);
    return link == env::Link::Tunnel || link == env::Link::Virtual;
}

void WINAPI routeChanged(PVOID context, PMIB_IPFORWARD_ROW2 row, MIB_NOTIFICATION_TYPE type) {
    if (type == MibInitialNotification || !context) return;
    // Интересен только маршрут по умолчанию, и только через настоящий адаптер.
    if (row && row->DestinationPrefix.PrefixLength != 0) return;
    if (row && ownOrVirtual(row->InterfaceLuid)) return;
    static_cast<NetWatch*>(context)->notify();
}

} // namespace

NetWatch::~NetWatch() {
    stop();
}

bool NetWatch::start(std::function<void()> changed) {
    stop();
    changed_ = std::move(changed);
    HANDLE handle = nullptr;
    if (NotifyRouteChange2(AF_UNSPEC, routeChanged, this, FALSE, &handle) != NO_ERROR) return false;
    handle_ = handle;
    return true;
}

void NetWatch::stop() {
    if (!handle_) return;
    // Отмена дожидается колбэков, которые уже выполняются: после неё this не тронут.
    CancelMibChangeNotify2(static_cast<HANDLE>(handle_));
    handle_ = nullptr;
}

void NetWatch::notify() {
    if (changed_) changed_();
}
