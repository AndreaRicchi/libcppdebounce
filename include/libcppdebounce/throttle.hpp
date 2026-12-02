#pragma once

#include <chrono>
#include <functional>
#include <string>

#include "libcppdebounce/detail/tag_registry.hpp"

namespace cppdebounce {

/**
 * @brief Throttle
 * First call is executed immediately,
 * all subsequent calls are ignored for a fixed time interval.
 *
 * on_execute runs synchronously on the caller's thread; an exception it
 * throws propagates to the caller and leaves the tag free. on_after runs on
 * the library's single scheduler thread: keep it short and never block inside
 * it waiting for another callback. An exception escaping on_after is passed
 * to the handler installed with set_error_handler().
 */
class Throttle {
 public:
  using ThrottleCallback = std::function<void()>;

  /**
   * @brief Throttles execution based on a tag and duration.
   * The tag stays throttled until duration has elapsed and on_after, if any,
   * has completed.
   * @param tag Unique identifier for the operation.
   * @param duration Time to ignore subsequent calls.
   * @param on_execute Function to run immediately.
   * @param on_after (Optional) Function to run after duration expires.
   * @return true if throttled (ignored), false if executed.
   */
  static auto throttle(const std::string& tag,
                       std::chrono::milliseconds duration,
                       const ThrottleCallback& on_execute,
                       const ThrottleCallback& on_after = nullptr) -> bool {
    const auto id = registry_.schedule(tag, duration, on_after,
                                       detail::TagRegistry::OnExisting::kKeep);
    if (id == detail::Scheduler::K_NO_TASK) {
      return true;
    }

    if (on_execute) {
      try {
        on_execute();
      } catch (...) {
        // A failing on_execute must not leave the tag throttled.
        registry_.discard(tag, id);
        throw;
      }
    }
    return false;
  }

  /**
   * @brief Cancels the throttle window for the tag so the next call executes.
   * on_after does not run if it has not started yet. When this returns, no
   * on_after for the tag is executing (unless called from inside it).
   * @param tag Unique identifier for the operation.
   * @return true if the window was open and on_after had not started.
   */
  static auto cancel(const std::string& tag) -> bool {
    return registry_.cancel(tag);
  }

  /**
   * @brief Checks whether the tag is currently throttled.
   * @param tag Unique identifier for the operation.
   * @return true while the tag is throttled, including while on_after runs.
   */
  static auto is_active(const std::string& tag) -> bool {
    return registry_.contains(tag);
  }

  /**
   * @brief Cancels every active window.
   * Test-only helper for isolating test cases; not part of the supported API.
   */
  static void reset_for_testing() { registry_.clear(); }

 private:
  static inline detail::TagRegistry registry_;
};

}  // namespace cppdebounce
