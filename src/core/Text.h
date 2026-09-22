#pragma once

#include <string>
#include <vector>

// мелкие строковые помощники, чтобы код парсера читался так же как котлиновский
namespace text {

std::wstring wide(const std::string& utf8);
std::string narrow(const std::wstring& s);
bool isValidUtf8(const std::string& s);
// Только для отображаемого текста: заменяет поврежденные байты символом U+FFFD.
// Адреса, ключи и пароли так исправлять нельзя.
std::string sanitizeUtf8(const std::string& s);

std::string trim(const std::string& s);
std::string lower(const std::string& s);
// Только латиница: имена адаптеров и файлов сравниваем ей, а трогать турецкую i
// и прочие местные правила нам ни к чему.
std::wstring lowerW(const std::wstring& s);
bool startsWith(const std::string& s, const std::string& part);
bool contains(const std::string& s, char c);

// как substringBefore/After в котлине: нет разделителя - отдаем fallback
std::string before(const std::string& s, const std::string& sep, const std::string& fallback);
std::string after(const std::string& s, const std::string& sep, const std::string& fallback);
std::string beforeLast(const std::string& s, char sep);
std::string afterLast(const std::string& s, char sep);

// разбить и выкинуть пустые куски
std::vector<std::string> split(const std::string& s, char sep, bool skipEmpty = false);

// свой декодер, стандартный меняет + на пробел и ломает пароли
std::string urlDecode(const std::string& s);
// обратно: имена серверов с эмодзи и пробелами надо чем-то закодировать
std::string urlEncode(const std::string& s);

// base64 бывает обычный и url-safe, с = на конце и без. false если это вообще не base64
bool fromBase64(const std::string& s, std::string& out);
std::string toBase64(const std::string& s);

// первые 10 байт sha1 в hex, для id серверов
std::string sha1Short(const std::string& s);

bool isIp(const std::string& host);

// число или fallback, без исключений
int toInt(const std::string& s, int fallback);
long long toLong(const std::string& s, long long fallback);

} // namespace text
