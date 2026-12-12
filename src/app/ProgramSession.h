#pragma once

#include <windows.h>
#include <string>

bool isExecutablePath(const std::wstring& path);

class ProgramSession {
public:
    enum class State { Running, Exited, Unknown };

    ProgramSession() = default;
    ~ProgramSession();
    ProgramSession(const ProgramSession&) = delete;
    ProgramSession& operator=(const ProgramSession&) = delete;

    DWORD launch(const std::wstring& path);
    State state() const;
    void reset();

private:
    HANDLE job_ = nullptr;
};
