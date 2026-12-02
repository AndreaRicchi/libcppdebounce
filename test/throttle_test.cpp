#include "libcppdebounce/throttle.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <exception>
#include <future>
#include <stdexcept>
#include <thread>
#include <vector>

#include "libcppdebounce/detail/scheduler.hpp"

#include "deadlock_hammer.hpp"
#include "sync_helpers.hpp"

using cppdebounce::Throttle;

using namespace std::chrono_literals;

class ThrottleTest : public ::testing::Test {
 protected:
  void SetUp() override { Throttle::reset_for_testing(); }

  void TearDown() override {
    Throttle::reset_for_testing();
    cppdebounce::set_error_handler({});
  }
};

TEST_F(ThrottleTest, ReturnsFalseOnFirstCall) {
  bool throttled = Throttle::throttle("tag1", 1000ms, [] {}, nullptr);
  EXPECT_FALSE(throttled) << "First call should not be throttled";
}

TEST_F(ThrottleTest, ReturnsTrueOnSecondCall) {
  Throttle::throttle("tag1", 1000ms, [] {}, nullptr);
  bool throttled = Throttle::throttle("tag1", 1000ms, [] {}, nullptr);
  EXPECT_TRUE(throttled) << "Second call within duration should be throttled";
}

TEST_F(ThrottleTest, ExecutesOnExecuteImmediately) {
  bool executed = false;
  Throttle::throttle("tag_exec", 1000ms, [&] { executed = true; }, nullptr);
  EXPECT_TRUE(executed) << "onExecute should run synchronously";
}

TEST_F(ThrottleTest, UnthrottlesAfterDuration) {
  const auto start = std::chrono::steady_clock::now();
  Throttle::throttle("tag_time", 100ms, []() -> void {}, nullptr);

  ASSERT_TRUE(wait_for_condition(
      []() -> bool { return !Throttle::is_active("tag_time"); }));
  EXPECT_GE(std::chrono::steady_clock::now() - start, 100ms);

  bool throttled =
      Throttle::throttle("tag_time", 100ms, []() -> void {}, nullptr);
  EXPECT_FALSE(throttled) << "Should be unthrottled after duration expires";
}

TEST_F(ThrottleTest, RunsOnAfterCallback) {
  std::atomic<bool> after_called{false};

  const auto start = std::chrono::steady_clock::now();
  Throttle::throttle(
      "tag_after", 100ms, []() -> void {},
      [&]() -> void { after_called = true; });

  ASSERT_TRUE(wait_for_true(after_called))
      << "onAfter should be called after timeout";
  EXPECT_GE(std::chrono::steady_clock::now() - start, 100ms)
      << "onAfter must not run before the window has closed";
}

TEST_F(ThrottleTest, CancelFreesTagImmediately) {
  Throttle::throttle("tag_cancel", 5000ms, [] {}, nullptr);

  EXPECT_TRUE(Throttle::throttle("tag_cancel", 5000ms, [] {}, nullptr));

  Throttle::cancel("tag_cancel");

  bool throttled = Throttle::throttle("tag_cancel", 100ms, [] {}, nullptr);
  EXPECT_FALSE(throttled) << "Cancel should free the tag immediately";
}

TEST_F(ThrottleTest, CancelDoesNotRunOnAfter) {
  std::atomic<bool> after_called{false};

  Throttle::throttle(
      "tag_no_after", 100ms, []() -> void {},
      [&]() -> void { after_called = true; });

  EXPECT_TRUE(Throttle::cancel("tag_no_after"));

  // Wait well past the window: a cancelled on_after must never run.
  std::this_thread::sleep_for(250ms);
  EXPECT_FALSE(after_called) << "onAfter should NOT run if cancelled manually";
}

TEST_F(ThrottleTest, DifferentTagsDoNotBlockEachOther) {
  Throttle::throttle("TAG_A", 1000ms, [] {}, nullptr);

  bool throttled_b = Throttle::throttle("TAG_B", 1000ms, [] {}, nullptr);

  EXPECT_FALSE(throttled_b) << "Tag B should run even if Tag A is active";
}

TEST_F(ThrottleTest, ThreadSafetyStressTest) {
  // Spawn 10 threads trying to hit the same tag
  // Only ONE should succeed (return false), 9 should fail (return true)

  std::atomic<int> success_count{0};
  std::vector<std::thread> threads;
  const auto spawn_count = 10;

  threads.reserve(spawn_count);
  for (int i = 0; i < spawn_count; ++i) {
    threads.emplace_back([&] {
      if (!Throttle::throttle("stress_tag", 1000ms, [] {}, nullptr)) {
        success_count++;
      }
    });
  }

  for (auto& t : threads) {
    t.join();
  }

  EXPECT_EQ(success_count, 1)
      << "Exactly one thread should have succeeded in acquiring the lock";
}

TEST_F(ThrottleTest, CancelReturnsTrueOnlyForOpenWindow) {
  Throttle::throttle("bool_tag", 500ms, []() -> void {});

  EXPECT_TRUE(Throttle::cancel("bool_tag"));
  EXPECT_FALSE(Throttle::cancel("bool_tag")) << "Nothing left to cancel";
  EXPECT_FALSE(Throttle::cancel("never_scheduled"));
}

TEST_F(ThrottleTest, ThrowingOnExecuteLeavesTagFreeAndPropagates) {
  EXPECT_THROW(
      Throttle::throttle("throw_exec_tag", 10ms,
                         []() -> void { throw std::runtime_error("boom"); }),
      std::runtime_error);

  EXPECT_FALSE(Throttle::is_active("throw_exec_tag"))
      << "A throwing on_execute must not leave the tag throttled";
  EXPECT_FALSE(Throttle::throttle("throw_exec_tag", 10ms, []() -> void {}))
      << "The next call must execute";
}

TEST_F(ThrottleTest, ThrowingOnAfterReachesErrorHandler) {
  std::promise<std::exception_ptr> caught;
  cppdebounce::set_error_handler([&](const std::exception_ptr& error) -> void {
    caught.set_value(error);
  });

  Throttle::throttle(
      "throw_after_tag", 0ms, []() -> void {},
      []() -> void { throw std::runtime_error("boom"); });

  auto error = caught.get_future();
  ASSERT_EQ(error.wait_for(K_SYNC_TIMEOUT), std::future_status::ready)
      << "on_after exceptions must not be swallowed";
  EXPECT_THROW(std::rethrow_exception(error.get()), std::runtime_error);
}

TEST_F(ThrottleTest, ZeroDurationRunsOnAfter) {
  std::atomic<bool> after_called{false};

  Throttle::throttle(
      "zero_tag", 0ms, []() -> void {}, [&]() -> void { after_called = true; });

  EXPECT_TRUE(wait_for_true(after_called));
}

TEST_F(ThrottleTest, CancelWaitsForRunningOnAfter) {
  std::promise<void> release;
  auto gate = release.get_future().share();
  std::atomic<bool> started{false};
  std::atomic<bool> finished{false};

  Throttle::throttle(
      "inflight_tag", 0ms, []() -> void {},
      [&]() -> void {
        started = true;
        gate.wait();
        finished = true;
      });
  ASSERT_TRUE(wait_for_true(started));

  std::atomic<bool> cancel_returned{false};
  bool finished_when_cancel_returned = false;
  std::thread canceller([&]() -> void {
    Throttle::cancel("inflight_tag");
    finished_when_cancel_returned = finished;
    cancel_returned = true;
  });

  std::this_thread::sleep_for(100ms);
  EXPECT_FALSE(cancel_returned) << "cancel must block while on_after runs";

  release.set_value();
  canceller.join();
  EXPECT_TRUE(finished_when_cancel_returned)
      << "cancel must return only after on_after finished";
}

TEST_F(ThrottleTest, CancelFromInsideOnAfterDoesNotBlock) {
  std::atomic<bool> completed{false};

  Throttle::throttle(
      "self_cancel_tag", 0ms, []() -> void {},
      [&]() -> void {
        Throttle::cancel("self_cancel_tag");
        completed = true;
      });

  EXPECT_TRUE(wait_for_true(completed))
      << "cancel from inside on_after must not deadlock";
}

TEST_F(ThrottleTest, IsActiveTrueWhileOnAfterRuns) {
  std::promise<void> release;
  auto gate = release.get_future().share();
  std::atomic<bool> started{false};

  Throttle::throttle(
      "running_tag", 0ms, []() -> void {},
      [&]() -> void {
        started = true;
        gate.wait();
      });
  ASSERT_TRUE(wait_for_true(started));

  EXPECT_TRUE(Throttle::is_active("running_tag"))
      << "The window lasts until on_after has completed";
  EXPECT_TRUE(Throttle::throttle("running_tag", 0ms, []() -> void {}))
      << "Calls during on_after are still throttled";

  release.set_value();
  Throttle::cancel("running_tag");  // waits for on_after to finish
  EXPECT_FALSE(Throttle::is_active("running_tag"));
}

TEST_F(ThrottleTest, ConcurrentExpiryAndCancelDoesNotDeadlock) {
  hammer_without_deadlock([]() -> void {
    Throttle::throttle("deadlock_tag", 0ms, []() -> void {}, []() -> void {});
    Throttle::cancel("deadlock_tag");
  });
}
