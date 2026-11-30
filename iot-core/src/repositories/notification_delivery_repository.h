#pragma once

#include <drogon/orm/DbClient.h>
#include "notifications/INotifier.h"
#include <utility>

// Only used by the notification thread, never by an HTTP/event-loop thread.
class NotificationDeliveryRepository
{
  public:
    NotificationDeliveryRepository(drogon::orm::DbClientPtr rules,
                                    drogon::orm::DbClientPtr owners)
        : rules_(std::move(rules)), owners_(std::move(owners)) {}
    bool deliverOne(INotifier &channel);

  private:
    drogon::orm::DbClientPtr rules_, owners_;
};
