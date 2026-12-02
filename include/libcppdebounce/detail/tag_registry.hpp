#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "libcppdebounce/detail/scheduler.hpp"

namespace cppdebounce::detail {

/**
 * @internal
 * @brief Maps string tags to scheduler tasks on behalf of Debounce and
 * Throttle.
 *
 * An entry lives from schedule() until its callback has finished, however it
 * finishes, so cancel() can find a callback that is already running and wait
 * for it. Callbacks run on the scheduler thread with no registry lock held.
 */
class TagRegistry {
 public:
  using Callback = std::function<void()>;
  using TaskId = Scheduler::TaskId;

  /// What schedule() does when the tag already has a live entry.
  enum class OnExisting : std::uint8_t { kReplace, kKeep };

  /**
   * @brief Schedules @p callback under @p tag after @p delay.
   * With kReplace a queued predecessor is cancelled (a running one finishes
   * but no longer owns the tag); with kKeep nothing is scheduled.
   * If this throws, the tag and its predecessor are left as they were.
   * @return The new task id, or Scheduler::K_NO_TASK when kKeep applied.
   */
  auto schedule(const std::string& tag, std::chrono::milliseconds delay,
                const Callback& callback, OnExisting on_existing) -> TaskId {
    auto& scheduler = Scheduler::instance();

    // Declared before the lock so that neither the new task, if scheduling
    // fails, nor the predecessor is destroyed while the lock is held: both
    // own a user callable whose destructor may call back into the library.
    Scheduler::Task task;
    TaskId replaced = Scheduler::K_NO_TASK;
    TaskId id = Scheduler::K_NO_TASK;
    {
      std::scoped_lock lock(mutex_);

      auto it = operations_.find(tag);
      if (it != operations_.end()) {
        if (on_existing == OnExisting::kKeep) {
          return Scheduler::K_NO_TASK;
        }
        replaced = it->second;
      }

      // The task learns its own id through `own_id`, which is filled in
      // below before the lock is released; the task reads it only under that
      // lock. The predecessor is cancelled only once the new task is queued,
      // so a failure up to that point changes nothing.
      auto own_id = std::make_shared<TaskId>(Scheduler::K_NO_TASK);
      task = [this, tag, own_id, callback]() -> void {
        run(tag, own_id, callback);
      };
      id = scheduler.schedule(delay, std::move(task));
      *own_id = id;
      operations_[tag] = id;
    }

    // A predecessor that starts before this point skips its callback: run()
    // sees that the tag no longer names it.
    if (replaced != Scheduler::K_NO_TASK) {
      scheduler.cancel(replaced, /*wait=*/false);
    }
    return id;
  }

  /**
   * @brief Removes the tag's entry and cancels its task.
   * Blocks until a running callback has finished, unless called from inside
   * that callback.
   * @return true if a not-yet-started task was removed.
   */
  auto cancel(const std::string& tag) -> bool {
    TaskId id = Scheduler::K_NO_TASK;
    {
      std::scoped_lock lock(mutex_);
      auto it = operations_.find(tag);
      if (it == operations_.end()) {
        return false;
      }
      id = it->second;
      operations_.erase(it);
    }
    // Not under mutex_: a running callback needs it before it can finish.
    return Scheduler::instance().cancel(id, /*wait=*/true);
  }

  /**
   * @brief Undoes a schedule() whose id is @p id, if the tag still refers to
   * it. Never waits; a callback that already started simply finishes.
   */
  void discard(const std::string& tag, TaskId id) {
    {
      std::scoped_lock lock(mutex_);
      auto it = operations_.find(tag);
      if (it != operations_.end() && it->second == id) {
        operations_.erase(it);
      }
    }
    Scheduler::instance().cancel(id, /*wait=*/false);
  }

  /// @return true while the tag is scheduled or its callback is executing.
  [[nodiscard]] auto contains(const std::string& tag) const -> bool {
    std::scoped_lock lock(mutex_);
    return operations_.find(tag) != operations_.end();
  }

  /// Cancels every entry, waiting for running callbacks as cancel() does.
  void clear() {
    std::vector<TaskId> ids;
    {
      std::scoped_lock lock(mutex_);
      ids.reserve(operations_.size());
      for (const auto& entry : operations_) {
        ids.push_back(entry.second);
      }
      operations_.clear();
    }
    auto& scheduler = Scheduler::instance();
    for (const TaskId id : ids) {
      scheduler.cancel(id, /*wait=*/true);
    }
  }

 private:
  // Erases the tag's entry when the callback finishes, however it finishes.
  struct EraseOnExit {
    TagRegistry& registry;
    const std::string& tag;
    TaskId own_id;

    ~EraseOnExit() {
      std::scoped_lock lock(registry.mutex_);
      auto it = registry.operations_.find(tag);
      if (it != registry.operations_.end() && it->second == own_id) {
        registry.operations_.erase(it);
      }
    }
  };

  // Runs on the scheduler thread.
  void run(const std::string& tag, const std::shared_ptr<TaskId>& own_id_slot,
           const Callback& callback) {
    TaskId own_id = Scheduler::K_NO_TASK;
    {
      std::scoped_lock lock(mutex_);
      own_id = *own_id_slot;
      auto it = operations_.find(tag);
      if (it == operations_.end() || it->second != own_id) {
        return;  // Cancelled or superseded before it could start.
      }
    }

    const EraseOnExit erase_guard{*this, tag, own_id};
    if (callback) {
      callback();
    }
  }

  std::unordered_map<std::string, TaskId> operations_;
  mutable std::mutex mutex_;
};

}  // namespace cppdebounce::detail
