#pragma once

#include <string>

namespace elevation {

bool isElevated();

// Запрашивает перезапуск через UAC. При успехе текущий процесс должен завершиться.
bool relaunch(const std::wstring& extraArgs);

void markRelaunched();
bool relaunched();

} // namespace elevation
