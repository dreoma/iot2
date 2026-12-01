#include "http_client.h"

#include <curl/curl.h>

#include <stdexcept>
#include <string>

namespace
{
size_t writeResponse(
    char* data,
    size_t size,
    size_t count,
    void* userData
)
{
    auto* response = static_cast<std::string*>(userData);

    const size_t bytes = size * count;
    response->append(data, bytes);

    return bytes;
}
}

HttpResponse HttpClient::request(
    const std::string& method,
    const std::string& url,
    const std::string& body,
    const std::string& caFile,
    const std::string& resolve,
    const std::string& token,
    std::chrono::milliseconds timeout
)
{
    CURL* curl = curl_easy_init();

    if (!curl)
        throw std::runtime_error("Cannot initialize CURL");

    HttpResponse response{};

    curl_slist* headers = nullptr;
    curl_slist* resolveList = nullptr;

    headers = curl_slist_append(
        headers,
        "Content-Type: application/json"
    );

    if (!token.empty())
        headers = curl_slist_append(headers, ("Authorization: Bearer " + token).c_str());
    curl_easy_setopt(curl, CURLOPT_NOPROXY, "*");
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

    if (method == "GET")
    {
        curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
    }
    else if (method == "POST")
    {
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
    }
    else
    {
        curl_easy_setopt(
            curl,
            CURLOPT_CUSTOMREQUEST,
            method.c_str()
        );
    }

    if (!body.empty())
    {
        curl_easy_setopt(
            curl,
            CURLOPT_POSTFIELDS,
            body.c_str()
        );

        curl_easy_setopt(
            curl,
            CURLOPT_POSTFIELDSIZE_LARGE,
            static_cast<curl_off_t>(body.size())
        );
    }

    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeResponse);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response.body);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(timeout.count()));
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    if (!caFile.empty())
    {
        curl_easy_setopt(curl, CURLOPT_CAINFO, caFile.c_str());
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    }

    if (!resolve.empty())
    {
        resolveList = curl_slist_append(
            resolveList,
            resolve.c_str()
        );

        curl_easy_setopt(curl, CURLOPT_RESOLVE, resolveList);
    }

    const CURLcode result = curl_easy_perform(curl);

    if (result != CURLE_OK)
    {
        const std::string error = curl_easy_strerror(result);

        curl_slist_free_all(headers);
        curl_slist_free_all(resolveList);
        curl_easy_cleanup(curl);

        throw std::runtime_error(error);
    }

    curl_easy_getinfo(
        curl,
        CURLINFO_RESPONSE_CODE,
        &response.status
    );

    curl_slist_free_all(headers);
    curl_slist_free_all(resolveList);
    curl_easy_cleanup(curl);

    return response;
}

HttpResponse HttpClient::get(
    const std::string& url,
    const std::string& caFile,
    const std::string& resolve,
    const std::string& token
)
{
    return request("GET", url, "", caFile, resolve, token);
}

HttpResponse HttpClient::post(
    const std::string& url,
    const std::string& body,
    const std::string& caFile,
    const std::string& resolve,
    const std::string& token
)
{
    return request("POST", url, body, caFile, resolve, token);
}

HttpResponse HttpClient::put(
    const std::string& url,
    const std::string& body,
    const std::string& caFile,
    const std::string& resolve,
    const std::string& token
)
{
    return request("PUT", url, body, caFile, resolve, token);
}

HttpResponse HttpClient::del(
    const std::string& url,
    const std::string& caFile,
    const std::string& resolve,
    const std::string& token
)
{
    return request("DELETE", url, "", caFile, resolve, token);
}
