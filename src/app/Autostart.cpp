#include "app/Autostart.h"

#define SECURITY_WIN32

#include <windows.h>
#include <comdef.h>
#include <security.h>
#include <taskschd.h>

#include <string>

#include "app/Log.h"
#include "app/Paths.h"

namespace autostart {
namespace {

// Раньше автозапуск жил в HKCU\...\Run. С манифестом requireAdministrator винда такую
// запись при входе просто пропускает: поднимать UAC за пользователя ей некогда, и галка
// в настройках врала. Теперь заводим задачу в планировщике — она умеет запускать с
// повышенными правами без вопросов. Старую запись по пути чистим.
const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t* kValueName = L"Vinyl";
const wchar_t* kTaskName = L"Vinyl";
const wchar_t* kTrayArg = L"--tray";

void removeRunValue() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return;
    RegDeleteValueW(key, kValueName);
    RegCloseKey(key);
}

// DOMAIN\user, планировщику нужно именно так
std::wstring currentUser() {
    ULONG size = 0;
    GetUserNameExW(NameSamCompatible, nullptr, &size);
    if (size > 1) {
        std::wstring name(size, L'\0');
        if (GetUserNameExW(NameSamCompatible, &name[0], &size)) {
            name.resize(size);
            return name;
        }
    }
    // на домашней машине без домена сойдет и так
    wchar_t machine[MAX_COMPUTERNAME_LENGTH + 1] = {};
    DWORD machineSize = (DWORD)(sizeof(machine) / sizeof(machine[0]));
    wchar_t user[256] = {};
    DWORD userSize = (DWORD)(sizeof(user) / sizeof(user[0]));
    if (!GetComputerNameW(machine, &machineSize) || !GetUserNameW(user, &userSize)) return std::wstring();
    return std::wstring(machine) + L"\\" + user;
}

std::wstring escapeXml(const std::wstring& text) {
    std::wstring out;
    out.reserve(text.size());
    for (wchar_t c : text) {
        if (c == L'&') out += L"&amp;";
        else if (c == L'<') out += L"&lt;";
        else if (c == L'>') out += L"&gt;";
        else if (c == L'"') out += L"&quot;";
        else out.push_back(c);
    }
    return out;
}

// Корневая папка планировщика. Обе ссылки освобождает вызывающий.
bool openRoot(ITaskService** service, ITaskFolder** root) {
    *service = nullptr;
    *root = nullptr;
    // com поднимает хозяин потока: в окне это wWinMain, в удалялке — она сама
    if (FAILED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                                IID_ITaskService, reinterpret_cast<void**>(service))) ||
        *service == nullptr) {
        return false;
    }
    VARIANT empty;
    VariantInit(&empty);
    if (FAILED((*service)->Connect(empty, empty, empty, empty)) ||
        FAILED((*service)->GetFolder(_bstr_t(L"\\"), root)) || *root == nullptr) {
        if (*root) (*root)->Release();
        *root = nullptr;
        (*service)->Release();
        *service = nullptr;
        return false;
    }
    return true;
}

std::wstring taskXml(const std::wstring& user) {
    const std::wstring exe = escapeXml(paths::exePath());
    const std::wstring dir = escapeXml(paths::exeDir());
    const std::wstring who = escapeXml(user);

    return std::wstring(
        L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
        L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
        L"  <RegistrationInfo>\r\n"
        L"    <Author>Vinyl</Author>\r\n"
        L"    <Description>Vinyl VPN starts with Windows</Description>\r\n"
        L"  </RegistrationInfo>\r\n"
        L"  <Triggers>\r\n"
        L"    <LogonTrigger>\r\n"
        L"      <Enabled>true</Enabled>\r\n"
        L"      <UserId>") + who + L"</UserId>\r\n"
        L"    </LogonTrigger>\r\n"
        L"  </Triggers>\r\n"
        L"  <Principals>\r\n"
        L"    <Principal id=\"Author\">\r\n"
        L"      <UserId>" + who + L"</UserId>\r\n"
        L"      <LogonType>InteractiveToken</LogonType>\r\n"
        L"      <RunLevel>HighestAvailable</RunLevel>\r\n"
        L"    </Principal>\r\n"
        L"  </Principals>\r\n"
        L"  <Settings>\r\n"
        L"    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>\r\n"
        // ноутбук на батарее — самый частый случай, запрещать тут нечего
        L"    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>\r\n"
        L"    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>\r\n"
        L"    <AllowHardTerminate>false</AllowHardTerminate>\r\n"
        L"    <StartWhenAvailable>false</StartWhenAvailable>\r\n"
        L"    <RunOnlyIfNetworkAvailable>false</RunOnlyIfNetworkAvailable>\r\n"
        L"    <IdleSettings>\r\n"
        L"      <StopOnIdleEnd>false</StopOnIdleEnd>\r\n"
        L"      <RestartOnIdle>false</RestartOnIdle>\r\n"
        L"    </IdleSettings>\r\n"
        L"    <AllowStartOnDemand>true</AllowStartOnDemand>\r\n"
        L"    <Enabled>true</Enabled>\r\n"
        L"    <Hidden>false</Hidden>\r\n"
        L"    <RunOnlyIfIdle>false</RunOnlyIfIdle>\r\n"
        L"    <WakeToRun>false</WakeToRun>\r\n"
        // программа живет в трее часами, ограничение по времени ее бы прибило
        L"    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>\r\n"
        L"    <Priority>7</Priority>\r\n"
        L"  </Settings>\r\n"
        L"  <Actions Context=\"Author\">\r\n"
        L"    <Exec>\r\n"
        L"      <Command>" + exe + L"</Command>\r\n"
        L"      <Arguments>" + kTrayArg + L"</Arguments>\r\n"
        L"      <WorkingDirectory>" + dir + L"</WorkingDirectory>\r\n"
        L"    </Exec>\r\n"
        L"  </Actions>\r\n"
        L"</Task>\r\n";
}

// на какой exe показывает уже заведенная задача, пусто если ее нет
std::wstring registeredTarget(ITaskFolder* root) {
    IRegisteredTask* task = nullptr;
    if (FAILED(root->GetTask(_bstr_t(kTaskName), &task)) || task == nullptr) return std::wstring();

    std::wstring path;
    ITaskDefinition* definition = nullptr;
    if (SUCCEEDED(task->get_Definition(&definition)) && definition) {
        IActionCollection* actions = nullptr;
        if (SUCCEEDED(definition->get_Actions(&actions)) && actions) {
            IAction* action = nullptr;
            if (SUCCEEDED(actions->get_Item(1, &action)) && action) {
                IExecAction* exec = nullptr;
                if (SUCCEEDED(action->QueryInterface(IID_IExecAction, reinterpret_cast<void**>(&exec))) &&
                    exec) {
                    BSTR command = nullptr;
                    if (SUCCEEDED(exec->get_Path(&command)) && command) {
                        path = command;
                        SysFreeString(command);
                    }
                    exec->Release();
                }
                action->Release();
            }
            actions->Release();
        }
        definition->Release();
    }
    task->Release();

    // планировщик отдает путь так, как его записали: мог остаться в кавычках
    if (path.size() > 1 && path.front() == L'"' && path.back() == L'"') {
        path = path.substr(1, path.size() - 2);
    }
    return path;
}

} // namespace

bool enabled() {
    ITaskService* service = nullptr;
    ITaskFolder* root = nullptr;
    if (!openRoot(&service, &root)) return false;

    const std::wstring target = registeredTarget(root);
    root->Release();
    service->Release();
    if (target.empty()) return false;

    // папку могли перенести, тогда задача уже не про нас
    return _wcsicmp(target.c_str(), paths::exePath().c_str()) == 0;
}

bool set(bool on) {
    // со старой записью в Run мы бы стартовали дважды, поэтому убираем ее в любом случае
    removeRunValue();

    ITaskService* service = nullptr;
    ITaskFolder* root = nullptr;
    if (!openRoot(&service, &root)) {
        applog::line("планировщик задач недоступен, автозапуск не настроить");
        return false;
    }

    bool ok = false;
    if (on) {
        const std::wstring user = currentUser();
        if (user.empty()) {
            applog::line("не удалось узнать имя пользователя для автозапуска");
        } else {
            VARIANT empty;
            VariantInit(&empty);
            VARIANT userId;
            VariantInit(&userId);
            userId.vt = VT_BSTR;
            userId.bstrVal = SysAllocString(user.c_str());

            IRegisteredTask* task = nullptr;
            const HRESULT hr = root->RegisterTask(_bstr_t(kTaskName), _bstr_t(taskXml(user).c_str()),
                                                  TASK_CREATE_OR_UPDATE, userId, empty,
                                                  TASK_LOGON_INTERACTIVE_TOKEN, empty, &task);
            if (SUCCEEDED(hr) && task) {
                task->Release();
                ok = true;
            } else {
                applog::line("не удалось завести задачу автозапуска, код " + std::to_string((long)hr));
            }
            VariantClear(&userId);
        }
    } else {
        const HRESULT hr = root->DeleteTask(_bstr_t(kTaskName), 0);
        // задачи и так нет — значит уже все как надо
        ok = SUCCEEDED(hr) || hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }

    root->Release();
    service->Release();
    return ok;
}

} // namespace autostart
