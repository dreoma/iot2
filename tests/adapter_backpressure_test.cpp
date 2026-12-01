#include "api/http_client.h"
#include "socket_support.h"

#include <curl/curl.h>
#include <nlohmann/json.hpp>

#include <barrier>
#include <fstream>
#include <future>
#include <iostream>

namespace
{
using namespace test;
using nlohmann::json;

void exercise(const std::map<std::string, std::string>& values, const fs::path& executable)
{
    const auto ca = fs::absolute(values.at("ca")).string();
    const auto backendPort = std::to_string(freePort());
    const auto backendUrl = "https://127.0.0.1:" + backendPort;
    Process backend({(executable.parent_path() / "fixture_backend").string(), "adapter", backendPort,
                     fs::absolute(values.at("cert")).string(), fs::absolute(values.at("key")).string()}, {}, -1, true);
    const auto stats = [&] { return json::parse(HttpClient::get(backendUrl + "/stats", ca).body); };
    for (const auto deadline = std::chrono::steady_clock::now() + 5s;;)
    {
        try { stats(); break; }
        catch (const std::exception&)
        {
            require(!backend.wait() && std::chrono::steady_clock::now() < deadline, "Backend did not start");
            std::this_thread::sleep_for(50ms);
        }
    }

    const TempDir temporary("iot-adapter-backpressure");
    const auto configFile = temporary.path / "adapter.json";
    const auto port = freePort();
    const json config = {{"listeners", json::array({{{"address", "127.0.0.1"}, {"port", port}}})},
                         {"app", {{"threads_num", 2}, {"client_max_body_size", "1M"}}}};
    std::ofstream(configFile) << config;
    const std::string trafficKey = std::string(64, '1');
    Process adapter({fs::absolute(values.at("adapter")).string()},
        {{"ADAPTER_CONFIG_FILE", configFile.string()}, {"CORE_URL", backendUrl},
         {"CORE_CA_FILE", ca}, {"TRAFFIC_KEY_HEX", trafficKey}}, -1, true);
    const auto url = "http://127.0.0.1:" + std::to_string(port) + "/telemetry";
    const auto post = [&](const std::string& body, bool authenticated) {
        return HttpClient::request("POST", url, body, {}, {}, authenticated ? std::string(64, 'a') : "", 15s).status;
    };
    for (const auto deadline = std::chrono::steady_clock::now() + 10s;;)
    {
        try { if (post("{}", false) == 400) break; }
        catch (const std::exception&) {}
        require(!adapter.wait() && std::chrono::steady_clock::now() < deadline, "Adapter did not start");
        std::this_thread::sleep_for(50ms);
    }

    constexpr int clients = 64;
    const std::string body = R"({"device_id":1,"data":{"temperature":23.5,"humidity":48.2}})";
    std::barrier gate(clients + 1);
    std::vector<std::future<long>> requests;
    requests.reserve(clients);
    try
    {
        for (int i = 0; i < clients; ++i)
            requests.push_back(std::async(std::launch::async, [&] { gate.arrive_and_wait(); return post(body, true); }));
    }
    catch (...)
    {
        for (std::size_t missing = requests.size(); missing < clients; ++missing) gate.arrive_and_drop();
        gate.arrive_and_drop();
        throw;
    }
    gate.arrive_and_wait();
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (stats().at("active").get<int>() < 4)
    {
        require(std::chrono::steady_clock::now() < deadline, "Forwarding never reached four concurrent requests");
        std::this_thread::sleep_for(10ms);
    }
    const auto started = std::chrono::steady_clock::now();
    require(post(body, false) == 401, "Missing device token was accepted");
    const auto elapsed = std::chrono::steady_clock::now() - started;
    require(elapsed < 600ms, "Forwarding blocked adapter request handling");

    int accepted = 0, limited = 0;
    for (auto& request : requests)
    {
        const auto status = request.get();
        require(status == 201 || status == 429, "Unexpected forwarding status: " + std::to_string(status));
        accepted += status == 201;
        limited += status == 429;
    }
    require(accepted && limited, "Overload was not exercised");
    require(stats().at("peak") == 4, "Unexpected Core concurrency");
    adapter.terminate();
    require(adapter.wait(10s) == 0, "Adapter did not shut down cleanly");
    std::cout << "PASS: peak=4, accepted=" << accepted << ", limited=" << limited
              << ", HTTP response=" << std::chrono::duration<double>(elapsed).count() << "s, clean shutdown\n";
}
}

int main(int argc, char** argv)
{
    try
    {
        if (argc == 2 && std::string_view(argv[1]) == "--help")
        {
            std::cout << "Usage: adapter_backpressure_test --adapter PATH --ca PATH --cert PATH --key PATH\n";
            return 0;
        }
        test::require(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK, "Cannot initialize libcurl");
        exercise(test::options(argc, argv), std::filesystem::absolute(argv[0]));
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
