#pragma once

#include <string>

// Регистрирует все HTTP-маршруты устройств.
#include <memory>
class RuleEvaluationService;
void registerDeviceRoutes(std::shared_ptr<RuleEvaluationService> evaluations, const std::string &prefix = "");
