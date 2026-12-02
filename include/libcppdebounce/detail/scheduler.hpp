#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <mutex>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>

namespace cppdebounce {

namespace detail {

/**
 * @internal
 * @brief Single-thread deadline scheduler shared by Debounce and Throttle.
 *
 * Tasks run one at a time on one internal thread, in deadline order, with no
 * scheduler lock held while user code executes. The thread is joined when the
 * process tears down statics, so no task can outlive the library's state;
 * tasks still queued at that point are dropped.
 *
 * A task object is destroyed with no scheduler lock held: on the scheduler
 * thread once it has run, on the cancelling thread if it never ran, or during
 * static destruction if it was dropped.
 *
 * A task that throws is reported to the error handler installed with
 * set_error_handler(); without one, std::terminate() is called.
 */
class Scheduler {
 public:
  using Task = std::function<void()>;
  using TaskId = std::uint64_t;
  using ErrorHandler = std::function<void(std::exception_ptr)>;
  using Clock = std::chrono::steady_clock;
  using TimePoint = Clock::time_point;

  /// Never returned by schedule(); cancel()/is_pending() treat it as unknown.
  static constexpr TaskId K_NO_TASK = 0;

  static auto instance() -> Scheduler& {
    static Scheduler scheduler;
    return scheduler;
  }

  Scheduler(const Scheduler&) = delete;
  Scheduler(Scheduler&&) = delete;
  auto operator=(const Scheduler&) -> Scheduler& = delete;
  auto operator=(Scheduler&&) -> Scheduler& = delete;

  ~Scheduler() {
    // Destroyed last, once the lock is free and the thread is gone: a dropped
    // task owns a user callable whose destructor may call back in.
    decltype(queue_) dropped;
    {
      std::scoped_lock lock(mutex_);
      stop_ = true;
      dropped.swap(queue_);
      deadlines_.clear();
    }
    wake_cv_.notify_all();
    if (worker_.joinable()) {
      try {
        worker_.join();
      } catch (const std::system_error&) {  // NOLINT(bugprone-empty-catch)
        // Nothing left to do while shutting down.
      }
    }
  }

  /**
   * @brief Queues @p task to run once @p delay has elapsed.
   * A zero or negative delay runs the task as soon as the thread is free.
   * @return The task id, or K_NO_TASK if the scheduler is shutting down.
   */
  auto schedule(std::chrono::milliseconds delay, Task task) -> TaskId {
    std::scoped_lock lock(mutex_);
    if (stop_) {
      return K_NO_TASK;
    }
    const TaskId id = next_id_++;
    const TimePoint deadline = Clock::now() + delay;
    queue_.emplace(std::make_pair(deadline, id), std::move(task));
    deadlines_.emplace(id, deadline);
    wake_cv_.notify_one();
    return id;
  }

  /**
   * @brief Removes a queued task.
   * @param id The id returned by schedule().
   * @param wait If the task is currently running on the scheduler thread and
   *             the caller is another thread, block until it has finished.
   *             Calling from inside the running task never blocks.
   * @return true if the task was still queued and has been removed; false if
   *         it was unknown, already finished, or currently running.
   *
   * Callers must not hold a lock that the running task may need when passing
   * wait = true.
   */
  auto cancel(TaskId id, bool wait) -> bool {
    // Declared before the lock, so the removed task is destroyed after the
    // lock is released: it owns a user callable whose destructor may call
    // back in.
    decltype(queue_)::node_type removed;
    std::unique_lock<std::mutex> lock(mutex_);
    auto it = deadlines_.find(id);
    if (it != deadlines_.end()) {
      removed = queue_.extract(std::make_pair(it->second, id));
      deadlines_.erase(it);
      wake_cv_.notify_one();
      return true;
    }
    if (wait && id != K_NO_TASK && running_id_ == id &&
        std::this_thread::get_id() != worker_.get_id()) {
      done_cv_.wait(lock, [&]() -> bool { return running_id_ != id; });
    }
    return false;
  }

  /// @return true while the task is queued; false once it started or was
  ///         cancelled.
  [[nodiscard]] auto is_pending(TaskId id) const -> bool {
    std::scoped_lock lock(mutex_);
    return deadlines_.find(id) != deadlines_.end();
  }

  /**
   * @brief Installs the handler invoked on the scheduler thread when a task
   * throws. An empty handler restores the default, which terminates.
   */
  void set_error_handler(ErrorHandler handler) {
    std::scoped_lock lock(mutex_);
    handler_ = std::move(handler);
  }

 private:
  Scheduler() : worker_([this]() -> void { run(); }) {}

  void run() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stop_) {
      if (queue_.empty()) {
        wake_cv_.wait(lock);
        continue;
      }
      const auto next = queue_.begin();
      const TimePoint deadline = next->first.first;
      if (Clock::now() < deadline) {
        wake_cv_.wait_until(lock, deadline);
        continue;
      }

      const TaskId id = next->first.second;
      Task task = std::move(next->second);
      queue_.erase(next);
      deadlines_.erase(id);
      running_id_ = id;
      ErrorHandler handler = handler_;

      lock.unlock();
      try {
        task();
      } catch (...) {
        if (handler) {
          handler(std::current_exception());
        } else {
          std::terminate();
        }
      }
      // Destroy the user's callable before taking the lock again: its
      // destructor may call back into the scheduler.
      task = nullptr;
      lock.lock();

      running_id_ = K_NO_TASK;
      done_cv_.notify_all();
    }
  }

  std::map<std::pair<TimePoint, TaskId>, Task> queue_;
  std::unordered_map<TaskId, TimePoint> deadlines_;
  mutable std::mutex mutex_;
  std::condition_variable wake_cv_;
  std::condition_variable done_cv_;
  TaskId next_id_{1};
  TaskId running_id_{K_NO_TASK};
  bool stop_{false};
  ErrorHandler handler_;
  // Declared last so every other member exists before the thread starts.
  std::thread worker_;
};

}  // namespace detail

/**
 * @brief Installs a process-wide handler for exceptions thrown by callbacks
 * that run on the library's scheduler thread (Debounce callbacks and
 * Throttle on_after). The handler runs on that thread. Passing an empty
 * handler restores the default behaviour, which is to call std::terminate().
 */
inline void set_error_handler(detail::Scheduler::ErrorHandler handler) {
  detail::Scheduler::instance().set_error_handler(std::move(handler));
}

}  // namespace cppdebounce
