
#include "NotificationService.h"
#include <chrono>
#include <iostream>
#include <stdexcept>

namespace {
constexpr int maxAttempts = 3;

void logFailure(const INotifier& notifier) noexcept {
    // Диагностика канала и сам вывод тоже могут бросать исключения.
    const char* name = nullptr;
    try { name = notifier.name(); } catch (...) {}
    try {
        std::cerr << "[notify] " << (name ? name : "unknown")
                  << ": не отправлено после " << maxAttempts << " попыток\n";
    } catch (...) {}
}
}

NotificationService::NotificationService(std::vector<std::unique_ptr<INotifier>> notifiers)
    : notifiers_(std::move(notifiers)) {
    for (const auto& notifier : notifiers_) {
        if (!notifier) throw std::invalid_argument("Notification channel must not be null");
    }
    th_ = std::thread(&NotificationService::worker, this);
}

NotificationService::~NotificationService() {
    { std::lock_guard<std::mutex> l(m_); stop_ = true; }
    cv_.notify_all();
    if (th_.joinable()) th_.join();
}

void NotificationService::notify(Notification n) {
    {
        std::lock_guard<std::mutex> l(m_);
        if (stop_) return;
        q_.push(std::move(n));
    }
    cv_.notify_one();
}

void NotificationService::worker() {
    for (;;) {
        Notification n;
        {
            std::unique_lock<std::mutex> l(m_);
            cv_.wait(l, [&] { return stop_ || !q_.empty(); });
            if (stop_ && q_.empty()) return;
            n = std::move(q_.front());
            q_.pop();
        }
        for (auto& notifier : notifiers_) {      // ошибка одного канала не мешает другому
            bool sent = false;
            for (int attempt = 1; attempt <= maxAttempts && !sent; ++attempt)
            {
                try
                {
                    sent = notifier->send(n);
                }
                catch (...)
                {
                    // An external channel must not terminate the worker/process.
                    // Exception messages can contain credentials: do not log them.
                    sent = false;
                }
                if (!sent && attempt < maxAttempts) {
                    std::unique_lock<std::mutex> l(m_);
                    // При остановке сохраняем лимит попыток и обработку очереди,
                    // но больше не задерживаем join искусственным backoff.
                    cv_.wait_for(l, std::chrono::milliseconds(100 * attempt),
                                 [this] { return stop_; });
                }
            }
            if (!sent)
                logFailure(*notifier);
        }
    }
}
