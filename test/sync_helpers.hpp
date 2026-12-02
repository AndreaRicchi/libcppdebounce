#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <thread>
#include <utility>

// Runs an action from its destructor. Captured by a callback through a
// shared_ptr, it stands in for a user object whose destructor calls back into
// the library when the callback is destroyed.
class RunsOnDestroy {
 public:
  explicit RunsOnDestroy(std::function<void()> action)
      : action_(std::move(action)) {}
  RunsOnDestroy(const RunsOnDestroy&) = delete;
  RunsOnDestroy(RunsOnDestroy&&) = delete;
  auto operator=(const RunsOnDestroy&) -> RunsOnDestroy& = delete;
  auto operator=(RunsOnDestroy&&) -> RunsOnDestroy& = delete;
  ~RunsOnDestroy() { action_(); }

 private:
  std::function<void()> action_;
};

// Bounded waits for test assertions, so tests block on the event they expect
// instead of sleeping for a guessed duration.
constexpr auto K_SYNC_TIMEOUT = std::chrono::seconds(5);
constexpr auto K_SYNC_POLL = std::chrono::milliseconds(1);

inline auto wait_for_true(const std::atomic<bool>& flag,
                          std::chrono::milliseconds timeout = K_SYNC_TIMEOUT)
    -> bool {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!flag) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::sleep_for(K_SYNC_POLL);
  }
  return true;
}

inline auto wait_for_count(const std::atomic<int>& counter, int expected,
                           std::chrono::milliseconds timeout = K_SYNC_TIMEOUT)
    -> bool {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (counter < expected) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::sleep_for(K_SYNC_POLL);
  }
  return true;
}

inline auto wait_for_condition(
    const std::function<bool()>& condition,
    std::chrono::milliseconds timeout = K_SYNC_TIMEOUT) -> bool {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!condition()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::sleep_for(K_SYNC_POLL);
  }
  return true;
}
