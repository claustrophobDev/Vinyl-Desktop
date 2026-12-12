#include "ui/views/SupportView.h"

#include <algorithm>
#include <array>

#include "core/Qr.h"
#include "core/Text.h"
#include "ui/Actions.h"
#include "ui/Clipboard.h"
#include "ui/Theme.h"

namespace {

using D2D1::Point2F;
using D2D1::RectF;

struct Asset {
    const wchar_t* name;
    const wchar_t* network;
    const wchar_t* mark;
    const wchar_t* address;
    UINT32 color;
    const wchar_t* walletHint = L"Отсканируйте QR-код в кошельке.";
};

constexpr std::array<Asset, SupportView::assetCount> assets{{
    {L"USDT", L"TRON (TRC-20)", L"₮", L"TZGsRCaE7EzV9W5fHCzBkQdTFFptFrQu2f", 0x7BD6BB},
    {L"BTC", L"Bitcoin", L"₿", L"bc1qp5uk8j3hld5024tu9va94js2ctggcteazn8dyd", 0xF5B371},
    {L"Gram", L"TON", L"◆", L"UQDxJ_QSF9M37dqFmeCrVungX_56NcqmGv2ij70qEBFlRqWm", 0xA8C6F0, L"Прежнее название монеты — Toncoin (TON)."},
}};

D2D1_COLOR_F copper() {
    return theme::active().atmosphere == theme::Atmosphere::Sakura ? theme::accentBright : theme::rgb(0xEDBC9C);
}

const qr::Code& codeFor(int assetIndex) {
    // В QR и буфере один адрес. Сеть и сумму человек выбирает в кошельке.
    static const auto codes = [] {
        std::array<qr::Code, SupportView::assetCount> result;
        for (size_t i = 0; i < assets.size(); ++i) result[i] = qr::encode(text::narrow(assets[i].address));
        return result;
    }();
    return codes[assetIndex];
}

void drawAsset(Ui& ui, D2D1_RECT_F row, int index, bool selected) {
    Painter& p = *ui.p;
    const auto& asset = assets[index];
    const int id = ActSupportAssetBase + index;
    const auto tint = theme::rgb(asset.color);
    const auto accent = copper();
    const float radius = p.dp(11.f);
    const auto fill = ui.isHot(id) ? theme::surfaceHover : theme::surfaceHigh;
    p.round(row, radius, selected ? w::mix(fill, accent, .10f) : fill);
    p.roundBorder(row, radius, selected ? accent : theme::stroke());
    const auto center = Point2F(row.left + p.dp(26.f), (row.top + row.bottom) * .5f);
    p.circle(center, p.dp(15.f), w::alpha(tint, .13f));
    p.text(asset.mark, Font::TitleMedium,
           RectF(center.x - p.dp(14.f), row.top, center.x + p.dp(14.f), row.bottom),
           tint, Align::Center, VAlign::Middle);
    const float textLeft = row.left + p.dp(48.f);
    p.text(asset.name, Font::LabelLarge, RectF(textLeft, row.top + p.dp(8.f), row.right - p.dp(8.f), row.top + p.dp(30.f)),
           theme::text, Align::Left, VAlign::Middle);
    p.text(asset.network, Font::LabelMedium, RectF(textLeft, row.top + p.dp(29.f), row.right - p.dp(8.f), row.bottom - p.dp(7.f)),
           selected ? accent : theme::textMuted, Align::Left, VAlign::Middle);
    ui.zone(row, id);
}

} // namespace

bool SupportView::isAction(int id) {
    return id == ActSupportClose || id == ActSupportCopy || (id >= ActSupportAssetBase && id < ActSupportAssetBase + assetCount);
}

void SupportView::open() {
    visible_ = true;
    selected_ = 0;
    copy_ = Copy::Ready;
}

void SupportView::click(int id, HWND owner) {
    if (!visible_) return;
    if (id == ActSupportClose || id == ActSupportBackdrop) {
        close();
    } else if (id == ActSupportCopy) {
        copy_ = clip::put(owner, assets[selected_].address) ? Copy::Done : Copy::Failed;
    } else if (id >= ActSupportAssetBase && id < ActSupportAssetBase + assetCount) {
        selected_ = id - ActSupportAssetBase;
        copy_ = Copy::Ready;
    }
}

void SupportView::drawButton(Ui& ui, D2D1_RECT_F bounds, bool compact) {
    Painter& p = *ui.p;
    const auto accent = copper();
    const float radius = p.dp(9.f);
    const bool hot = ui.isHot(ActSupport);
    p.round(bounds, radius, w::mix(hot ? theme::surfaceHover : theme::surface, accent, hot ? .17f : .07f));
    p.roundBorder(bounds, radius, w::alpha(accent, hot ? .64f : .30f));
    if (compact) {
        p.text(glyph::heart, Font::Icon, RectF(bounds.left, bounds.top + p.dp(2.f), bounds.right, bounds.bottom - p.dp(14.f)),
               accent, Align::Center, VAlign::Middle);
        p.text(L"Помочь", Font::LabelSmall, RectF(bounds.left, bounds.bottom - p.dp(17.f), bounds.right, bounds.bottom - p.dp(2.f)),
               accent, Align::Center, VAlign::Middle);
    } else {
        p.text(glyph::heart, Font::Icon, RectF(bounds.left + p.dp(12.f), bounds.top, bounds.left + p.dp(35.f), bounds.bottom),
               accent, Align::Center, VAlign::Middle);
        p.text(L"Поддержать", Font::LabelLarge, RectF(bounds.left + p.dp(46.f), bounds.top, bounds.right - p.dp(8.f), bounds.bottom),
               accent, Align::Left, VAlign::Middle);
    }
    ui.zone(bounds, ActSupport);
}

void SupportView::draw(Ui& ui, D2D1_RECT_F area) const {
    if (!visible_) return;
    Painter& p = *ui.p;
    const auto accent = copper();
    p.rect(area, w::alpha(theme::shade, .67f));
    ui.zone(area, ActSupportBackdrop);

    const float width = std::min(p.dp(564.f), area.right - area.left - p.dp(24.f));
    const float height = std::min(p.dp(406.f), area.bottom - area.top - p.dp(12.f));
    const float x = area.left + (area.right - area.left - width) * .5f;
    const float y = area.top + (area.bottom - area.top - height) * .5f;
    const auto panel = RectF(x, y, x + width, y + height);
    ui.zone(panel, ActSupportPanel);
    const float radius = p.dp(17.f);
    w::surface(p, panel, radius, w::mix(theme::surfaceTop, accent, .04f), theme::surface,
               w::alpha(accent, .20f), p.dp(22.f), .48f);

    const float left = panel.left + p.dp(24.f);
    const float right = panel.right - p.dp(24.f);
    const auto disc = Point2F(right - p.dp(60.f), y + p.dp(43.f));
    for (float groove : {23.f, 31.f, 39.f}) {
        p.arc(disc, p.dp(groove), 125.f, 160.f, w::alpha(accent, .16f), p.dp(1.f));
    }
    p.circle(disc, p.dp(13.f), w::alpha(accent, .12f));
    p.text(glyph::heart, Font::Icon,
           RectF(disc.x - p.dp(13.f), disc.y - p.dp(13.f), disc.x + p.dp(13.f), disc.y + p.dp(13.f)),
           accent, Align::Center, VAlign::Middle);
    p.text(L"Поддержать Vinyl", Font::Headline, RectF(left, y + p.dp(16.f), disc.x - p.dp(46.f), y + p.dp(51.f)),
           theme::text, Align::Left, VAlign::Middle);
    p.text(L"Добровольный перевод на развитие проекта", Font::BodyMedium,
           RectF(left, y + p.dp(51.f), disc.x - p.dp(44.f), y + p.dp(75.f)), theme::textSecond,
           Align::Left, VAlign::Middle);
    w::circleButton(ui, Point2F(right - p.dp(1.f), y + p.dp(26.f)), p.dp(15.f), glyph::close,
                    ActSupportClose, theme::textSecond, theme::surfaceHigh);

    const float gap = p.dp(8.f);
    const float tabWidth = (right - left - gap * (assetCount - 1)) / assetCount;
    for (int i = 0; i < assetCount; ++i) {
        const float tabLeft = left + i * (tabWidth + gap);
        drawAsset(ui, RectF(tabLeft, y + p.dp(88.f), tabLeft + tabWidth, y + p.dp(144.f)), i, i == selected_);
    }

    const float addressBottom = panel.bottom - p.dp(21.f);
    const float addressTop = addressBottom - p.dp(38.f);
    const float addressLabel = addressTop - p.dp(24.f);
    const float qrTop = y + p.dp(160.f);
    const float qrSize = std::min(p.dp(148.f), addressLabel - qrTop - p.dp(6.f));
    const float qrLeft = right - qrSize;
    const auto qrBox = RectF(qrLeft, qrTop, right, qrTop + qrSize);
    const auto& code = codeFor(selected_);
    p.round(qrBox, p.dp(10.f), theme::rgb(0xFFFFFF));
    p.qrCode(code.modules, code.size, w::inset(qrBox, p.dp(5.f), p.dp(5.f)));

    const auto& asset = assets[selected_];
    const float textRight = qrLeft - p.dp(14.f);
    p.text(L"Сеть перевода", Font::LabelMedium, RectF(left, qrTop, textRight, qrTop + p.dp(18.f)), theme::textMuted);
    p.text(asset.network, Font::TitleLarge, RectF(left, qrTop + p.dp(21.f), textRight, qrTop + p.dp(53.f)), theme::text);
    p.text(asset.walletHint, Font::BodyMedium, RectF(left, qrTop + p.dp(53.f), textRight, qrTop + p.dp(75.f)), theme::textSecond);

    const auto copyButton = RectF(left, qrTop + p.dp(83.f), left + p.dp(195.f), qrTop + p.dp(123.f));
    const auto buttonTone = copy_ == Copy::Done ? theme::success : accent;
    p.round(copyButton, p.dp(9.f), ui.isHot(ActSupportCopy) ? w::mix(buttonTone, theme::light, .18f) : buttonTone);
    p.text(copy_ == Copy::Done ? glyph::check : glyph::copy, Font::Icon,
           RectF(left + p.dp(12.f), copyButton.top, left + p.dp(34.f), copyButton.bottom),
           theme::backgroundDeep, Align::Center, VAlign::Middle);
    p.text(copy_ == Copy::Done ? L"Адрес скопирован" : L"Скопировать адрес", Font::LabelLarge,
           RectF(left + p.dp(43.f), copyButton.top, copyButton.right - p.dp(7.f), copyButton.bottom),
           theme::backgroundDeep, Align::Left, VAlign::Middle);
    ui.zone(copyButton, ActSupportCopy);
    if (copy_ == Copy::Failed) {
        p.text(L"Буфер занят. Попробуйте ещё раз.", Font::BodyMedium,
               RectF(left, copyButton.bottom + p.dp(2.f), textRight, addressLabel), theme::warning);
    }

    p.text(L"Адрес кошелька", Font::LabelMedium, RectF(left, addressLabel, right, addressTop - p.dp(4.f)),
           theme::textMuted);
    const auto addressBox = RectF(left, addressTop, right, addressBottom);
    p.round(addressBox, p.dp(8.f), theme::backgroundDeep);
    p.roundBorder(addressBox, p.dp(8.f), theme::stroke());
    p.text(asset.address, Font::BodyMedium, w::inset(addressBox, p.dp(12.f), 0.f),
           theme::text, Align::Left, VAlign::Middle);
}
