#include "app/Updater.h"

#include <bcrypt.h>
#include <wincrypt.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>
#include <vector>

#include "app/Install.h"
#include "app/Log.h"
#include "app/Paths.h"
#include "core/Text.h"
#include "net/Http.h"

namespace updater {
namespace {

namespace fs = std::filesystem;

// Потолок архива. Настоящий выпуск весит десятки мегабайт; сотни — повод не продолжать.
constexpr unsigned long long kMaxArchive = 256ull * 1024 * 1024;

fs::path updateDir() { return fs::path(paths::exeDir()) / L"update"; }
fs::path resultFile(const fs::path& appDir) { return appDir / L"update" / L"result.txt"; }

void writeResult(const fs::path& appDir, const std::string& value) {
    std::error_code error;
    fs::create_directories(appDir / L"update", error);
    std::ofstream out(resultFile(appDir), std::ios::binary | std::ios::trunc);
    out << value;
}

std::string hex(const unsigned char* bytes, size_t size) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) {
        out.push_back(digits[bytes[i] >> 4]);
        out.push_back(digits[bytes[i] & 15]);
    }
    return out;
}

// Отпечаток SHA-256 сертификата, которым подписан файл. Пусто — подписи нет.
std::string signerThumbprint(const std::wstring& path) {
    HCERTSTORE store = nullptr;
    HCRYPTMSG message = nullptr;
    if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE, path.c_str(), CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
                          CERT_QUERY_FORMAT_FLAG_BINARY, 0, nullptr, nullptr, nullptr, &store, &message, nullptr)) {
        return {};
    }
    std::string out;
    DWORD size = 0;
    if (CryptMsgGetParam(message, CMSG_SIGNER_INFO_PARAM, 0, nullptr, &size) && size > 0) {
        std::vector<BYTE> buffer(size);
        if (CryptMsgGetParam(message, CMSG_SIGNER_INFO_PARAM, 0, buffer.data(), &size)) {
            const auto* signer = reinterpret_cast<const CMSG_SIGNER_INFO*>(buffer.data());
            CERT_INFO wanted = {};
            wanted.Issuer = signer->Issuer;
            wanted.SerialNumber = signer->SerialNumber;
            PCCERT_CONTEXT cert = CertFindCertificateInStore(store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0,
                                                            CERT_FIND_SUBJECT_CERT, &wanted, nullptr);
            if (cert) {
                BYTE hash[32] = {};
                DWORD hashSize = sizeof(hash);
                if (CertGetCertificateContextProperty(cert, CERT_SHA256_HASH_PROP_ID, hash, &hashSize)) {
                    out = hex(hash, hashSize);
                }
                CertFreeCertificateContext(cert);
            }
        }
    }
    CryptMsgClose(message);
    CertCloseStore(store, 0);
    return out;
}

// Подпись цела: файл не меняли после подписи. Доверие к корню не требуем — сертификат
// самоподписанный. Его заменяет совпадение с сертификатом текущей версии.
bool signatureIntact(const std::wstring& path) {
    const long status = install::signatureStatus(path);
    return status == ERROR_SUCCESS || status == CERT_E_UNTRUSTEDROOT || status == CERT_E_CHAINING;
}

bool runHidden(const std::wstring& exe, const std::wstring& args, DWORD timeoutMs, const std::atomic<bool>* cancel) {
    std::wstring line = L"\"" + exe + L"\" " + args;
    std::vector<wchar_t> mutableLine(line.begin(), line.end());
    mutableLine.push_back(L'\0');
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe.c_str(), mutableLine.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &si, &pi)) return false;
    CloseHandle(pi.hThread);
    // ждём кусками: человек может закрыть программу посреди распаковки, и ждать
    // минуты до выхода он не должен
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    bool finished = false;
    while (!(cancel && cancel->load()) && GetTickCount64() < deadline) {
        if (WaitForSingleObject(pi.hProcess, 200) == WAIT_OBJECT_0) {
            finished = true;
            break;
        }
    }
    DWORD code = 1;
    if (finished) GetExitCodeProcess(pi.hProcess, &code);
    else TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hProcess);
    return finished && code == 0;
}

// Распаковка. Архив выпуска собирает Compress-Archive, и Expand-Archive читает его
// имена файлов так же, включая кириллицу. tar из Windows на этих именах спотыкается,
// поэтому он только запасной путь — для машин, где PowerShell урезан политиками.
bool extract(const fs::path& zip, const fs::path& into, const std::atomic<bool>* cancel = nullptr) {
    wchar_t system[MAX_PATH] = {};
    GetSystemDirectoryW(system, MAX_PATH);
    const std::wstring shell = std::wstring(system) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
    // одинарные кавычки внутри пути удваиваем: иначе строка PowerShell оборвётся
    auto quoted = [](std::wstring value) {
        for (size_t at = value.find(L'\''); at != std::wstring::npos; at = value.find(L'\'', at + 2)) value.insert(at, 1, L'\'');
        return L"'" + value + L"'";
    };
    if (runHidden(shell, L"-NoProfile -NonInteractive -ExecutionPolicy Bypass -Command \"Expand-Archive -LiteralPath " +
                         quoted(zip.wstring()) + L" -DestinationPath " + quoted(into.wstring()) + L" -Force\"", 180000, cancel)) {
        return true;
    }
    if (cancel && cancel->load()) return false;
    const std::wstring tar = std::wstring(system) + L"\\tar.exe";
    return GetFileAttributesW(tar.c_str()) != INVALID_FILE_ATTRIBUTES &&
           runHidden(tar, L"-xf \"" + zip.wstring() + L"\" -C \"" + into.wstring() + L"\"", 120000, cancel);
}

bool retry(const std::function<bool()>& action) {
    // антивирус и индексатор держат свежие файлы по паре сотен миллисекунд
    for (int attempt = 0; attempt < 24; ++attempt) {
        if (action()) return true;
        Sleep(250);
    }
    return false;
}

void launch(const fs::path& exe, const std::wstring& args) {
    std::wstring line = L"\"" + exe.wstring() + L"\"" + (args.empty() ? L"" : L" " + args);
    std::vector<wchar_t> mutableLine(line.begin(), line.end());
    mutableLine.push_back(L'\0');
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(exe.c_str(), mutableLine.data(), nullptr, nullptr, FALSE, 0, nullptr,
                       exe.parent_path().c_str(), &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

} // namespace

std::string sha256File(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::string out;
    if (BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) &&
        BCRYPT_SUCCESS(BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0))) {
        std::vector<unsigned char> buffer(256 * 1024);
        bool ok = true;
        for (;;) {
            DWORD read = 0;
            // Ошибка чтения не означает, что дошли до конца скачанного архива.
            if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) {
                ok = false;
                break;
            }
            if (read == 0) break;
            if (!BCRYPT_SUCCESS(BCryptHashData(hash, buffer.data(), read, 0))) { ok = false; break; }
        }
        unsigned char digest[32] = {};
        if (ok && BCRYPT_SUCCESS(BCryptFinishHash(hash, digest, sizeof(digest), 0))) out = hex(digest, sizeof(digest));
    }
    if (hash) BCryptDestroyHash(hash);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    CloseHandle(file);
    return out;
}

std::string expectedHash(const std::string& sums, const std::string& archiveName) {
    // формат sha256sum: "<64 hex>  <имя>", имя сравниваем целиком
    for (std::string line : text::split(sums, '\n')) {
        line = text::trim(line);
        if (line.size() < 66) continue;
        const std::string hash = text::lower(line.substr(0, 64));
        std::string name = text::trim(line.substr(64));
        if (!name.empty() && name.front() == '*') name.erase(name.begin());
        if (name != archiveName) continue;
        if (hash.find_first_not_of("0123456789abcdef") != std::string::npos) return {};
        return hash;
    }
    return {};
}

Prepared prepare(const update::Info& info, const std::atomic<bool>* cancel, const std::function<void(int)>& progress) {
    Prepared out;
    if (!info.found || info.archiveUrl.empty()) {
        out.error = "Нет архива для этой версии Windows";
        return out;
    }
    if (info.sumsUrl.empty()) {
        // без сумм нечем проверить, что скачалось ровно то, что выложено
        out.error = "В выпуске нет контрольных сумм. Скачайте его со страницы выпуска";
        return out;
    }
    std::error_code error;
    const fs::path root = updateDir();
    fs::remove_all(root / L"staging", error);
    fs::create_directories(root / L"staging", error);
    if (error) {
        out.error = "Нет доступа к папке программы, обновить можно только вручную";
        return out;
    }

    const http::Response sums = http::get(info.sumsUrl, cancel, 20000);
    if (!sums.ok) {
        out.error = "Не удалось скачать контрольные суммы: " + sums.error;
        return out;
    }
    const std::string wanted = expectedHash(sums.body, info.archiveName);
    if (wanted.empty()) {
        out.error = "В файле контрольных сумм нет этого архива";
        return out;
    }

    const fs::path zip = root / text::wide(info.archiveName);
    const http::Response archive = http::download(info.archiveUrl, zip.wstring(), cancel, 15 * 60 * 1000, kMaxArchive,
        [&](unsigned long long done, unsigned long long total) {
            if (!total && info.archiveSize > 0) total = static_cast<unsigned long long>(info.archiveSize);
            if (total && progress) progress(static_cast<int>(std::min<unsigned long long>(100, done * 100 / total)));
        });
    if (!archive.ok) {
        out.error = archive.error.empty() ? "Архив не скачался" : archive.error;
        return out;
    }
    const std::string actual = sha256File(zip.wstring());
    if (actual.empty() || actual != wanted) {
        fs::remove(zip, error);
        applog::line("обновление: сумма архива не совпала, ждали " + wanted + ", вышло " + actual);
        out.error = "Скачанный архив не совпал с опубликованной суммой. Обновление отменено";
        return out;
    }
    if (!extract(zip, root / L"staging", cancel)) {
        out.error = "Не удалось распаковать архив";
        return out;
    }
    fs::remove(zip, error);

    // В архиве одна папка Vinyl-<версия>[-arm64], внутри vinyl.exe.
    fs::path staged;
    for (const auto& entry : fs::directory_iterator(root / L"staging", error)) {
        if (entry.is_directory() && fs::exists(entry.path() / L"vinyl.exe")) staged = entry.path();
    }
    if (staged.empty()) {
        out.error = "В архиве не оказалось программы";
        return out;
    }

    // Подпись: если текущая версия подписана, новая обязана быть подписана тем же
    // сертификатом и не изменена после подписи. Подменить такой архив можно только
    // вместе с ключом подписи, а не одним доступом к странице загрузок.
    const std::string current = signerThumbprint(paths::exePath());
    if (!current.empty()) {
        const std::wstring next = (staged / L"vinyl.exe").wstring();
        if (signerThumbprint(next) != current || !signatureIntact(next)) {
            applog::line("обновление: подпись нового vinyl.exe не совпала с текущей");
            out.error = "Подпись новой версии не совпала с подписью установленной. Обновление отменено";
            return out;
        }
    }
    out.ok = true;
    out.stagedDir = staged.wstring();
    applog::line("обновление " + info.version + " скачано и проверено");
    return out;
}

bool launchInstall(const std::wstring& stagedDir, bool reconnect) {
    const fs::path exe = fs::path(stagedDir) / L"vinyl.exe";
    std::wstring args = L"--apply-update \"" + paths::exeDir() + L"\" " + std::to_wstring(GetCurrentProcessId());
    if (reconnect) args += L" --connect";
    std::wstring line = L"\"" + exe.wstring() + L"\" " + args;
    std::vector<wchar_t> mutableLine(line.begin(), line.end());
    mutableLine.push_back(L'\0');
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe.c_str(), mutableLine.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        stagedDir.c_str(), &si, &pi)) {
        applog::line("обновление: установщик не запустился, ошибка " + std::to_string(GetLastError()));
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    applog::line("обновление: установщик запущен, выходим");
    return true;
}

bool extractArchive(const std::wstring& zip, const std::wstring& into) {
    return extract(zip, into);
}

int apply(const std::wstring& appDirText, DWORD waitPid, bool reconnect) {
    const fs::path app = appDirText;
    // Старая версия должна выйти целиком: её exe, ядро и драйвер заменяем мы.
    if (HANDLE previous = OpenProcess(SYNCHRONIZE, FALSE, waitPid)) {
        WaitForSingleObject(previous, 30000);
        CloseHandle(previous);
    }
    std::string failure;
    if (!replaceFiles(paths::exeDir(), app.wstring(), failure)) {
        writeResult(app, "fail:" + failure);
        launch(app / L"vinyl.exe", L"");
        return 1;
    }
    writeResult(app, std::string("ok:") + install::kVersion);
    launch(app / L"vinyl.exe", reconnect ? L"--connect" : L"");
    return 0;
}

bool replaceFiles(const std::wstring& stagedText, const std::wstring& appText, std::string& failure) {
    const fs::path staged = stagedText;
    const fs::path app = appText;
    std::error_code error;
    std::vector<fs::path> files;
    for (auto it = fs::recursive_directory_iterator(staged, error); !error && it != fs::recursive_directory_iterator(); it.increment(error)) {
        const fs::path rel = fs::relative(it->path(), staged, error);
        if (error) break;
        // Папка data — серверы и настройки человека. Её в архиве нет, но и если
        // появится, затирать её не будем.
        if (!rel.empty() && _wcsicmp(rel.begin()->c_str(), L"data") == 0) {
            if (it->is_directory()) it.disable_recursion_pending();
            continue;
        }
        if (it->is_regular_file()) files.push_back(rel);
    }
    if (error || files.empty()) {
        failure = "не удалось прочитать распакованную версию";
        return false;
    }

    const fs::path rollback = app / L"update" / L"rollback";
    fs::remove_all(rollback, error);
    std::vector<fs::path> moved, copied;
    failure.clear();
    for (const fs::path& rel : files) {
        const fs::path target = app / rel;
        fs::create_directories(target.parent_path(), error);
        if (fs::exists(target)) {
            fs::create_directories((rollback / rel).parent_path(), error);
            // Переименовать можно даже запущенный exe, поэтому прежний файл уезжает
            // в rollback целиком и при сбое возвращается на место.
            if (!retry([&] { return MoveFileExW(target.c_str(), (rollback / rel).c_str(), MOVEFILE_REPLACE_EXISTING) != 0; })) {
                failure = "файл занят: " + text::narrow(rel.wstring());
                break;
            }
            moved.push_back(rel);
        }
        if (!retry([&] { return CopyFileW((staged / rel).c_str(), target.c_str(), FALSE) != 0; })) {
            failure = "не удалось записать " + text::narrow(rel.wstring());
            break;
        }
        copied.push_back(rel);
    }

    if (!failure.empty()) {
        for (const fs::path& rel : copied) DeleteFileW((app / rel).c_str());
        for (const fs::path& rel : moved) MoveFileExW((rollback / rel).c_str(), (app / rel).c_str(), MOVEFILE_REPLACE_EXISTING);
        return false;
    }
    return true;
}

std::string takeResult() {
    const fs::path app = paths::exeDir();
    std::string value;
    {
        std::ifstream in(resultFile(app), std::ios::binary);
        if (in) {
            std::ostringstream buffer;
            buffer << in.rdbuf();
            value = text::trim(buffer.str());
        }
    }
    std::error_code error;
    if (!value.empty()) fs::remove(resultFile(app), error);
    // Остатки установки: распакованная версия и копия прежних файлов. Установщик может
    // ещё завершаться — что не удалилось сейчас, удалится при следующем запуске.
    if (fs::exists(updateDir(), error)) {
        fs::remove_all(updateDir() / L"staging", error);
        fs::remove_all(updateDir() / L"rollback", error);
    }
    return value;
}

} // namespace updater
