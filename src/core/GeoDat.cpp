#include "core/GeoDat.h"

#include <algorithm>
#include <cstdint>
#include <string_view>

#include "core/Json.h"
#include "core/Text.h"

namespace geodat {
namespace {

// Минимальный разбор protobuf: только то, что есть в базах Xray. Чужие поля пропускаем,
// битые длины останавливают разбор, а не читают за край.
class Reader {
public:
    explicit Reader(std::string_view data)
        : p_(reinterpret_cast<const unsigned char*>(data.data())), end_(p_ + data.size()) {}

    bool done() const { return p_ >= end_; }
    bool bad() const { return bad_; }

    bool varint(uint64_t& value) {
        value = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            if (p_ >= end_) break;
            const unsigned char byte = *p_++;
            value |= static_cast<uint64_t>(byte & 0x7F) << shift;
            if ((byte & 0x80) == 0) return true;
        }
        bad_ = true;
        return false;
    }

    // Следующее поле; false — конец сообщения или ошибка.
    bool field(uint32_t& number, uint32_t& wire) {
        if (done() || bad_) return false;
        uint64_t key = 0;
        if (!varint(key)) return false;
        number = static_cast<uint32_t>(key >> 3);
        wire = static_cast<uint32_t>(key & 7);
        return true;
    }

    bool bytes(std::string_view& out) {
        uint64_t length = 0;
        if (!varint(length)) return false;
        if (length > static_cast<uint64_t>(end_ - p_)) {
            bad_ = true;
            return false;
        }
        out = std::string_view(reinterpret_cast<const char*>(p_), static_cast<size_t>(length));
        p_ += length;
        return true;
    }

    bool skip(uint32_t wire) {
        uint64_t ignored = 0;
        std::string_view view;
        switch (wire) {
        case 0: return varint(ignored);
        case 1: return advance(8);
        case 2: return bytes(view);
        case 5: return advance(4);
        default:
            bad_ = true;
            return false;
        }
    }

private:
    bool advance(size_t count) {
        if (count > static_cast<size_t>(end_ - p_)) {
            bad_ = true;
            return false;
        }
        p_ += count;
        return true;
    }

    const unsigned char* p_;
    const unsigned char* end_;
    bool bad_ = false;
};

// Код категории из сообщения GeoSite или GeoIP (поле 1).
std::string codeOf(std::string_view entry) {
    Reader reader(entry);
    uint32_t number = 0, wire = 0;
    while (reader.field(number, wire)) {
        if (number == 1 && wire == 2) {
            std::string_view code;
            if (!reader.bytes(code)) return std::string();
            return text::lower(std::string(code));
        }
        if (!reader.skip(wire)) return std::string();
    }
    return std::string();
}

struct Domain {
    uint64_t type = 0;
    std::string value;
    std::vector<std::string> attributes;
};

bool parseDomain(std::string_view data, Domain& out) {
    Reader reader(data);
    uint32_t number = 0, wire = 0;
    while (reader.field(number, wire)) {
        if (number == 1 && wire == 0) {
            if (!reader.varint(out.type)) return false;
        } else if (number == 2 && wire == 2) {
            std::string_view value;
            if (!reader.bytes(value)) return false;
            out.value.assign(value);
        } else if (number == 3 && wire == 2) {
            std::string_view attribute;
            if (!reader.bytes(attribute)) return false;
            Reader inner(attribute);
            uint32_t n = 0, w = 0;
            while (inner.field(n, w)) {
                if (n == 1 && w == 2) {
                    std::string_view key;
                    if (!inner.bytes(key)) break;
                    out.attributes.push_back(text::lower(std::string(key)));
                } else if (!inner.skip(w)) {
                    break;
                }
            }
        } else if (!reader.skip(wire)) {
            return false;
        }
    }
    return !reader.bad() && !out.value.empty();
}

void add(Domains& out, const Domain& domain) {
    switch (domain.type) {
    case 0: out.keyword.push_back(domain.value); break;   // Plain — подстрока
    case 1: out.regex.push_back(domain.value); break;
    case 2: out.suffix.push_back(domain.value); break;    // Domain — имя и поддомены
    case 3: out.full.push_back(domain.value); break;
    default: break;
    }
}

std::string cidr(std::string_view ip, uint64_t prefix) {
    if (ip.size() == 4 && prefix <= 32) {
        std::string out;
        for (size_t i = 0; i < 4; ++i) {
            if (i) out.push_back('.');
            out += std::to_string(static_cast<unsigned char>(ip[i]));
        }
        return out + "/" + std::to_string(prefix);
    }
    if (ip.size() == 16 && prefix <= 128) {
        static const char* hex = "0123456789abcdef";
        std::string out;
        for (size_t group = 0; group < 8; ++group) {
            if (group) out.push_back(':');
            const unsigned value = (static_cast<unsigned char>(ip[group * 2]) << 8) | static_cast<unsigned char>(ip[group * 2 + 1]);
            bool started = false;
            for (int shift = 12; shift >= 0; shift -= 4) {
                const unsigned digit = (value >> shift) & 0xF;
                if (digit == 0 && !started && shift > 0) continue;
                started = true;
                out.push_back(hex[digit]);
            }
        }
        return out + "/" + std::to_string(prefix);
    }
    return std::string();
}

} // namespace

bool sites(const std::string& data, const std::set<std::string>& wanted, std::map<std::string, Domains>& out) {
    // Что ищем: категория → какие из запрошенных имён на неё ссылаются (с атрибутами и без).
    std::map<std::string, std::vector<std::string>> byCode;
    for (const std::string& name : wanted) {
        const std::string code = text::before(name, "@", name);
        byCode[code].push_back(name);
    }
    Reader reader(data);
    uint32_t number = 0, wire = 0;
    size_t entries = 0;
    while (reader.field(number, wire)) {
        if (number != 1 || wire != 2) {
            if (!reader.skip(wire)) break;
            continue;
        }
        std::string_view entry;
        if (!reader.bytes(entry)) break;
        ++entries;
        auto requested = byCode.find(codeOf(entry));
        if (requested == byCode.end()) continue;
        for (const std::string& name : requested->second) out[name];
        Reader site(entry);
        uint32_t n = 0, w = 0;
        while (site.field(n, w)) {
            if (n != 2 || w != 2) {
                if (!site.skip(w)) break;
                continue;
            }
            std::string_view raw;
            if (!site.bytes(raw)) break;
            Domain domain;
            if (!parseDomain(raw, domain)) continue;
            for (const std::string& name : requested->second) {
                const size_t at = name.find('@');
                if (at != std::string::npos) {
                    const std::string attribute = name.substr(at + 1);
                    if (std::find(domain.attributes.begin(), domain.attributes.end(), attribute) == domain.attributes.end()) continue;
                }
                add(out[name], domain);
            }
        }
    }
    return !reader.bad() && entries > 0;
}

bool ips(const std::string& data, const std::set<std::string>& wanted, std::map<std::string, std::vector<std::string>>& out) {
    Reader reader(data);
    uint32_t number = 0, wire = 0;
    size_t entries = 0;
    while (reader.field(number, wire)) {
        if (number != 1 || wire != 2) {
            if (!reader.skip(wire)) break;
            continue;
        }
        std::string_view entry;
        if (!reader.bytes(entry)) break;
        ++entries;
        const std::string code = codeOf(entry);
        if (!wanted.count(code)) continue;
        std::vector<std::string> cidrs;
        bool reverse = false;
        Reader geo(entry);
        uint32_t n = 0, w = 0;
        while (geo.field(n, w)) {
            if (n == 3 && w == 0) {
                uint64_t value = 0;
                if (!geo.varint(value)) break;
                reverse = value != 0;
                continue;
            }
            if (n != 2 || w != 2) {
                if (!geo.skip(w)) break;
                continue;
            }
            std::string_view raw;
            if (!geo.bytes(raw)) break;
            Reader range(raw);
            std::string_view ip;
            uint64_t prefix = 0;
            uint32_t rn = 0, rw = 0;
            while (range.field(rn, rw)) {
                if (rn == 1 && rw == 2) {
                    if (!range.bytes(ip)) break;
                } else if (rn == 2 && rw == 0) {
                    if (!range.varint(prefix)) break;
                } else if (!range.skip(rw)) {
                    break;
                }
            }
            const std::string value = cidr(ip, prefix);
            if (!value.empty()) cidrs.push_back(value);
        }
        // "Всё, кроме этих сетей" одним списком в sing-box не выразить: такую категорию не берём.
        if (!reverse) out[code] = std::move(cidrs);
    }
    return !reader.bad() && entries > 0;
}

std::string ruleSet(const Domains& domains) {
    Json rule = Json::object();
    if (!domains.full.empty()) rule["domain"] = domains.full;
    if (!domains.suffix.empty()) rule["domain_suffix"] = domains.suffix;
    if (!domains.keyword.empty()) rule["domain_keyword"] = domains.keyword;
    if (!domains.regex.empty()) rule["domain_regex"] = domains.regex;
    Json out = Json::object();
    out["version"] = 2;
    out["rules"] = rule.empty() ? Json::array() : Json::array({ rule });
    return out.dump();
}

std::string ruleSet(const std::vector<std::string>& cidrs) {
    Json out = Json::object();
    out["version"] = 2;
    if (cidrs.empty()) {
        out["rules"] = Json::array();
    } else {
        Json rule = Json::object();
        rule["ip_cidr"] = cidrs;
        out["rules"] = Json::array({ rule });
    }
    return out.dump();
}

std::string fileName(const std::string& kind, const std::string& name) {
    std::string clean;
    for (char c : text::lower(name)) {
        const bool safe = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '@' ||
                          c == '!' || c == '-';
        clean.push_back(safe ? c : '_');
        if (clean.size() >= 96) break;
    }
    if (clean.empty() || clean == "." || clean == "..") clean = "_";
    return kind + "-" + clean + ".json";
}

} // namespace geodat
