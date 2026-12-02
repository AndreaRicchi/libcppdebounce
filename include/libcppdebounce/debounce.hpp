#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "libcppdebounce/detail/scheduler.hpp"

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
    auto& scheduler = detail::Scheduler::instance();
    std::scoped_lock lock(mutex_);

    auto it = operations_.find(tag);
    if (it != operations_.end()) {
      scheduler.cancel(it->second, /*wait=*/false);
    }

    // The task learns its own id through `own_id`, which is filled in below
    // before the lock is released; the task takes the same lock first.
    auto own_id = std::make_shared<TaskId>(detail::Scheduler::K_NO_TASK);
    const TaskId id = scheduler.schedule(
        duration,
        [tag, own_id, on_execute]() -> void { run(tag, *own_id, on_execute); });
    *own_id = id;
    operations_[tag] = id;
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
    TaskId id = detail::Scheduler::K_NO_TASK;
    {
      std::scoped_lock lock(mutex_);
      auto it = operations_.find(tag);
      if (it == operations_.end()) {
        return false;
      }
      id = it->second;
      operations_.erase(it);
    }
    // Not under mutex_: a running callback may need it before it can finish.
    return detail::Scheduler::instance().cancel(id, /*wait=*/true);
  }

  /**
   * @brief Checks whether a debounce operation is pending for the tag.
   * @param tag Unique identifier.
   * @return true while an operation for the tag is scheduled or its callback
   *         is executing.
   */
  static auto is_pending(const std::string& tag) -> bool {
    std::scoped_lock lock(mutex_);
    return operations_.find(tag) != operations_.end();
  }

  /**
   * @brief Cancels every pending operation.
   * Test-only helper for isolating test cases; not part of the supported API.
   */
  static void reset_for_testing() {
    std::vector<TaskId> ids;
    {
      std::scoped_lock lock(mutex_);
      ids.reserve(operations_.size());
      for (const auto& entry : operations_) {
        ids.push_back(entry.second);
      }
      operations_.clear();
    }
    auto& scheduler = detail::Scheduler::instance();
    for (const TaskId id : ids) {
      scheduler.cancel(id, /*wait=*/true);
    }
  }

 private:
  using TaskId = detail::Scheduler::TaskId;

  // Erases the tag's entry when the callback finishes, however it finishes.
  struct EraseOnExit {
    const std::string& tag;
    TaskId own_id;

    ~EraseOnExit() {
      std::scoped_lock lock(mutex_);
      auto it = operations_.find(tag);
      if (it != operations_.end() && it->second == own_id) {
        operations_.erase(it);
      }
    }
  };

  // Runs on the scheduler thread. The map entry stays in place while the
  // callback executes so cancel() can find the task and wait for it.
  static void run(const std::string& tag, TaskId own_id,
                  const DebounceCallback& callback) {
    {
      std::scoped_lock lock(mutex_);
      auto it = operations_.find(tag);
      if (it == operations_.end() || it->second != own_id) {
        return;  // Cancelled or superseded before it could start.
      }
    }

    const EraseOnExit erase_guard{tag, own_id};
    if (callback) {
      callback();
    }
  }

  static inline std::unordered_map<std::string, TaskId> operations_;
  static inline std::mutex mutex_;
};

}  // namespace cppdebounce
