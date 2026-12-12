#include "app/Install.h"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <winsvc.h>
#include <winver.h>

#include <memory>
#include <type_traits>
#include <vector>

#include "app/Elevation.h"
#include "app/Paths.h"

namespace install {
namespace {

const wchar_t* const kService = L"VinylDeck";
const wchar_t* const kImage = L"\\SystemRoot\\System32\\drivers\\VinylDeck.sys";

using Service = std::unique_ptr<std::remove_pointer_t<SC_HANDLE>, decltype(&CloseServiceHandle)>;

std::wstring payload() {
    return paths::exeDir() + L"\\core\\VinylDeck.sys";
}

bool exists(const std::wstring& file) {
    const DWORD attributes = GetFileAttributesW(file.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool verified(const std::wstring& path) {
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    if (size == 0) return false;
    std::vector<unsigned char> info(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, info.data())) return false;

    void* fixed = nullptr;
    UINT fixedSize = 0;
    if (!VerQueryValueW(info.data(), L"\\", &fixed, &fixedSize) || fixedSize < sizeof(VS_FIXEDFILEINFO)) return false;
    if (static_cast<const VS_FIXEDFILEINFO*>(fixed)->dwFileType != VFT_DRV) return false;

    void* filename = nullptr;
    UINT characters = 0;
    if (!VerQueryValueW(info.data(), L"\\StringFileInfo\\040904b0\\OriginalFilename", &filename, &characters) ||
        characters != sizeof(L"VinylDeck.sys") / sizeof(wchar_t)) return false;
    return std::wstring(static_cast<const wchar_t*>(filename), characters - 1) == L"VinylDeck.sys" &&
           signatureStatus(path) == ERROR_SUCCESS;
}

bool ready(SC_HANDLE manager) {
    Service service(OpenServiceW(manager, kService, SERVICE_QUERY_STATUS), CloseServiceHandle);
    SERVICE_STATUS status{};
    if (!service || !QueryServiceStatus(service.get(), &status) ||
        status.dwServiceType != SERVICE_KERNEL_DRIVER || status.dwCurrentState != SERVICE_RUNNING) return false;
    DWORD startType = 0;
    DWORD size = sizeof(startType);
    return RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\VinylDeck", L"Start",
                        RRF_RT_REG_DWORD, nullptr, &startType, &size) == ERROR_SUCCESS &&
           startType == SERVICE_AUTO_START;
}

bool ownService(SC_HANDLE service, const std::wstring& path) {
    DWORD size = 0;
    QueryServiceConfigW(service, nullptr, 0, &size);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) return false;
    std::vector<unsigned char> data(size);
    auto* config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(data.data());
    if (!QueryServiceConfigW(service, config, size, &size)) return false;
    return config->dwServiceType == SERVICE_KERNEL_DRIVER &&
           (_wcsicmp(config->lpBinaryPathName, kImage) == 0 ||
            _wcsicmp(config->lpBinaryPathName, L"System32\\drivers\\VinylDeck.sys") == 0 ||
            _wcsicmp(config->lpBinaryPathName, path.c_str()) == 0);
}

bool installDriver(const std::wstring& source) {
    Service manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE), CloseServiceHandle);
    wchar_t system[MAX_PATH]{};
    const UINT length = GetSystemDirectoryW(system, MAX_PATH);
    if (!manager || length == 0 || length >= MAX_PATH) return false;

    const std::wstring target = std::wstring(system) + L"\\drivers\\VinylDeck.sys";
    const DWORD access = SERVICE_QUERY_CONFIG | SERVICE_START | SERVICE_CHANGE_CONFIG | DELETE;
    Service service(OpenServiceW(manager.get(), kService, access), CloseServiceHandle);
    const DWORD openError = service ? ERROR_SUCCESS : GetLastError();
    if (service ? !ownService(service.get(), target) : openError != ERROR_SERVICE_DOES_NOT_EXIST) return false;
    if (!exists(target) && !CopyFileW(source.c_str(), target.c_str(), TRUE) && GetLastError() != ERROR_FILE_EXISTS) {
        return false;
    }
    if (!verified(target)) return false;
    const bool created = !service;
    if (created) {
        service.reset(CreateServiceW(manager.get(), kService, L"Vinyl Deck", access, SERVICE_KERNEL_DRIVER,
                                     SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL, kImage,
                                     nullptr, nullptr, nullptr, nullptr, nullptr));
        if (!service) return false;
    }

    // Автозапуск прописываем только после того, как ядро приняло драйвер.
    if (!StartServiceW(service.get(), 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) {
        if (created) DeleteService(service.get());
        return false;
    }
    return ChangeServiceConfigW(service.get(), SERVICE_NO_CHANGE, SERVICE_AUTO_START, SERVICE_NO_CHANGE,
                                nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr) != 0;
}

bool launch(const wchar_t* verb, const wchar_t* args) {
    const std::wstring exe = paths::exePath();
    SHELLEXECUTEINFOW call = {};
    call.cbSize = sizeof(call);
    call.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    call.lpVerb = verb;
    call.lpFile = exe.c_str();
    call.lpParameters = args;
    call.nShow = SW_HIDE;
    return ShellExecuteExW(&call) != 0;
}

} // namespace

void launchDeckSetup(bool interactive) {
    if (exists(payload())) launch(nullptr, interactive ? L"--deck-setup --deck-prompt" : L"--deck-setup");
}

int deckSetup(bool interactive) {
    const std::wstring source = payload();
    if (!exists(source)) return 0;
    if (!verified(source)) return 2;
    Service manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT), CloseServiceHandle);
    if (manager && ready(manager.get())) return 0;
    if (elevation::isElevated()) return installDriver(source) ? 0 : 1;
    if (!interactive) return 0;

    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool launched = launch(L"runas", L"--deck-setup");
    if (SUCCEEDED(com)) CoUninitialize();
    return launched ? 0 : 1;
}

} // namespace install
