#pragma once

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
        const std::string& resolve = ""
    );

    static HttpResponse get(
        const std::string& url,
        const std::string& caFile = "",
        const std::string& resolve = ""
    );

    static HttpResponse post(
        const std::string& url,
        const std::string& body,
        const std::string& caFile = "",
        const std::string& resolve = ""
    );

    static HttpResponse put(
        const std::string& url,
        const std::string& body,
        const std::string& caFile = "",
        const std::string& resolve = ""
    );

    static HttpResponse del(
        const std::string& url,
        const std::string& caFile = "",
        const std::string& resolve = ""
    );
};