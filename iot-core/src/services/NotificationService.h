
#pragma once
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>
#include "../notifications/INotifier.h"

namespace drogon::orm { class DbClient; }

class NotificationService {
public:
    // Каждый канал должен быть ненулевым.
    explicit NotificationService(std::vector<std::unique_ptr<INotifier>> notifiers);
    // Перед разрушением вызывающий код должен остановить и дождаться производителей.
    // Legacy memory mode drains the queue. Persistent mode finishes in-flight
    // work and leaves the remaining jobs in PostgreSQL for the next process.
    ~NotificationService();
    void stop();
    void notify(Notification n);        // потокобезопасная постановка в очередь без сетевого I/O
    // Production delivery reads the persistent outbox; called after DB startup.
    void startPersistentDelivery(std::shared_ptr<drogon::orm::DbClient> rules,
                                 std::shared_ptr<drogon::orm::DbClient> owners);
    void wake();
private:
    void worker();
    std::vector<std::unique_ptr<INotifier>> notifiers_;
    std::queue<Notification> q_;
    std::mutex m_;
    std::condition_variable cv_;
    bool stop_ = false;
    bool wakeRequested_ = false;
    std::function<bool(INotifier&)> deliveryTask_;
    std::thread th_;
};
