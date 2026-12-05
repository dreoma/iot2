#pragma once

#include <drogon/orm/DbClient.h>
#include <json/value.h>

#include <functional>
#include <string>

class TelemetryRepository
{
  public:
    using Success = std::function<void(const drogon::orm::Result &)>;
    using Failure = std::function<void(const drogon::orm::DrogonDbException &)>;

    explicit TelemetryRepository(drogon::orm::DbClientPtr db);
    void setDb(drogon::orm::DbClientPtr db) { db_ = db; }

    void create(long long deviceId, const Json::Value &data,
                Success onSuccess, Failure onFailure);
    // Per-device transaction lock provides a committed predecessor across Core instances.
    // onSuccess is called only after COMMIT. Non-empty fingerprint claims a
    // permanent receipt atomically with telemetry.
    // Empty result: no owner/device; replayed=true: receipt already exists.
    // HTTP callers MUST pass the verified credential digest. Empty digest is
    // reserved for trusted in-process callers/tests, never a network fallback.
    // Enabled-rule snapshots and their first lease are committed with telemetry.
    void create(long long deviceId, const Json::Value &data,
                const std::string &fingerprint, Success onSuccess, Failure onFailure,
                const std::string &credentialDigest = "");
    void list(long long deviceId, long long userId, const std::string &from, const std::string &to,
              int limit, int offset, Success onSuccess, Failure onFailure);
    void aggregateTemperature(long long deviceId, long long userId, const std::string &from,
                              const std::string &to, int limit,
                              Success onSuccess, Failure onFailure);

  private:
    drogon::orm::DbClientPtr db_;
};
