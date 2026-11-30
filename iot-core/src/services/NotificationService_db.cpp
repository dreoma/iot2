#include "NotificationService.h"
#include "repositories/notification_delivery_repository.h"
#include <stdexcept>

void NotificationService::startPersistentDelivery(std::shared_ptr<drogon::orm::DbClient> rules,
                                                  std::shared_ptr<drogon::orm::DbClient> owners)
{
    if (!rules || !owners) throw std::invalid_argument("notification databases are required");
    auto repository = std::make_shared<NotificationDeliveryRepository>(std::move(rules), std::move(owners));
    {
        std::lock_guard<std::mutex> lock(m_);
        if (stop_ || deliveryTask_ || !q_.empty())
            throw std::logic_error("persistent delivery must be configured before enqueueing");
        deliveryTask_ = [repository](INotifier &notifier) { return repository->deliverOne(notifier); };
        wakeRequested_ = true;
    }
    cv_.notify_one();
}
