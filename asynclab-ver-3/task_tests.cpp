#include "concepts.hpp"
#include "sync_wait.hpp"
#include "task.hpp"
#include "thread_pool.hpp"

#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <type_traits>

using namespace AsyncLab;
using namespace std::literals;

TEST_CASE("Task")
{
    ThreadPool pool{2};

    SECTION("returns value by co_return")
    {
        auto task = []() -> Task<int> {
            co_return 42;
        }();

        int result = AsyncLab::run_async(pool.get_executor(), std::move(task)).get();
        REQUIRE(result == 42);
    }

    SECTION("can be co_awaited")
    {
        auto task_1 = []() -> Task<int> {
            co_return 42;
        };

        auto task_2 = [task_1](int n) -> Task<std::string> {
            int value = co_await task_1();
            co_return std::to_string(n * value);
        };

        std::string result = run_async(pool.get_executor(), task_2(2)).get();

        REQUIRE(result == "84"s);
    }
}

TEST_CASE("Task supports move-constructible non-assignable results", "[task]")
{
    struct Result
    {
        std::unique_ptr<int> value;
        const int tag;
    };
    static_assert(std::is_move_constructible_v<Result>);
    static_assert(!std::is_move_assignable_v<Result>);

    auto make_task = []() -> Task<Result> {
        co_return Result{std::make_unique<int>(42), 7};
    };
    ThreadPool pool{1};

    SECTION("run_async returns the result")
    {
        auto result = run_async(pool.get_executor(), make_task()).get();
        REQUIRE(*result.value == 42);
        REQUIRE(result.tag == 7);
    }

    SECTION("a nested task awaits the result")
    {
        auto outer = [&make_task]() -> Task<int> {
            auto result = co_await make_task();
            co_return *result.value + result.tag;
        };
        REQUIRE(run_async(pool.get_executor(), outer()).get() == 49);
    }
}

TEST_CASE("sync_wait")
{
    SECTION("propagates exceptions from Task")
    {
        auto task = []() -> AsyncLab::Task<int> {
            throw std::runtime_error("Test exception");
            co_return 0; // Unreachable, but required for return type
        }();

        REQUIRE_THROWS_AS(AsyncLab::sync_wait(std::move(task)), std::runtime_error);
    }

    SECTION("propagates exception from nested Tasks")
    {
        auto task_1 = [](int id) -> Task<int> {
            throw std::runtime_error("Test exception: id="s + std::to_string(id));
            co_return 42;
        };

        auto make_task_2 = [=]() -> Task<std::string> {
            int value = co_await task_1(13);

            co_return "test";
        };
        auto task_2 = make_task_2();

        REQUIRE_THROWS_AS(sync_wait(std::move(task_2)), std::runtime_error);
    }

    SECTION("Task<void>")
    {
        int value{};

        auto task = [](int& value) -> Task<void> {
            value = 42;
            co_return;
        };

        REQUIRE(value == 0);

        sync_wait(task(value));

        REQUIRE(value == 42);
    }
}