#include <drogon/drogon.h>
#include <drogon/MultiPart.h>

#include <ctime>
#include <map>
#include <mutex>
#include <stdexcept>

namespace
{
using namespace drogon;
using Reply = std::function<void(const HttpResponsePtr&)>;
const Json::Value bot = [] {
    Json::Value value;
    value["id"] = 456789;
    value["is_bot"] = true;
    value["first_name"] = "IoT Test";
    value["username"] = "iot2_test_bot";
    return value;
}();

void respond(const Reply& send, Json::Value result, HttpStatusCode status = k200OK)
{
    Json::Value answer;
    answer["ok"] = status == k200OK;
    answer["result"] = std::move(result);
    auto response = HttpResponse::newHttpJsonResponse(answer);
    response->setStatusCode(status);
    send(response);
}

Json::Value fields(const HttpRequestPtr& request)
{
    if (const auto& json = request->getJsonObject()) return *json;
    Json::Value values(Json::objectValue);
    if (request->getContentType() == CT_MULTIPART_FORM_DATA)
    {
        MultiPartParser parser;
        if (parser.parse(request) != 0) throw std::invalid_argument("Invalid multipart form");
        for (const auto& [key, value] : parser.getParameters()) values[key] = value;
    }
    else
    {
        for (const auto& [key, value] : request->getParameters()) values[key] = value;
    }
    return values;
}

Json::Int64 integer(const Json::Value& value)
{
    if (value.isIntegral()) return value.asInt64();
    const auto text = value.asString();
    std::size_t end = 0;
    const auto number = std::stoll(text, &end);
    if (end != text.size()) throw std::invalid_argument("Invalid numeric field");
    return number;
}

class TelegramMock
{
public:
    void start(const Json::Value& data, const Reply& send)
    {
        const auto id = integer(data["user_id"]);
        Json::Value update;
        auto& message = update["message"];
        message["date"] = Json::Int64(std::time(nullptr));
        message["from"]["id"] = id;
        message["from"]["first_name"] = "Test";
        message["from"]["is_bot"] = false;
        message["chat"]["id"] = data.get("chat_id", id);
        message["chat"]["type"] = data.get("chat_type", "private");
        message["text"] = "/start " + data["payload"].asString();
        Json::Value entity;
        entity["type"] = "bot_command";
        entity["offset"] = 0;
        entity["length"] = 6;
        message["entities"].append(entity);
        Json::UInt updateId;
        {
            std::lock_guard lock(mutex_);
            updateId = updates_.size() + 1;
            update["update_id"] = updateId;
            message["message_id"] = updateId;
            updates_.append(std::move(update));
        }
        respond(send, updateId);
    }

    void replies(const Json::Value& data, const Reply& send)
    {
        const auto chat = integer(data["chat_id"]);
        Json::Value result(Json::arrayValue);
        {
            std::lock_guard lock(mutex_);
            if (const auto it = replies_.find(chat); it != replies_.end()) result = it->second;
        }
        respond(send, std::move(result));
    }

    void getUpdates(const Json::Value& data, const Reply& send)
    {
        const auto offset = integer(data.get("offset", 0));
        Json::Value result(Json::arrayValue);
        {
            std::lock_guard lock(mutex_);
            for (const auto& update : updates_)
                if (update["update_id"].asInt64() >= offset) result.append(update);
        }
        if (!result.empty()) respond(send, std::move(result));
        else app().getLoop()->runAfter(0.25, [send] { respond(send, Json::Value(Json::arrayValue)); });
    }

    void sendMessage(const Json::Value& data, const Reply& send)
    {
        const auto chat = integer(data["chat_id"]);
        const auto text = data["text"].asString();
        {
            std::lock_guard lock(mutex_);
            replies_[chat].append(text);
        }
        Json::Value message;
        message["message_id"] = 1;
        message["date"] = Json::Int64(std::time(nullptr));
        message["from"] = bot;
        message["chat"]["id"] = chat;
        message["chat"]["type"] = "private";
        message["text"] = text;
        respond(send, std::move(message));
    }

private:
    std::mutex mutex_;
    Json::Value updates_{Json::arrayValue};
    std::map<Json::Int64, Json::Value> replies_;
};
}

int main()
{
    TelegramMock mock;
    using Action = void (TelegramMock::*)(const Json::Value&, const Reply&);
    const auto add = [&mock](const std::string& path, Action action) {
        app().registerHandler(path, [&mock, action](const HttpRequestPtr& request, Reply&& send) {
            try { (mock.*action)(fields(request), send); }
            catch (const std::exception&) { respond(send, {}, k400BadRequest); }
        }, {Get, Post});
    };
    add("/start", &TelegramMock::start);
    add("/replies", &TelegramMock::replies);
    add("/bot456789:test-token/getUpdates", &TelegramMock::getUpdates);
    add("/bot456789:test-token/sendMessage", &TelegramMock::sendMessage);
    app().registerHandler("/bot456789:test-token/getMe",
        [](const HttpRequestPtr&, Reply&& send) { respond(send, bot); }, {Get, Post});
    app().setLogLevel(trantor::Logger::kWarn).setThreadNum(2).addListener("0.0.0.0", 8085).run();
}
