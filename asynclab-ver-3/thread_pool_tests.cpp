#include "concurrent_queue.hpp"
#include "thread_pool.hpp"
#include "task.hpp"

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <future>
#include <iostream>
#include <memory>
#include <semaphore>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace std::literals;

using namespace AsyncLab;

TEST_CASE("ThreadPool")
{
    SECTION("submit and shutdown")
    {
        std::atomic<int> counter{0};
        {
            ThreadPool pool{4};

            auto submit_tasks = [&pool, &counter](int num_tasks) {
                 for (int i = 0; i < num_tasks; ++i)
                 {
                     pool.submit([&counter] {
                         std::this_thread::sleep_for(std::chrono::milliseconds(100));
                         ++counter;
                     });
                 }

            };

            {
                std::vector<std::jthread> submitters;

                for (int i = 0; i < 10; ++i)
                {
                    submitters.emplace_back(submit_tasks, 25);
                }
            }
        }

        REQUIRE(counter == 250);
    }

    SECTION("submit returns future")
    {
        ThreadPool pool{2};

        auto future_result = pool.submit([] {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            return 42;
        });

        REQUIRE(future_result.get() == 42);
    }
}

TEST_CASE("ThreadPool cleans up workers when thread creation fails", "[thread_pool]")
{
    int fail_after = 0;
    SECTION("before the first worker") { }
    SECTION("after workers have started") { fail_after = 2; }

    ConcurrentQueue<int> tasks;
    std::vector<std::thread> threads;
    std::atomic<int> finished{0};
    int attempts = 0;
    auto start_worker = [&]() -> std::thread {
        if (attempts++ == fail_after)
            throw std::runtime_error("thread creation failed");
        return std::thread([&] {
            (void)tasks.pop();
            ++finished;
        });
    };

    REQUIRE_THROWS_WITH(detail::start_pool_workers(threads, 3, tasks, start_worker), "thread creation failed");
    REQUIRE(tasks.is_closed());
    REQUIRE(threads.size() == static_cast<std::size_t>(fail_after));
    REQUIRE(finished.load() == fail_after);
    for (const auto& thread : threads)
        REQUIRE_FALSE(thread.joinable());
}

TEST_CASE("ThreadPool - submit_task")
{
    using namespace AsyncLab;

    SECTION("submit_task executes function in pool and returns awaitable")
    {
        ThreadPool thd_pool{4};

        auto calculate = []() {
            std::cout << "Calculation started on thread " << std::this_thread::get_id() << std::endl;
            
            return 42;
        };

        auto task = [=, &thd_pool]() -> Task<std::string> {
            std::cout << "Task started on thread " << std::this_thread::get_id() << std::endl;

            int result_1 = co_await thd_pool.run_async(calculate);
            
            std::cout << "Task received result " << result_1 << " on thread " << std::this_thread::get_id() << std::endl;

            int result_2 = co_await thd_pool.run_async([=] {
                std::cout << "Nested calculation started on thread " << std::this_thread::get_id() << std::endl;
                return result_1 * 2;
            });

            std::cout << "Task received next result " << result_2 << " on thread " << std::this_thread::get_id() << std::endl;

            co_return std::to_string(result_1) + " and " + std::to_string(result_2);
        };

        std::string result = AsyncLab::run_async(thd_pool.get_executor(), task()).get();
        REQUIRE(result == "42 and 84");
    }
}

TEST_CASE("ThreadPool run_async results and errors")
{
    ThreadPool pool{2};

    SECTION("supports void results")
    {
        int value = 0;
        auto task = [&]() -> Task<void> {
            co_await pool.run_async([&] { value = 42; });
        };
        run_async(pool.get_executor(), task()).get();
        REQUIRE(value == 42);
    }

    SECTION("propagates worker exceptions through a void Task")
    {
        auto task = [&]() -> Task<void> {
            co_await pool.run_async([] { throw std::runtime_error("worker failure"); });
        };
        auto result = run_async(pool.get_executor(), task());
        REQUIRE_THROWS_AS(result.get(), std::runtime_error);
    }

    SECTION("returns move-only results")
    {
        auto task = [&]() -> Task<std::unique_ptr<int>> {
            co_return co_await pool.run_async([value = std::make_unique<int>(42)]() mutable {
                return std::move(value);
            });
        };
        auto result = run_async(pool.get_executor(), task()).get();
        REQUIRE(*result == 42);
    }
}

TEST_CASE("Executor runs Tasks and returns their completion", "[executor]")
{
    ThreadPool pool{2};
    Executor auto executor = pool.get_executor();
    const auto caller_thread = std::this_thread::get_id();

    SECTION("starts a named Task on a pool worker")
    {
        auto make_task = []() -> Task<std::thread::id> {
            co_return std::this_thread::get_id();
        };
        auto task = make_task();
        auto future = run_async(executor, std::move(task));
        REQUIRE_FALSE(task.handle());
        REQUIRE(future.get() != caller_thread);
    }

    SECTION("propagates exceptions from a Task")
    {
        auto make_task = []() -> Task<int> {
            throw std::runtime_error("task failure");
            co_return 0;
        };
        auto future = run_async(executor, make_task());
        REQUIRE_THROWS_AS(future.get(), std::runtime_error);
    }

    SECTION("supports an executor that resumes immediately")
    {
        struct InlineExecutor
        {
            void post(std::coroutine_handle<> continuation) const { continuation.resume(); }
            void on_work_started() const { }
            void on_work_finished() const noexcept { }
        };
        auto make_task = []() -> Task<int> { co_return 42; };
        auto future = run_async(InlineExecutor{}, make_task());
        REQUIRE(future.get() == 42);
    }

    SECTION("destroys the Task when scheduling is rejected")
    {
        struct RejectExecutor
        {
            int& work_count_;

            void on_work_started() const { ++work_count_; }
            void on_work_finished() const noexcept { --work_count_; }
            void post(std::coroutine_handle<>) const
            {
                throw std::runtime_error("rejected");
            }
        };
        auto make_task = [](std::shared_ptr<int> value) -> Task<void> {
            (void)value;
            co_return;
        };
        auto value = std::make_shared<int>(42);
        std::weak_ptr<int> weak_value = value;
        auto task = make_task(value);
        value.reset();
        int work_count = 0;
        REQUIRE_THROWS_AS(run_async(RejectExecutor{work_count}, std::move(task)), std::runtime_error);
        REQUIRE(work_count == 0);
        REQUIRE(weak_value.expired());
    }

    SECTION("keeps a suspended Task alive until it completes")
    {
        std::binary_semaphore suspended{0};
        std::coroutine_handle<> continuation;
        struct Suspend
        {
            std::binary_semaphore& suspended_;
            std::coroutine_handle<>& continuation_;

            bool await_ready() const noexcept { return false; }
            void await_suspend(std::coroutine_handle<> handle) const noexcept
            {
                continuation_ = handle;
                suspended_.release();
            }
            void await_resume() const noexcept { }
        };

        auto make_task = [&]() -> Task<int> {
            co_await Suspend{suspended, continuation};
            co_return 42;
        };
        auto future = run_async(executor, make_task());
        suspended.acquire();
        REQUIRE(future.wait_for(0ms) == std::future_status::timeout);
        continuation.resume();
        REQUIRE(future.get() == 42);
    }

    SECTION("continues after the future is discarded")
    {
        std::binary_semaphore started{0};
        std::binary_semaphore proceed{0};
        std::binary_semaphore completed{0};
        auto make_task = [&]() -> Task<void> {
            started.release();
            proceed.acquire();
            completed.release();
            co_return;
        };
        {
            ThreadPool drop_pool{1};
            {
                auto future = run_async(drop_pool.get_executor(), make_task());
                started.acquire();
            }
            proceed.release();
            REQUIRE(completed.try_acquire_for(2s));
        }
    }
}

TEST_CASE("WorkGuard owns and transfers work references", "[executor]")
{
    struct CountingExecutor
    {
        int& work_count_;

        void post(std::coroutine_handle<>) const { }
        void on_work_started() const { ++work_count_; }
        void on_work_finished() const noexcept { --work_count_; }
    };

    int work_count = 0;
    {
        WorkGuard first{CountingExecutor{work_count}};
        REQUIRE(work_count == 1);
        {
            auto second = first;
            REQUIRE(work_count == 2);
            auto third = std::move(second);
            REQUIRE(work_count == 2);
            second.reset();
            third.reset();
            third.reset();
            REQUIRE(work_count == 1);
            auto empty = third;
            REQUIRE(work_count == 1);
        }
        REQUIRE(work_count == 1);
    }
    REQUIRE(work_count == 0);
}

TEST_CASE("ThreadPool join waits for suspended launched work", "[thread_pool][executor]")
{
    ThreadPool pool{1};
    WorkGuard guard{pool.get_executor()};
    std::counting_semaphore<2> suspended{0};
    std::coroutine_handle<> continuations[2];
    struct Suspend
    {
        std::counting_semaphore<2>& suspended_;
        std::coroutine_handle<>& continuation_;

        bool await_ready() const noexcept { return false; }
        void await_suspend(std::coroutine_handle<> handle) const noexcept
        {
            continuation_ = handle;
            suspended_.release();
        }
        void await_resume() const noexcept { }
    };

    auto task = [&](int index) -> Task<int> {
        co_await Suspend{suspended, continuations[index]};
        co_return 42 + index;
    };
    auto first = run_async(pool.get_executor(), task(0));
    auto second = run_async(pool.get_executor(), task(1));
    suspended.acquire();
    suspended.acquire();
    std::binary_semaphore joining{0};
    auto joined = std::async(std::launch::async, [&] {
        joining.release();
        pool.join();
    });
    joining.acquire();
    const auto waiting = joined.wait_for(50ms);
    continuations[0].resume();
    const auto still_waiting = joined.wait_for(50ms);
    continuations[1].resume();
    const auto waiting_for_guard = joined.wait_for(50ms);
    guard.reset();
    joined.get();

    REQUIRE(waiting == std::future_status::timeout);
    REQUIRE(still_waiting == std::future_status::timeout);
    REQUIRE(waiting_for_guard == std::future_status::timeout);
    REQUIRE(first.get() == 42);
    REQUIRE(second.get() == 43);
    REQUIRE_THROWS_AS(run_async(pool.get_executor(), task(0)), std::runtime_error);
    pool.join();
}

TEST_CASE("ThreadPool join completes after task failure", "[thread_pool][executor]")
{
    ThreadPool pool{1};
    auto task = []() -> Task<void> {
        throw std::runtime_error("task failure");
        co_return;
    };
    auto result = run_async(pool.get_executor(), task());
    pool.join();
    REQUIRE_THROWS_AS(result.get(), std::runtime_error);
}

TEST_CASE("ThreadPool join drains submitted work", "[thread_pool]")
{
    ThreadPool pool{1};
    auto result = pool.submit([] { return 42; });
    pool.join();
    REQUIRE(result.get() == 42);
    REQUIRE_THROWS_AS(pool.submit([] { }), std::runtime_error);
}