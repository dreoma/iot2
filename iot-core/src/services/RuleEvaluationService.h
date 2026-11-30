#pragma once

#include "rule_engine.h"
#include "repositories/rule_evaluation_repository.h"
#include <memory>
#include <mutex>
#include <string>
#include <thread>

class RuleEvaluationService
{
  public:
    explicit RuleEvaluationService(std::shared_ptr<NotificationService> notifications);
    ~RuleEvaluationService();
    RuleEvaluationService(const RuleEvaluationService &) = delete;
    RuleEvaluationService &operator=(const RuleEvaluationService &) = delete;

    // Call once after DB startup, before producers. Sets both clients' SQL
    // timeouts to 5s. Clients must be ordinary thread-safe clients, not FastDb.
    void start(drogon::orm::DbClientPtr mainDb, drogon::orm::DbClientPtr rulesDb);
    // Interrupts polling/waiting and joins the worker; in-flight callbacks use
    // shared state, never this. SQL has a 5s timeout, callback drain at most 16s.
    // Stop producers first; closeAll() clients on the main thread before
    // releasing their final main-thread references (Drogon DB thread lifetime).
    void stop();
    void evaluateNow(const Json::Value &stored, const std::string &leaseToken,
                     RuleEngine::Done callback);

  private:
    struct State;
    static void evaluate(const std::shared_ptr<State> &state,
                         const RuleEvaluationRepository::Job &job, RuleEngine::Done callback);
    static void worker(const std::shared_ptr<State> &state);
    std::shared_ptr<NotificationService> notifications_;
    std::shared_ptr<State> state_;
    std::mutex lifecycle_;
    std::mutex stopping_;
    std::thread worker_;
};
