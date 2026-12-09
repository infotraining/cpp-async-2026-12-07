#include "task.hpp"
#include "io_context.hpp"
#include "thread_pool.hpp"
#include "delay.hpp"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <coroutine>
#include <cstdint>
#include <future>
#include <semaphore>
#include <stdexcept>
#include <thread>
#include <utility>
#include <uv.h>
#include <vector>

using namespace std::literals;
using namespace AsyncLab;

TEST_CASE("IoContext initialization", "[io_context]")
{
    IoContext io_context;
    uv_loop_t* loop = io_context.get_native_handle();

    bool completed = false;

    uv_idle_t idler{};
    REQUIRE(uv_idle_init(loop, &idler) == 0);
    idler.data = &completed;

    REQUIRE(uv_idle_start(&idler, [](uv_idle_t* handle) {
        auto* completed = static_cast<bool*>(handle->data);
        *completed = true;
        uv_idle_stop(handle);
        uv_close(reinterpret_cast<uv_handle_t*>(handle), nullptr);
    }) == 0);

    REQUIRE(completed == false);

    io_context.run();

    REQUIRE(completed == true);
}

Task<int> test_awaiting_for_sleep(IoContext& io_context, std::chrono::milliseconds duration)
{
    int i = 0;

    // std::this_thread::sleep_for(1ms); // blocking op

    co_await delay(io_context, 0ms);
    ++i;

    co_await delay(io_context, duration);
    ++i;

    co_return i;
}

TEST_CASE("Async sleep", "[io_context]")
{
    IoContext io_context;
    auto make_task = [&]() -> AsyncLab::Task<int> {
        try
        {
            int value = co_await test_awaiting_for_sleep(io_context, std::chrono::milliseconds(100));
            io_context.stop();
            co_return value;
        }
        catch (...)
        {
            io_context.stop();
            throw;
        }
    };
    auto task = make_task();

    auto result = AsyncLab::run_async(io_context.get_executor(), std::move(task));

    io_context.run_until_stopped();

    REQUIRE(result.get() == 2);

    int handle_count = 0;
    uv_walk(io_context.get_native_handle(), [](uv_handle_t*, void* data) {
        ++*static_cast<int*>(data);
    }, &handle_count);
    REQUIRE(handle_count == 1); // Only the context's wakeup handle remains.
}

TEST_CASE("Non-positive delays complete immediately", "[io_context][delay]")
{
    auto duration = 0ms;
    SECTION("zero") { }
    SECTION("negative") { duration = -1ms; }
    SECTION("minimum duration") { duration = (std::chrono::milliseconds::min)(); }

    IoContext io;
    auto awaitable = delay(io, duration);
    REQUIRE(awaitable.await_ready());
    awaitable.await_resume();

    bool completed = false;
    auto operation = [&]() -> Task<void> {
        co_await delay(io, duration);
        completed = true;
    };
    auto task = operation();
    task.handle().resume();
    REQUIRE(task.handle().done());
    REQUIRE(completed);
}

TEST_CASE("CPU work switches explicitly back to the IO loop", "[io_context]")
{
    IoContext io_context;
    AsyncLab::ThreadPool pool{1};
    const auto loop_thread = std::this_thread::get_id();
    std::thread::id worker_thread;
    std::thread::id resumed_thread;
    std::thread::id timer_thread;

    auto task = [&]() -> AsyncLab::Task<int> {
        try
        {
            const int value = co_await pool.run_async([&] {
                worker_thread = std::this_thread::get_id();
                return 42;
            });
            co_await io_context.switch_to();
            resumed_thread = std::this_thread::get_id();
            co_await delay(io_context, 10ms);
            timer_thread = std::this_thread::get_id();
            io_context.stop();
            co_return value;
        }
        catch (...)
        {
            io_context.stop();
            throw;
        }
    };

    auto result = AsyncLab::run_async(pool.get_executor(), task());
    io_context.run_until_stopped();

    REQUIRE(result.get() == 42);
    REQUIRE(worker_thread != loop_thread);
    REQUIRE(resumed_thread == loop_thread);
    REQUIRE(timer_thread == loop_thread);
}

TEST_CASE("Coroutine switches between IO loop and thread pool", "[io_context][thread_pool]")
{
    IoContext io_context;
    ThreadPool pool{1};
    const auto loop_thread = std::this_thread::get_id();
    std::thread::id initial_thread;
    std::thread::id worker_thread;
    std::thread::id resumed_thread;

    auto task = [&]() -> Task<void> {
        initial_thread = std::this_thread::get_id();
        co_await pool.switch_to();
        worker_thread = std::this_thread::get_id();
        co_await io_context.switch_to();
        resumed_thread = std::this_thread::get_id();
    };

    auto result = run_async(io_context.get_executor(), task());
    io_context.run();
    result.get();

    REQUIRE(initial_thread == loop_thread);
    REQUIRE(worker_thread != loop_thread);
    REQUIRE(resumed_thread == loop_thread);
}

TEST_CASE("Switching to a closed thread pool reports an error", "[io_context][thread_pool]")
{
    IoContext io_context;
    ThreadPool pool{1};
    pool.join();
    auto task = [&]() -> Task<void> {
        co_await pool.switch_to();
    };

    auto result = run_async(io_context.get_executor(), task());
    io_context.run();
    REQUIRE_THROWS_AS(result.get(), std::runtime_error);
}

TEST_CASE("Concurrent callers can switch to the IO loop", "[io_context]")
{
    IoContext io_context;
    AsyncLab::ThreadPool pool{4};
    constexpr int task_count = 16;
    const auto loop_thread = std::this_thread::get_id();
    int completed = 0;
    bool wrong_thread = false;

    auto task = [&]() -> AsyncLab::Task<void> {
        co_await io_context.switch_to();
        wrong_thread |= std::this_thread::get_id() != loop_thread;
        if (++completed == task_count)
            io_context.stop();
    };

    std::vector<std::future<void>> results(task_count);
    {
        std::vector<std::jthread> callers;
        for (int i = 0; i < task_count; ++i)
            callers.emplace_back([&, i] { results[i] = AsyncLab::run_async(pool.get_executor(), task()); });
    }
    io_context.run_until_stopped();
    for (auto& result : results)
        result.get();
    REQUIRE(completed == task_count);
    REQUIRE_FALSE(wrong_thread);
}

TEST_CASE("IoContext tracks tasks across pool work", "[io_context]")
{
    IoContext io_context;
    ThreadPool pool{4};
    const auto loop_thread = std::this_thread::get_id();
    std::thread::id worker_thread;
    std::thread::id timer_thread;

    auto task = [&]() -> AsyncLab::Task<int> {
        const int value = co_await pool.run_async([&] {
            worker_thread = std::this_thread::get_id();
            std::this_thread::sleep_for(20ms);
            return 42;
        });
        co_await io_context.switch_to();
        co_await delay(io_context, 10ms);
        timer_thread = std::this_thread::get_id();
        co_return value;
    };

    auto result = AsyncLab::run_async(io_context.get_executor(), task());
    io_context.run();
    REQUIRE(result.wait_for(0ms) == std::future_status::ready);
    REQUIRE(result.get() == 42);
    REQUIRE(worker_thread != loop_thread);
    REQUIRE(timer_thread == loop_thread);
}

TEST_CASE("IoContext run returns when idle after task failure", "[io_context]")
{
    IoContext io_context;
    auto task = []() -> AsyncLab::Task<void> {
        throw std::runtime_error("task failure");
        co_return;
    };
    auto result = AsyncLab::run_async(io_context.get_executor(), task());
    io_context.run();
    REQUIRE_THROWS_AS(result.get(), std::runtime_error);
    io_context.run();
}

TEST_CASE("IoContext waits for every submitted task", "[io_context]")
{
    IoContext io_context;
    ThreadPool pool{2};
    
    auto task = [&](std::chrono::milliseconds duration) -> AsyncLab::Task<int> {
        co_return co_await pool.run_async([duration] {
            std::this_thread::sleep_for(duration);
            return static_cast<int>(duration.count());
        });
    };

    auto first = AsyncLab::run_async(io_context.get_executor(), task(10ms));
    auto second = AsyncLab::run_async(io_context.get_executor(), task(40ms));

    io_context.run();
    
    REQUIRE(first.wait_for(0ms) == std::future_status::ready);
    REQUIRE(second.wait_for(0ms) == std::future_status::ready);
    REQUIRE(first.get() == 10);
    REQUIRE(second.get() == 40);
}

TEST_CASE("IoContext work guard keeps the loop running", "[io_context][executor]")
{
    IoContext io_context;
    WorkGuard guard{io_context.get_executor()};
    std::binary_semaphore started{0};
    auto task = [&]() -> Task<void> {
        started.release();
        co_return;
    };
    auto result = AsyncLab::run_async(io_context.get_executor(), task());
    auto running = std::async(std::launch::async, [&] { io_context.run(); });
    started.acquire();
    const auto waiting = running.wait_for(50ms);
    guard.reset();
    running.get();

    REQUIRE(waiting == std::future_status::timeout);
    result.get();
}

TEST_CASE("ThreadPool tracks a task while it runs on the IO loop", "[io_context][thread_pool]")
{
    IoContext io_context;
    ThreadPool pool{1};
    const auto loop_thread = std::this_thread::get_id();
    auto task = [&]() -> Task<std::thread::id> {
        co_await io_context.switch_to();
        co_await delay(io_context, 10ms);
        co_return std::this_thread::get_id();
    };
    auto result = AsyncLab::run_async(pool.get_executor(), task());
    pool.submit([] { }).get();

    std::binary_semaphore joining{0};
    auto joined = std::async(std::launch::async, [&] {
        joining.release();
        pool.join();
    });
    joining.acquire();
    const auto waiting = joined.wait_for(50ms);
    io_context.run();
    joined.get();

    REQUIRE(waiting == std::future_status::timeout);
    REQUIRE(result.get() == loop_thread);
}