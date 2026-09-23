#include "vpn/TrafficGuard.h"

#include <windows.h>
#include <fwpmu.h>
#include <shlwapi.h>

#include <array>
#include <utility>

namespace trafficguard {

std::vector<Filter> policy(uint64_t allowedLuid) {
    std::vector<Filter> filters;
    for (Layer layer : {Layer::ConnectV4, Layer::ConnectV6, Layer::ReceiveV4, Layer::ReceiveV6}) {
        for (Application app : {Application::Other, Application::Unknown}) {
            if (allowedLuid == 0) {
                filters.push_back({layer, app, Interface::Any, 0});
            } else {
                filters.push_back({layer, app, Interface::Other, allowedLuid});
                filters.push_back({layer, app, Interface::Unknown, allowedLuid});
            }
        }
    }
    return filters;
}

bool matches(const Filter& filter, const Flow& flow) {
    if (filter.layer != flow.layer || flow.loopback) return false;
    const bool appMatches = filter.application == Application::Unknown
        ? !flow.coreApplication.has_value()
        : flow.coreApplication.has_value() && !*flow.coreApplication;
    if (!appMatches) return false;
    switch (filter.networkInterface) {
    case Interface::Any: return true;
    case Interface::Other: return flow.localInterface.has_value() && *flow.localInterface != filter.allowedLuid;
    case Interface::Unknown: return !flow.localInterface.has_value();
    }
    return false;
}

namespace {

bool fail(std::string& error, const char* operation, DWORD code) {
    // Не включаем путь программы и сведения о сети в сообщения об ошибках.
    error = std::string("WFP: ") + operation + " (код " + std::to_string(code) + ")";
    return false;
}

const GUID& layerKey(Layer layer) {
    switch (layer) {
    case Layer::ConnectV4: return FWPM_LAYER_ALE_AUTH_CONNECT_V4;
    case Layer::ConnectV6: return FWPM_LAYER_ALE_AUTH_CONNECT_V6;
    case Layer::ReceiveV4: return FWPM_LAYER_ALE_AUTH_RECV_ACCEPT_V4;
    case Layer::ReceiveV6: return FWPM_LAYER_ALE_AUTH_RECV_ACCEPT_V6;
    }
    return FWPM_LAYER_ALE_AUTH_CONNECT_V4;
}

class Transaction {
public:
    explicit Transaction(HANDLE engine) : engine_(engine) {}
    ~Transaction() { if (started_) FwpmTransactionAbort0(engine_); }
    DWORD begin() {
        DWORD result = FwpmTransactionBegin0(engine_, 0);
        started_ = result == ERROR_SUCCESS;
        return result;
    }
    DWORD commit() {
        DWORD result = FwpmTransactionCommit0(engine_);
        if (result == ERROR_SUCCESS) started_ = false;
        return result;
    }
    DWORD abort() {
        DWORD result = FwpmTransactionAbort0(engine_);
        if (result == ERROR_SUCCESS) started_ = false;
        return result;
    }
private:
    HANDLE engine_;
    bool started_ = false;
};

class WindowsBackend final : public Backend {
public:
    ~WindowsBackend() override {
        std::string ignored;
        close(ignored);
    }

    bool open(const std::wstring& corePath, std::string& error) override {
        if (engine_) { error = "WFP: предыдущая сессия ещё открыта"; return false; }
        if (corePath.empty() || corePath.find(L'\0') != std::wstring::npos || PathIsRelativeW(corePath.c_str())) {
            error = "WFP: нужен абсолютный путь к ядру";
            return false;
        }
        DWORD attributes = GetFileAttributesW(corePath.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            error = "WFP: исполняемый файл ядра не найден";
            return false;
        }
        DWORD result = FwpmGetAppIdFromFileName0(corePath.c_str(), &appId_);
        if (result != ERROR_SUCCESS) return fail(error, "идентификация ядра", result);
        HRESULT guidResult = CoCreateGuid(&subLayer_);
        if (FAILED(guidResult)) {
            releaseAppId();
            return fail(error, "создание идентификатора сессии", static_cast<DWORD>(guidResult));
        }
        FWPM_SESSION0 session{};
        session.displayData.name = const_cast<wchar_t*>(L"Vinyl traffic guard");
        session.flags = FWPM_SESSION_FLAG_DYNAMIC;
        session.txnWaitTimeoutInMSec = 3000;
        result = FwpmEngineOpen0(nullptr, RPC_C_AUTHN_WINNT, nullptr, &session, &engine_);
        if (result != ERROR_SUCCESS) {
            engine_ = nullptr;
            releaseAppId();
            return fail(error, "открытие защитной сессии", result);
        }
        return true;
    }

    bool replace(const std::vector<Filter>& filters, std::string& error) override {
        if (!engine_ || !appId_ || filters.empty()) {
            error = "WFP: защитная сессия не готова";
            return false;
        }
        // Выделения памяти выполняем до транзакции: после commit не должно быть
        // исключений между установкой фильтров и сохранением их идентификаторов.
        std::vector<UINT64> nextIds(filters.size());
        Transaction transaction(engine_);
        DWORD result = transaction.begin();
        if (result != ERROR_SUCCESS) return fail(error, "начало изменения правил", result);
        if (!stage(filters, nextIds, error)) return false;
        result = transaction.commit();
        if (result != ERROR_SUCCESS) return fail(error, "применение защитных правил", result);
        filterIds_.swap(nextIds);
        subLayerAdded_ = true;
        return true;
    }

    bool validate(std::string& error) {
        // Только новая сессия. Проверяем и блокирующий набор, и условия TUN-набора.
        // LUID фиктивный: этот тест не ищет адаптеры и ни при каких условиях
        // не применяет фильтры. Принятие условий BFE не доказывает их поведение.
        if (!engine_ || !appId_ || subLayerAdded_ || !filterIds_.empty()) {
            error = "WFP: проверке нужна отдельная пустая сессия";
            return false;
        }
        auto filters = policy(0);
        const auto tunFilters = policy(1);
        filters.insert(filters.end(), tunFilters.begin(), tunFilters.end());
        std::vector<UINT64> stagedIds(filters.size());
        Transaction transaction(engine_);
        DWORD result = transaction.begin();
        if (result != ERROR_SUCCESS) return fail(error, "начало проверочной транзакции", result);
        if (!stage(filters, stagedIds, error)) return false;
        result = transaction.abort();
        if (result != ERROR_SUCCESS) return fail(error, "отмена проверочной транзакции", result);
        return true;
    }

private:
    // Общая сборка условий для реальной защиты и ручной проверки: здесь нет commit.
    bool stage(const std::vector<Filter>& filters, std::vector<UINT64>& nextIds, std::string& error) {
        DWORD result = ERROR_SUCCESS;
        if (!subLayerAdded_) {
            FWPM_SUBLAYER0 subLayer{};
            subLayer.subLayerKey = subLayer_;
            subLayer.displayData.name = const_cast<wchar_t*>(L"Vinyl traffic guard");
            // BLOCK на собственном слое не создаёт разрешений и не изменяет чужие правила.
            subLayer.weight = 0xFFFF;
            result = FwpmSubLayerAdd0(engine_, &subLayer, nullptr);
            if (result != ERROR_SUCCESS) return fail(error, "добавление защитного слоя", result);
        }
        for (UINT64 id : filterIds_) {
            result = FwpmFilterDeleteById0(engine_, id);
            if (result != ERROR_SUCCESS) return fail(error, "замена старого правила", result);
        }
        for (size_t index = 0; index < filters.size(); ++index) {
            const Filter& spec = filters[index];
            std::array<FWPM_FILTER_CONDITION0, 3> conditions{};
            auto& app = conditions[0];
            app.fieldKey = FWPM_CONDITION_ALE_APP_ID;
            app.matchType = spec.application == Application::Unknown ? FWP_MATCH_EQUAL : FWP_MATCH_NOT_EQUAL;
            app.conditionValue.type = spec.application == Application::Unknown ? FWP_EMPTY : FWP_BYTE_BLOB_TYPE;
            if (spec.application == Application::Other) app.conditionValue.byteBlob = appId_;

            auto& flags = conditions[1];
            flags.fieldKey = FWPM_CONDITION_FLAGS;
            flags.matchType = FWP_MATCH_FLAGS_NONE_SET;
            flags.conditionValue.type = FWP_UINT32;
            flags.conditionValue.uint32 = FWP_CONDITION_FLAG_IS_LOOPBACK;

            UINT64 luid = spec.allowedLuid;
            UINT32 count = 2;
            if (spec.networkInterface != Interface::Any) {
                auto& adapter = conditions[2];
                adapter.fieldKey = FWPM_CONDITION_IP_LOCAL_INTERFACE;
                adapter.matchType = spec.networkInterface == Interface::Unknown ? FWP_MATCH_EQUAL : FWP_MATCH_NOT_EQUAL;
                adapter.conditionValue.type = spec.networkInterface == Interface::Unknown ? FWP_EMPTY : FWP_UINT64;
                if (spec.networkInterface == Interface::Other) adapter.conditionValue.uint64 = &luid;
                count = 3;
            }
            // Unknown-поля требуют отдельных фильтров: условия на один fieldKey
            // внутри одного фильтра могут объединяться OR, что расширило бы исключения.
            // ALE reauthorization: https://learn.microsoft.com/en-us/windows/win32/fwp/ale-re-authorization
            FWPM_FILTER0 filter{};
            filter.displayData.name = const_cast<wchar_t*>(L"Vinyl: block outside tunnel");
            filter.layerKey = layerKey(spec.layer);
            filter.subLayerKey = subLayer_;
            filter.action.type = FWP_ACTION_BLOCK;
            filter.weight.type = FWP_EMPTY;
            filter.numFilterConditions = count;
            filter.filterCondition = conditions.data();
            result = FwpmFilterAdd0(engine_, &filter, nullptr, &nextIds[index]);
            if (result != ERROR_SUCCESS) return fail(error, "добавление защитного правила", result);
        }
        return true;
    }

public:
    bool verify(std::string& error) const override {
        if (!engine_ || filterIds_.empty()) { error = "WFP: защита не включена"; return false; }
        for (UINT64 id : filterIds_) {
            FWPM_FILTER0* filter = nullptr;
            DWORD result = FwpmFilterGetById0(engine_, id, &filter);
            if (result != ERROR_SUCCESS) return fail(error, "проверка защитного правила", result);
            bool valid = filter && IsEqualGUID(filter->subLayerKey, subLayer_) && filter->action.type == FWP_ACTION_BLOCK;
            if (filter) FwpmFreeMemory0(reinterpret_cast<void**>(&filter));
            if (!valid) { error = "WFP: защитное правило отсутствует или изменено"; return false; }
        }
        return true;
    }

    bool close(std::string& error) override {
        if (engine_) {
            DWORD result = FwpmEngineClose0(engine_);
            if (result != ERROR_SUCCESS) return fail(error, "закрытие защитной сессии", result);
            engine_ = nullptr;
        }
        // Закрытие dynamic session удаляет только созданные в ней объекты.
        filterIds_.clear();
        subLayerAdded_ = false;
        releaseAppId();
        return true;
    }

private:
    void releaseAppId() {
        if (appId_) FwpmFreeMemory0(reinterpret_cast<void**>(&appId_));
    }
    HANDLE engine_ = nullptr;
    FWP_BYTE_BLOB* appId_ = nullptr;
    GUID subLayer_{};
    bool subLayerAdded_ = false;
    std::vector<UINT64> filterIds_;
};

} // namespace

bool validatePolicy(const std::wstring& corePath, std::string& error) {
    error.clear();
    WindowsBackend backend;
    if (!backend.open(corePath, error)) return false;
    const bool valid = backend.validate(error);
    std::string closeError;
    if (!backend.close(closeError)) {
        if (!error.empty()) error += "; ";
        error += closeError;
        return false;
    }
    return valid;
}

} // namespace trafficguard

TrafficGuard::TrafficGuard() : TrafficGuard(std::make_unique<trafficguard::WindowsBackend>()) {}
TrafficGuard::TrafficGuard(std::unique_ptr<trafficguard::Backend> backend) : backend_(std::move(backend)) {}
TrafficGuard::~TrafficGuard() {
    std::string ignored;
    disarm(ignored);
}

bool TrafficGuard::arm(const std::wstring& corePath, std::string& error) {
    std::lock_guard lock(mutex_);
    error.clear();
    if (!backend_) { error = "WFP: защитный модуль недоступен"; return false; }
    if (opened_) {
        if (!committed_ || CompareStringOrdinal(corePath_.c_str(), -1, corePath.c_str(), -1, TRUE) != CSTR_EQUAL) {
            error = "WFP: сначала закройте предыдущую защитную сессию";
            return false;
        }
        return replaceLocked(0, error);
    }
    if (!backend_->open(corePath, error)) return false;
    opened_ = true;
    corePath_ = corePath;
    if (replaceLocked(0, error)) return true;
    std::string closeError;
    if (backend_->close(closeError)) {
        opened_ = false;
        corePath_.clear();
    } else {
        error += "; " + closeError;
    }
    return false;
}

bool TrafficGuard::replaceLocked(uint64_t luid, std::string& error) {
    if (!backend_->replace(trafficguard::policy(luid), error)) return false;
    allowedLuid_ = luid;
    committed_ = true;
    return true;
}

bool TrafficGuard::allowInterface(uint64_t luid, std::string& error) {
    std::lock_guard lock(mutex_);
    error.clear();
    if (!committed_ || luid == 0) { error = "WFP: нет активной защиты или интерфейса TUN"; return false; }
    return replaceLocked(luid, error);
}

bool TrafficGuard::block(std::string& error) {
    std::lock_guard lock(mutex_);
    error.clear();
    if (!committed_) { error = "WFP: защита ещё не включена"; return false; }
    // Даже при LUID=0 выполняем транзакцию: она подтверждает BFE и запускает
    // reauthorization существующих потоков, в том числе после изменения маршрута.
    return replaceLocked(0, error);
}

bool TrafficGuard::disarm(std::string& error) {
    std::lock_guard lock(mutex_);
    error.clear();
    if (opened_ && !backend_->close(error)) return false;
    opened_ = false;
    committed_ = false;
    allowedLuid_ = 0;
    corePath_.clear();
    return true;
}

bool TrafficGuard::active() const {
    std::lock_guard lock(mutex_);
    std::string error;
    return committed_ && backend_->verify(error);
}

bool TrafficGuard::ownsSession() const {
    std::lock_guard lock(mutex_);
    return opened_;
}

uint64_t TrafficGuard::allowedInterface() const {
    std::lock_guard lock(mutex_);
    return allowedLuid_;
}
