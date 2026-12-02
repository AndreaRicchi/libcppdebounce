#include "libcppdebounce/debounce.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "libcppdebounce/detail/scheduler.hpp"

#include "deadlock_hammer.hpp"
#include "sync_helpers.hpp"

using cppdebounce::Debounce;

using namespace std::chrono_literals;

namespace {

// A callable whose copy constructor throws once it has been armed.
class ThrowsOnCopy {
 public:
  explicit ThrowsOnCopy(std::shared_ptr<std::atomic<bool>> armed)
      : armed_(std::move(armed)) {}
  ThrowsOnCopy(const ThrowsOnCopy& other) : armed_(other.armed_) {
    if (*armed_) {
      throw std::runtime_error("copy failed");
    }
  }
  ThrowsOnCopy(ThrowsOnCopy&&) = default;
  auto operator=(const ThrowsOnCopy&) -> ThrowsOnCopy& = delete;
  auto operator=(ThrowsOnCopy&&) -> ThrowsOnCopy& = default;
  ~ThrowsOnCopy() = default;

  void operator()() const {}

 private:
  std::shared_ptr<std::atomic<bool>> armed_;
};

}  // namespace

class DebounceTest : public ::testing::Test {
 protected:
  void SetUp() override { Debounce::reset_for_testing(); }

  void TearDown() override {
    Debounce::reset_for_testing();
    cppdebounce::set_error_handler({});
  }
};

TEST_F(DebounceTest, ExecutesAfterDelay) {
  std::atomic<bool> executed{false};

  const auto start = std::chrono::steady_clock::now();
  Debounce::debounce("basic_tag", 100ms, [&]() -> void { executed = true; });

  EXPECT_TRUE(wait_for_true(executed))
      << "Callback should execute after the duration expires";
  EXPECT_GE(std::chrono::steady_clock::now() - start, 100ms);
}

TEST_F(DebounceTest, SubsequentCallsResetTimer) {
  std::atomic<bool> first_ran{false};
  std::atomic<bool> second_ran{false};

  // Long enough that the first call can only end by being replaced.
  Debounce::debounce("reset_tag", 5s, [&]() -> void { first_ran = true; });

  const auto second_call = std::chrono::steady_clock::now();
  Debounce::debounce("reset_tag", 100ms, [&]() -> void { second_ran = true; });

  ASSERT_TRUE(wait_for_true(second_ran));
  EXPECT_GE(std::chrono::steady_clock::now() - second_call, 100ms)
      << "The second call must restart the delay";
  EXPECT_FALSE(first_ran) << "Only the last call should execute";
}

TEST_F(DebounceTest, ManualCancelPreventsExecution) {
  std::atomic<bool> executed{false};

  Debounce::debounce("cancel_tag", 50ms, [&]() -> void { executed = true; });

  EXPECT_TRUE(Debounce::cancel("cancel_tag"));

  std::this_thread::sleep_for(150ms);
  EXPECT_FALSE(executed) << "Cancelled operation should never run";
}

TEST_F(DebounceTest, CancelRemovesPendingStatus) {
  Debounce::debounce("status_tag", 500ms, []() -> void {});

  EXPECT_TRUE(Debounce::is_pending("status_tag"));

  Debounce::cancel("status_tag");

  EXPECT_FALSE(Debounce::is_pending("status_tag"));
}

TEST_F(DebounceTest, DifferentTagsRunIndependently) {
  std::atomic<bool> a_ran{false};
  std::atomic<bool> b_ran{false};
  std::atomic<bool> a_ran_before_b{false};

  Debounce::debounce("TAG_A", 100ms, [&]() -> void { a_ran = true; });
  Debounce::debounce("TAG_B", 300ms, [&]() -> void {
    a_ran_before_b = a_ran.load();
    b_ran = true;
  });

  ASSERT_TRUE(wait_for_true(b_ran));
  EXPECT_TRUE(a_ran_before_b) << "A has the shorter delay and must run first";
}

TEST_F(DebounceTest, RapidFireOnlyRunsLast) {
  std::atomic<int> run_count{0};
  constexpr int K_SPAM_COUNT = 100;

  for (int i = 0; i < K_SPAM_COUNT; ++i) {
    Debounce::debounce("spam_tag", 1000ms, [&]() -> void { run_count++; });
    std::this_thread::sleep_for(1ms);
    EXPECT_EQ(run_count, 0) << "Intermediate calls should not execute";
  }

  ASSERT_TRUE(wait_for_count(run_count, 1));
  std::this_thread::sleep_for(50ms);
  EXPECT_EQ(run_count, 1)
      << "Even after 100 rapid calls, only the final one should execute";
}

TEST_F(DebounceTest, CancelReturnsTrueOnlyForPendingOperation) {
  Debounce::debounce("bool_tag", 500ms, []() -> void {});

  EXPECT_TRUE(Debounce::cancel("bool_tag"));
  EXPECT_FALSE(Debounce::cancel("bool_tag")) << "Nothing left to cancel";
  EXPECT_FALSE(Debounce::cancel("never_scheduled"));
}

TEST_F(DebounceTest, ZeroDurationRunsCallback) {
  std::atomic<bool> executed{false};

  Debounce::debounce("zero_tag", 0ms, [&]() -> void { executed = true; });

  EXPECT_TRUE(wait_for_true(executed));
}

TEST_F(DebounceTest, CancelWaitsForRunningCallback) {
  std::promise<void> release;
  auto gate = release.get_future().share();
  std::atomic<bool> started{false};
  std::atomic<bool> finished{false};

  Debounce::debounce("inflight_tag", 0ms, [&]() -> void {
    started = true;
    gate.wait();
    finished = true;
  });
  ASSERT_TRUE(wait_for_true(started));

  std::atomic<bool> cancel_returned{false};
  bool finished_when_cancel_returned = false;
  std::thread canceller([&]() -> void {
    Debounce::cancel("inflight_tag");
    finished_when_cancel_returned = finished;
    cancel_returned = true;
  });

  std::this_thread::sleep_for(100ms);
  EXPECT_FALSE(cancel_returned) << "cancel must block while the callback runs";

  release.set_value();
  canceller.join();
  EXPECT_TRUE(finished_when_cancel_returned)
      << "cancel must return only after the callback finished";
}

TEST_F(DebounceTest, CancelFromInsideCallbackDoesNotBlock) {
  std::atomic<bool> completed{false};

  Debounce::debounce("self_cancel_tag", 0ms, [&]() -> void {
    Debounce::cancel("self_cancel_tag");
    completed = true;
  });

  EXPECT_TRUE(wait_for_true(completed))
      << "cancel from inside the callback must not deadlock";
}

TEST_F(DebounceTest, RescheduleFromInsideCallbackRunsAgain) {
  std::atomic<int> run_count{0};
  std::function<void()> callback;
  callback = [&]() -> void {
    if (++run_count == 1) {
      Debounce::debounce("reschedule_tag", 10ms, callback);
    }
  };

  Debounce::debounce("reschedule_tag", 0ms, callback);

  EXPECT_TRUE(wait_for_count(run_count, 2));
}

TEST_F(DebounceTest, IsPendingTrueWhileCallbackRuns) {
  std::promise<void> release;
  auto gate = release.get_future().share();
  std::atomic<bool> started{false};

  Debounce::debounce("running_tag", 0ms, [&]() -> void {
    started = true;
    gate.wait();
  });
  ASSERT_TRUE(wait_for_true(started));

  EXPECT_TRUE(Debounce::is_pending("running_tag"))
      << "An operation whose callback is executing is still pending";

  release.set_value();
  Debounce::cancel("running_tag");  // waits for the callback to finish
  EXPECT_FALSE(Debounce::is_pending("running_tag"));
}

TEST_F(DebounceTest, ThrowingCallbackReachesErrorHandler) {
  std::promise<std::exception_ptr> caught;
  cppdebounce::set_error_handler([&](const std::exception_ptr& error) -> void {
    caught.set_value(error);
  });

  Debounce::debounce("throw_tag", 0ms,
                     []() -> void { throw std::runtime_error("boom"); });

  auto error = caught.get_future();
  ASSERT_EQ(error.wait_for(K_SYNC_TIMEOUT), std::future_status::ready);
  EXPECT_THROW(std::rethrow_exception(error.get()), std::runtime_error);
}

TEST_F(DebounceTest, FailedRescheduleKeepsPreviousOperation) {
  std::atomic<bool> first_ran{false};
  Debounce::debounce("rollback_tag", 100ms,
                     [&]() -> void { first_ran = true; });

  auto armed = std::make_shared<std::atomic<bool>>(false);
  const Debounce::DebounceCallback failing{ThrowsOnCopy{armed}};
  *armed = true;

  EXPECT_THROW(Debounce::debounce("rollback_tag", 100ms, failing),
               std::runtime_error);

  EXPECT_TRUE(wait_for_true(first_ran))
      << "A failed debounce() must leave the previous operation scheduled";
}

TEST_F(DebounceTest, CallbackDestructorMayCallLibraryOnCancel) {
  auto guard = std::make_shared<RunsOnDestroy>([]() -> void {
    Debounce::debounce("guard_other_tag", 1h, []() -> void {});
  });
  Debounce::debounce("guard_tag", 1h, [guard]() -> void {});
  guard.reset();

  EXPECT_TRUE(Debounce::cancel("guard_tag"));
  EXPECT_TRUE(Debounce::is_pending("guard_other_tag"))
      << "cancel() destroys the callback, whose destructor may use the library";
}

TEST_F(DebounceTest, CallbackDestructorMayCallLibraryOnReplace) {
  std::atomic<bool> destroyed{false};
  auto guard = std::make_shared<RunsOnDestroy>([&]() -> void {
    static_cast<void>(Debounce::is_pending("guard_tag"));
    destroyed = true;
  });
  Debounce::debounce("guard_tag", 1h, [guard]() -> void {});
  guard.reset();

  Debounce::debounce("guard_tag", 1h, []() -> void {});
  EXPECT_TRUE(destroyed)
      << "Replacing an operation destroys its callback, whose destructor may "
         "use the library";
}

TEST_F(DebounceTest, ConcurrentExpiryAndRescheduleDoesNotDeadlock) {
  hammer_without_deadlock([]() -> void {
    Debounce::debounce("deadlock_tag", 0ms, []() -> void {});
  });
}
