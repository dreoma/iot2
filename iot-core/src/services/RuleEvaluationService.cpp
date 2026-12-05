#include "RuleEvaluationService.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <stdexcept>
#include <utility>

namespace {
using namespace std::chrono_literals;

bool positiveId(const Json::Value &value)
{ return value.isInt64() && value.asInt64() > 0; }

bool validSnapshot(const RuleEvaluationRepository::Job &job)
{
    const auto &s = job.context;
    return s.isObject() && positiveId(s["id"]) && positiveId(s["device_id"]) &&
        positiveId(s["user_id"]) && s["id"].asInt64() == job.telemetryId &&
        s["device_id"].asInt64() == job.deviceId && s["user_id"].asInt64() == job.userId &&
        s["notifications_enabled"].isBool() && s["device_name"].isString() &&
        s["mail"].isString() && s.isMember("telegram_id") &&
        (s["telegram_id"].isNull() || s["telegram_id"].isInt64()) &&
        s["received_at"].isString() && !s["received_at"].asString().empty() &&
        s["data"].isObject() && s["previous_data"].isObject();
}

bool disabledSnapshot(const Json::Value &s)
{
    return s.isObject() && s["notifications_enabled"].isBool() &&
        (!s["notifications_enabled"].asBool() ||
         (s.isMember("user_id") && s["user_id"].isNull()));
}
}

struct RuleEvaluationService::State
{
    State(std::shared_ptr<NotificationService> notifications,
          drogon::orm::DbClientPtr mainDb, drogon::orm::DbClientPtr rulesDb)
        : repository(std::move(mainDb)), engine(std::move(notifications), std::move(rulesDb)) {}
    RuleEvaluationRepository repository;
    RuleEngine engine;
    std::atomic<bool> stopping{false};
    std::mutex mutex;
    std::condition_variable cv;
    unsigned active = 0;
};

RuleEvaluationService::RuleEvaluationService(std::shared_ptr<NotificationService> notifications)
    : notifications_(std::move(notifications))
{
    if (!notifications_) throw std::invalid_argument("notification service is required");
}

RuleEvaluationService::~RuleEvaluationService() { stop(); }

void RuleEvaluationService::start(drogon::orm::DbClientPtr mainDb, drogon::orm::DbClientPtr rulesDb)
{
    std::lock_guard<std::mutex> lock(lifecycle_);
    if (state_) throw std::logic_error("rule evaluation already started");
    if (!mainDb || !rulesDb) throw std::invalid_argument("both databases are required");
    mainDb->setTimeout(5);
    rulesDb->setTimeout(5);
    auto state = std::make_shared<State>(notifications_, std::move(mainDb), std::move(rulesDb));
    worker_ = std::thread([state] { worker(state); });
    state_ = std::move(state);
}

void RuleEvaluationService::stop()
{
    std::lock_guard<std::mutex> stopping(stopping_);
    std::shared_ptr<State> state;
    {
        std::lock_guard<std::mutex> lock(lifecycle_);
        state = state_;
        if (!state) return;
        std::lock_guard<std::mutex> pending(state->mutex);
        state->stopping = true;
    }
    state->cv.notify_all();
    if (worker_.joinable()) worker_.join(); // at most one bounded claim query
    std::unique_lock<std::mutex> pending(state->mutex);
    state->cv.wait_for(pending, 16s, [&] { return state->active == 0; });
}

void RuleEvaluationService::evaluateNow(const Json::Value &stored, const std::string &leaseToken,
                                      RuleEngine::Done callback)
{
    if (leaseToken.empty()) {
        callback(disabledSnapshot(stored), 0);
        return;
    }
    std::shared_ptr<State> state;
    {
        std::lock_guard<std::mutex> lock(lifecycle_);
        state = state_;
    }
    if (!state) { callback(false, 0); return; }
    RuleEvaluationRepository::Job job{
        stored.isObject() && positiveId(stored["id"]) ? stored["id"].asInt64() : 0,
        stored.isObject() && positiveId(stored["device_id"]) ? stored["device_id"].asInt64() : 0,
        stored.isObject() && positiveId(stored["user_id"]) ? stored["user_id"].asInt64() : 0,
        1, stored, leaseToken};
    evaluate(state, job, std::move(callback));
}

void RuleEvaluationService::evaluate(const std::shared_ptr<State> &state,
                                     const RuleEvaluationRepository::Job &job,
                                     RuleEngine::Done callback)
{
    bool stopped;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        stopped = state->stopping;
        if (!stopped) ++state->active;
    }
    if (stopped) { callback(false, 0); return; }
    // Own every callback dependency independently of the service object. A
    // bounded stop can leave a late callback, without dangling this/promise.
    auto completed = std::make_shared<std::atomic<bool>>(false);
    auto done = [state, completed, callback = std::move(callback)](bool ok, int count) {
        if (completed->exchange(true)) return;
        // Drain includes the entire user callback, not just its DB mark.
        // A throwing consumer must not strand active or kill the DB loop.
        try { callback(ok, count); } catch (...) {}
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            --state->active;
        }
        state->cv.notify_all();
    };
    auto error = [done](const drogon::orm::DrogonDbException &) { done(false, 0); };
    try {
        if (!validSnapshot(job)) {
            if (job.telemetryId <= 0) { done(false, 0); return; }
            state->repository.fail(job.telemetryId, job.leaseToken,
                [done](bool) { done(false, 0); }, error);
            return;
        }
        state->engine.evaluate(job.context,
            [state, id = job.telemetryId, lease = job.leaseToken, done, error](bool ok, int count) {
                if (state->stopping) { done(false, 0); return; }
                // A notification commit followed by a failed main-DB mark is
                // recovered by the next lease; outbox uniqueness deduplicates.
                if (ok)
                    state->repository.finish(id, lease,
                        [done, count](bool applied) { done(applied, applied ? count : 0); }, error);
                else
                    state->repository.retry(id, lease,
                        [done](bool) { done(false, 0); }, error);
            });
    } catch (...) {
        // Never log a snapshot, credentials, SQL, or exception text.
        done(false, 0);
    }
}

void RuleEvaluationService::worker(const std::shared_ptr<State> &state)
{
    while (!state->stopping) {
        try {
            const auto job = state->repository.claimReady();
            if (state->stopping) return;
            if (job) {
                auto promise = std::make_shared<std::promise<void>>();
                auto future = promise->get_future();
                evaluate(state, *job, [promise](bool, int) { promise->set_value(); });
                const auto deadline = std::chrono::steady_clock::now() + 16s;
                // Futures are waited on only here, never on a DB/event thread.
                while (future.wait_for(50ms) != std::future_status::ready) {
                    if (state->stopping) return;
                    if (std::chrono::steady_clock::now() >= deadline) break;
                }
                continue;
            }
        } catch (...) {} // Main DB outages leave jobs durable and polling resumes.
        std::unique_lock<std::mutex> lock(state->mutex);
        state->cv.wait_for(lock, 250ms, [&] { return state->stopping.load(); });
    }
}
