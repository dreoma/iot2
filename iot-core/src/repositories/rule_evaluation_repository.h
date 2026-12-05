#pragma once

#include <drogon/orm/DbClient.h>
#include <json/value.h>
#include <functional>
#include <optional>
#include <string>

// Main DB only; never resolves a client through drogon::app(). Configure the
// client's SQL timeout before use (RuleEvaluationService::start uses 5 seconds).
class RuleEvaluationRepository
{
  public:
    struct Job {
        long long telemetryId, deviceId, userId, attempts;
        Json::Value context;
        std::string leaseToken;
    };
    using Mark = std::function<void(bool applied)>; // false means lost lease / 0 rows
    using Failure = drogon::orm::ExceptionCallback;
    explicit RuleEvaluationRepository(drogon::orm::DbClientPtr mainDb);

    std::optional<Job> claimReady() const;
    bool finish(long long id, const std::string &lease) const;
    bool retry(long long id, const std::string &lease) const;
    bool fail(long long id, const std::string &lease) const;
    void finish(long long id, const std::string &lease, Mark done, Failure error) const;
    void retry(long long id, const std::string &lease, Mark done, Failure error) const;
    void fail(long long id, const std::string &lease, Mark done, Failure error) const;

  private:
    drogon::orm::DbClientPtr db_;
};
