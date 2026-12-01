#include "device_routes.h"
#include "telemetry_query.h"

#include "models/device.h"
#include "repositories/device_repository.h"
#include "repositories/telemetry_repository.h"
#include "services/auth.h"
#include "services/api.h"
#include "services/device_schema.h"
#include "services/rule_engine.h"
#include "services/RuleEvaluationService.h"

#include "crypto/decoder.h"
#include "crypto/bearer_token.h"
#include <sodium.h>

#include <drogon/drogon.h>

#include <atomic>
#include <cstdlib>
#include <sstream>

using namespace drogon;
using namespace drogon::orm;

namespace {
void sendError(const std::function<void(const HttpResponsePtr &)> &callback,
               HttpStatusCode status, const std::string &message) {
    api::error(callback, status, message);
}

void acknowledgeTelemetry(RuleEvaluationService &evaluations,
                          const Json::Value &stored, const std::string &lease,
                          Json::Value saved,
                          const std::function<void(const HttpResponsePtr &)> &callback) {
    auto answer = [saved = std::move(saved), callback](bool evaluated, int count) mutable {
        saved["rules_evaluated"] = evaluated;
        saved["rule_evaluation_pending"] = !evaluated;
        saved["notifications_created"] = count;
        auto response = HttpResponse::newHttpJsonResponse(saved);
        response->setStatusCode(k201Created);
        callback(response);
    };
    if (lease.empty()) {
        evaluations.evaluateNow(stored, lease, std::move(answer));
        return;
    }

    // The measurement and job are already committed. Leave time to send
    // the acknowledgement before the adapter's five-second transfer timeout.
    auto completed = std::make_shared<std::atomic_bool>(false);
    auto response = std::make_shared<decltype(answer)>(std::move(answer));
    const auto complete = [completed, response](bool evaluated, int count) {
        if (!completed->exchange(true))
            (*response)(evaluated, count);
    };
    auto *loop = app().getLoop();
    const auto timer = loop->runAfter(2.0, [complete] { complete(false, 0); });
    evaluations.evaluateNow(stored, lease, [loop, timer, complete, id = stored["id"].asInt64()]
                            (bool evaluated, int count) {
        loop->invalidateTimer(timer);
        if (!evaluated)
            LOG_ERROR << "Rule evaluation failed for telemetry " << id;
        complete(evaluated, count);
    });
}

bool isValidDeviceBody(const Json::Value *body) {
  return body && body->isObject() && (*body)["name"].isString() &&
         !(*body)["name"].asString().empty() && (*body)["name"].asString().size() <= 200 &&
         (!body->isMember("api_protocol") || ((*body)["api_protocol"].isString() &&
          ((*body)["api_protocol"] == "http-json" || (*body)["api_protocol"] == "https-encrypted"))) &&
         (!body->isMember("telemetry_fields") || device_schema::validFields((*body)["telemetry_fields"])) &&
         (!body->isMember("notifications_enabled") ||
          (*body)["notifications_enabled"].isBool());
}

Json::Value jsonFromDatabase(const std::string &json) {
  Json::Value result;
  Json::CharReaderBuilder builder;
  std::string errors;
  std::istringstream stream(json);
  Json::parseFromStream(builder, stream, &result, &errors);
  return result;
}

std::string trafficKey() {
  const char *value = std::getenv("TRAFFIC_KEY_HEX");
  if (!value)
    throw std::runtime_error("TRAFFIC_KEY_HEX is not set");
  return value;
}
bool pagination(const HttpRequestPtr &request, int &limit, int &offset)
{
    return parsePageNumber(request->getParameter("limit"), 100, 1, 500, limit) &&
           parsePageNumber(request->getParameter("offset"), 0, 0, 100000, offset) &&
           validTelemetryRange(request->getParameter("from"), request->getParameter("to"));
}

Json::Value telemetryJson(const Result &rows)
{
    Json::Value values(Json::arrayValue);
    for (const auto &row : rows)
    {
        Json::Value value;
        value["id"] = Json::Int64(row["id"].as<long long>());
        value["device_id"] = Json::Int64(row["device_id"].as<long long>());
        if (!row["user_id"].isNull())
            value["user_id"] = Json::Int64(row["user_id"].as<long long>());
        value["data"] = jsonFromDatabase(row["data"].as<std::string>());
        value["received_at"] = row["received_at"].as<std::string>();
        values.append(value);
    }
    return values;
}
}  // namespace

void registerDeviceRoutes(std::shared_ptr<RuleEvaluationService> evaluations, const std::string &prefix) {
  auto repository = std::make_shared<DeviceRepository>(nullptr);
  auto telemetryRepository = std::make_shared<TelemetryRepository>(nullptr);
  app().registerBeginningAdvice([repository, telemetryRepository] {
    repository->setDb(app().getDbClient("postgres"));
    telemetryRepository->setDb(app().getDbClient("postgres"));
  });

  app().registerHandler(
      prefix + "/devices",
      [repository](const HttpRequestPtr &request,
                   std::function<void(const HttpResponsePtr &)> &&callback) {
        const auto body = request->getJsonObject();
        if (!isValidDeviceBody(body.get())) {
          sendError(
              callback, k400BadRequest,
              "valid name, api_protocol, telemetry_fields and boolean notifications_enabled required");
          return;
        }
        const bool notifications =
            body->get("notifications_enabled", true).asBool();
        const auto token = auth::newToken();
        repository->create(
            (*body)["name"].asString(), notifications, auth::userId(request),
            [callback, token](const Result &result) {
              auto device = deviceToJson(result[0]);
              device["device_token"] = token;
              auto response =
                  HttpResponse::newHttpJsonResponse(device);
              response->addHeader("Cache-Control", "no-store");
              response->setStatusCode(k201Created);
              callback(response);
            },
            [callback](const DrogonDbException &) {
              sendError(callback, k409Conflict, "user does not exist");
            }, body->get("api_protocol", "http-json").asString(),
            body->get("telemetry_fields", Json::Value(Json::arrayValue)), auth::digest(token));
      },
      {Post, "UserAuthFilter"});

  app().registerHandler(
      prefix + "/devices",
      [repository](const HttpRequestPtr &request,
                   std::function<void(const HttpResponsePtr &)> &&callback) {
        const auto page = api::pagination(request, callback);
        if (!page) return;
        repository->findAll(
            auth::userId(request),
            [callback, page = *page](const Result &result) {
              Json::Value devices(Json::arrayValue);
              for (const auto &row : result)
                devices.append(deviceToJson(row));
              callback(api::listResponse(std::move(devices), page));
            },
            [callback](const DrogonDbException &) {
              sendError(callback, k500InternalServerError, "database error");
            }, page->limit, page->offset);
      },
      {Get, "UserAuthFilter"});

  app().registerHandler(
      prefix + "/devices/{1}",
      [repository](const HttpRequestPtr &request,
                   std::function<void(const HttpResponsePtr &)> &&callback,
                   long long deviceId) {
        repository->findById(
            deviceId, auth::userId(request),
            [callback](const Result &result) {
              if (result.empty()) {
                sendError(callback, k404NotFound, "device not found");
                return;
              }
              callback(
                  HttpResponse::newHttpJsonResponse(deviceToJson(result[0])));
            },
            [callback](const DrogonDbException &) {
              sendError(callback, k500InternalServerError, "database error");
            });
      },
      {Get, "UserAuthFilter"});

  app().registerHandler(
      prefix + "/devices/{1}",
      [repository](const HttpRequestPtr &request,
                   std::function<void(const HttpResponsePtr &)> &&callback,
                   long long deviceId) {
        const auto body = request->getJsonObject();
        if (!isValidDeviceBody(body.get())) {
          sendError(
              callback, k400BadRequest,
              "valid name, api_protocol, telemetry_fields and boolean notifications_enabled required");
          return;
        }
        const bool notifications =
            body->get("notifications_enabled", true).asBool();
        repository->update(
            deviceId, (*body)["name"].asString(), notifications,
            auth::userId(request),
            [callback](const Result &result) {
              if (result.empty()) {
                sendError(callback, k404NotFound, "device not found");
                return;
              }
              callback(
                  HttpResponse::newHttpJsonResponse(deviceToJson(result[0])));
            },
            [callback](const DrogonDbException &) {
              sendError(callback, k409Conflict, "user does not exist");
            }, *body);
      },
      {Put, "UserAuthFilter"});

  app().registerHandler(
      prefix + "/devices/{1}",
      [repository](const HttpRequestPtr &request,
                   std::function<void(const HttpResponsePtr &)> &&callback,
                   long long deviceId) {
        repository->remove(
            deviceId, auth::userId(request),
            [callback](const Result &result) {
              if (result.empty()) {
                sendError(callback, k404NotFound, "device not found");
                return;
              }
              auto response = HttpResponse::newHttpResponse();
              response->setStatusCode(k204NoContent);
              callback(response);
            },
            [callback](const DrogonDbException &) {
              sendError(callback, k500InternalServerError, "database error");
            });
      },
      {Delete, "UserAuthFilter"});

  app().registerHandler(
      prefix + "/devices/{1}/credentials",
      [repository](const HttpRequestPtr &request,
                   std::function<void(const HttpResponsePtr &)> &&callback, long long deviceId) {
        const bool revoke = request->method() == Delete;
        const auto token = revoke ? std::string{} : auth::newToken();
        repository->setCredential(deviceId, auth::userId(request),
            revoke ? std::string{} : auth::digest(token),
            [callback, token, revoke, deviceId](const Result &rows) {
              if (rows.empty()) return sendError(callback, k404NotFound, "device not found");
              if (revoke) {
                auto response = HttpResponse::newHttpResponse();
                response->setStatusCode(k204NoContent);
                return callback(response);
              }
              Json::Value result;
              result["device_id"] = Json::Int64(deviceId);
              result["device_token"] = token;
              auto response = HttpResponse::newHttpJsonResponse(result);
              response->addHeader("Cache-Control", "no-store");
              callback(response);
            }, [callback](const DrogonDbException &) {
              sendError(callback, k503ServiceUnavailable, "device credentials unavailable");
            });
      }, {Post, Delete, "UserAuthFilter"});

    app().registerHandler(
        prefix + "/devices/{1}/telemetry",
        [telemetryRepository, repository](const HttpRequestPtr &request,
                                          std::function<void(const HttpResponsePtr &)> &&callback,
                                          long long deviceId)
        {
            int limit = 0;
            int offset = 0;
            if (!pagination(request, limit, offset))
            {
                sendError(callback, k400BadRequest,
                          "invalid limit/offset or UTC time range (from must precede to)");
                return;
            }
            repository->findById(
                deviceId, auth::userId(request),
                [telemetryRepository, request, limit, offset, callback,
                 deviceId](const Result &devices)
                {
                    if (devices.empty())
                    {
                        sendError(callback, k404NotFound, "device not found");
                        return;
                    }
                    telemetryRepository->list(
                        deviceId, auth::userId(request), request->getParameter("from"), request->getParameter("to"), limit,
                        offset, [callback](const Result &rows)
                        { callback(HttpResponse::newHttpJsonResponse(telemetryJson(rows))); },
                        [callback](const DrogonDbException &)
                        { sendError(callback, k500InternalServerError, "database error"); });
                },
                [callback](const DrogonDbException &)
                { sendError(callback, k500InternalServerError, "database error"); });
        },
        {Get, "UserAuthFilter"});

    app().registerHandler(
        prefix + "/devices/{1}/telemetry/temperature",
        [telemetryRepository, repository](const HttpRequestPtr &request,
                                          std::function<void(const HttpResponsePtr &)> &&callback,
                                          long long deviceId)
        {
            int limit = 0;
            int offset = 0;
            if (!pagination(request, limit, offset) || offset != 0)
            {
                sendError(callback, k400BadRequest,
                          "invalid limit/UTC time range; offset is not supported for aggregates");
                return;
            }
            repository->findById(
                deviceId, auth::userId(request),
                [telemetryRepository, request, limit, callback, deviceId](const Result &devices)
                {
                    if (devices.empty())
                    {
                        sendError(callback, k404NotFound, "device not found");
                        return;
                    }
                    telemetryRepository->aggregateTemperature(
                        deviceId, auth::userId(request), request->getParameter("from"), request->getParameter("to"), limit,
                        [callback](const Result &rows)
                        {
                            Json::Value values(Json::arrayValue);
                            for (const auto &row : rows)
                            {
                                Json::Value value;
                                value["device_id"] = Json::Int64(row["device_id"].as<long long>());
                                value["bucket"] = row["bucket"].as<std::string>();
                                value["temperature_avg"] = row["temperature_avg"].as<double>();
                                value["temperature_min"] = row["temperature_min"].as<double>();
                                value["temperature_max"] = row["temperature_max"].as<double>();
                                value["sample_count"] =
                                    Json::Int64(row["sample_count"].as<long long>());
                                values.append(value);
                            }
                            callback(HttpResponse::newHttpJsonResponse(values));
                        },
                        [callback](const DrogonDbException &)
                        { sendError(callback, k500InternalServerError, "database error"); });
                },
                [callback](const DrogonDbException &)
                { sendError(callback, k500InternalServerError, "database error"); });
        },
        {Get, "UserAuthFilter"});

  // Этот маршрут используется http-adapter для сохранения данных устройств.
  app().registerHandler(
      (prefix.empty() ? "/telemetry/encrypted" : prefix + "/telemetry"),
      [telemetryRepository, repository,
       evaluations](const HttpRequestPtr &request,
                      std::function<void(const HttpResponsePtr &)> &&callback) {
        if (request->getBody().size() > 2 * 1024 * 1024) {
          sendError(callback, k413RequestEntityTooLarge, "encrypted payload is too large");
          return;
        }
        const auto body = request->getJsonObject();
        if (!body || !body->isMember("payload") ||
            !(*body)["payload"].isString()) {
          sendError(callback, k400BadRequest, "encrypted payload is required");
          return;
        }
        try {
          Decoder decoder(trafficKey());
          Json::Value telemetry;
          Json::CharReaderBuilder reader;
          std::string errors;
          std::string fingerprint;
          std::istringstream stream(
              decoder.decrypt((*body)["payload"].asString(), fingerprint));
          if (!Json::parseFromStream(reader, stream, &telemetry, &errors) ||
              !telemetry.isMember("device_id") ||
              !telemetry["device_id"].isInt64() ||
              !telemetry.isMember("data") || !telemetry["data"].isObject()) {
            sendError(callback, k400BadRequest, "invalid encrypted telemetry");
            return;
          }
          repository->findIngressConfig(telemetry["device_id"].asInt64(),
            [callback, evaluations, telemetryRepository, telemetry, fingerprint](const Result &configuration) {
              if (configuration.empty())
                return sendError(callback, k404NotFound, "device with owner not found");
              const auto &credential = configuration[0]["ingress_token_digest"];
              if (!telemetry["device_token"].isString() ||
                  !device_auth::validToken(telemetry["device_token"].asString()) || credential.isNull())
                return sendError(callback, k401Unauthorized, "valid device credential required");
              const auto digest = auth::digest(telemetry["device_token"].asString());
              const auto expected = credential.as<std::string>();
              if (expected.size() != digest.size() || sodium_memcmp(expected.data(), digest.data(), digest.size()) != 0)
                return sendError(callback, k401Unauthorized, "invalid device credential");
              const auto fields = jsonFromDatabase(configuration[0]["telemetry_fields"].as<std::string>());
              const auto validation = device_schema::validate(fields, telemetry["data"]);
              if (!validation.empty()) return sendError(callback, k400BadRequest, validation);
              telemetryRepository->create(
              telemetry["device_id"].asInt64(), telemetry["data"], fingerprint,
              [callback, evaluations](const Result &result) {
                if (result.empty()) {
                  sendError(callback, k404NotFound,
                            "device with owner not found");
                  return;
                }
                const auto &row = result[0];
                if (row["replayed"].as<bool>()) {
                  sendError(callback, k409Conflict, "telemetry packet already accepted");
                  return;
                }
                Json::Value saved;
                saved["id"] = Json::Int64(row["id"].as<long long>());
                saved["device_id"] =
                    Json::Int64(row["device_id"].as<long long>());
                saved["user_id"] = Json::Int64(row["user_id"].as<long long>());
                saved["data"] = jsonFromDatabase(row["data"].as<std::string>());
                saved["received_at"] = row["received_at"].as<std::string>();
                auto stored = saved;
                stored["device_name"] = row["device_name"].as<std::string>();
                stored["mail"] =
                    row["mail"].isNull() ? "" : row["mail"].as<std::string>();
                stored["previous_data"] =
                    jsonFromDatabase(row["previous_data"].as<std::string>());
                stored["notifications_enabled"] =
                    row["notifications_enabled"].as<bool>();
                stored["user_id"] = row["user_id"].isNull()
                                        ? Json::Value()
                                        : Json::Value(Json::Int64(
                                              row["user_id"].as<long long>()));
                stored["telegram_id"] =
                    row["telegram_id"].isNull()
                        ? Json::Value()
                        : Json::Value(
                              Json::Int64(row["telegram_id"].as<int64_t>()));
                const auto lease = row["evaluation_lease"].isNull() ? "" : row["evaluation_lease"].as<std::string>();
                acknowledgeTelemetry(*evaluations, stored, lease, std::move(saved), callback);
              },
              [callback](const DrogonDbException &) {
                sendError(callback, k503ServiceUnavailable, "telemetry storage unavailable");
              }, digest);
            }, [callback](const DrogonDbException &) {
              sendError(callback, k503ServiceUnavailable, "device configuration unavailable");
            });
        } catch (const std::exception &) {
          sendError(callback, k400BadRequest, "cannot decrypt telemetry");
        }
      },
      {Post});
}
