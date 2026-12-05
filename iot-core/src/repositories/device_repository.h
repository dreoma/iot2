#pragma once

#include <drogon/orm/DbClient.h>
#include <json/value.h>

#include <functional>
#include <string>

// SQL для устройств, их владельцев и телеметрии.
class DeviceRepository
{
  public:
    using Success = std::function<void(const drogon::orm::Result &)>;
    using Failure = std::function<void(const drogon::orm::DrogonDbException &)>;

    explicit DeviceRepository(drogon::orm::DbClientPtr db);
    void setDb(drogon::orm::DbClientPtr db) { db_ = db; }

    void create(const std::string &name, bool notificationsEnabled, long long userId,
                Success onSuccess, Failure onFailure,
                const std::string &apiProtocol = "http-json",
                const Json::Value &fields = Json::Value(Json::arrayValue),
                const std::string &credentialDigest = "");
    void setCredential(long long deviceId, long long userId, const std::string &digest,
                       Success onSuccess, Failure onFailure);
    void findAll(long long userId, Success onSuccess, Failure onFailure, int limit = 2147483647, int offset = 0);
    void findById(long long deviceId, long long userId, Success onSuccess, Failure onFailure);
    void update(long long deviceId, const std::string &name, bool notificationsEnabled,
                long long userId, Success onSuccess, Failure onFailure,
                const Json::Value &configuration = Json::Value(Json::objectValue));
    void findIngressConfig(long long deviceId, Success onSuccess, Failure onFailure);
    void remove(long long deviceId, long long userId, Success onSuccess, Failure onFailure);

  private:
    drogon::orm::DbClientPtr db_;
};
