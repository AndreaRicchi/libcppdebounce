// Regression: returning from main while an operation is still pending must
// not let a worker touch destroyed library state.
// Run under ThreadSanitizer to catch the original heap-use-after-free.
#include <chrono>

#include "libcppdebounce/debounce.hpp"
#include "libcppdebounce/throttle.hpp"

constexpr auto K_PENDING_DELAY = std::chrono::milliseconds(50);

auto main() -> int {
  cppdebounce::Debounce::debounce("pending", K_PENDING_DELAY, []() -> void {});
  cppdebounce::Throttle::throttle(
      "pending", K_PENDING_DELAY, []() -> void {}, []() -> void {});
  return 0;
}
