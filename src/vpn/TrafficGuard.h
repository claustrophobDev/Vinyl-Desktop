#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace trafficguard {

enum class Layer { ConnectV4, ConnectV6, ReceiveV4, ReceiveV6 };
enum class Application { Other, Unknown };
enum class Interface { Any, Other, Unknown };

// Все правила — BLOCK. Исключение не является PERMIT и не отменяет чужой firewall.
// Unknown — отдельное равенство FWP_EMPTY, а не сравнение пустого поля с числом.
struct Filter {
    Layer layer;
    Application application;
    Interface networkInterface;
    uint64_t allowedLuid = 0;
    bool operator==(const Filter&) const = default;
};

std::vector<Filter> policy(uint64_t allowedLuid);

// Чистая модель классификации для проверки границ политики без установки WFP.
// nullopt соответствует FWP_EMPTY; FLAGS доступен также при reauthorization.
struct Flow {
    Layer layer;
    bool loopback = false;
    std::optional<bool> coreApplication;
    std::optional<uint64_t> localInterface;
};
bool matches(const Filter& filter, const Flow& flow);

// Ручной admin smoke: пробует все production-условия в транзакции и отменяет её.
// Не вызывает commit, не запускает ядро и не подтверждает фактическую фильтрацию.
bool validatePolicy(const std::wstring& corePath, std::string& error);

// Граница с Windows позволяет тестировать отказы и жизненный цикл без доступа к BFE.
// replace обязан заменить весь набор атомарно: ошибка оставляет предыдущий набор.
class Backend {
public:
    virtual ~Backend() = default;
    virtual bool open(const std::wstring& corePath, std::string& error) = 0;
    virtual bool replace(const std::vector<Filter>& filters, std::string& error) = 0;
    virtual bool verify(std::string& error) const = 0;
    virtual bool close(std::string& error) = 0;
};

} // namespace trafficguard

// Сессия принадлежит Vinyl, поэтому смерть sing-box не снимает защиту.
// Динамические фильтры удаляются при закрытии сессии/процесса Vinyl или остановке BFE.
// Это не постоянная защита после сбоя самого клиента и не проверка отсутствия утечек.
class TrafficGuard {
public:
    TrafficGuard();
    explicit TrafficGuard(std::unique_ptr<trafficguard::Backend> backend);
    ~TrafficGuard();
    TrafficGuard(const TrafficGuard&) = delete;
    TrafficGuard& operator=(const TrafficGuard&) = delete;

    // Первый успешный commit блокирует внешнюю сеть, кроме процесса по этому пути.
    // Повторный arm с тем же путём атомарно возвращает состояние без TUN-исключения.
    bool arm(const std::wstring& corePath, std::string& error);
    // Вызывающий код обязан подтвердить, что LUID принадлежит именно его TUN.
    bool allowInterface(uint64_t luid, std::string& error);
    // Перед остановкой/повторным запуском ядра сначала убрать исключение старого TUN.
    bool block(std::string& error);
    // Только явное отключение или выход. Ошибка закрытия сохраняет состояние для retry.
    bool disarm(std::string& error);

    // Проверяет собственные фильтры в BFE. true не обещает победу над чужим hard permit.
    bool active() const;
    // Владение отделено от готовности: неудачный первый commit/close тоже требует cleanup.
    bool ownsSession() const;
    // Последний успешно committed LUID; ноль означает отсутствие TUN-исключения.
    uint64_t allowedInterface() const;

private:
    bool replaceLocked(uint64_t luid, std::string& error);
    mutable std::mutex mutex_;
    std::unique_ptr<trafficguard::Backend> backend_;
    std::wstring corePath_;
    bool opened_ = false;
    bool committed_ = false;
    uint64_t allowedLuid_ = 0;
};
