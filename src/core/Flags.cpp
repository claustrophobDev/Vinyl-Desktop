#include "core/Flags.h"

#include <windows.h>

#include <vector>

#include "core/Text.h"

namespace Flags {

namespace {

struct Country {
    const char* code;
    std::vector<std::string> words;
};

const std::vector<Country>& countries() {
    static const std::vector<Country> list = {
        { "RU", { "russia", "россия", "moscow", "москва", "петербург" } },
        { "DE", { "germany", "германия", "frankfurt", "франкфурт", "berlin", "берлин" } },
        { "NL", { "netherlands", "нидерланды", "голландия", "amsterdam", "амстердам" } },
        { "US", { "united states", "usa", "сша", "america", "америка", "new york", "los angeles" } },
        { "FI", { "finland", "финляндия", "helsinki", "хельсинки" } },
        { "FR", { "france", "франция", "paris", "париж" } },
        { "GB", { "united kingdom", "england", "britain", "великобритания", "англия", "london", "лондон" } },
        { "JP", { "japan", "япония", "tokyo", "токио" } },
        { "TR", { "turkey", "türkiye", "турция", "istanbul", "стамбул" } },
        { "SE", { "sweden", "швеция", "stockholm", "стокгольм" } },
        { "PL", { "poland", "польша", "warsaw", "варшава" } },
        { "LV", { "latvia", "латвия", "riga", "рига" } },
        { "LT", { "lithuania", "литва", "vilnius", "вильнюс" } },
        { "EE", { "estonia", "эстония", "tallinn", "таллин" } },
        { "KZ", { "kazakhstan", "казахстан", "almaty", "алматы", "astana", "астана" } },
        { "AE", { "emirates", "uae", "оаэ", "dubai", "дубай" } },
        { "SG", { "singapore", "сингапур" } },
        { "HK", { "hong kong", "гонконг" } },
        { "CH", { "switzerland", "швейцария", "zurich", "цюрих" } },
        { "AT", { "austria", "австрия", "vienna", "вена" } },
        { "IT", { "italy", "италия", "milan", "милан" } },
        { "ES", { "spain", "испания", "madrid", "мадрид" } },
        { "CA", { "canada", "канада", "toronto", "торонто" } },
        { "UA", { "ukraine", "украина", "kyiv", "киев" } },
        { "GE", { "georgia", "грузия", "tbilisi", "тбилиси" } },
        { "AM", { "armenia", "армения", "yerevan", "ереван" } },
        { "RS", { "serbia", "сербия", "belgrade", "белград" } },
        { "CZ", { "czech", "чехия", "prague", "прага" } },
        { "RO", { "romania", "румыния", "bucharest" } },
        { "BG", { "bulgaria", "болгария", "sofia", "софия" } },
        { "MD", { "moldova", "молдова" } },
        { "HU", { "hungary", "венгрия", "budapest" } },
        { "NO", { "norway", "норвегия", "oslo" } },
        { "DK", { "denmark", "дания", "copenhagen" } },
        { "IE", { "ireland", "ирландия", "dublin" } },
        { "PT", { "portugal", "португалия", "lisbon" } },
        { "GR", { "greece", "греция", "athens" } },
        { "CY", { "cyprus", "кипр" } },
        { "IL", { "israel", "израиль" } },
        { "IN", { "india", "индия", "mumbai" } },
        { "KR", { "korea", "корея", "seoul" } },
        { "AU", { "australia", "австралия", "sydney" } },
        { "BR", { "brazil", "бразилия" } },
        { "BY", { "belarus", "беларусь", "minsk", "минск" } },
        { "UZ", { "uzbekistan", "узбекистан", "tashkent" } }
    };
    return list;
}

// эти коды часто просто английские слова (in, no, it...), по ним не угадываем
bool skipCode(const std::string& code) {
    static const char* skip[] = { "IN", "NO", "IT", "ES", "AT", "AM", "CA", "BY" };
    for (const char* s : skip) {
        if (code == s) return true;
    }
    return false;
}

// свой нижний регистр: в названиях бывает кириллица, а ascii-версия ее не тронет
std::string lowerAll(const std::string& s) {
    std::wstring w = text::wide(s);
    if (w.empty()) return s;
    CharLowerBuffW(w.data(), (DWORD)w.size());
    return text::narrow(w);
}

void appendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
        out.push_back((char)cp);
    } else if (cp < 0x800) {
        out.push_back((char)(0xC0 | (cp >> 6)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back((char)(0xE0 | (cp >> 12)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else {
        out.push_back((char)(0xF0 | (cp >> 18)));
        out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    }
}

struct CodePoint {
    unsigned value;
    size_t offset;
    size_t length;
};

std::vector<CodePoint> codePoints(const std::string& s) {
    std::vector<CodePoint> out;
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = (unsigned char)s[i];
        size_t len = 1;
        unsigned value = c;
        if (c >= 0xF0)      { len = 4; value = c & 0x07u; }
        else if (c >= 0xE0) { len = 3; value = c & 0x0Fu; }
        else if (c >= 0xC0) { len = 2; value = c & 0x1Fu; }
        if (i + len > s.size()) len = 1;
        for (size_t k = 1; k < len; k++) {
            value = (value << 6) | ((unsigned char)s[i + k] & 0x3Fu);
        }
        out.push_back({ value, i, len });
        i += len;
    }
    return out;
}

bool isRegional(unsigned cp) {
    return cp >= 0x1F1E6 && cp <= 0x1F1FF;
}

// убираем мусор по краям и двойные пробелы
std::string tidy(const std::string& s) {
    static const std::string junk = " |-_\t";
    size_t b = 0, e = s.size();
    auto isJunk = [&](char c) {
        // точка-разделитель и буллет приходят в utf-8 несколькими байтами, их режем отдельно
        return junk.find(c) != std::string::npos;
    };
    while (b < e && isJunk(s[b])) b++;
    while (e > b && isJunk(s[e - 1])) e--;

    std::string out;
    bool lastSpace = false;
    for (size_t i = b; i < e; i++) {
        bool space = s[i] == ' ';
        if (space && lastSpace) continue;
        out.push_back(s[i]);
        lastSpace = space;
    }
    return out;
}

std::string guess(const std::string& name) {
    std::string lower = lowerAll(name);
    for (const Country& c : countries()) {
        for (const std::string& word : c.words) {
            if (lower.find(word) != std::string::npos) return flagOf(c.code);
        }
    }

    // отдельно стоящий код страны: "Amsterdam NL" но не "NLxx"
    auto isLatin = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    };
    for (const Country& c : countries()) {
        std::string code = c.code;
        if (skipCode(code)) continue;
        size_t pos = name.find(code);
        while (pos != std::string::npos) {
            bool freeBefore = pos == 0 || !isLatin(name[pos - 1]);
            bool freeAfter = pos + 2 >= name.size() || !isLatin(name[pos + 2]);
            if (freeBefore && freeAfter) return flagOf(code);
            pos = name.find(code, pos + 1);
        }
    }
    return "\xF0\x9F\x8C\x90";   // глобус
}

} // namespace

std::string codeOf(const std::string& emoji) {
    std::string code;
    for (const CodePoint& cp : codePoints(emoji)) {
        if (isRegional(cp.value)) code += (char)('A' + (cp.value - 0x1F1E6));
    }
    return code.size() == 2 ? code : std::string();
}

std::string flagOf(const std::string& code) {
    std::string out;
    for (char c : code) {
        char up = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
        if (up < 'A' || up > 'Z') continue;
        appendUtf8(out, 0x1F1E6u + (unsigned)(up - 'A'));
    }
    return out;
}

void split(const std::string& name, std::string& flag, std::string& clean) {
    std::vector<CodePoint> cps = codePoints(name);
    for (size_t i = 0; i + 1 < cps.size(); i++) {
        if (!isRegional(cps[i].value) || !isRegional(cps[i + 1].value)) continue;

        size_t start = cps[i].offset;
        size_t length = cps[i].length + cps[i + 1].length;
        flag = name.substr(start, length);

        std::string rest = name.substr(0, start) + " " + name.substr(start + length);
        clean = tidy(rest);
        if (clean.empty()) clean = name;
        return;
    }
    flag = guess(name);
    clean = name;
}

} // namespace Flags
