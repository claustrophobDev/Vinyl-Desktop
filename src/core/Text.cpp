#include "core/Text.h"

#include <windows.h>
#include <bcrypt.h>

#include <cstdio>
#include <charconv>
#include <climits>

namespace text {

std::wstring wide(const std::string& utf8) {
    if (utf8.empty()) return std::wstring();
    int need = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), nullptr, 0);
    if (need <= 0) return std::wstring();
    std::wstring out((size_t)need, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), out.data(), need);
    return out;
}

std::string narrow(const std::wstring& s) {
    if (s.empty()) return std::string();
    int need = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (need <= 0) return std::string();
    std::string out((size_t)need, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), need, nullptr, nullptr);
    return out;
}

bool isValidUtf8(const std::string& s) {
    return s.empty() || (s.size() <= INT_MAX &&
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0) > 0);
}

std::string sanitizeUtf8(const std::string& s) {
    return isValidUtf8(s) ? s : narrow(wide(s));
}

static bool isSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && isSpace(s[b])) b++;
    while (e > b && isSpace(s[e - 1])) e--;
    return s.substr(b, e - b);
}

std::string lower(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return out;
}

std::wstring lowerW(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& c : out) {
        if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
    }
    return out;
}

bool startsWith(const std::string& s, const std::string& part) {
    return s.size() >= part.size() && s.compare(0, part.size(), part) == 0;
}

bool contains(const std::string& s, char c) {
    return s.find(c) != std::string::npos;
}

std::string before(const std::string& s, const std::string& sep, const std::string& fallback) {
    size_t pos = s.find(sep);
    if (pos == std::string::npos) return fallback;
    return s.substr(0, pos);
}

std::string after(const std::string& s, const std::string& sep, const std::string& fallback) {
    size_t pos = s.find(sep);
    if (pos == std::string::npos) return fallback;
    return s.substr(pos + sep.size());
}

std::string beforeLast(const std::string& s, char sep) {
    size_t pos = s.rfind(sep);
    if (pos == std::string::npos) return s;
    return s.substr(0, pos);
}

std::string afterLast(const std::string& s, char sep) {
    size_t pos = s.rfind(sep);
    if (pos == std::string::npos) return s;
    return s.substr(pos + 1);
}

std::vector<std::string> split(const std::string& s, char sep, bool skipEmpty) {
    std::vector<std::string> out;
    size_t start = 0;
    while (true) {
        size_t pos = s.find(sep, start);
        std::string part = (pos == std::string::npos) ? s.substr(start) : s.substr(start, pos - start);
        if (!skipEmpty || !part.empty()) out.push_back(part);
        if (pos == std::string::npos) break;
        start = pos + 1;
    }
    return out;
}

std::string toBase64(const std::string& s) {
    static const char* alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((s.size() + 2) / 3 * 4);
    for (size_t i = 0; i < s.size(); i += 3) {
        unsigned block = (unsigned char)s[i] << 16;
        size_t tail = s.size() - i;
        if (tail > 1) block |= (unsigned char)s[i + 1] << 8;
        if (tail > 2) block |= (unsigned char)s[i + 2];

        out.push_back(alphabet[(block >> 18) & 0x3F]);
        out.push_back(alphabet[(block >> 12) & 0x3F]);
        out.push_back(tail > 1 ? alphabet[(block >> 6) & 0x3F] : '=');
        out.push_back(tail > 2 ? alphabet[block & 0x3F] : '=');
    }
    return out;
}

std::string urlEncode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back((char)c);
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0xF]);
        }
    }
    return out;
}

std::string urlDecode(const std::string& s) {
    if (s.find('%') == std::string::npos) return s;
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        if (s[i] == '%' && i + 2 < s.size()) {
            int hi = hex(s[i + 1]);
            int lo = hex(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back((char)(hi * 16 + lo));
                i += 3;
                continue;
            }
        }
        out.push_back(s[i]);
        i++;
    }
    return out;
}

bool fromBase64(const std::string& s, std::string& out) {
    std::string clean;
    clean.reserve(s.size());
    for (char c : s) {
        if (isSpace(c)) continue;
        if (c == '-') c = '+';
        else if (c == '_') c = '/';
        clean.push_back(c);
    }
    while (!clean.empty() && clean.back() == '=') clean.pop_back();
    if (clean.empty()) return false;

    auto value = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    for (char c : clean) {
        if (value(c) < 0) return false;
    }
    // хвост в один символ невозможен, это битая строка
    if (clean.size() % 4 == 1) return false;

    std::string result;
    result.reserve(clean.size() / 4 * 3 + 3);
    unsigned buffer = 0;
    int bits = 0;
    for (char c : clean) {
        buffer = (buffer << 6) | (unsigned)value(c);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            result.push_back((char)((buffer >> bits) & 0xFF));
        }
    }
    out = result;
    return true;
}

std::string sha1Short(const std::string& s) {
    unsigned char digest[20] = {};
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::string out;

    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA1_ALGORITHM, nullptr, 0) == 0) {
        if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
            BCryptHashData(hash, (PUCHAR)s.data(), (ULONG)s.size(), 0);
            BCryptFinishHash(hash, digest, sizeof(digest), 0);
            BCryptDestroyHash(hash);
        }
        BCryptCloseAlgorithmProvider(alg, 0);
    }

    char buf[3];
    for (int i = 0; i < 10; i++) {
        sprintf_s(buf, "%02x", digest[i]);
        out += buf;
    }
    return out;
}

bool isIp(const std::string& host) {
    int colons = 0;
    for (char c : host) {
        if (c == ':') colons++;
    }
    if (colons >= 2) return true;   // ipv6

    // четыре группы цифр через точку
    std::vector<std::string> parts = split(host, '.');
    if (parts.size() != 4) return false;
    for (const std::string& part : parts) {
        if (part.empty() || part.size() > 3) return false;
        for (char c : part) {
            if (c < '0' || c > '9') return false;
        }
    }
    return true;
}

int toInt(const std::string& s, int fallback) {
    long long v = toLong(s, (long long)fallback);
    if (v < INT_MIN || v > INT_MAX) return fallback;
    return (int)v;
}

long long toLong(const std::string& s, long long fallback) {
    std::string v = trim(s);
    if (v.empty()) return fallback;
    const char* first = v.data();
    const char* last = first + v.size();
    // from_chars понимает минус, но плюс нужно пропустить самим.
    if (*first == '+') {
        ++first;
        if (first == last || *first < '0' || *first > '9') return fallback;
    }
    long long result = 0;
    const auto parsed = std::from_chars(first, last, result);
    return parsed.ec == std::errc{} && parsed.ptr == last ? result : fallback;
}

} // namespace text
