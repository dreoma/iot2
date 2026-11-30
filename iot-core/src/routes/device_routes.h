#pragma once

#include <string>

// Регистрирует все HTTP-маршруты устройств.
#include <memory>
class NotificationService;
void registerDeviceRoutes(std::shared_ptr<NotificationService> notifications, const std::string &prefix = "");
