#pragma once

#include <map>
#include <string>

// Что панель провайдера сообщает о подписке. Приходит заголовками ответа или строками
// "#имя: значение" в самом теле подписки — так делают провайдеры со статическим файлом.
// Имена те же, что читает Happ: провайдеру не нужно настраивать панель отдельно под нас.
namespace provider {

// Инфоблок провайдера над списком серверов: что-то важное и кнопка.
struct InfoBlock {
    std::string color;        // red, green или blue
    std::string text;
    std::string buttonText;
    std::string buttonLink;   // только веб и Telegram, иначе пусто
    bool empty() const { return text.empty(); }
};

struct Info {
    std::string title;        // profile-title
    std::string announce;     // announce
    std::string supportUrl;   // support-url
    std::string webPageUrl;   // profile-web-page-url
    int updateHours = 0;      // profile-update-interval
    long long upload = 0;     // subscription-userinfo
    long long download = 0;
    long long total = 0;
    long long expireAt = 0;   // секунды, как в заголовке
    // Запасной адрес: если основной не ответил. Не меняет основной.
    std::string fallbackUrl;  // fallback-url
    // Новый адрес подписки насовсем (new-url или new-domain): старый домен заблокировали.
    std::string newUrl;
    std::string renewUrl;     // sub-expire-button-link: кнопка "Продлить"
    InfoBlock info;           // sub-info-*
};

// Строки "#имя: значение" из тела. Имена в нижнем регистре. Тело может быть и в base64.
std::map<std::string, std::string> bodyParams(const std::string& body);

// headers — имена в нижнем регистре. Заголовок главнее строки в теле.
// currentUrl нужен, чтобы собрать адрес из new-domain и не дать адресу стать хуже:
// с https подписку на http не переносим.
Info parse(const std::map<std::string, std::string>& headers, const std::string& body, const std::string& currentUrl);

// Текст из заголовка: как есть или "base64:..." (так панели передают кириллицу).
std::string decodeText(const std::string& value);

// Адрес подписки, на который можно перейти из currentUrl: http(s), с хостом, без
// управляющих символов и не хуже по защищённости. Пусто — нельзя.
std::string safeUrl(const std::string& candidate, const std::string& currentUrl);

} // namespace provider
