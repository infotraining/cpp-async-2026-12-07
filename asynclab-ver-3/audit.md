# AsyncLab version 3 correctness audit

## Findings

### Fixed: ThreadPool construction could terminate the process (high)

Previously, if creating a later worker threw, destruction of the already
created joinable `std::thread` objects called `std::terminate`. The constructor
in [thread_pool.hpp](./include/thread_pool.hpp) now closes the queue, joins
started workers, and rethrows. A fault-injection test covers failures before
the first worker and after workers have started.

### Fixed: Negative delays could hang (high)

Previously, `-1ms` was converted to an unsigned timeout of
`18446744073709551615ms`. [delay.hpp](./include/delay.hpp) now treats zero and
negative durations as immediately complete. Tests cover zero, a negative
duration, and the minimum representable duration.

### Fixed: Delay header could cause duplicate symbols (medium)

Previously, using `delay` from two translation units produced a duplicate
symbol linker error with Clang on Windows. The header definition in
[delay.hpp](./include/delay.hpp) is now `inline`, and a separate test source
uses it alongside the existing I/O context tests.

### Fixed: try_pop could not drain a closed queue (medium)

Previously, `try_pop` returned `Closed` even when buffered values remained.
[concurrent_queue.hpp](./include/concurrent_queue.hpp) now drains buffered
values before returning `Closed`, consistent with the blocking and
asynchronous pop operations. A regression test covers FIFO draining and the
closed-and-empty state.

### Fixed: Task rejected some move-only results (medium)

Previously, `return_value` assigned into an `std::optional`, rejecting
move-constructible but non-move-assignable result types. It now constructs
the result in place in [task.hpp](./include/task.hpp). Tests cover both
`run_async` and nested `co_await` with such a result.

### Fixed: A test used a dangling coroutine-lambda capture (medium)

Previously, the nested-exception test in [task_tests.cpp](./task_tests.cpp)
immediately invoked a temporary capturing coroutine lambda, leaving its
capture dangling when the lazy coroutine ran. The test now keeps the lambda
alive through `sync_wait()`.

### Fixed: Benchmark tests and documentation were out of date (low)

The generators in [async_pipeline_tests.cpp](./async_pipeline_tests.cpp) now
include all registered approaches in the relevant correctness and failure
tests. [README.md](./README.md) now describes the 12-worker variant and the
hardware-concurrency-sized CPU pool.

## Validation

The existing AsyncLab version 3 suite passed all 48 tests. Isolated probes
confirmed the negative timeout, closed-queue behavior, Clang linker failure,
and move-only result compilation failure. No implementation changes were
made as part of the audit. After the approved fixes, all 52 tests pass and the
two-translation-unit delay check links and runs with Clang.
