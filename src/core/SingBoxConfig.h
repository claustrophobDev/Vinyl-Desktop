#pragma once

#include <map>
#include <set>
#include <string>
#include <vector>

#include "core/LinkParser.h"
#include "data/Models.h"

// конфиг под sing-box 1.14
// старый формат (dns с address, outbound dns/block, sniff в inbound) новое ядро уже не принимает!
namespace SingBoxConfig {

// локальный api ядра, оттуда берем скорость и статистику
inline const int kClashApiPort = 9191;
// порт системного прокси. номер намеренно не круглый: 1080 и 2080 уже заняты
// соседями по жанру, а два клиента на одном порту просто не запустятся
inline const int kProxyPort = 12080;
// сколько соседних портов пробуем, если наш все-таки занят
inline const int kPortRange = 10;

// Порты выбираются в момент запуска: рядом может работать другой клиент.
// По умолчанию — те, что выше, чтобы тесты и проверка конфигов не зависели от машины.
struct Ports {
    int clashApi = kClashApiPort;
    int proxy = kProxyPort;
    // Имя выбирает владелец процесса. Пусто — обычный конфиг без внешней защиты.
    std::string tunName;
    // Секрет локального api, новый на каждый запуск. Пусто — без секрета (проверки и тесты).
    std::string apiSecret;
    // Адреса VPN-серверов, найденные заранее (net::resolveServers): имя в нижнем регистре →
    // IPv4. Ядро берёт их из своего hosts-сервера и не спрашивает DNS провайдера связи.
    std::map<std::string, std::vector<std::string>> serverAddresses;
};

// Добавить DoH-адреса серверов в локальный резолвер ядра. Для TCP через Xray с
// несколькими адресами отдельное правило применяет этот резолвер только к входу Xray.
void pinServerAddresses(Json& config, const std::map<std::string, std::vector<std::string>>& addresses);

// Адрес, которым меряют задержку через туннель. Пустой ответ 204, его используют все
// клиенты на sing-box, и запрос идёт через сервер, так что блокировки у провайдера не мешают.
inline const char* kProbeUrl = "https://www.gstatic.com/generate_204";
inline const char* kBackupProbeUrl = "https://cp.cloudflare.com/generate_204";

const std::vector<std::string>& ruDomains();
const std::vector<std::string>& bankDomains();
// Всегда через VPN, когда включён Routing::yamikoViaVpn. Правило по суффиксу: сам домен
// и все поддомены.
const std::vector<std::string>& yamikoDomains();

// Участник группы автовыбора: свой тег и свой outbound
struct GroupMember {
    std::string tag;
    Proxy proxy;
};

// Что подключаем. Либо один сервер, либо группа, в которой ядро само меряет задержку
// и берет лучший — и переключается, если он отвалился.
inline const char* kRelayTag = "vinyl-relay";

struct Target {
    Proxy single;
    Proxy relay;
    Json xrayRelayEgress;
    std::vector<GroupMember> group;
    // Страховка: группа — не автовыбор, а выбранный сервер (первый) и его запасные.
    // Ядро держит первого; переключает Vinyl сам, когда тот перестаёт отвечать.
    bool failover = false;
    // socks-вход для Xray (XrayConfig::egressInbound), если часть серверов идёт через
    // него. null — Xray в этом запуске не нужен.
    Json xrayEgress;
};

// Имена файлов наборов. Их кладет рядом с программой сборщик релиза, а ядро читает
// на старте: без локальной копии оно отказывается запускаться, если сеть недоступна.
const std::vector<std::string>& geoFileNames();

// Наборы правил включённого профиля маршрутов, собранные из баз провайдера (GeoDat).
// Категорию, которой нет в ready, профиль просто не использует: лучше подключиться без
// неё, чем не подключиться совсем.
struct ProfileFiles {
    std::string dir;                // папка с geosite-*.json и geoip-*.json
    std::set<std::string> ready;    // "geosite:ru", "geoip:ru" — что лежит готовым
};

// geoDir пустой — наборы не подключаем вовсе. Лучше остаться на встроенных списках
// доменов, чем не подключиться совсем.
std::string build(const Target& target, const Routing& routing, const Settings& settings,
                  const Ports& ports = Ports(), const std::string& geoDir = std::string(),
                  const ProfileFiles& profileFiles = ProfileFiles());

// то же самое для одиночного сервера, чтобы не плодить Target на каждый вызов
std::string build(const Proxy& proxy, const Routing& routing, const Settings& settings,
                  const Ports& ports = Ports(), const std::string& geoDir = std::string(),
                  const ProfileFiles& profileFiles = ProfileFiles());

// Туннель, который никуда не ведет: адаптер поднят, наружу не выпускается ничего.
// Нужен на те секунды, пока мы переподключаемся, иначе трафик утекает мимо VPN.
std::string buildBlocking(const Settings& settings, const Ports& ports = Ports());

// https://Site.ru/path -> site.ru, false если получился мусор
bool cleanDomain(const std::string& input, std::string& out);

// Сайт целиком по имени узла: rr3---sn-abc.googlevideo.com -> googlevideo.com,
// news.bbc.co.uk -> bbc.co.uk. Правило по суффиксу ловит и все поддомены.
// Для IP-адреса и мусора — пусто: правило по сайту к ним не применится.
std::string siteOf(const std::string& host);

// Подходит ли узел под правило списка: тот же домен или его поддомен.
bool coveredBy(const std::string& host, const std::string& rule);

// на телефоне это были include_package/exclude_package у tun,
// на винде так нельзя, поэтому делим трафик правилами по имени процесса
void splitByProcess(const Routing& routing, std::vector<std::string>& viaProxy, std::vector<std::string>& viaDirect);

} // namespace SingBoxConfig
