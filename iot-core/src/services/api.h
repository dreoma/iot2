#pragma once

#include <drogon/drogon.h>
#include <charconv>
#include <limits>
#include <optional>

namespace api
{
using Callback = std::function<void(const drogon::HttpResponsePtr &)>;

inline void error(const Callback &done, drogon::HttpStatusCode status, const std::string &message)
{
    const char *code = "INTERNAL_ERROR";
    switch (status)
    {
        case drogon::k400BadRequest: code = "VALIDATION_ERROR"; break;
        case drogon::k401Unauthorized: code = "UNAUTHORIZED"; break;
        case drogon::k403Forbidden: code = "FORBIDDEN"; break;
        case drogon::k404NotFound: code = "NOT_FOUND"; break;
        case drogon::k409Conflict: code = "CONFLICT"; break;
        case drogon::k429TooManyRequests: code = "RATE_LIMITED"; break;
        case drogon::k503ServiceUnavailable: code = "SERVICE_UNAVAILABLE"; break;
        default: break;
    }
    Json::Value body;
    body["error"]["code"] = code;
    body["error"]["message"] = message;
    body["error"]["status"] = static_cast<int>(status);
    auto response = drogon::HttpResponse::newHttpJsonResponse(body);
    response->setStatusCode(status);
    if (status == drogon::k401Unauthorized)
        response->addHeader("WWW-Authenticate", "Bearer");
    done(response);
}

struct Page
{
    int number = 1;
    int limit = std::numeric_limits<int>::max();
    int offset = 0;
    bool envelope = false;
};

inline std::optional<Page> pagination(const drogon::HttpRequestPtr &request,
                                      const Callback &done,
                                      int legacyLimit = std::numeric_limits<int>::max())
{
    const auto &params = request->getParameters();
    Page page;
    page.envelope = request->path().starts_with("/api/v1/") ||
                    params.count("page") || params.count("limit");
    page.limit = page.envelope ? 10 : legacyLimit;
    auto parse = [](const std::string &text, int &value) {
        const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
        return ec == std::errc{} && end == text.data() + text.size() && value > 0;
    };
    if ((params.count("page") && !parse(request->getParameter("page"), page.number)) ||
        (params.count("limit") && !parse(request->getParameter("limit"), page.limit)) ||
        (page.envelope && page.limit > 100) ||
        static_cast<long long>(page.number - 1) * page.limit > std::numeric_limits<int>::max())
    {
        error(done, drogon::k400BadRequest, "page must be positive; limit must be between 1 and 100");
        return std::nullopt;
    }
    page.offset = (page.number - 1) * page.limit;
    return page;
}

inline drogon::HttpResponsePtr listResponse(Json::Value values, const Page &page)
{
    if (!page.envelope)
        return drogon::HttpResponse::newHttpJsonResponse(values);
    Json::Value body;
    body["data"] = std::move(values);
    body["meta"]["page"] = page.number;
    body["meta"]["limit"] = page.limit;
    return drogon::HttpResponse::newHttpJsonResponse(body);
}
}
