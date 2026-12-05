#include <gtest/gtest.h>
#include "services/NotificationService.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <limits>
#include <memory>
#include <stdexcept>
#include <thread>

namespace
{
enum class Failure { ReturnFalse, StandardException, NonStandardException };

class StubNotifier : public INotifier
{
  public:
    StubNotifier(std::atomic<int> &attempts, int failures,
                 Failure failure = Failure::ReturnFalse)
        : attempts_(attempts), failures_(failures), failure_(failure) {}

    bool send(const Notification &) override
    {
        const int attempt = ++attempts_;
        if (attempt > failures_) return true;
        if (failure_ == Failure::StandardException)
            throw std::runtime_error("simulated transport failure");
        if (failure_ == Failure::NonStandardException) throw 42;
        return false;
    }
    const char *name() const override { return "stub"; }

  private:
    std::atomic<int> &attempts_;
    int failures_;
    Failure failure_;
};

class ThrowingNameNotifier : public StubNotifier
{
  public:
    explicit ThrowingNameNotifier(std::atomic<int>& attempts)
        : StubNotifier(attempts, std::numeric_limits<int>::max()) {}
    const char* name() const override { throw std::runtime_error("private channel data"); }
};

class RecordingNotifier : public INotifier
{
  public:
    explicit RecordingNotifier(std::vector<int64_t>& received) : received_(received) {}
    bool send(const Notification& n) override
    {
        received_.push_back(n.telemetryId);
        return true;
    }
    const char* name() const override { return "recording"; }

  private:
    std::vector<int64_t>& received_;
};

class CallbackNotifier : public INotifier
{
  public:
    explicit CallbackNotifier(std::function<bool(const Notification&)> send)
        : send_(std::move(send)) {}
    bool send(const Notification& n) override { return send_(n); }
    const char* name() const override { return "callback"; }

  private:
    std::function<bool(const Notification&)> send_;
};
}

TEST(NotificationServiceTest, BoundsAttemptsAndContinuesOtherChannels)
{
    std::atomic<int> failing{0}, healthy{0};
    {
        std::vector<std::unique_ptr<INotifier>> channels;
        channels.push_back(std::make_unique<StubNotifier>(failing, 100));
        channels.push_back(std::make_unique<StubNotifier>(healthy, 0));
        NotificationService service(std::move(channels));
        service.notify(Notification{});
    }  // Destruction waits for the enqueued notification to finish.
    EXPECT_EQ(failing.load(), 3);
    EXPECT_EQ(healthy.load(), 1);
}

TEST(NotificationServiceTest, RecoversFromTemporaryExceptions)
{
    std::atomic<int> attempts{0};
    {
        std::vector<std::unique_ptr<INotifier>> channels;
        channels.push_back(std::make_unique<StubNotifier>(attempts, 1, Failure::StandardException));
        NotificationService service(std::move(channels));
        service.notify(Notification{});
    }
    EXPECT_EQ(attempts.load(), 2);
}

TEST(NotificationServiceTest, RecoversFromNonStandardExceptions)
{
    std::atomic<int> attempts{0};
    {
        std::vector<std::unique_ptr<INotifier>> channels;
        channels.push_back(std::make_unique<StubNotifier>(attempts, 2, Failure::NonStandardException));
        NotificationService service(std::move(channels));
        service.notify(Notification{});
    }
    EXPECT_EQ(attempts.load(), 3);
}

TEST(NotificationServiceTest, RetriesWithBackoffWhileServiceIsRunning)
{
    using Clock = std::chrono::steady_clock;
    std::vector<Clock::time_point> attempts;
    std::promise<void> sent;
    auto completion = sent.get_future();
    {
        std::vector<std::unique_ptr<INotifier>> channels;
        channels.push_back(std::make_unique<CallbackNotifier>([&](const Notification&) {
            attempts.push_back(Clock::now());
            if (attempts.size() < 3) return false;
            sent.set_value();
            return true;
        }));
        NotificationService service(std::move(channels));
        service.notify(Notification{});
        EXPECT_EQ(completion.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    }
    ASSERT_EQ(attempts.size(), 3u);
    EXPECT_GE(attempts[1] - attempts[0], std::chrono::milliseconds(100));
    EXPECT_GE(attempts[2] - attempts[1], std::chrono::milliseconds(200));
}

TEST(NotificationServiceTest, BoundsExceptionsPerChannelAndNotification)
{
    std::atomic<int> standard{0}, nonStandard{0}, healthy{0};
    {
        std::vector<std::unique_ptr<INotifier>> channels;
        channels.push_back(std::make_unique<StubNotifier>(standard, 100, Failure::StandardException));
        channels.push_back(std::make_unique<StubNotifier>(nonStandard, 100, Failure::NonStandardException));
        channels.push_back(std::make_unique<StubNotifier>(healthy, 0));
        NotificationService service(std::move(channels));
        service.notify(Notification{});
        service.notify(Notification{});
    }
    EXPECT_EQ(standard.load(), 6);
    EXPECT_EQ(nonStandard.load(), 6);
    EXPECT_EQ(healthy.load(), 2);
}

TEST(NotificationServiceTest, ThrowingNameDoesNotStopOtherChannelsOrNotifications)
{
    std::atomic<int> failing{0}, healthy{0};
    {
        std::vector<std::unique_ptr<INotifier>> channels;
        channels.push_back(std::make_unique<ThrowingNameNotifier>(failing));
        channels.push_back(std::make_unique<StubNotifier>(healthy, 0));
        NotificationService service(std::move(channels));
        service.notify(Notification{});
        service.notify(Notification{});
    }
    EXPECT_EQ(failing.load(), 6);
    EXPECT_EQ(healthy.load(), 2);
}

TEST(NotificationServiceTest, RejectsNullChannelBeforeStartingWorker)
{
    std::vector<std::unique_ptr<INotifier>> channels;
    channels.push_back(nullptr);
    EXPECT_THROW(NotificationService service(std::move(channels)), std::invalid_argument);
}

TEST(NotificationServiceTest, StopsWithEmptyQueue)
{
    std::atomic<int> attempts{0};
    {
        std::vector<std::unique_ptr<INotifier>> channels;
        channels.push_back(std::make_unique<StubNotifier>(attempts, 0));
        NotificationService service(std::move(channels));
    }
    EXPECT_EQ(attempts.load(), 0);
}

TEST(NotificationServiceTest, DrainsQueueWithoutChannels)
{
    NotificationService service({});
    service.notify(Notification{});
    service.notify(Notification{});
}

TEST(NotificationServiceTest, DestructionWaitsForInFlightSendAndDrainsQueuedNotifications)
{
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false, release = false;
    std::vector<int64_t> received;
    std::vector<std::unique_ptr<INotifier>> channels;
    channels.push_back(std::make_unique<CallbackNotifier>([&](const Notification& n) {
        if (n.telemetryId == 0) {
            std::unique_lock<std::mutex> lock(mutex);
            entered = true;
            cv.notify_all();
            cv.wait(lock, [&] { return release; });
        }
        received.push_back(n.telemetryId);
        return true;
    }));
    auto service = std::make_unique<NotificationService>(std::move(channels));
    service->notify(Notification{});
    {
        std::unique_lock<std::mutex> lock(mutex);
        // Не выходим через ASSERT: заблокированный send в любом случае нужно освободить.
        EXPECT_TRUE(cv.wait_for(lock, std::chrono::seconds(5), [&] { return entered; }));
    }
    for (int64_t id = 1; id <= 10; ++id) {
        Notification n;
        n.telemetryId = id;
        service->notify(std::move(n));
    }
    std::promise<void> shutdownStarted, shutdownFinished;
    auto started = shutdownStarted.get_future();
    auto finished = shutdownFinished.get_future();
    std::thread shutdown([owned = std::move(service), &shutdownStarted, &shutdownFinished]() mutable {
        shutdownStarted.set_value();
        owned.reset();
        shutdownFinished.set_value();
    });
    started.wait();
    EXPECT_EQ(finished.wait_for(std::chrono::milliseconds(20)), std::future_status::timeout);
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
    }
    cv.notify_all();
    shutdown.join();
    ASSERT_EQ(received.size(), 11u);
    for (size_t i = 0; i < received.size(); ++i) EXPECT_EQ(received[i], i);
}

TEST(NotificationServiceTest, ConcurrentProducersAreDrainedExactlyOnceInOrderPerProducer)
{
    constexpr int producerCount = 8;
    constexpr int notificationsPerProducer = 100;
    std::vector<int64_t> received;
    {
        std::vector<std::unique_ptr<INotifier>> channels;
        channels.push_back(std::make_unique<RecordingNotifier>(received));
        NotificationService service(std::move(channels));
        std::vector<std::thread> producers;
        for (int producer = 0; producer < producerCount; ++producer) {
            producers.emplace_back([&, producer] {
                for (int i = 0; i < notificationsPerProducer; ++i) {
                    Notification n;
                    n.telemetryId = producer * notificationsPerProducer + i;
                    service.notify(std::move(n));
                }
            });
        }
        // Производители завершаются до разрушения сервиса. received читается после join worker.
        for (auto& producer : producers) producer.join();
    }
    ASSERT_EQ(received.size(), producerCount * notificationsPerProducer);
    for (int producer = 0; producer < producerCount; ++producer) {
        int next = producer * notificationsPerProducer;
        for (int64_t id : received) {
            if (id / notificationsPerProducer == producer) { EXPECT_EQ(id, next++); }
        }
        EXPECT_EQ(next, (producer + 1) * notificationsPerProducer);
    }
    std::sort(received.begin(), received.end());
    for (size_t i = 0; i < received.size(); ++i) EXPECT_EQ(received[i], i);
}
