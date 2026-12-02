#include "libcppdebounce/detail/scheduler.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <exception>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "sync_helpers.hpp"

using cppdebounce::detail::Scheduler;
using namespace std::chrono_literals;

namespace {

constexpr auto K_WAIT = 2s;

auto scheduler() -> Scheduler& { return Scheduler::instance(); }

}  // namespace

class SchedulerTest : public ::testing::Test {
 protected:
  void TearDown() override { scheduler().set_error_handler({}); }
};

TEST_F(SchedulerTest, FiresAfterDelay) {
  std::promise<void> fired;
  auto done = fired.get_future();
  const auto start = std::chrono::steady_clock::now();

  scheduler().schedule(20ms, [&]() -> void { fired.set_value(); });

  ASSERT_EQ(done.wait_for(K_WAIT), std::future_status::ready);
  EXPECT_GE(std::chrono::steady_clock::now() - start, 20ms);
}

TEST_F(SchedulerTest, FiresInDeadlineOrder) {
  std::mutex mtx;
  std::vector<int> order;
  std::promise<void> both_fired;

  auto record = [&](int value) -> void {
    std::scoped_lock lock(mtx);
    order.push_back(value);
    if (order.size() == 2) {
      both_fired.set_value();
    }
  };

  scheduler().schedule(60ms, [&]() -> void { record(2); });
  scheduler().schedule(20ms, [&]() -> void { record(1); });

  ASSERT_EQ(both_fired.get_future().wait_for(K_WAIT),
            std::future_status::ready);
  EXPECT_EQ(order, (std::vector<int>{1, 2}));
}

TEST_F(SchedulerTest, ZeroDelayFiresPromptly) {
  std::promise<void> fired;

  scheduler().schedule(0ms, [&]() -> void { fired.set_value(); });

  EXPECT_EQ(fired.get_future().wait_for(K_WAIT), std::future_status::ready);
}

TEST_F(SchedulerTest, CancelQueuedTaskReturnsTrueAndTaskNeverRuns) {
  std::atomic<bool> ran{false};

  const auto id = scheduler().schedule(50ms, [&]() -> void { ran = true; });
  EXPECT_TRUE(scheduler().is_pending(id));

  EXPECT_TRUE(scheduler().cancel(id, /*wait=*/false));
  EXPECT_FALSE(scheduler().is_pending(id));

  std::this_thread::sleep_for(150ms);
  EXPECT_FALSE(ran) << "A cancelled task must never run";
}

TEST_F(SchedulerTest, CancelDestroysTaskOutsideLock) {
  std::atomic<bool> destroyed{false};
  auto guard = std::make_shared<RunsOnDestroy>([&]() -> void {
    static_cast<void>(scheduler().is_pending(Scheduler::K_NO_TASK));
    destroyed = true;
  });

  const auto id =
      scheduler().schedule(1h, [guard = std::move(guard)]() -> void {});

  EXPECT_TRUE(scheduler().cancel(id, /*wait=*/false));
  EXPECT_TRUE(destroyed)
      << "The task's destructor may call back into the scheduler";
}

TEST_F(SchedulerTest, CancelUnknownTaskReturnsFalse) {
  EXPECT_FALSE(scheduler().cancel(0, /*wait=*/true));
  EXPECT_FALSE(scheduler().cancel(0, /*wait=*/false));
  EXPECT_FALSE(scheduler().is_pending(0));
}

TEST_F(SchedulerTest, CancelWithWaitBlocksUntilRunningTaskFinishes) {
  std::promise<void> started;
  std::promise<void> release;
  auto gate = release.get_future().share();
  std::atomic<bool> finished{false};

  const auto id = scheduler().schedule(0ms, [&]() -> void {
    started.set_value();
    gate.wait();
    finished = true;
  });
  ASSERT_EQ(started.get_future().wait_for(K_WAIT), std::future_status::ready);

  std::atomic<bool> cancel_returned{false};
  bool was_pending = true;
  bool finished_when_cancel_returned = false;
  std::thread canceller([&]() -> void {
    was_pending = scheduler().cancel(id, /*wait=*/true);
    finished_when_cancel_returned = finished;
    cancel_returned = true;
  });

  std::this_thread::sleep_for(100ms);
  EXPECT_FALSE(cancel_returned) << "cancel must block while the task runs";

  release.set_value();
  canceller.join();

  EXPECT_FALSE(was_pending) << "A running task is not pending";
  EXPECT_TRUE(finished_when_cancel_returned)
      << "cancel must return only after the task finished";
}

TEST_F(SchedulerTest, CancelWithWaitFromInsideTaskDoesNotBlock) {
  std::atomic<Scheduler::TaskId> own_id{0};
  std::promise<bool> result;

  own_id = scheduler().schedule(20ms, [&]() -> void {
    result.set_value(scheduler().cancel(own_id, /*wait=*/true));
  });

  auto done = result.get_future();
  ASSERT_EQ(done.wait_for(K_WAIT), std::future_status::ready)
      << "cancel from inside the running task must not deadlock";
  EXPECT_FALSE(done.get());
}

TEST_F(SchedulerTest, ExceptionReachesHandlerAndSchedulerKeepsRunning) {
  std::promise<std::exception_ptr> caught;
  scheduler().set_error_handler([&](const std::exception_ptr& error) -> void {
    caught.set_value(error);
  });

  scheduler().schedule(0ms, []() -> void { throw std::runtime_error("boom"); });

  auto error = caught.get_future();
  ASSERT_EQ(error.wait_for(K_WAIT), std::future_status::ready);
  EXPECT_THROW(std::rethrow_exception(error.get()), std::runtime_error);

  std::promise<void> next_fired;
  scheduler().schedule(0ms, [&]() -> void { next_fired.set_value(); });
  EXPECT_EQ(next_fired.get_future().wait_for(K_WAIT), std::future_status::ready)
      << "The scheduler must survive a throwing task";
}

TEST_F(SchedulerTest, DefaultHandlerTerminatesOnException) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(
      {
        scheduler().set_error_handler({});
        scheduler().schedule(
            0ms, []() -> void { throw std::runtime_error("boom"); });
        std::this_thread::sleep_for(K_WAIT);
      },
      "");
}

TEST_F(SchedulerTest, IsPendingReflectsQueueState) {
  std::promise<void> fired;

  const auto id =
      scheduler().schedule(30ms, [&]() -> void { fired.set_value(); });
  EXPECT_TRUE(scheduler().is_pending(id));

  ASSERT_EQ(fired.get_future().wait_for(K_WAIT), std::future_status::ready);
  // The task has started; once it has fully finished it is no longer pending.
  EXPECT_FALSE(scheduler().cancel(id, /*wait=*/true));
  EXPECT_FALSE(scheduler().is_pending(id));
}
