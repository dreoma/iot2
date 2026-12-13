#pragma once

#include <drogon/orm/DbClient.h>
#include <memory>

class NotificationService;

void checkTelemetrySilence(const drogon::orm::DbClientPtr &mainDb,
                           const drogon::orm::DbClientPtr &rulesDb,
                           const std::shared_ptr<NotificationService> &notifications);
