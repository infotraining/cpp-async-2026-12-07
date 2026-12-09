# AsyncLab version 3

Headers are in `include`; add this directory to the compiler's include path.

AsyncLab is a C++23 learning library for combining coroutines, a libuv event
loop, and a thread pool. It is not a complete asynchronous runtime: in
particular, cancellation of in-flight operations is not supported.

## Asynchronous programming basics

A **synchronous** operation finishes before its caller continues. If it waits
for a file, the calling thread waits too. An **asynchronous** operation can
start work, suspend its caller, and continue it when a result is available.
Suspension is not the same as blocking: the thread can execute other work while
the coroutine is suspended.

**Concurrency** means that operations overlap in time. **Parallelism** means
that work actually runs at the same time on multiple threads or cores. Many
coroutines can be concurrent on one event-loop thread; they do not each create
a thread. CPU work runs in parallel only when scheduled onto multiple workers.
On this platform, libuv also uses its own worker pool for asynchronous file
operations; that is separate from AsyncLab's `ThreadPool`.

| Concept | Role in AsyncLab |
| --- | --- |
| `Task<T>` | A lazy coroutine that eventually returns `T` or an exception. |
| `co_await` | Suspends a coroutine until an awaitable can provide a result. |
| Executor | Chooses where a posted coroutine continuation starts running. |
| `IoContext` | Runs the libuv event loop and I/O continuations. |
| `ThreadPool` | Runs CPU callables and posted continuations on worker threads. |
| Work guard | Keeps an execution context aware of outstanding work. |
| `AsyncScope` | Tracks a group of `Task<void>` children and joins them asynchronously. |
| `ConcurrentQueue<T>` | Transfers values between threads and async consumers. |

```mermaid
sequenceDiagram
    participant Caller
    participant IoThread as IoContext thread
    participant UV as libuv file worker
    participant CPU as ThreadPool worker
    Caller->>IoThread: run_async(io executor, task)
    Caller->>IoThread: io.run()
    IoThread->>UV: start async file read
    Note over IoThread: Coroutine suspends while loop runs other work
    UV-->>IoThread: read completion
    IoThread->>CPU: pool.run_async(hash)
    Note over IoThread: Coroutine suspends again
    CPU-->>CPU: hash and resume coroutine
    CPU->>IoThread: io.switch_to()
    IoThread-->>Caller: task finishes and io.run() can return
```

The diagram is one possible execution path, not an automatic guarantee that
every continuation returns to the loop. Code must explicitly switch back when
it needs loop affinity.

## A complete first example

This program starts a lazy task on the I/O loop, waits for a timer, runs a
calculation on the pool, and returns to the loop before completing:

```cpp
#include "delay.hpp"
#include "executor.hpp"
#include "io_context.hpp"
#include "task.hpp"
#include "thread_pool.hpp"

#include <chrono>
#include <iostream>

using namespace AsyncLab;
using namespace std::chrono_literals;

Task<int> calculate(IoContext& io, ThreadPool& pool)
{
    co_await delay(io, 10ms);

    const int value = co_await pool.run_async([] {
        return 6 * 7;
    });

    co_await io.switch_to();
    co_return value;
}

int main()
{
    IoContext io;
    ThreadPool pool{2};

    auto result = run_async(io.get_executor(), calculate(io, pool));
    io.run();

    std::cout << result.get() << '\n'; // 42
    pool.join();
}
```

`run_async` returns a `std::future<int>` and starts the task by posting it.
`io.run()` runs the loop on the calling thread. Calling `result.get()` *after*
the loop returns is safe here; blocking on that future from the loop thread
before the task completes could deadlock. `pool.join()` waits for the pool to
finish and closes it; it does not run the I/O loop.

The following examples are fragments intended to be used with the relevant
headers from `include`. Unless otherwise stated, they use `namespace AsyncLab`
and `std::chrono_literals`.

## Coroutines and `Task<T>`

Calling a coroutine that returns `Task<T>` creates a coroutine frame but does
not execute its body: tasks are **lazy**. Start a task by awaiting it from a
running coroutine, or transfer it to `run_async`. A task is move-only and must
remain alive until its operation finishes.

```cpp
Task<int> twice(int value)
{
    co_return value * 2;
}

Task<int> calculate_answer()
{
    const int value = co_await twice(21); // Starts and awaits the child.
    co_return value;
}

ThreadPool pool{2};
auto task = calculate_answer();           // Created, not started.
auto future = run_async(pool.get_executor(), std::move(task));
int answer = future.get();                // Blocks this calling thread.
pool.join();
```

`co_return` provides the result; an uncaught exception is stored in the task
and rethrown at `co_await` or by the future's `get()`. `Task<void>` represents
completion without a value. A task result can be move-constructible without
being move-assignable.

The executor passed to `run_async` determines where a task **starts**, not
where it always resumes. An awaitable determines how its awaiting coroutine is
resumed. `std::future` itself is not awaitable in this library.

Avoid an immediately invoked *capturing coroutine lambda*: the coroutine may
refer to a lambda object that has already been destroyed. Keep the closure
alive through completion, or use a regular coroutine function with parameters:

```cpp
// The named closure stays alive until after future.get().
ThreadPool pool{2};
auto make_task = [factor = 2](int value) -> Task<int> {
    co_return value * factor;
};
auto future = run_async(pool.get_executor(), make_task(21));
int answer = future.get();
pool.join();
```

Likewise, coroutine references, queues, buffers, contexts, and captured objects
must remain alive while they are used. Destroying a suspended task is not a
supported way to cancel it.

### Blocking at a synchronous boundary

`sync_wait` starts an awaitable and blocks the calling thread until completion:

```cpp
#include "sync_wait.hpp"

int answer = sync_wait(twice(21));
```

This works because `twice` completes without needing another thread or event
loop. Do **not** call `sync_wait` or `future.get()` on the thread that must
run the loop or worker needed to complete the operation. For example, waiting
inside an `IoContext` coroutine for a file-read future driven by that same
loop can deadlock.

## Executors, the loop, and work tracking

`IoContext::get_executor()` and `ThreadPool::get_executor()` provide non-owning
executor handles. An executor accepts coroutine continuations via `post()` and
provides paired `on_work_started()` / `on_work_finished()` hooks. A context
must outlive its executor handles and their operations.

```mermaid
flowchart LR
    Start["run_async(io executor, task)"] --> Guard["Acquire I/O work"]
    Guard --> Run["Start task on I/O loop"]
    Run --> Wait["Suspend or switch to another thread"]
    Wait --> Finish["Task completes"]
    Finish --> Release["Release I/O work"]
    Release --> Idle["io.run() may return when all work is idle"]
```

The work reference belongs to the **starting executor** until task completion,
even while the task is suspended or executing on another thread. Posting a
continuation or switching to a second context does not automatically create a
work reference on that second context.

Run an `IoContext` on only one thread at a time:

```cpp
IoContext io;
auto future = run_async(io.get_executor(), calculate_answer());
io.run();                 // Returns when tracked work and libuv work are idle.
int answer = future.get();
```

For a loop that must stay available until explicitly stopped, use
`io.run_until_stopped()` and call `io.stop()` when appropriate. Stopping the
loop does not cancel pending operations; arrange to finish them, potentially by
running the loop again, before destroying their resources.

### Keeping a context alive for an external producer

`WorkGuard` is useful when an operation will be submitted later, after the loop
has started. Create the guard before `io.run()`, and release it after the
producer has submitted its last operation:

```cpp
IoContext io;
WorkGuard guard{io.get_executor()};
std::future<int> result;
std::exception_ptr submit_error;

std::jthread producer([&] {
    try {
        result = run_async(io.get_executor(), twice(21));
    } catch (...) {
        submit_error = std::current_exception();
    }
    guard.reset();
});

io.run();
producer.join();
if (submit_error)
    std::rethrow_exception(submit_error);
int answer = result.get();
```

The guard prevents `io.run()` from becoming idle while the producer has not yet
submitted work. `run_async` acquires its own work reference before the
producer releases the guard. Copying an owning guard acquires another
reference; moving transfers ownership. A guard that is never released can
keep `io.run()` or `pool.join()` waiting indefinitely.

## Running CPU work

There are two ways to move work to a pool from a coroutine:

```cpp
Task<int> run_callable(IoContext& io, ThreadPool& pool)
{
    // The callable runs on a pool worker; the coroutine resumes there.
    int result = co_await pool.run_async([] { return 42; });

    // Explicitly return before accessing loop-affine state.
    co_await io.switch_to();
    co_return result;
}

Task<void> move_continuation(IoContext& io, ThreadPool& pool)
{
    co_await pool.switch_to(); // The following coroutine code runs on a worker.
    // Do CPU work here.
    co_await io.switch_to();   // Continue on the I/O loop.
}
```

`pool.run_async(fn)` supports `void` and move-only values and propagates
callable exceptions at `co_await`; reference results are not supported.
`switch_to()` posts even if the caller is already on that context. Switching
to a closed pool throws.

### Why switch contexts explicitly?

`co_await` suspends a coroutine; it does not automatically remember and
restore the thread or executor on which the coroutine started. The awaitable
decides how to resume it. In this library:

| Awaited operation | Where the coroutine continues |
| --- | --- |
| `pool.run_async(fn)` | Normally on the pool worker that ran `fn`, including when `fn` throws. |
| `pool.switch_to()` | On a pool worker after the continuation is posted. |
| `io.switch_to()` | On the thread running the I/O loop after the continuation is posted. |
| `queue.async_pop()` | On the current thread if immediately ready; otherwise inline on the thread that pushes a value or closes the queue. |
| A `Task<T>` | On the thread where the child task finishes; awaiting it does not restore the parent's original executor. |

These are completion paths; if scheduling itself throws, the exception is
delivered without a successful switch. Starting a task with
`run_async(io.get_executor(), ...)` puts its **initial execution** on the
loop, but does not change those continuation rules. Its work guard keeps the
starting context aware of the task; it is not thread affinity.

This matters because libuv loop state is not generally safe to manipulate from
arbitrary threads. For example, after `pool.run_async` completes, starting a
file read or a positive-duration timer immediately would do so from a pool
worker, not the I/O loop. `co_await io.switch_to()` posts the continuation
back to the loop so the next loop-affine operation is initiated on its thread.
Similarly, a queue consumer may resume on a producer thread and must switch
before initiating I/O. The loop must still be running, and its lifetime and
work tracking must be managed separately.

Switching applies to the code that follows, not permanently to the coroutine:
a later `co_await` can resume it on another thread again. The same issue
applies to exceptions: if a pool callable throws, `co_await` rethrows on the
worker and skips a subsequent switch. If error handling needs the loop, save
the exception and switch before handling or rethrowing it:

```cpp
Task<int> calculate_with_loop_error_handling(IoContext& io, ThreadPool& pool)
{
    int result = 0;
    std::exception_ptr failure;
    try {
        result = co_await pool.run_async([] { return 42; });
    } catch (...) {
        failure = std::current_exception();
    }

    co_await io.switch_to();
    if (failure)
        std::rethrow_exception(failure);
    co_return result;
}
```

An explicit switch is not needed for every operation: for example,
`ConcurrentQueue::push` is thread-safe. Each switch posts work and has a cost,
so switch when the following code needs a particular execution context.

From non-coroutine code, `submit` returns a `std::future`:

```cpp
ThreadPool pool{2};
auto future = pool.submit([] { return 42; });
int result = future.get();
pool.join(); // Drains queued work, joins workers, and closes the pool.
```

Do not call `pool.join()` from one of that pool's workers. Also avoid blocking
all workers on futures whose work needs those same workers.
It need not immediately follow `io.run()`; it can wait for pool-tracked work
to finish. Ensure operations not tracked by the pool cannot schedule more work
once it starts closing. If pool-tracked work still needs the I/O loop, keep
that loop running on another thread while waiting for the pool.

## Asynchronous files

File opening and reading must be initiated on the I/O loop thread. The file
operations resume on that thread. This example reads an entire file, including
embedded zero bytes, into a string:

```cpp
#include "async_file.hpp"
#include <array>
#include <string>
#include <system_error>

Task<std::string> read_all(IoContext& io, std::string path)
{
    auto file = co_await async_open_file(io, std::move(path));
    std::array<char, 4096> buffer{};
    std::string contents;

    for (;;) {
        const auto [ec, count] = co_await async_read(file, buffer);
        if (ec == make_uv_error_code(UV_EOF))
            break;
        if (ec)
            throw std::system_error(ec);
        contents.append(buffer.data(), count);
    }
    file.close();
    co_return contents;
}

// From non-coroutine code:
IoContext io;
auto future = run_async(io.get_executor(), read_all(io, "input.txt"));
io.run();
std::string contents = future.get();
```

`async_read` returns `[error_code, byte_count]`; EOF is the libuv `UV_EOF`
error code and a count of zero. Reads can return fewer bytes than requested.
An empty buffer succeeds with zero bytes rather than reporting EOF. The
default offset, `-1`, uses the file's current position; a nonnegative offset
reads at that position. File paths are UTF-8.

Opening and explicit closing report errors by throwing; reads report errors
through the returned code. `close()` is synchronous. Destruction also closes
synchronously and terminates if close fails. Do not close or move a file while
a read is pending, and keep the file and buffer alive until it completes.

## Writing awaitables for libuv I/O

libuv exposes many asynchronous operations through a C API: submit a request
and provide a callback that runs when the operation completes. An awaitable
adapts that callback to `co_await` by storing the suspended coroutine's handle
and resuming it from the callback. This is the pattern used by the file
awaitables in `async_file.hpp`.

The three coroutine hooks have distinct responsibilities:

1. `await_ready()` returns `true` only if no suspension or asynchronous
   submission is needed. Otherwise, the coroutine proceeds to
   `await_suspend()`.
2. `await_suspend(handle)` saves the continuation, registers the libuv
   callback, and starts the operation. For a `bool` return type, `true` means
   stay suspended; `false` means immediately continue to `await_resume()`.
3. `await_resume()` returns the stored result or reports the stored error.
   It runs on whichever thread resumes the coroutine.

For a one-shot libuv file request, the typical flow is:

```mermaid
sequenceDiagram
    participant Coroutine
    participant Awaitable
    participant Libuv as libuv
    Coroutine->>Awaitable: await_ready()
    Awaitable-->>Coroutine: false
    Coroutine->>Awaitable: await_suspend(continuation)
    Awaitable->>Awaitable: Save continuation
    Awaitable->>Libuv: Submit request
    Awaitable-->>Coroutine: Return true and suspend
    Libuv->>Awaitable: Completion callback
    Awaitable->>Awaitable: Save result and clean up
    Awaitable->>Coroutine: Resume continuation
    Coroutine->>Awaitable: await_resume()
    Awaitable-->>Coroutine: Return result or throw
```

If submission fails immediately, save the error, clean up the request, and
return `false` instead. There will be no completion callback for that failed
submission. `await_resume()` then reports the error on the current thread.
Submission success, on the other hand, is **not** the operation's result: the
eventual callback can still report an error.

### Example: an asynchronous stat request

The following complete example is an illustrative awaitable, not an existing
AsyncLab API. It uses `uv_fs_stat` to retrieve file metadata and returns the
file size. Start it on the I/O loop thread, just like AsyncLab's file reads.
The program expects one UTF-8 path argument. On Windows, narrow command-line
arguments may use a different code page; convert paths to UTF-8 or use an
ASCII path for a quick test:

```cpp
#include "executor.hpp"
#include "io_context.hpp"
#include "task.hpp"

#include <coroutine>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <uv.h>

using namespace AsyncLab;

class StatAwaitable
{
public:
    StatAwaitable(IoContext& io, std::string path)
        : io_(io), path_(std::move(path))
    {
        if (path_.find('\0') != std::string::npos)
            throw std::invalid_argument("File path contains a null character");
    }

    StatAwaitable(const StatAwaitable&) = delete;
    StatAwaitable& operator=(const StatAwaitable&) = delete;

    bool await_ready() const noexcept { return false; }

    bool await_suspend(std::coroutine_handle<> continuation) noexcept
    {
        continuation_ = continuation;
        request_.data = this;

        const int error = uv_fs_stat(io_.get_native_handle(), &request_,
                                     path_.c_str(), &StatAwaitable::complete);
        if (error < 0) {
            result_ = error;
            uv_fs_req_cleanup(&request_);
            return false;
        }
        return true;
    }

    uv_stat_t await_resume() const
    {
        if (result_ < 0)
            throw std::runtime_error(uv_strerror(static_cast<int>(result_)));
        return metadata_;
    }

private:
    static void complete(uv_fs_t* request) noexcept
    {
        auto* self = static_cast<StatAwaitable*>(request->data);
        self->result_ = request->result;
        if (self->result_ >= 0)
            self->metadata_ = request->statbuf;

        uv_fs_req_cleanup(request);
        auto continuation = self->continuation_;
        continuation.resume();
        // Resuming can destroy the awaitable: do not access self here.
    }

    IoContext& io_;
    std::string path_;
    uv_fs_t request_{};
    std::coroutine_handle<> continuation_{};
    std::int64_t result_ = 0;
    uv_stat_t metadata_{};
};

StatAwaitable async_stat(IoContext& io, std::string path)
{
    return StatAwaitable{io, std::move(path)};
}

Task<std::uint64_t> file_size(IoContext& io, std::string path)
{
    auto metadata = co_await async_stat(io, std::move(path));
    co_return metadata.st_size;
}

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::cerr << "Usage: stat-example <UTF-8 path>\n";
        return 2;
    }

    try {
        IoContext io;
        auto result = run_async(io.get_executor(), file_size(io, argv[1]));
        io.run();
        std::cout << result.get() << '\n';
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
```

The awaitable owns its `uv_fs_t`, path, continuation, and result. Its address
must remain stable while libuv holds the request and its `data` pointer. The
type is non-copyable and non-movable; returning a prvalue from `async_stat`
uses guaranteed copy elision. The temporary awaitable remains alive in the
coroutine frame across suspension. The task and `IoContext` must also remain
alive through completion; destroying an in-flight coroutine is not supported
cancellation.

The callback copies `request->statbuf` **before** `uv_fs_req_cleanup()` and
resumes only after cleanup. Resumption can immediately run and destroy the
coroutine frame, including the awaitable, so the callback must not touch
`request` or `self` afterward. The callback is `noexcept`: an exception must
not escape into libuv's C callback machinery. `Task` stores exceptions thrown
by `await_resume()` for its caller; an unexpected exception escaping
resumption would terminate the program.

### Adapting the pattern to another operation

- Check the specific libuv function's submission and callback contract. The
  example relies on `uv_fs_stat` reporting immediate failure through its
  return value without a callback, and otherwise calling back on the loop.
  Other APIs can have different completion, cancellation, and cleanup rules.
- Store everything needed until completion, including request structures,
  buffers, paths, and callback state. A `std::span` or pointer does not own its
  data; the caller must keep the referenced storage valid. Do not move or
  destroy the state while the operation is pending.
- Initiate loop-bound operations on the loop thread. In the example, that same
  loop thread executes the completion callback; it cannot run the callback
  while still executing the submission code. If adapting to an API that can
  complete inline or on another thread, coordinate publication and resumption
  explicitly so the coroutine cannot resume twice or destroy state still being
  accessed by `await_suspend()`.
- Preserve both immediate and callback errors. Choose an API convention:
  the example throws in `await_resume()`, while `async_read` returns an error
  code and byte count. Follow the specific operation's result and EOF rules.
- Match cleanup to the libuv resource. `uv_fs_t` requests use
  `uv_fs_req_cleanup()`. Handles such as `uv_timer_t` instead require
  `uv_close()`, and their storage must survive until the close callback.
  AsyncLab's `delay` resumes from that close callback, including when
  starting an initialized timer fails; a non-positive delay needs no timer.
- A work guard keeps the starting executor alive but does not itself cancel an
  operation or transfer work tracking to another context. Ensure the loop is
  running until callbacks and any required close callbacks complete. Do not
  assume stopping the loop completes or cancels pending requests.

## Queues and continuation threads

`ConcurrentQueue<T>` is an unbounded, thread-safe queue. `push` returns
`false` after closure; `pop` blocks a thread; `try_pop` reports `Success`,
`Empty`, `Closed`, or `Busy`; and `async_pop` suspends instead of blocking.
Closing a queue prevents new pushes but allows already buffered values to be
drained.

```cpp
Task<std::vector<int>> consume(IoContext& io, ConcurrentQueue<int>& queue)
{
    std::vector<int> values;
    while (auto value = co_await queue.async_pop()) {
        // A producer on another thread may have resumed this coroutine.
        co_await io.switch_to();
        values.push_back(*value);
    }
    co_return values;
}

IoContext io;
ConcurrentQueue<int> queue;
queue.push(10);
queue.push(20);
queue.close();
auto future = run_async(io.get_executor(), consume(io, queue));
io.run();
auto values = future.get(); // {10, 20}
```

An empty optional from `async_pop()` means **closed and empty**, not merely
temporarily empty. Async waiters are served FIFO before blocking consumers.
When a suspended consumer is satisfied, it resumes inline on the thread
calling `push()` or `close()`, outside the queue mutex. If the operation is
immediately ready, it continues on the current thread. Neither case promises
I/O-loop affinity; switch explicitly before accessing libuv loop state.

## A scoped file-processing pipeline

This example combines a path queue, I/O workers, CPU hashing, a result queue,
and an `AsyncScope`. It uses `read_all` from the file example above. Each
worker handles one file at a time; three workers allow up to three files to be
in progress, not three separate I/O loop threads.

```mermaid
flowchart LR
    Producer --> Paths["path queue"]
    Paths --> Workers["3 coroutine workers"]
    Workers --> Read["async file reads (IoContext / libuv)"]
    Read --> Hash["hash on ThreadPool"]
    Hash --> Results["result queue"]
    Results --> Collector
    Scope["AsyncScope: join workers, then close results"] -.-> Workers
    Scope -.-> Results
```

```cpp
#include "async_scope.hpp"
#include "concurrent_queue.hpp"
#include <cstdint>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

using HashResult = std::pair<std::string, std::uint64_t>;

std::uint64_t fnv1a(std::string_view bytes)
{
    std::uint64_t hash = 14695981039346656037ull;
    for (unsigned char byte : bytes) {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    return hash;
}

Task<void> hash_worker(IoContext& io, ThreadPool& pool,
                       ConcurrentQueue<std::string>& paths,
                       ConcurrentQueue<HashResult>& results)
{
    while (auto path = co_await paths.async_pop()) {
        co_await io.switch_to();
        auto contents = co_await read_all(io, *path);

        auto hash = co_await pool.run_async([contents = std::move(contents)] {
            return fnv1a(contents);
        });
        co_await io.switch_to();

        if (!results.push(HashResult{std::move(*path), hash}))
            throw std::runtime_error("Result queue closed before workers finished");
    }
}

Task<void> supervise(IoContext& io, ThreadPool& pool,
                     ConcurrentQueue<std::string>& paths,
                     ConcurrentQueue<HashResult>& results)
{
    AsyncScope workers{io.get_executor(), [&] { results.close(); }};
    for (int i = 0; i < 3; ++i) {
        if (!workers.spawn([&] { return hash_worker(io, pool, paths, results); }))
            break; // Startup failure is reported by join().
    }
    workers.close();         // No more children can be added.
    co_await workers.join(); // Wait, close results, then report any failures.
}

Task<std::vector<HashResult>> collect(ConcurrentQueue<HashResult>& results)
{
    std::vector<HashResult> collected;
    while (auto result = co_await results.async_pop())
        collected.push_back(std::move(*result));
    co_return collected;
}
```

One possible caller preloads and closes the path queue, starts both coroutines,
and runs the loop. Replace the sample path with a readable UTF-8 file path:

```cpp
IoContext io;
ThreadPool pool{3};
ConcurrentQueue<std::string> paths;
ConcurrentQueue<HashResult> results;

if (!paths.push("input.txt"))
    throw std::runtime_error("Path queue is closed");
paths.close();

auto collected = run_async(io.get_executor(), collect(results));
auto workers = run_async(io.get_executor(), supervise(io, pool, paths, results));
io.run();

auto hashes = collected.get(); // Results available after the queue is closed.
workers.get();                 // Reports any worker or callback failures.
pool.join();
```

The scope closes the result queue **after all started workers finish**, even
when a worker fails. Closing it earlier could reject another worker's result;
never closing it could leave the collector suspended indefinitely. A real
producer can push paths from another thread, but must close the path queue on
both success and failure so that workers can finish.

This design limits the number of files concurrently handled by the workers.
The queues themselves are unbounded, and `read_all` buffers whole files, so
memory usage still depends on queued paths and file sizes. The benchmark below
also compares a task-per-file design, which has different concurrency and
memory trade-offs.

In `hash_worker`, the first switch returns to the loop after `async_pop`,
whose producer may have resumed the worker on another thread. The second
returns after hashing on the pool. The result queue itself is thread-safe,
so the second switch is not necessary just to push a result; it makes the
following code run on the loop until another awaitable changes context.

### `AsyncScope` errors and lifetime

`spawn` takes a factory returning `Task<void>`. It returns `false` on startup
failure, closes the scope to further spawns, and records the error for
`join()`. Spawning after closure throws. Always call `close()` and await
`join()`, including after a startup failure; the completion callback runs
as part of the join, not merely when `close()` is called.

`join()` waits without blocking the loop, invokes the callback once, then
throws `AsyncScopeError` if children, startup, scheduling, or the callback
failed. The exception contains `std::exception_ptr`s. To inspect them, replace
the `co_await workers.join()` in `supervise` with:

```cpp
try {
    co_await workers.join();
} catch (const AsyncScopeError& error) {
    for (const auto& failure : error.errors()) {
        try {
            std::rethrow_exception(failure);
        } catch (const std::exception& cause) {
            std::cerr << cause.what() << '\n';
        } catch (...) {
            std::cerr << "Non-standard exception\n";
        }
    }
    throw; // Preserve the aggregate for the caller.
}
```

The completion callback normally runs on the scope's executor. If posting that
continuation fails, it runs inline instead, and the scheduling failure is
included in the aggregate; callbacks must tolerate that fallback. The scope
must outlive its children and join. Its destructor does not wait and
terminates if children or a join are active. Cancellation is not supported.

## API details and lifetime rules

An `Executor` posts coroutine continuations to an execution context and
provides paired `on_work_started()` and `on_work_finished()` hooks. Both
`ThreadPool` and `IoContext` provide `get_executor()`. Start a lazy `Task<T>`
with `run_async(executor, task)` and obtain its result through the returned
`std::future<T>`. This consumes the task; pass a named task with `std::move`.
The operation owns the task until completion even if the future is discarded.
Task result types may be move-constructible without being move-assignable.
Executors are non-owning: their execution contexts must outlive all use.
An executor's `post` must either accept the continuation or throw before
accepting it. `on_work_finished()` must not throw.

```cpp
AsyncLab::ThreadPool pool{4};
AsyncLab::Executor auto executor = pool.get_executor();
auto task = make_task(); // Returns Task<T>.
auto future = AsyncLab::run_async(executor, std::move(task));
auto result = future.get();
```

The executor determines where the task starts, not where every continuation
runs. A launch holds one work reference on its starting executor until its
completion, including while suspended or running elsewhere. Switching contexts
does not automatically track the task on the other context. Scheduling a
continuation alone does not acquire a work reference.

`co_await delay(io, duration)` waits using the I/O loop for positive
durations. Zero and negative durations complete immediately without a timer.

`AsyncScope` groups `Task<void>` children and holds work on its executor until
they finish and its completion callback runs:

```cpp
AsyncLab::AsyncScope workers{io.get_executor(), [&] { results.close(); }};
for (int i = 0; i < worker_count; ++i) {
    if (!workers.spawn([&] { return worker(); }))
        break;
}
workers.close();
co_await workers.join();
```

`spawn` takes a factory returning a task. It returns `false` on a startup
failure, closes the scope to further spawns, and records the failure for
`join()`. The factory is not retained; do not use a temporary capturing
coroutine lambda whose task depends on the lambda's lifetime. Spawning after
`close()` throws. Close and join exactly once, even
after a startup failure; joining waits asynchronously for all started children
and then runs the callback once. `join()` throws `AsyncScopeError` containing
all child, startup, scheduling, and callback exceptions, accessible through
`errors()` as `std::exception_ptr`s. The callback normally runs on the scope's
executor. If posting that continuation fails, it runs inline instead, and the
scheduling failure is included in the aggregate. The callback and any objects
it references must therefore tolerate that fallback.

The destructor never waits and terminates if children or a join are active.
The scope and executor must remain alive until `join()` completes. Cancellation
of children or an in-progress join is not supported.

`WorkGuard` can hold an explicit work reference while waiting for an external
producer. Copying an owning guard acquires another reference, moving transfers
it, and `reset()` or destruction releases it. Release guards before waiting
for their context to become idle.

`pool.join()` waits for tracked work to finish, closes the pool, drains queued
work, and joins its workers. The pool cannot be reused after joining. Establish
work references before the pool becomes idle; new tracked work is rejected
once shutdown starts. Do not call `join()` from a worker of the same pool.
If worker creation fails during construction, already-started workers are
stopped and joined before the exception is rethrown.
The destructor retains its existing behavior of closing and draining the queue
without first waiting for suspended tracked operations; the pool must outlive
all such operations.

`ThreadPool` runs CPU work on its own workers; libuv is used for I/O.
`co_await pool.switch_to()` schedules the coroutine's continuation on a pool
worker. `co_await pool.run_async(fn)` runs the callable and resumes on a pool
worker. Before using libuv loop state, explicitly return to its thread with
`co_await io.switch_to()`. Switching to a closed pool throws.
Callable results, including `void` and move-only values, and exceptions are
propagated to the awaiting coroutine. Reference results are not supported.

`async_file.hpp` provides read-only file operations using libuv:

```cpp
auto file = co_await AsyncLab::async_open_file(io, "input.txt");
std::array<char, 4096> buffer;
const auto [ec, count] = co_await AsyncLab::async_read(file, buffer);
if (ec == AsyncLab::make_uv_error_code(UV_EOF)) {
    // End of file.
} else if (ec) {
    throw std::system_error(ec);
} else {
    // Process count bytes from buffer.
}
file.close();
```

Initiate these operations on the I/O loop thread. Both resume on that thread.
Reads return a `std::error_code` and byte count and may return fewer bytes than
requested. A nonempty read at end of file returns `UV_EOF` in the libuv error
category and a zero count; an empty buffer succeeds with a zero count. Other
read failures also return a libuv error code and a zero count. Compare codes
using `make_uv_error_code()` and use `ec.message()` for a description.
The default offset `-1` uses the file's current position; a nonnegative offset
reads at that position. The file and buffer must remain alive and untouched
until the read completes; the I/O context must outlive the file.
Paths are UTF-8. Opening errors throw `std::runtime_error`. `close()` is
synchronous and reports errors;
destruction also closes the file synchronously and terminates on close failure.
Do not close or move a file while a read is pending.

`ConcurrentQueue<T>::async_pop()` can be awaited without blocking a thread. It
returns `std::optional<T>`: queued values are drained even after `close()`, and
an empty optional means the queue is closed and empty. Suspended async
consumers are served in FIFO order ahead of blocking consumers. A suspended
coroutine resumes inline on the thread calling `push()` or `close()`, outside
the queue mutex; switch explicitly to another context if needed. The queue and
coroutine must outlive the pending operation; cancellation is not supported.
If a resumed coroutine lets an exception escape its resume, `push()` propagates
it after the value has been delivered. `close()` resumes all waiters before
propagating the first such exception.
`try_pop()` also drains queued values after closure; it returns `Closed` only
when the queue is both closed and empty.

Run the context on one thread only. Submit tasks with
`run_async(io.get_executor(), std::move(task))` before calling `io.run()`. The context
tracks those tasks until completion, including while they run on other
executors, and `run()` returns when they and all other referenced libuv work
finish. Work submitted after `run()` has become idle is not guaranteed to run
until the next call to `run()`. Tasks started on another executor are not
automatically tracked. The context must outlive its tracked tasks.
For a loop that must remain available while CPU work is
running, use `io.run_until_stopped()` and call `io.stop()` when finished;
`stop()` and `switch_to()` can be called from other threads. Neither
`sync_wait()` nor `future.get()` must block the thread responsible for
running an I/O loop needed by the task. Avoid blocking all pool workers on
futures whose tasks require that same pool.

Keep the context and pool alive until their operations and continuations
finish. Cancellation by destroying an in-flight task is not supported. Stop
and join the loop thread before destroying the context, and finish pending
work before stopping the loop.

## Building and testing

From the repository root, configure and build with a C++23-capable compiler,
CMake, and the project's dependencies:

```powershell
cmake -S code -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target asynclab-ver-3_test --parallel
ctest --test-dir build\asynclab-ver-3 --output-on-failure --timeout 30
```

The headers are in `code\asynclab-ver-3\include`. Programs using `IoContext`,
timers, or asynchronous files must also link libuv. On Windows, initialize the
Visual Studio C++ build environment before running the build commands.

## File hashing benchmark

The opt-in Catch2 test `Benchmark real file hashing pipelines` compares a
synchronous reader with async queue workers (3, 6, and 12), one async task per
file, and a generator-based async approach. All use whole-file buffering and the
same FNV-1a hash. The generator approach uses 4 KiB reads; the others use 64 KiB.
Async approaches use `std::thread::hardware_concurrency()` CPU pool threads,
with a minimum of one. The per-file approach is not bounded and can hold many
file contents in memory at once.

By default the benchmark reads `D:\tmp\Doyle, Arthur Conan`; set
`ASYNCLAB_BENCHMARK_DIR` to use another directory. It selects regular `.txt`
files in that directory, without recursion. Run it explicitly, preferably in
a Release build:

```powershell
cmake -S code -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --target asynclab-ver-3_test --parallel
.\code\build\bin\asynclab-ver-3_test.exe '[.benchmark]' --benchmark-samples 10
```

Directory enumeration, opening, reading, hashing, and async context and pool
setup and shutdown are included in each timed run. Corpus size reporting,
sorting and result comparisons are outside the timed region. Every result is
checked against the synchronous baseline, outside the timed region. Catch2
estimates and warms up each approach, then collects samples sequentially for
that approach and reports statistics
including the mean and confidence interval. `--benchmark-samples` controls the
sample count (Catch2 defaults to 100). These are warm-cache measurements, not
cold-disk throughput. Any `std::cout` output during measurement is discarded,
though its formatting overhead remains.
