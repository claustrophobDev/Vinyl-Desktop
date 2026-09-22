#include "ui/Clipboard.h"

#include <cstring>

namespace clip {

std::wstring get(HWND owner) {
    if (!OpenClipboard(owner)) return std::wstring();
    std::wstring value;
    HANDLE data = GetClipboardData(CF_UNICODETEXT);
    if (data != nullptr) {
        const wchar_t* locked = (const wchar_t*)GlobalLock(data);
        if (locked != nullptr) {
            value = locked;
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
    return value;
}

bool put(HWND owner, const std::wstring& text) {
    if (!OpenClipboard(owner)) return false;
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    bool copied = false;
    if (memory != nullptr) {
        void* target = GlobalLock(memory);
        if (target != nullptr) {
            memcpy(target, text.c_str(), bytes);
            GlobalUnlock(memory);
            // после SetClipboardData память принадлежит системе, освобождать ее нельзя
            if (EmptyClipboard()) copied = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
        }
        if (!copied) GlobalFree(memory);
    }
    CloseClipboard();
    return copied;
}

} // namespace clip
