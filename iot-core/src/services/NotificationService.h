
#pragma once
#include <condition_variable>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>
#include "../notifications/INotifier.h"

class NotificationService {
public:
    // Каждый канал должен быть ненулевым.
    explicit NotificationService(std::vector<std::unique_ptr<INotifier>> notifiers);
    // Перед разрушением вызывающий код должен остановить и дождаться производителей.
    // Обрабатывает очередь до конца; время send() ограничивает сам канал.
    ~NotificationService();
    void notify(Notification n);        // потокобезопасная постановка в очередь без сетевого I/O
private:
    void worker();
    std::vector<std::unique_ptr<INotifier>> notifiers_;
    std::queue<Notification> q_;
    std::mutex m_;
    std::condition_variable cv_;
    bool stop_ = false;
    std::thread th_;
};
