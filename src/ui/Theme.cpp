#include "ui/Theme.h"

namespace theme {
namespace {

void set(Palette& p, Token token, UINT32 hex, float a = 1.f) {
    p.colors[token] = D2D1::ColorF(hex, a);
}

// Графитовые поверхности и фиолетовые акценты.
Palette original() {
    Palette p;
    p.key = "original";
    p.title = L"Фиалка";
    p.subtitle = L"Графит и фиолетовый";
    set(p, Background, 0x18171C);
    set(p, BackgroundDeep, 0x101014);
    set(p, Sidebar, 0x101014);
    set(p, Surface, 0x1F1E24);
    set(p, SurfaceTop, 0x222129);
    set(p, SurfaceHigh, 0x2B2934);
    set(p, SurfaceHover, 0x35323F);
    set(p, Accent, 0xAE92FF);
    set(p, AccentBright, 0xD7C3FF);
    set(p, AccentDeep, 0x6630D8);
    // Насыщенная заливка и светлый текст сохраняют контраст кнопок.
    set(p, Primary, 0x7844E8);
    set(p, OnPrimary, 0xFFFFFF);
    // Отражения на виниле и второстепенные показатели.
    set(p, AccentWarm, 0xBF94FF);
    set(p, AccentCool, 0x9A9DA9);
    set(p, Text, 0xF4F2F6);
    set(p, TextSecond, 0xC9C6D0);
    set(p, TextMuted, 0xA9A5B2);
    set(p, HeroTop, 0x24232A);
    set(p, HeroBottom, 0x1E1D23);
    set(p, RecordLabelTop, 0x985DFF);
    set(p, RecordLabelBottom, 0x49277F);
    set(p, Direct, 0x5CC6F2);
    set(p, Success, 0x70E8AF);
    set(p, Warning, 0xFFB340);
    set(p, Danger, 0xFF5C7A);
    set(p, CloseTop, 0xFF4A63);
    set(p, CloseBottom, 0xD31432);
    set(p, PlatterTop, 0x2E2839);
    set(p, PlatterBottom, 0x100E16);
    set(p, Vinyl, 0x131217);
    set(p, PivotTop, 0x3B3449);
    set(p, PivotBottom, 0x15131C);
    set(p, ArmRest, 0x2A2533);
    set(p, Counterweight, 0x4A4358);
    set(p, ArmTube, 0x8E879B);
    set(p, Headshell, 0x2F2A39);
    set(p, CapTop, 0xB5AEC2);
    set(p, CapBottom, 0x4A4358);
    set(p, Light, 0xFFFFFF);
    set(p, Shade, 0x000000);
    return p;
}

Palette sakura() {
    Palette p;
    p.key = "sakura";
    p.title = L"Сакура";
    p.subtitle = L"Сад в лунном свете";
    set(p, Background, 0x15101F);
    set(p, BackgroundDeep, 0x0D0914);
    set(p, Sidebar, 0x181022);
    set(p, Surface, 0x21162C);
    set(p, SurfaceTop, 0x291B35);
    set(p, SurfaceHigh, 0x35233F);
    set(p, SurfaceHover, 0x442F50);
    set(p, Accent, 0xF1A3C1);
    set(p, AccentBright, 0xFFCCE0);
    set(p, AccentDeep, 0x8B3D64);
    set(p, Primary, 0xF0A1BC);
    set(p, OnPrimary, 0x280F22);
    set(p, AccentWarm, 0xF1B878);
    set(p, AccentCool, 0xAE9DDA);
    set(p, Text, 0xFFF2F7);
    set(p, TextSecond, 0xE4C9DA);
    set(p, TextMuted, 0xBEA5C2);
    set(p, HeroTop, 0x2E203D);
    set(p, HeroBottom, 0x170E22);
    set(p, RecordLabelTop, 0x81344E);
    set(p, RecordLabelBottom, 0x35112C);
    set(p, Direct, 0x96C9FC);
    set(p, Success, 0x95E6C4);
    set(p, Warning, 0xFFD19A);
    set(p, Danger, 0xFF84A3);
    set(p, CloseTop, 0xB84160);
    set(p, CloseBottom, 0x8D2345);
    set(p, PlatterTop, 0x624153);
    set(p, PlatterBottom, 0x1C1126);
    set(p, Vinyl, 0x110D19);
    set(p, PivotTop, 0x826050);
    set(p, PivotBottom, 0x271724);
    set(p, ArmRest, 0x473047);
    set(p, Counterweight, 0x875D57);
    set(p, ArmTube, 0xC9A782);
    set(p, Headshell, 0x572E46);
    set(p, CapTop, 0xF4D4A4);
    set(p, CapBottom, 0x90654F);
    set(p, Light, 0xFFF0E8);
    set(p, Shade, 0x09050F);
    p.stroke = .11f;
    p.strokeStrong = .22f;
    p.sheen = .14f;
    p.shadow = .64f;
    p.atmosphere = Atmosphere::Sakura;
    return p;
}

constexpr int kCount = 2;

const Palette& all(int index) {
    static const Palette list[] = { original(), sakura() };
    static_assert(sizeof(list) / sizeof(list[0]) == kCount, "kCount не совпадает со списком тем");
    return list[index];
}
bool gMotion = true;
} // namespace

int paletteCount() { return kCount; }

const Palette& palette(int index) {
    return all(index >= 0 && index < kCount ? index : 0);
}

int indexOf(const std::string& key) {
    for (int i = 0; i < kCount; ++i) {
        if (key == all(i).key) return i;
    }
    return 0;
}

Palette& active() {
    static Palette current = all(0);
    return current;
}

bool apply(const std::string& key) {
    for (int i = 0; i < kCount; ++i) {
        if (key == all(i).key) {
            active() = all(i);
            return true;
        }
    }
    return false;
}

void setMotion(bool on) { gMotion = on; }
bool motion() { return gMotion; }

} // namespace theme
