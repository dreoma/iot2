#pragma once

#include <drogon/drogon.h>
#include <utility>

// Правила и очередь уведомлений живут в отдельной PostgreSQL-базе.
class RuleRepository
{
  public:
    using Success = std::function<void(const drogon::orm::Result &)>;
    using Failure = std::function<void(const drogon::orm::DrogonDbException &)>;
    explicit RuleRepository(drogon::orm::DbClientPtr db = {}) : db_(std::move(db)) {}

    void save(long long id, long long userId, const Json::Value &rule,
              Success done, Failure fail) const;
    void list(long long deviceId, long long userId, Success done, Failure fail, int limit = 2147483647, int offset = 0) const;
    void remove(long long id, long long userId, Success done, Failure fail) const;
    void active(long long deviceId, long long userId, Success done, Failure fail) const;
    void enqueue(const Json::Value &notifications, Success done, Failure fail) const;
    void notifications(long long userId, Success done, Failure fail, int limit = 100, int offset = 0) const;
  private:
    drogon::orm::DbClientPtr db() const {
        return db_ ? db_ : drogon::app().getDbClient("rules");
    }
    drogon::orm::DbClientPtr db_;
};

// SQL возвращает JSON; преобразование используется и в маршрутах, и в engine.
Json::Value ruleJson(const drogon::orm::Row &row);
