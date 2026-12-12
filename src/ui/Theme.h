#pragma once
#include <d2d1.h>

#include <string>

// Темы Vinyl. Цвет на экране берётся только отсюда, по имени токена: theme::accent,
// theme::surface и так далее. Каждое имя смотрит в активную палитру, поэтому новая
// кнопка, нарисованная токенами, сама выглядит правильно в любой теме. Тесты проверяют,
// что у каждой темы задан каждый токен и что текст читается на её поверхностях.
namespace theme {

inline D2D1_COLOR_F rgb(UINT32 hex, float a = 1.0f) {
    return D2D1::ColorF(hex, a);
}

enum Token : int {
    // Нейтральные поверхности отделяются яркостью, акцент остаётся у важных действий.
    Background, BackgroundDeep, Sidebar,
    Surface, SurfaceTop, SurfaceHigh, SurfaceHover,
    // Фирменный цвет темы и его оттенки. Primary — заливка кнопок, OnPrimary — текст на ней.
    Accent, AccentBright, AccentDeep, Primary, OnPrimary, AccentWarm, AccentCool,
    Text, TextSecond, TextMuted,
    HeroTop, HeroBottom, RecordLabelTop, RecordLabelBottom,
    // Маршрут мимо VPN. Свой оттенок, а не второй акцент: на экране трафика оба пути стоят
    // рядом и должны различаться с одного взгляда.
    Direct,
    Success, Warning, Danger,
    // кнопка закрытия окна под мышкой
    CloseTop, CloseBottom,
    // проигрыватель на главной: опорный диск, пластинка, тонарм
    PlatterTop, PlatterBottom, Vinyl, PivotTop, PivotBottom, ArmRest, Counterweight, ArmTube, Headshell, CapTop, CapBottom,
    // свет бликов и рамок, тьма теней
    Light, Shade,
    Count
};

enum class Atmosphere { None, Sakura };

struct Palette {
    const char* key = "";             // имя в настройках
    const wchar_t* title = L"";       // для человека
    const wchar_t* subtitle = L"";
    D2D1_COLOR_F colors[Count] = {};
    // прозрачность рамок, подсветки и бликов поверх поверхностей
    float stroke = 0.07f;
    float strokeStrong = 0.15f;
    float hover = 0.045f;
    float sheen = 0.11f;
    float shadow = 0.55f;
    Atmosphere atmosphere = Atmosphere::None;
};

// Все темы по порядку: первая — по умолчанию.
int paletteCount();
const Palette& palette(int index);
// Номер темы по имени из настроек; незнакомое имя — тема по умолчанию.
int indexOf(const std::string& key);

// Активная палитра. Её поля и видят имена ниже.
Palette& active();
// Сменить тему. false — такой нет, осталась прежняя.
bool apply(const std::string& key);
// Отключение движения сохраняет фон темы.
void setMotion(bool on);
bool motion();

inline const D2D1_COLOR_F& background     = active().colors[Background];
inline const D2D1_COLOR_F& backgroundDeep = active().colors[BackgroundDeep];
inline const D2D1_COLOR_F& sidebar        = active().colors[Sidebar];
inline const D2D1_COLOR_F& surface        = active().colors[Surface];
inline const D2D1_COLOR_F& surfaceTop     = active().colors[SurfaceTop];
inline const D2D1_COLOR_F& surfaceHigh    = active().colors[SurfaceHigh];
inline const D2D1_COLOR_F& surfaceHover   = active().colors[SurfaceHover];
inline const D2D1_COLOR_F& accent         = active().colors[Accent];
inline const D2D1_COLOR_F& accentBright   = active().colors[AccentBright];
inline const D2D1_COLOR_F& accentDeep     = active().colors[AccentDeep];
inline const D2D1_COLOR_F& primary        = active().colors[Primary];
inline const D2D1_COLOR_F& onPrimary      = active().colors[OnPrimary];
inline const D2D1_COLOR_F& accentWarm     = active().colors[AccentWarm];
inline const D2D1_COLOR_F& accentCool     = active().colors[AccentCool];
inline const D2D1_COLOR_F& text           = active().colors[Text];
inline const D2D1_COLOR_F& textSecond     = active().colors[TextSecond];
inline const D2D1_COLOR_F& textMuted      = active().colors[TextMuted];
inline const D2D1_COLOR_F& heroTop        = active().colors[HeroTop];
inline const D2D1_COLOR_F& heroBottom     = active().colors[HeroBottom];
inline const D2D1_COLOR_F& recordLabelTop = active().colors[RecordLabelTop];
inline const D2D1_COLOR_F& recordLabelBottom = active().colors[RecordLabelBottom];
inline const D2D1_COLOR_F& direct         = active().colors[Direct];
inline const D2D1_COLOR_F& success        = active().colors[Success];
inline const D2D1_COLOR_F& warning        = active().colors[Warning];
inline const D2D1_COLOR_F& danger         = active().colors[Danger];
inline const D2D1_COLOR_F& closeTop       = active().colors[CloseTop];
inline const D2D1_COLOR_F& closeBottom    = active().colors[CloseBottom];
inline const D2D1_COLOR_F& platterTop     = active().colors[PlatterTop];
inline const D2D1_COLOR_F& platterBottom  = active().colors[PlatterBottom];
inline const D2D1_COLOR_F& vinyl          = active().colors[Vinyl];
inline const D2D1_COLOR_F& pivotTop       = active().colors[PivotTop];
inline const D2D1_COLOR_F& pivotBottom    = active().colors[PivotBottom];
inline const D2D1_COLOR_F& armRest        = active().colors[ArmRest];
inline const D2D1_COLOR_F& counterweight  = active().colors[Counterweight];
inline const D2D1_COLOR_F& armTube        = active().colors[ArmTube];
inline const D2D1_COLOR_F& headshell      = active().colors[Headshell];
inline const D2D1_COLOR_F& capTop         = active().colors[CapTop];
inline const D2D1_COLOR_F& capBottom      = active().colors[CapBottom];
inline const D2D1_COLOR_F& light          = active().colors[Light];
inline const D2D1_COLOR_F& shade          = active().colors[Shade];

inline D2D1_COLOR_F withAlpha(const D2D1_COLOR_F& c, float a) { return D2D1::ColorF(c.r, c.g, c.b, a); }

// полупрозрачные, как Stroke/AccentSoft на телефоне
inline D2D1_COLOR_F stroke()       { return withAlpha(light, active().stroke); }
inline D2D1_COLOR_F strokeStrong() { return withAlpha(light, active().strokeStrong); }
inline D2D1_COLOR_F accentSoft()   { return withAlpha(accent, 0.10f); }
inline D2D1_COLOR_F hover()        { return withAlpha(light, active().hover); }

// Блик по верхнему краю и тень под низом. Вдвоем они и дают ощущение, что карточка
// лежит над фоном, а не нарисована на нем.
inline D2D1_COLOR_F sheen()        { return withAlpha(light, active().sheen); }
inline D2D1_COLOR_F sheenFade()    { return withAlpha(light, 0.f); }
inline D2D1_COLOR_F shadow()       { return withAlpha(shade, active().shadow); }

} // namespace theme
