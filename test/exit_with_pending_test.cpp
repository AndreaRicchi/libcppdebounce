// Regression: returning from main while an operation is still pending must
// not let a worker touch destroyed library state, and the callbacks dropped
// at exit may call back into the library from their destructors.
// Run under ThreadSanitizer to catch the original heap-use-after-free.
#include <chrono>
#include <memory>

#include "libcppdebounce/debounce.hpp"
#include "libcppdebounce/throttle.hpp"

#include "sync_helpers.hpp"

constexpr auto K_PENDING_DELAY = std::chrono::milliseconds(50);
constexpr auto K_NEVER_DELAY = std::chrono::hours(1);

auto main() -> int {
  cppdebounce::Debounce::debounce("pending", K_PENDING_DELAY, []() -> void {});
  cppdebounce::Throttle::throttle(
      "pending", K_PENDING_DELAY, []() -> void {}, []() -> void {});

  auto guard = std::make_shared<RunsOnDestroy>(
      []() -> void { cppdebounce::Debounce::cancel("still_queued"); });
  cppdebounce::Debounce::debounce("still_queued", K_NEVER_DELAY,
                                  []() -> void {});
  cppdebounce::Debounce::debounce("guarded", K_NEVER_DELAY,
                                  [guard]() -> void {});
  return 0;
}
