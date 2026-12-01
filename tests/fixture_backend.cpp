#include <drogon/drogon.h>

#include <atomic>
#include <iostream>
#include <string_view>

namespace
{
using namespace drogon;
using Reply = std::function<void(const HttpResponsePtr&)>;

void respond(const Reply& send, HttpStatusCode status, std::string body = {})
{
    auto response = HttpResponse::newHttpResponse();
    response->setStatusCode(status);
    response->setBody(std::move(body));
    send(response);
}

void serveNginx(int port)
{
    app().addListener("127.0.0.1", port).addListener("127.0.0.2", port);
    app().registerHandler("/health", [](const HttpRequestPtr& request, Reply&& send) {
        if (request->query() != "probe=1") respond(send, k404NotFound);
        else respond(send, k200OK, request->localAddr().toIp() == "127.0.0.1" ? "backend-a" : "backend-b");
    }, {Get});
    app().registerHandler("/telemetry", [](const HttpRequestPtr& request, Reply&& send) {
        if (request->getHeader("authorization") != "Bearer test-device") respond(send, k400BadRequest);
        else respond(send, k201Created, std::string(request->body()));
    }, {Post});
    app().run();
}

void serveAdapter(int port, const char* cert, const char* key)
{
    std::atomic<int> active{0}, peak{0};
    app().addListener("127.0.0.1", port, true, cert, key);
    app().registerHandler("/stats", [&](const HttpRequestPtr&, Reply&& send) {
        Json::Value data;
        data["active"] = active.load();
        data["peak"] = peak.load();
        send(HttpResponse::newHttpJsonResponse(data));
    }, {Get});
    app().registerHandler("/api/v1/telemetry", [&](const HttpRequestPtr&, Reply&& send) {
        const int count = ++active;
        auto observed = peak.load();
        while (observed < count && !peak.compare_exchange_weak(observed, count)) {}
        app().getLoop()->runAfter(0.7, [&active, send = std::move(send)] {
            --active;
            Json::Value stored;
            stored["stored"] = true;
            auto response = HttpResponse::newHttpJsonResponse(stored);
            response->setStatusCode(k201Created);
            send(response);
        });
    }, {Post});
    app().run();
}
}

int main(int argc, char** argv)
{
    try
    {
        app().setLogLevel(trantor::Logger::kWarn).setThreadNum(2);
        if (argc == 3 && std::string_view(argv[1]) == "nginx") serveNginx(std::stoi(argv[2]));
        else if (argc == 5 && std::string_view(argv[1]) == "adapter") serveAdapter(std::stoi(argv[2]), argv[3], argv[4]);
        else throw std::invalid_argument("Expected nginx PORT or adapter PORT CERT KEY");
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
