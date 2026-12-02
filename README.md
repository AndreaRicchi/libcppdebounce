

# libcppdebounce [![Continuous Integration](https://github.com/AndreaRicchi/libcppdebounce/actions/workflows/ci.yml/badge.svg)](https://github.com/AndreaRicchi/libcppdebounce/actions/workflows/ci.yml)

Header-only C++17 library for safe **throttling** and **debouncing** using only the standard library.

📖 [API documentation](https://andrearicchi.github.io/libcppdebounce/)

`libcppdebounce` provides two lightweight utilities:

| Feature | Behavior |
|--------|----------|
| **Throttle** | First call is executed immediately, all subsequent calls are ignored for a fixed time interval |
| **Debounce** | Execution is deferred until calls stop; repeated calls reset the delay |

Useful for rate-limiting high-frequency events such as UI callbacks, hardware interrupts, logging bursts, periodic updates, and asynchronous input streams.

---

## Features

- 🟢 Header-only — just include and use
- 🔒 Thread-safe implementation
- ⏳ Based on `std::chrono` and `std::thread`
- 🚫 No external dependencies (Standard Library only)
- ⚙ Works on embedded, desktop and server environments
- 💡 Clean and minimal API

---

## Usage

```CMake
include(FetchContent)
FetchContent_Declare(
	cppdebounce
	GIT_REPOSITORY https://github.com/AndreaRicchi/libcppdebounce.git
	GIT_TAG v0.1.0
	FIND_PACKAGE_ARGS 0.1 CONFIG
	)
FetchContent_MakeAvailable(cppdebounce)

target_link_libraries(<target> <PRIVATE|PUBLIC|INTERFACE> cppdebounce::cppdebounce)
```

Both classes live in the `cppdebounce` namespace.

---

## API

### Debounce

```cpp
#include "libcppdebounce/debounce.hpp"

// Runs the callback once no call for "search" has arrived for 300 ms.
// Calling again with the same tag restarts the delay.
cppdebounce::Debounce::debounce("search", std::chrono::milliseconds(300),
                                []() { run_search(); });

cppdebounce::Debounce::cancel("search");      // true if it had not fired yet
cppdebounce::Debounce::is_pending("search");  // true until the callback finished
```

### Throttle

```cpp
#include "libcppdebounce/throttle.hpp"

// Runs on_execute now and ignores further calls for "save" for 1 s.
// on_after (optional) runs when the window closes.
bool ignored = cppdebounce::Throttle::throttle(
    "save", std::chrono::seconds(1), []() { save(); }, []() { flush(); });

cppdebounce::Throttle::cancel("save");     // closes the window early
cppdebounce::Throttle::is_active("save");  // true until on_after finished
```

`cancel()` returns `true` when it removed an operation that had not started.
In every case, once `cancel()` returns no callback for that tag is running
(unless `cancel()` was called from inside that callback).

### Errors

```cpp
cppdebounce::set_error_handler([](std::exception_ptr error) {
  // Called on the scheduler thread for any callback that throws.
});
```

Without a handler an exception escaping a callback calls `std::terminate()`.
An exception thrown by Throttle's `on_execute` propagates to the caller and
leaves the tag free.

---

## Threading model

- All Debounce callbacks and Throttle `on_after` callbacks run on one internal
  scheduler thread, one at a time, in deadline order. Keep them short and never
  block inside one waiting for another callback.
- Throttle's `on_execute` runs synchronously on the calling thread.
- Everything captured by a callback must stay alive until the callback has
  finished or `cancel()` has returned.
- A callback and what it captured are destroyed with no library lock held: on
  the scheduler thread once it has run, or on the thread that cancelled or
  replaced it if it never ran. A destructor that runs there may call back into
  the library.
- Tags are process-wide: two components using the same tag string share one
  operation.
- At process exit the scheduler thread is joined; operations still queued are
  dropped and never run.

---

## Building

```sh
cmake --preset host-debug
cmake --build --preset host-debug
ctest --preset host-debug
```

`host-release` is also available. `host-tsan` builds and runs the tests under
ThreadSanitizer, `host-asan` under AddressSanitizer and
UndefinedBehaviorSanitizer. Tests and examples are built only when this project
is the top-level project; consumers pulling it in with FetchContent get the
library alone.
