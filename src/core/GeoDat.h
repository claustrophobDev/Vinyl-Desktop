#pragma once

#include <map>
#include <set>
#include <string>
#include <vector>

// Базы Xray (geosite.dat и geoip.dat) — protobuf-списки категорий. sing-box их не читает,
// поэтому нужные профилю категории достаём сами и складываем в наборы правил sing-box.
// Так работает любой профиль провайдера, с любыми его категориями, а не только те, что
// случайно есть в готовых наборах sing-box.
namespace geodat {

// Домены одной категории, разложенные так, как их понимает sing-box.
struct Domains {
    std::vector<std::string> full;      // точное имя
    std::vector<std::string> suffix;    // имя и все поддомены
    std::vector<std::string> keyword;   // подстрока
    std::vector<std::string> regex;
    size_t size() const { return full.size() + suffix.size() + keyword.size() + regex.size(); }
};

// Категории из geosite.dat. wanted — имена в нижнем регистре, можно с @атрибутом
// ("google@cn": только домены с этим атрибутом). Чего нет в файле, нет и в ответе.
// false — файл не похож на geosite.dat.
bool sites(const std::string& data, const std::set<std::string>& wanted, std::map<std::string, Domains>& out);

// Подсети из geoip.dat: код → список CIDR ("1.2.3.0/24", "2001:db8:0:0:0:0:0:0/32").
bool ips(const std::string& data, const std::set<std::string>& wanted, std::map<std::string, std::vector<std::string>>& out);

// Набор правил sing-box в исходном виде (JSON, "format": "source").
std::string ruleSet(const Domains& domains);
std::string ruleSet(const std::vector<std::string>& cidrs);

// Имя файла набора: geosite-<категория>.json / geoip-<код>.json, без опасных символов.
std::string fileName(const std::string& kind, const std::string& name);

} // namespace geodat
