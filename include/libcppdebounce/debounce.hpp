#pragma once

#include <chrono>
#include <functional>
#include <string>

#include "libcppdebounce/detail/tag_registry.hpp"

namespace cppdebounce {

/**
 * @brief Debounce
 * Execution is deferred until calls stop,
 * repeated calls reset the delay.
 *
 * Callbacks run on the library's single scheduler thread: keep them short and
 * never block inside one waiting for another callback. An exception escaping
 * a callback is passed to the handler installed with set_error_handler().
 */
class Debounce {
 public:
  using DebounceCallback = std::function<void()>;

  /**
   * @brief Debounces execution.
   * If called again with the same tag before duration expires, the previous
   * call is cancelled and the timer restarts. The callback runs at the END of
   * the duration.
   * @param tag Unique identifier.
   * @param duration Time to wait before executing.
   * @param on_execute The function to execute after the silence period.
   */
  static void debounce(const std::string& tag,
                       std::chrono::milliseconds duration,
                       const DebounceCallback& on_execute) {
    registry_.schedule(tag, duration, on_execute,
                       detail::TagRegistry::OnExisting::kReplace);
  }

  /**
   * @brief Cancels the pending debounce operation for the tag.
   * When this returns, no callback for the tag is executing (unless called
   * from inside that callback, in which case it returns at once).
   * @param tag Unique identifier.
   * @return true if a not-yet-started operation was cancelled, false if
   *         there was none or its callback had already started.
   */
  static auto cancel(const std::string& tag) -> bool {
    return registry_.cancel(tag);
  }

  /**
   * @brief Checks whether a debounce operation is pending for the tag.
   * @param tag Unique identifier.
   * @return true while an operation for the tag is scheduled or its callback
   *         is executing.
   */
  static auto is_pending(const std::string& tag) -> bool {
    return registry_.contains(tag);
  }

  /**
   * @brief Cancels every pending operation.
   * Test-only helper for isolating test cases; not part of the supported API.
   */
  static void reset_for_testing() { registry_.clear(); }

 private:
  static inline detail::TagRegistry registry_;
};

}  // namespace cppdebounce
