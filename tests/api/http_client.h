#pragma once

#include <chrono>
#include <string>

struct HttpResponse
{
    long status;
    std::string body;
};

class HttpClient
{
public:
    static HttpResponse request(
        const std::string& method,
        const std::string& url,
        const std::string& body = "",
        const std::string& caFile = "",
        const std::string& resolve = "",
        const std::string& token = "",
        std::chrono::milliseconds timeout = std::chrono::seconds(10)
    );

    static HttpResponse get(
        const std::string& url,
        const std::string& caFile = "",
        const std::string& resolve = "",
        const std::string& token = ""
    );

    static HttpResponse post(
        const std::string& url,
        const std::string& body,
        const std::string& caFile = "",
        const std::string& resolve = "",
        const std::string& token = ""
    );

    static HttpResponse put(
        const std::string& url,
        const std::string& body,
        const std::string& caFile = "",
        const std::string& resolve = "",
        const std::string& token = ""
    );

    static HttpResponse del(
        const std::string& url,
        const std::string& caFile = "",
        const std::string& resolve = "",
        const std::string& token = ""
    );
};
