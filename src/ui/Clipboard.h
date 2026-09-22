#pragma once

#include <windows.h>

#include <string>

// Буфер обмена. Он один на всю систему и его может держать кто угодно,
// поэтому каждый вызов может ничего не сделать — это нормально, не ошибка.
namespace clip {

// Пустая строка, если буфер занят или в нем лежит не текст.
std::wstring get(HWND owner);

// false, если положить не вышло: вызывающий решает, говорить об этом или молчать.
bool put(HWND owner, const std::wstring& text);

} // namespace clip
