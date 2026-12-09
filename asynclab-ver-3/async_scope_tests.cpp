#include "async_scope.hpp"
#include "concurrent_queue.hpp"
#include "io_context.hpp"
#include "thread_pool.hpp"
#include "async_file.hpp"

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <delay.hpp>
#include <generator>
#include <memory>
#include <semaphore>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <filesystem>

using namespace AsyncLab;
using namespace std::literals;

namespace
{
    struct RejectingExecutor
    {
        IoContext::IoExecutor executor;
        std::shared_ptr<std::atomic<int>> posts;
        int reject_at;

        void on_work_started() const { executor.on_work_started(); }
        void on_work_finished() const noexcept { executor.on_work_finished(); }
        void post(std::coroutine_handle<> continuation) const
        {
            if (++*posts == reject_at)
                throw std::runtime_error("post rejected");
            executor.post(continuation);
        }
    };

    Task<void> empty_task()
    {
        co_return;
    }

    Task<void> failing_task(const char* message)
    {
        throw std::runtime_error(message);
        co_return;
    }

    std::vector<std::string> messages(const AsyncScopeError& error)
    {
        std::vector<std::string> result;
        for (const auto& failure : error.errors())
        {
            try
            {
                std::rethrow_exception(failure);
            }
            catch (const std::runtime_error& exception)
            {
                result.emplace_back(exception.what());
            }
        }
        return result;
    }
} // namespace

TEST_CASE("AsyncScope joins an empty scope once", "[async_scope]")
{
    IoContext io;
    int calls = 0;
    std::thread::id callback_thread;
    const auto loop_thread = std::this_thread::get_id();
    AsyncScope scope{io.get_executor(), [&] {
                         ++calls;
                         callback_thread = std::this_thread::get_id();
                     }};
    scope.close();
    REQUIRE_THROWS_AS(scope.spawn([] { return empty_task(); }), std::logic_error);
    auto result = run_async(io.get_executor(), scope.join());
    io.run();
    result.get();
    REQUIRE(calls == 1);
    REQUIRE(callback_thread == loop_thread);

    auto duplicate = run_async(io.get_executor(), scope.join());
    io.run();
    REQUIRE_THROWS_AS(duplicate.get(), std::logic_error);
    REQUIRE(calls == 1);
}

TEST_CASE("AsyncScope waits for suspended children and completes on its executor", "[async_scope]")
{
    IoContext io;
    ThreadPool pool{2};
    ConcurrentQueue<int> queue;
    std::counting_semaphore<3> started{0};
    std::atomic<int> finished{0};
    int finished_at_callback = 0;
    std::thread::id callback_thread;
    const auto loop_thread = std::this_thread::get_id();
    AsyncScope scope{io.get_executor(), [&] {
                         finished_at_callback = finished.load();
                         callback_thread = std::this_thread::get_id();
                     }};

    auto child = [&]() -> Task<void> {
        started.release();
        auto value = co_await queue.async_pop();
        if (value)
        {
            co_await pool.switch_to();
            ++finished;
        }
    };
    for (int i = 0; i < 3; ++i)
        REQUIRE(scope.spawn([&] { return child(); }));
    scope.close();
    auto result = run_async(io.get_executor(), scope.join());
    std::thread producer([&] {
        for (int i = 0; i < 3; ++i)
            started.acquire();
        for (int i = 0; i < 3; ++i)
            queue.push(i);
        queue.close();
    });

    io.run();
    producer.join();
    result.get();
    pool.join();
    REQUIRE(finished_at_callback == 3);
    REQUIRE(callback_thread == loop_thread);
}

TEST_CASE("AsyncScope supports children starting concurrently on a thread pool", "[async_scope]")
{
    IoContext io;
    ThreadPool pool{4};
    std::atomic<int> finished{0};
    int finished_at_callback = 0;
    AsyncScope scope{pool.get_executor(), [&] { finished_at_callback = finished.load(); }};
    auto child = [&]() -> Task<void> {
        ++finished;
        co_return;
    };
    for (int i = 0; i < 200; ++i)
        REQUIRE(scope.spawn([&] { return child(); }));
    scope.close();
    auto result = run_async(io.get_executor(), scope.join());
    io.run();
    result.get();
    pool.join();
    REQUIRE(finished_at_callback == 200);
}

TEST_CASE("AsyncScope aggregates child and completion errors", "[async_scope]")
{
    IoContext io;
    int calls = 0;
    AsyncScope scope{io.get_executor(), [&] {
                         ++calls;
                         throw std::runtime_error("completion");
                     }};
    REQUIRE(scope.spawn([] { return failing_task("first child"); }));
    REQUIRE(scope.spawn([] { return failing_task("second child"); }));
    scope.close();
    auto result = run_async(io.get_executor(), scope.join());
    io.run();
    try
    {
        result.get();
        FAIL("Expected an aggregate error");
    }
    catch (const AsyncScopeError& error)
    {
        const auto failures = messages(error);
        REQUIRE(failures.size() == 3);
        REQUIRE(failures[0] == "completion");
        REQUIRE(failures[1] == "first child");
        REQUIRE(failures[2] == "second child");
    }
    REQUIRE(calls == 1);
}

TEST_CASE("AsyncScope drains children after startup failure", "[async_scope]")
{
    IoContext io;
    auto posts = std::make_shared<std::atomic<int>>(0);
    bool factory_fails = false;
    SECTION("executor rejects a child")
    { }
    SECTION("task factory throws")
    { factory_fails = true; }
    RejectingExecutor executor{io.get_executor(), posts, factory_fails ? 0 : 2};
    int finished = 0;
    int finished_at_callback = 0;
    AsyncScope scope{executor, [&] { finished_at_callback = finished; }};
    auto child = [&]() -> Task<void> {
        ++finished;
        co_return;
    };
    REQUIRE(scope.spawn([&] { return child(); }));
    REQUIRE_FALSE(scope.spawn([&]() -> Task<void> {
        if (factory_fails)
            throw std::runtime_error("factory failed");
        return empty_task();
    }));
    REQUIRE_THROWS_AS(scope.spawn([] { return empty_task(); }), std::logic_error);
    scope.close();
    auto result = run_async(io.get_executor(), scope.join());
    io.run();
    try
    {
        result.get();
        FAIL("Expected an aggregate error");
    }
    catch (const AsyncScopeError& error)
    {
        REQUIRE(messages(error) == std::vector<std::string>{factory_fails ? "factory failed" : "post rejected"});
    }
    REQUIRE(finished_at_callback == 1);
}

TEST_CASE("AsyncScope runs completion when its executor rejects the join continuation", "[async_scope]")
{
    IoContext io;
    ThreadPool pool{1};
    ConcurrentQueue<int> queue;
    auto posts = std::make_shared<std::atomic<int>>(0);
    RejectingExecutor executor{io.get_executor(), posts, 2};
    std::thread::id callback_thread;
    const auto loop_thread = std::this_thread::get_id();
    AsyncScope scope{executor, [&] { callback_thread = std::this_thread::get_id(); }};
    auto child = [&]() -> Task<void> {
        co_await queue.async_pop();
        co_await pool.switch_to();
    };
    REQUIRE(scope.spawn([&] { return child(); }));
    scope.close();
    auto result = run_async(io.get_executor(), scope.join());
    auto release = [&]() -> Task<void> {
        queue.push(1);
        co_return;
    };
    auto released = run_async(io.get_executor(), release());
    io.run();
    released.get();
    try
    {
        result.get();
        FAIL("Expected an aggregate error");
    }
    catch (const AsyncScopeError& error)
    {
        REQUIRE(messages(error) == std::vector<std::string>{"post rejected"});
    }
    pool.join();
    REQUIRE(callback_thread != loop_thread);
}

TEST_CASE("AsyncScope runs completion when no children are spawned", "[async_scope]")
{
    IoContext io;
    ThreadPool pool{1};
    bool callback_ran = false;
    AsyncScope scope{pool.get_executor(), [&] { callback_ran = true; }};
    scope.close();
    auto result = run_async(io.get_executor(), scope.join());
    io.run();
    result.get();
    REQUIRE(callback_ran);
}

TEST_CASE("AsyncScope on IoContext", "[async_scope]")
{
    IoContext ioc;

    auto task = [](IoContext& ioc, std::string name, std::chrono::milliseconds delay_duration) -> Task<void> {
        std::cout << "Task " << name << " started on thread " << std::this_thread::get_id() << std::endl;
        for (int i = 0; i < 3; ++i)
        {
            co_await delay(ioc, delay_duration);
            std::cout << "Task " << name << " iteration " << i << " completed on thread " << std::this_thread::get_id() << std::endl;
        }

        std::cout << "Task " << name << " finished on thread " << std::this_thread::get_id() << std::endl;
        co_return;
    };

    AsyncScope scope{ioc.get_executor(), [] {
                         std::cout << "AsyncScope completion callback ran" << std::endl;
                     }};

    for (int i = 0; i < 10; ++i)
    {
        REQUIRE(scope.spawn([&, i] { return task(ioc, "Task " + std::to_string(i), 1s); }));
    }
    scope.close();
    auto result = run_async(ioc.get_executor(), scope.join());
    std::cout << "Running ioc loop..." << std::endl;
    ioc.run();
    result.get();

    std::cout << "All tasks completed successfully" << std::endl;
}

