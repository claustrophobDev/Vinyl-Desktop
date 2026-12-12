#pragma once

#include <map>
#include <string>
#include <vector>

#include "core/Json.h"
#include "core/LinkParser.h"
#include "core/ProxyUri.h"

// Xray рядом с sing-box. XHTTP, mKCP, VLESS Encryption, маскировку finalmask и REALITY новых
// серверов (гибридный ключ X25519MLKEM768) sing-box не умеет, а Xray умеет, поэтому под
// такие серверы поднимаем его отдельным процессом.
//
// Путь трафика: программа → sing-box → socks-вход Xray → сервер. Наружу Xray выходит не
// сам, а обратно через socks-вход sing-box (sockopt.dialerProxy). Своего пути в сеть у
// него нет: защита трафика, выбор интерфейса и обход собственного туннеля остаются за
// sing-box, как и у всех остальных серверов.
//
// Формат конфига сверен с Xray 26.10.21: транспорт в network, ключ REALITY в password,
// маскировка mKCP — одна маска mkcp-legacy в finalmask, allowInsecure из TLS убран.
namespace XrayConfig {

// Нужен ли ссылке Xray: транспорт, которого нет в sing-box, или маскировка, без которой
// сервер не ответит. Для vless ещё и шифрование, см. vlessEncrypted.
bool needed(const Params& p);
// VLESS Encryption (encryption=mlkem768x25519plus...): sing-box его не знает.
bool vlessEncrypted(const Params& p);
// Короткая подпись для списка серверов: XHTTP, mKCP, REALITY.
std::string transportLabel(const Params& p);

// Выход Xray для сервера. protocol — vless, vmess или trojan, settings — готовая секция
// settings этого протокола, host — адрес сервера из ссылки.
// LinkError — ссылка битая; NotSupportedError — Xray этой версии такой сервер не поднимет.
Json outbound(const std::string& protocol, const Json& settings, const Params& p, const std::string& host);

// Подставить IP с сохранением SNI и HTTP Host. Когда у TCP-входа несколько IP,
// оставляем домен для резолвера sing-box. У XHTTP отдельно обрабатываем адрес загрузки.
bool pinAddress(Json& outbound, const std::map<std::string, std::vector<std::string>>& addresses);

// Адрес отдельного соединения для загрузки у XHTTP (extra.downloadSettings). Пусто — его нет.
std::string downloadAddress(const Json& outbound);

// Тег socks-входа sing-box, через который Xray ходит наружу.
inline const char* kEgressTag = "xray-egress";
inline const char* kRelayEgressTag = "xray-relay-egress";

struct Member {
    std::string tag;   // тег выхода в sing-box: kProxyTag или id сервера
    Json outbound;     // выход Xray
    int port = 0;      // socks-вход Xray под этот сервер
    bool throughRelay = false;
};

// Всё, что связывает sing-box и Xray в одном запуске.
struct Bridge {
    std::string user = "vinyl";
    // Новый на каждый запуск: socks-входы на loopback видит любая программа на машине.
    std::string password;
    int egressPort = 0;
    int relayEgressPort = 0;
    // Свободные порты под входы участников; attach забирает их по одному.
    std::vector<int> spare;
    std::vector<Member> members;

    bool empty() const { return members.empty(); }
    // Сервер для Xray: занимает порт и подменяет proxy.json socks-выходом sing-box.
    // false — свободных портов не осталось, proxy не тронут.
    bool attach(Proxy& proxy, const std::string& tag, bool throughRelay = false);
};

// socks-вход sing-box для Xray и правило "всё с него — напрямую".
Json egressInbound(const Bridge& bridge, bool throughRelay = false);
Json egressRule();

// Конфиг для xray.exe: socks-вход на каждого участника, его выход и общий путь наружу.
std::string build(const Bridge& bridge);

} // namespace XrayConfig
