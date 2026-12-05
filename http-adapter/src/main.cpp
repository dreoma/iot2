#include <curl/curl.h>
#include <drogon/drogon.h>

#include "crypto/encoder.h"
#include "crypto/bearer_token.h"
#include <trantor/utils/ConcurrentTaskQueue.h>

#include <cstdlib>
#include <string>
#include <limits>
#include <semaphore>

using namespace drogon;

namespace
{
std::string coreUrl()
{
    const char *value = std::getenv("CORE_URL");
    return value ? value : "https://core-tls:8443";
}

std::string caFile()
{
    const char *value = std::getenv("CORE_CA_FILE");
    return value ? value : "/certs/ca.crt";
}

std::string trafficKey()
{
    const char *value = std::getenv("TRAFFIC_KEY_HEX");
    if (!value)
        throw std::runtime_error("TRAFFIC_KEY_HEX is not set");
    return value;
}

size_t appendResponse(char *data, size_t size, size_t count, void *userData)
{
    auto &body = *static_cast<std::string *>(userData);
    if (size && count > std::numeric_limits<size_t>::max() / size) return 0;
    if (size * count > 2 * 1024 * 1024 - body.size()) return 0;
    body.append(data, size * count);
    return size * count;
}

HttpResponsePtr forwardTelemetry(long long deviceId, const Json::Value &data, const std::string &token)
{
    Json::Value body;
    body["device_id"] = Json::Int64(deviceId);
    body["data"] = data;
    body["device_token"] = token;
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    // Do not expand UTF-8 text into \uXXXX sequences before Base64 encoding.
    writer["emitUTF8"] = true;
    const Encoder encoder(trafficKey());
    Json::Value encrypted;
    encrypted["payload"] = encoder.encrypt(Json::writeString(writer, body));
    const auto json = Json::writeString(writer, encrypted);
    std::string responseBody;

    CURL *curl = curl_easy_init();
    if (!curl)
        return HttpResponse::newHttpResponse(k500InternalServerError, CT_APPLICATION_JSON);

    const auto core = coreUrl();
    const auto ca = caFile();
    const auto url = core + "/api/v1/telemetry";
    struct curl_slist *headers = curl_slist_append(nullptr, "Content-Type: application/json");
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, appendResponse);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &responseBody);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 5000L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 2000L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    // TLS: адаптер доверяет только нашему CA и проверяет имя сервера.
    curl_easy_setopt(curl, CURLOPT_CAINFO, ca.c_str());
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);

    const auto transfer = curl_easy_perform(curl);
    long status = 502;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (transfer != CURLE_OK)
        return HttpResponse::newHttpResponse(k502BadGateway, CT_APPLICATION_JSON);

    auto response = HttpResponse::newHttpResponse();
    response->setStatusCode(static_cast<HttpStatusCode>(status));
    response->setContentTypeCode(CT_APPLICATION_JSON);
    response->setBody(responseBody);
    return response;
}
}  // namespace

int main()
{
    curl_global_init(CURL_GLOBAL_DEFAULT);
    [[maybe_unused]] const Encoder keyValidator{trafficKey()};
    auto workers = std::make_shared<trantor::ConcurrentTaskQueue>(4, "ingress");
    auto slots = std::make_shared<std::counting_semaphore<32>>(32);

    // Устройства отправляют: {"device_id": 1, "data": {"temperature": 22.5}}.
    app().registerHandler(
        "/telemetry",
        [workers, slots](const HttpRequestPtr &request,
           std::function<void(const HttpResponsePtr &)> &&callback) {
            if (request->getBody().size() > 1024 * 1024)
            {
                auto response = HttpResponse::newHttpResponse();
                response->setStatusCode(k413RequestEntityTooLarge);
                callback(response);
                return;
            }
            const auto body = request->getJsonObject();
            if (!body || !body->isMember("device_id") || !body->isMember("data") ||
                !(*body)["device_id"].isInt64() || !(*body)["data"].isObject())
            {
                Json::Value error;
                error["error"] = "device_id and data object are required";
                auto response = HttpResponse::newHttpJsonResponse(error);
                response->setStatusCode(k400BadRequest);
                callback(response);
                return;
            }
            const auto token = device_auth::bearer(request->getHeader("Authorization"));
            if (token.empty())
            {
                Json::Value error;
                error["error"] = "valid device bearer token required";
                auto response = HttpResponse::newHttpJsonResponse(error);
                response->setStatusCode(k401Unauthorized);
                callback(response);
                return;
            }
            if (!slots->try_acquire())
            {
                auto response = HttpResponse::newHttpResponse(k429TooManyRequests, CT_APPLICATION_JSON);
                response->setBody("{\"error\":\"ingress queue is full\"}");
                callback(response);
                return;
            }
            workers->runTaskInQueue([slots, callback = std::move(callback),
                                     deviceId = (*body)["device_id"].asInt64(),
                                     data = (*body)["data"], token] {
                HttpResponsePtr response;
                try { response = forwardTelemetry(deviceId, data, token); }
                catch (const std::exception &) {
                    response = HttpResponse::newHttpResponse(k502BadGateway, CT_APPLICATION_JSON);
                    response->setBody("{\"error\":\"telemetry forwarding failed\"}");
                }
                slots->release();
                callback(response);
            });
        },
        {Post});

    const char *config = std::getenv("ADAPTER_CONFIG_FILE");
    app().loadConfigFile(config ? config : "config.json");
    app().run();
    // HTTP producers have stopped. Drain queued/in-flight requests before curl cleanup.
    for (int i = 0; i < 32; ++i) slots->acquire();
    workers->stop();
    curl_global_cleanup();
}
