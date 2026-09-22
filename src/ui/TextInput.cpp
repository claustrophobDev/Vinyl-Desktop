#include "ui/TextInput.h"

#include <algorithm>

#include "ui/Clipboard.h"

namespace {
// полпериода мигания каретки, как в системных полях
const ULONGLONG kBlinkMs = 530;
}

void TextInput::open(const std::wstring& value, size_t limit, bool singleLine) {
    value_ = value;
    limit_ = limit;
    singleLine_ = singleLine;
    active_ = true;
    revision_++;
    // как в обычном поле: открыли - весь текст выделен, первый же символ его заменит
    state_.caret = value_.size();
    state_.selFrom = 0;
    state_.selTo = value_.size();
    state_.scrollX = 0.f;
    state_.caretOn = true;
    caretSince_ = GetTickCount64();
}

void TextInput::close() {
    value_.clear();
    state_ = w::FieldEdit{};
    active_ = false;
    revision_++;
}

bool TextInput::blink(ULONGLONG nowMs) {
    if (!active_) return false;
    const bool on = ((nowMs - caretSince_) / kBlinkMs) % 2 == 0;
    if (on == state_.caretOn) return false;
    state_.caretOn = on;
    return true;
}

void TextInput::wake(ULONGLONG nowMs) {
    caretSince_ = nowMs;
    state_.caretOn = true;
}

void TextInput::dropSelection() {
    state_.selFrom = state_.selTo = state_.caret;
}

void TextInput::deleteSelection() {
    if (state_.selTo <= state_.selFrom) return;
    value_.erase(state_.selFrom, state_.selTo - state_.selFrom);
    state_.caret = state_.selFrom;
    dropSelection();
    revision_++;
}

void TextInput::insert(const std::wstring& piece) {
    deleteSelection();
    // Лимит проверяем после снятия выделения: замена выделенного куска на такой же
    // длины не должна упираться в потолок.
    if (value_.size() + piece.size() > limit_) return;
    value_.insert(state_.caret, piece);
    state_.caret += piece.size();
    dropSelection();
    revision_++;
}

void TextInput::moveCaret(int delta, bool select) {
    const size_t before = state_.caret;
    if (delta < 0) state_.caret = state_.caret >= size_t(-delta) ? state_.caret + delta : 0;
    else state_.caret = std::min(value_.size(), state_.caret + size_t(delta));

    if (!select) {
        dropSelection();
        return;
    }
    // тянем выделение от того края, который не двигается
    size_t anchor = before == state_.selFrom ? state_.selTo : state_.selFrom;
    if (state_.selTo <= state_.selFrom) anchor = before;
    state_.selFrom = std::min(anchor, state_.caret);
    state_.selTo = std::max(anchor, state_.caret);
}

void TextInput::selectAll() {
    state_.selFrom = 0;
    state_.selTo = value_.size();
    state_.caret = value_.size();
}

void TextInput::placeCaret(size_t position) {
    state_.caret = std::min(position, value_.size());
    dropSelection();
}

TextInput::Key TextInput::key(WPARAM virtualKey, bool ctrl, bool shift, HWND owner) {
    if (!active_) return Key::Ignored;
    wake(GetTickCount64());

    switch (virtualKey) {
    case VK_RETURN: return Key::Commit;
    case VK_ESCAPE: return Key::Cancel;
    case VK_LEFT: moveCaret(-1, shift); return Key::Handled;
    case VK_RIGHT: moveCaret(1, shift); return Key::Handled;
    case VK_HOME: moveCaret(-(int)state_.caret, shift); return Key::Handled;
    case VK_END: moveCaret((int)(value_.size() - state_.caret), shift); return Key::Handled;

    case VK_BACK:
        if (state_.selTo > state_.selFrom) deleteSelection();
        else if (state_.caret > 0) {
            value_.erase(state_.caret - 1, 1);
            state_.caret--;
            dropSelection();
            revision_++;
        }
        return Key::Handled;

    case VK_DELETE:
        if (state_.selTo > state_.selFrom) deleteSelection();
        else if (state_.caret < value_.size()) {
            value_.erase(state_.caret, 1);
            revision_++;
        }
        return Key::Handled;

    case 'A':
        if (!ctrl) return Key::Ignored;
        selectAll();
        return Key::Handled;

    case 'C':
    case 'X': {
        if (!ctrl) return Key::Ignored;
        if (state_.selTo <= state_.selFrom) return Key::Handled;
        clip::put(owner, value_.substr(state_.selFrom, state_.selTo - state_.selFrom));
        // Режем в любом случае: если буфер занят чужой программой, оставить текст на
        // месте хуже - пользователь нажмет еще раз и решит, что клавиша не работает.
        if (virtualKey == 'X') deleteSelection();
        return Key::Handled;
    }

    case 'V': {
        if (!ctrl) return Key::Ignored;
        std::wstring piece = clip::get(owner);
        if (singleLine_) {
            for (wchar_t& c : piece) {
                if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
            }
        }
        insert(piece);
        return Key::Handled;
    }

    default: return Key::Ignored;
    }
}
