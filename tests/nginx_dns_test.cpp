#include "api/http_client.h"
#include "socket_support.h"

#include <nlohmann/json.hpp>

#include <array>
#include <atomic>
#include <fstream>
#include <iostream>
#include <iterator>
#include <poll.h>

namespace
{
using namespace test;
using nlohmann::json;

class DnsServer
{
public:
    DnsServer() : socket_(SOCK_DGRAM), worker_([this](std::stop_token stop) { serve(stop); }) {}
    int port() const { return socket_.port(); }
    void useSecondBackend() { backend_ = 2; }
    int lookups() const { return lookups_; }

private:
    void serve(std::stop_token stop)
    {
        pollfd incoming{socket_.fd(), POLLIN, 0};
        while (!stop.stop_requested())
        {
            if (poll(&incoming, 1, 100) <= 0 || !(incoming.revents & POLLIN)) continue;
            std::array<unsigned char, 512> packet{};
            sockaddr_in peer{};
            socklen_t addressLength = sizeof(peer);
            const auto length = recvfrom(socket_.fd(), packet.data(), packet.size(), 0,
                                         reinterpret_cast<sockaddr*>(&peer), &addressLength);
            if (length < 17 || packet[4] != 0 || packet[5] != 1) continue;
            std::size_t end = 12;
            const auto size = static_cast<std::size_t>(length);
            while (end < size && packet[end] && packet[end] <= 63) end += packet[end] + 1;
            if (end + 5 > size || packet[end] != 0) continue;
            const bool isA = packet[end + 1] == 0 && packet[end + 2] == 1;
            ++lookups_;
            std::vector<unsigned char> reply{packet[0], packet[1], 0x81, 0x80,
                                             0, 1, 0, static_cast<unsigned char>(isA), 0, 0, 0, 0};
            reply.insert(reply.end(), packet.begin() + 12, packet.begin() + end + 5);
            if (isA)
            {
                const std::array<unsigned char, 16> answer{0xc0, 0x0c, 0, 1, 0, 1,
                    0, 0, 0, 1, 0, 4, 127, 0, 0, static_cast<unsigned char>(backend_.load())};
                reply.insert(reply.end(), answer.begin(), answer.end());
            }
            sendto(socket_.fd(), reply.data(), reply.size(), 0,
                   reinterpret_cast<const sockaddr*>(&peer), addressLength);
        }
    }

    LoopbackSocket socket_;
    std::atomic<int> backend_{1}, lookups_{0};
    std::jthread worker_;
};

std::string read(const fs::path& path)
{
    std::ifstream input(path);
    require(input.good(), "Could not open " + path.string());
    return {std::istreambuf_iterator<char>(input), {}};
}

void substitute(std::string& config, std::string_view old, const std::string& replacement)
{
    const auto found = config.find(old);
    require(found != std::string::npos && config.find(old, found + old.size()) == std::string::npos,
            "Nginx fixture drift: expected one instance of " + std::string(old));
    config.replace(found, old.size(), replacement);
}

void exercise(const std::map<std::string, std::string>& values, const fs::path& executable,
              const fs::path& configuration)
{
    const TempDir root("iot-nginx");
    const auto cert = fs::absolute(values.at("cert")).string();
    const auto key = fs::absolute(values.at("key")).string();
    const auto ca = fs::absolute(values.at("ca")).string();
    const auto nginx = values.contains("nginx") ? values.at("nginx") : "nginx";
    const auto port = std::to_string(freePort());
    const auto backendPort = std::to_string(freePort());
    Process backend({(executable.parent_path() / "fixture_backend").string(), "nginx", backendPort});
    DnsServer dns;
    auto config = read(configuration);
    substitute(config, "listen 8443 ssl;", "listen 127.0.0.1:" + port + " ssl;");
    substitute(config, "/etc/nginx/certs/server.crt", '"' + cert + '"');
    substitute(config, "/etc/nginx/certs/server.key", '"' + key + '"');
    substitute(config, "resolver 127.0.0.11 valid=10s ipv6=off;",
               "resolver 127.0.0.1:" + std::to_string(dns.port()) + " valid=1s ipv6=off;");
    substitute(config, "set $core_backend http://iot-core:8080;",
               "set $core_backend http://iot-core.test:" + backendPort + ";");
    substitute(config, "set $adapter_ingress http://http-adapter:8081/telemetry;",
               "set $adapter_ingress http://http-adapter.test:" + backendPort + "/telemetry;");
    const auto configPath = root.path / "nginx.conf";
    const auto logPath = root.path / "error.log";
    {
        std::ofstream output(configPath);
        output << "pid " << root.path / "nginx.pid" << ";\nerror_log " << logPath
               << " warn;\nevents { worker_connections 64; }\nhttp { access_log off;\n";
        for (const char* name : {"client_body", "proxy", "fastcgi", "uwsgi", "scgi"})
            output << name << "_temp_path " << root.path / name << ";\n";
        output << config << "\n}\n";
        require(output.good(), "Could not write Nginx configuration");
    }
    auto command = std::vector<std::string>{nginx, "-p", root.path.string() + '/', "-c", configPath.string(), "-e", "stderr"};
    auto verify = command;
    verify.push_back("-t");
    runCommand(std::move(verify), 5s);
    command.insert(command.end(), {"-g", "daemon off;"});
    Process server(std::move(command));
    const auto url = "https://127.0.0.1:" + port;
    const auto waitFor = [&](std::string_view expected) {
        const auto deadline = std::chrono::steady_clock::now() + 6s;
        std::string lastError;
        while (std::chrono::steady_clock::now() < deadline)
        {
            require(!server.wait() && !backend.wait(), "Nginx or its test backend exited unexpectedly");
            try
            {
                const auto response = HttpClient::request("GET", url + "/health?probe=1", {}, ca, {}, {}, 1s);
                if (response.status == 200 && response.body == expected) return;
                lastError = "HTTP " + std::to_string(response.status) + ": " + response.body;
            }
            catch (const std::exception& error) { lastError = error.what(); }
            std::this_thread::sleep_for(50ms);
        }
        throw std::runtime_error("Nginx did not reach " + std::string(expected) + "; DNS lookups=" +
                                 std::to_string(dns.lookups()) + "; " + lastError + "\n" + read(logPath));
    };
    waitFor("backend-a");
    const json sample = {{"device_id", 1}, {"data", {{"temperature", 22.5}}}};
    const auto response = HttpClient::request("POST", url + "/ingest/telemetry", sample.dump(), ca, {}, "test-device", 3s);
    require(response.status == 201 && json::parse(response.body) == sample, "Nginx ingress did not forward token and data");
    dns.useSecondBackend();
    waitFor("backend-b");
    require(dns.lookups() >= 2, "DNS was not refreshed");
    server.terminate();
    require(server.wait(5s) == 0, "Nginx did not shut down cleanly");
    const auto errors = read(logPath);
    require(errors.find("[emerg]") == std::string::npos && errors.find("[crit]") == std::string::npos &&
            errors.find("[alert]") == std::string::npos, errors);
    std::cout << "PASS: " << configuration.string() << ": verified TLS and backend IP refresh without Nginx restart\n";
}
}

int main(int argc, char** argv)
{
    try
    {
        const auto values = test::options(argc, argv);
        test::runCommand({"openssl", "verify", "-x509_strict", "-purpose", "sslserver", "-verify_ip", "127.0.0.1",
                          "-CAfile", values.at("ca"), values.at("cert")}, std::chrono::seconds(5));
        for (const auto* config : {"nginx/core-tls.conf", "tests/nginx.conf"})
            exercise(values, std::filesystem::absolute(argv[0]), std::filesystem::path(IOT_PROJECT_ROOT) / config);
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
