#include "device_routes.h"
#include "telemetry_query.h"

#include "models/device.h"
#include "repositories/device_repository.h"
#include "repositories/telemetry_repository.h"
#include "services/rule_engine.h"

#include "crypto/decoder.h"

#include <drogon/drogon.h>

#include <sstream>
#include <cstdlib>

using namespace drogon;
using namespace drogon::orm;

namespace
{
void sendError(const std::function<void(const HttpResponsePtr &)> &callback,
               HttpStatusCode status,
               const std::string &message)
{
    Json::Value body;
    body["error"] = message;
    auto response = HttpResponse::newHttpJsonResponse(body);
    response->setStatusCode(status);
    callback(response);
}

bool isValidDeviceBody(const Json::Value *body)
{
    return body && body->isMember("name") && body->isMember("user_id") &&
           (*body)["name"].isString() && (*body)["user_id"].isInt64();
}

Json::Value jsonFromDatabase(const std::string &json)
{
    Json::Value result;
    Json::CharReaderBuilder builder;
    std::string errors;
    std::istringstream stream(json);
    Json::parseFromStream(builder, stream, &result, &errors);
    return result;
}

std::string trafficKey()
{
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

void registerDeviceRoutes(std::shared_ptr<NotificationService> notifications)
{
    auto repository = std::make_shared<DeviceRepository>(nullptr);
    auto telemetryRepository = std::make_shared<TelemetryRepository>(nullptr);
    app().registerBeginningAdvice([repository, telemetryRepository] {
        repository->setDb(app().getDbClient("postgres"));
        telemetryRepository->setDb(app().getDbClient("postgres"));
    });

    app().registerHandler(
        "/devices",
        [repository](const HttpRequestPtr &request,
                     std::function<void(const HttpResponsePtr &)> &&callback) {
            const auto body = request->getJsonObject();
            if (!isValidDeviceBody(body.get()))
            {
                sendError(callback, k400BadRequest, "name and user_id are required");
                return;
            }
            const bool notifications = body->get("notifications_enabled", true).asBool();
            repository->create(
                (*body)["name"].asString(), notifications, (*body)["user_id"].asInt64(),
                [callback](const Result &result) {
                    auto response = HttpResponse::newHttpJsonResponse(deviceToJson(result[0]));
                    response->setStatusCode(k201Created);
                    callback(response);
                },
                [callback](const DrogonDbException &) {
                    sendError(callback, k409Conflict, "user does not exist");
                });
        },
        {Post});

    app().registerHandler(
        "/devices",
        [repository](const HttpRequestPtr &,
                     std::function<void(const HttpResponsePtr &)> &&callback) {
            repository->findAll(
                [callback](const Result &result) {
                    Json::Value devices(Json::arrayValue);
                    for (const auto &row : result)
                        devices.append(deviceToJson(row));
                    callback(HttpResponse::newHttpJsonResponse(devices));
                },
                [callback](const DrogonDbException &) {
                    sendError(callback, k500InternalServerError, "database error");
                });
        },
        {Get});

    app().registerHandler(
        "/devices/{1}",
        [repository](const HttpRequestPtr &,
                     std::function<void(const HttpResponsePtr &)> &&callback,
                     long long deviceId) {
            repository->findById(
                deviceId,
                [callback](const Result &result) {
                    if (result.empty())
                    {
                        sendError(callback, k404NotFound, "device not found");
                        return;
                    }
                    callback(HttpResponse::newHttpJsonResponse(deviceToJson(result[0])));
                },
                [callback](const DrogonDbException &) {
                    sendError(callback, k500InternalServerError, "database error");
                });
        },
        {Get});

    app().registerHandler(
        "/devices/{1}",
        [repository](const HttpRequestPtr &request,
                     std::function<void(const HttpResponsePtr &)> &&callback,
                     long long deviceId) {
            const auto body = request->getJsonObject();
            if (!isValidDeviceBody(body.get()))
            {
                sendError(callback, k400BadRequest, "name and user_id are required");
                return;
            }
            const bool notifications = body->get("notifications_enabled", true).asBool();
            repository->update(
                deviceId, (*body)["name"].asString(), notifications,
                (*body)["user_id"].asInt64(),
                [callback](const Result &result) {
                    if (result.empty())
                    {
                        sendError(callback, k404NotFound, "device not found");
                        return;
                    }
                    callback(HttpResponse::newHttpJsonResponse(deviceToJson(result[0])));
                },
                [callback](const DrogonDbException &) {
                    sendError(callback, k409Conflict, "user does not exist");
                });
        },
        {Put});

    app().registerHandler(
        "/devices/{1}",
        [repository](const HttpRequestPtr &,
                     std::function<void(const HttpResponsePtr &)> &&callback,
                     long long deviceId) {
            repository->remove(
                deviceId,
                [callback](const Result &result) {
                    if (result.empty())
                    {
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
        {Delete});

    app().registerHandler(
        "/devices/{1}/telemetry",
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
                deviceId,
                [telemetryRepository, request, limit, offset, callback,
                 deviceId](const Result &devices)
                {
                    if (devices.empty())
                    {
                        sendError(callback, k404NotFound, "device not found");
                        return;
                    }
                    telemetryRepository->list(
                        deviceId, request->getParameter("from"), request->getParameter("to"), limit,
                        offset, [callback](const Result &rows)
                        { callback(HttpResponse::newHttpJsonResponse(telemetryJson(rows))); },
                        [callback](const DrogonDbException &)
                        { sendError(callback, k500InternalServerError, "database error"); });
                },
                [callback](const DrogonDbException &)
                { sendError(callback, k500InternalServerError, "database error"); });
        },
        {Get});

    app().registerHandler(
        "/devices/{1}/telemetry/temperature",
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
                deviceId,
                [telemetryRepository, request, limit, callback, deviceId](const Result &devices)
                {
                    if (devices.empty())
                    {
                        sendError(callback, k404NotFound, "device not found");
                        return;
                    }
                    telemetryRepository->aggregateTemperature(
                        deviceId, request->getParameter("from"), request->getParameter("to"), limit,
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
        {Get});

    // Этот маршрут используется http-adapter для сохранения данных устройств.
    app().registerHandler(
        "/telemetry/encrypted",
        [telemetryRepository, notifications](
            const HttpRequestPtr &request, std::function<void(const HttpResponsePtr &)> &&callback)
        {
            if (request->getBody().size() > 2 * 1024 * 1024)
            {
                auto response = HttpResponse::newHttpResponse();
                response->setStatusCode(k413RequestEntityTooLarge);
                callback(response);
                return;
            }
            const auto body = request->getJsonObject();
            if (!body || !body->isMember("payload") || !(*body)["payload"].isString())
            {
                sendError(callback, k400BadRequest, "encrypted payload is required");
                return;
            }
            try
            {
                Decoder decoder(trafficKey());
                Json::Value telemetry;
                Json::CharReaderBuilder reader;
                std::string errors;
                std::istringstream stream(decoder.decrypt((*body)["payload"].asString()));
                if (!Json::parseFromStream(reader, stream, &telemetry, &errors) ||
                    !telemetry.isMember("device_id") || !telemetry["device_id"].isInt64() ||
                    !telemetry.isMember("data") || !telemetry["data"].isObject())
                {
                    sendError(callback, k400BadRequest, "invalid encrypted telemetry");
                    return;
                }
                telemetryRepository->create(
                    telemetry["device_id"].asInt64(), telemetry["data"],
                    [callback, notifications](const Result &result) {
                        if (result.empty())
                        {
                            sendError(callback, k404NotFound, "device with owner not found");
                            return;
                        }
                        const auto &row = result[0];
                        Json::Value saved;
                        saved["id"] = Json::Int64(row["id"].as<long long>());
                        saved["device_id"] = Json::Int64(row["device_id"].as<long long>());
                        saved["user_id"] = Json::Int64(row["user_id"].as<long long>());
                        saved["data"] = jsonFromDatabase(row["data"].as<std::string>());
                        saved["received_at"] = row["received_at"].as<std::string>();
                        auto stored = saved;
                        stored["device_name"] = row["device_name"].as<std::string>();
                        stored["mail"] = row["mail"].isNull() ? "" : row["mail"].as<std::string>();
                        stored["previous_data"] = jsonFromDatabase(row["previous_data"].as<std::string>());
                        stored["notifications_enabled"] = row["notifications_enabled"].as<bool>();
                        stored["user_id"] = row["user_id"].isNull()
                            ? Json::Value() : Json::Value(Json::Int64(row["user_id"].as<long long>()));
                        stored["telegram_id"] = row["telegram_id"].isNull()
                            ? Json::Value() : Json::Value(Json::Int64(row["telegram_id"].as<int64_t>()));
                        RuleEngine(notifications).evaluate(stored, [saved, callback](bool ok, int count) mutable {
                            // Телеметрия уже сохранена. Ошибка rules-db видна клиенту,
                            // но не маскируется под потерю измерения.
                            saved["rules_evaluated"] = ok;
                            saved["notifications_created"] = count;
                            if (!ok) LOG_ERROR << "Rule evaluation failed for telemetry " << saved["id"].asInt64();
                            auto response = HttpResponse::newHttpJsonResponse(saved);
                            response->setStatusCode(k201Created);
                            callback(response);
                        });
                    },
                    [callback](const DrogonDbException &) {
                        sendError(callback, k409Conflict, "device does not exist");
                    });
            }
            catch (const std::exception &)
            {
                sendError(callback, k400BadRequest, "cannot decrypt telemetry");
            }
        },
        {Post});
}
