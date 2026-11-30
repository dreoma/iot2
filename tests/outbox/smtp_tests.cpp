#include <gtest/gtest.h>
#include "notifications/EmailNotifier.h"
#include <curl/curl.h>
#include <json/reader.h>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <sstream>
#include <thread>
#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace
{
class SmtpErrorServer
{
  public:
    explicit SmtpErrorServer(int status) {
        fd_ = socket(AF_INET, SOCK_STREAM, 0);
        if (fd_ < 0) throw std::runtime_error("test socket failed");
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(fd_, reinterpret_cast<sockaddr *>(&address), sizeof(address)) || listen(fd_, 1)) {
            close(fd_);
            throw std::runtime_error("test socket bind failed");
        }
        socklen_t length = sizeof(address);
        getsockname(fd_, reinterpret_cast<sockaddr *>(&address), &length);
        url_ = "smtp://127.0.0.1:" + std::to_string(ntohs(address.sin_port));
        thread_ = std::thread([this, status] {
            pollfd ready{fd_, POLLIN, 0};
            if (poll(&ready, 1, 5000) <= 0) return;
            const int client = accept(fd_, nullptr, nullptr);
            if (client < 0) return;
#ifdef SO_NOSIGPIPE
            const int noSigpipe = 1;
            setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &noSigpipe, sizeof(noSigpipe));
#endif
            timeval timeout{3, 0};
            setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
            auto reply = [client](const std::string &text) {
#ifdef MSG_NOSIGNAL
                constexpr int flags = MSG_NOSIGNAL;
#else
                constexpr int flags = 0;
#endif
                return send(client, text.data(), text.size(), flags) > 0;
            };
            reply("220 localhost SMTP test\r\n");
            std::string line;
            char byte = 0;
            while (recv(client, &byte, 1, 0) == 1) {
                line += byte;
                if (line.size() > 4096) break;
                if (byte != '\n') continue;
                if (line.starts_with("MAIL FROM:")) {
                    reply(std::to_string(status) + " injected test failure\r\n");
                    break;
                }
                if (!reply("250 localhost\r\n")) break;
                line.clear();
            }
            close(client);
        });
    }
    ~SmtpErrorServer() { if (thread_.joinable()) thread_.join(); close(fd_); }
    const std::string &url() const { return url_; }
  private:
    int fd_ = -1;
    std::thread thread_;
    std::string url_;
};

size_t append(char *data, size_t size, size_t count, void *output) {
    static_cast<std::string *>(output)->append(data, size * count);
    return size * count;
}
Json::Value getJson(const std::string &url) {
    const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), &curl_easy_cleanup);
    if (!curl) throw std::runtime_error("curl init failed");
    std::string body;
    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_NOPROXY, "*");
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, append);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, 5L);
    if (curl_easy_perform(curl.get()) != CURLE_OK) throw std::runtime_error("Mailpit API unavailable");
    long status = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
    if (status != 200) throw std::runtime_error("Mailpit API failed");
    Json::Value json;
    Json::CharReaderBuilder reader;
    std::istringstream input(body);
    std::string errors;
    if (!Json::parseFromStream(reader, input, &json, &errors)) throw std::runtime_error("invalid Mailpit JSON");
    return json;
}
}

TEST(EmailTransportTest, RejectsHeaderInjectionBeforeNetwork) {
    EmailNotifier notifier({"smtp://127.0.0.1:1", "", "", "iot@example.invalid"});
    Notification n; n.email = "bad@example.invalid\r\nBcc: stranger@example.invalid";
    EXPECT_EQ(notifier.deliver(n), DeliveryOutcome::PermanentFailure);
}

TEST(EmailTransportTest, RejectsUnexpectedProtocolBeforeNetwork) {
    EmailNotifier notifier({"file:///etc/passwd", "", "", "iot@example.invalid"});
    Notification n; n.email = "test@example.invalid";
    EXPECT_EQ(notifier.deliver(n), DeliveryOutcome::PermanentFailure);
}

TEST(EmailTransportTest, ClassifiesTemporarySmtpFailure) {
    SmtpErrorServer server(421);
    EmailNotifier notifier({server.url(), "", "", "iot@example.invalid"});
    Notification n; n.email = "test@example.invalid";
    EXPECT_EQ(notifier.deliver(n), DeliveryOutcome::RetryableFailure);
}

TEST(EmailTransportTest, ClassifiesPermanentSmtpFailure) {
    SmtpErrorServer server(550);
    EmailNotifier notifier({server.url(), "", "", "iot@example.invalid"});
    Notification n; n.email = "test@example.invalid";
    EXPECT_EQ(notifier.deliver(n), DeliveryOutcome::PermanentFailure);
}

TEST(EmailTransportTest, DeliversUtf8MultipartToLocalMailpit) {
    const char *smtp = std::getenv("IOT_TEST_SMTP_URL");
    const char *api = std::getenv("IOT_TEST_MAILPIT_URL");
    if (!smtp || !api) GTEST_SKIP() << "Set isolated localhost Mailpit SMTP/API URLs";
    ASSERT_TRUE(std::string(smtp).starts_with("smtp://127.0.0.1:"));
    ASSERT_TRUE(std::string(api).starts_with("http://127.0.0.1:"));
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    Notification n;
    n.email = "mailpit-" + std::to_string(stamp) + "@example.invalid";
    n.userId = 1; n.deviceId = 2; n.ruleId = 3; n.telemetryId = 4;
    n.deviceName = "Датчик температуры"; n.message = "Температура выше порога";
    n.field = "temperature"; n.previousValue = "20"; n.currentValue = "30";
    EmailNotifier notifier({smtp, "", "", "iot@example.invalid"});
    ASSERT_EQ(notifier.deliver(n), DeliveryOutcome::Sent);
    const auto list = getJson(std::string(api) + "/api/v1/messages");
    ASSERT_TRUE(list["messages"].isArray());
    std::string id;
    for (const auto &message : list["messages"])
        for (const auto &recipient : message["To"])
            if (recipient["Address"].asString() == n.email) id = message["ID"].asString();
    ASSERT_FALSE(id.empty());
    const auto saved = getJson(std::string(api) + "/api/v1/message/" + id);
    EXPECT_NE(saved["Text"].asString().find(n.message), std::string::npos);
    EXPECT_NE(saved["HTML"].asString().find(n.deviceName), std::string::npos);
    EXPECT_EQ(saved["Subject"].asString(), "IoT: сработало правило — " + n.deviceName);
}
