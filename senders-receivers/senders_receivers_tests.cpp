#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <exec/single_thread_context.hpp>
#include <exec/static_thread_pool.hpp>
#include <iostream>
#include <list>
#include <map>
#include <numeric>
#include <set>
#include <stdexec/execution.hpp>
#include <string>
#include <syncstream>
#include <vector>

inline auto sync_cout = []() {
    return std::osyncstream(std::cout);
};

namespace ex = stdexec; // std::execution
using namespace exec;   // exec - beyond C++26
using namespace std::literals;

TEST_CASE("Senders/Receivers")
{
    SECTION("basics")
    {
        static_thread_pool thread_pool{8};

        ex::scheduler auto thd_pool = thread_pool.get_scheduler();

        ex::sender auto start = ex::schedule(thd_pool);

        ex::sender auto hi = ex::then(start, []() {
            std::cout << "Hello, World! Have an int." << std::endl;
            return 13;
        });

        ex::sender auto add_42 = ex::then(hi, [](int arg) {
            std::cout << "Adding 42 to " << arg << std::endl;
            return arg + 42;
        });

        std::cout << "-------\n";

        auto [result] = ex::sync_wait(add_42).value();

        CHECK(result == 55);
    }

    SECTION("pipes")
    {
        static_thread_pool thread_pool{8};

        ex::scheduler auto thd_pool = thread_pool.get_scheduler();

        ex::sender auto pipeline = ex::schedule(thd_pool)
            | ex::then([]() {
                  std::cout << "Hello, World! Have an int." << std::endl;
                  return 13;
              })
            | ex::then([](int arg) {
                  std::cout << "Adding 42 to " << arg << std::endl;
                  return arg + 42;
              });

        std::cout << "------- with pipes\n";

        auto [result] = ex::sync_wait(pipeline).value();

        CHECK(result == 55);
    }
}

TEST_CASE("Execution contexts")
{
    exec::single_thread_context thread_context_1;
    exec::single_thread_context thread_context_2;

    ex::scheduler auto scheduler_1 = thread_context_1.get_scheduler();
    ex::scheduler auto scheduler_2 = thread_context_2.get_scheduler();

    auto step_1 = [](int i) {
        std::cout << "Work#1 on thread " << std::this_thread::get_id() << std::endl;
        return i * 2;
    };

    auto step_2 = [](int i) {
        std::cout << "Work#2 on thread " << std::this_thread::get_id() << std::endl;
        return i + 1;
    };

    ex::sender auto work = ex::starts_on(scheduler_1, ex::just(42))
        | ex::then(step_1)
        | ex::continues_on(scheduler_2)
        | ex::then(step_2);

    auto [result] = ex::sync_wait(std::move(work)).value();
}

TEST_CASE("When all")
{
    using namespace stdexec;

    static_thread_pool thread_pool{3};

    auto scheduler = thread_pool.get_scheduler();

    auto func = [](int i) -> int {
        sync_cout() << "Work#" << i << " on thread " << std::this_thread::get_id() << "\n";
        return i * i;
    };

    auto work = ex::when_all(
        ex::starts_on(scheduler, just(1) | then(func)),
        ex::starts_on(scheduler, just(2) | then(func)),
        ex::starts_on(scheduler, just(3) | then(func)));

    auto [i, j, k] = sync_wait(std::move(work)).value();

    std::cout << "Results: " << i << ", " << j << ", " << k << std::endl;
}

TEST_CASE("bulk", "[stdexec]")
{
    using namespace stdexec;
    using namespace exec;

    static_thread_pool thread_pool{8};

    std::vector<int> data_1 = {1, 2, 3, 4, 5};
    std::vector<int> data_2 = {10, 20, 30, 40, 50};
    std::vector<int> results(data_1.size());

    scheduler auto sch = thread_pool.get_scheduler();

    sender auto work = schedule(sch)
        | bulk(data_1.size(), [&](size_t i) {
              std::osyncstream(std::cout) << std::format("Processing element #{} on thread {}\n", i, std::this_thread::get_id());
              results[i] = data_1[i] + data_2[i];
          });

    sync_wait(std::move(work));

    REQUIRE(results == std::vector({11, 22, 33, 44, 55}));
}

TEST_CASE("let_value")
{
    auto sndr = 
        ex::just(std::string("hello"))
        | ex::let_value([](std::string s) {
            return ex::just(s + " world");
        })
        | ex::then([](std::string r) {
            return r.size();
        });

    auto [result] = ex::sync_wait(std::move(sndr)).value();
}

ex::sender auto simple_sender(ex::scheduler auto scheduler_1, ex::scheduler auto scheduler_2)
{
    auto step_1 = [](int i) {
        std::cout << "Work#1 on thread " << std::this_thread::get_id() << std::endl;
        return i * 2;
    };

    auto step_2 = [](int i) {
        std::cout << "Work#2 on thread " << std::this_thread::get_id() << std::endl;
        return i + 1;
    };

    ex::sender auto work = ex::starts_on(scheduler_1, ex::just(42))
        | ex::then(step_1)
        | ex::continues_on(scheduler_2)
        | ex::then(step_2);

    return work;
}


ex::task<int> example_task(ex::scheduler auto scheduler_1, ex::scheduler auto scheduler_2)
{
    auto result = co_await simple_sender(scheduler_1, scheduler_2);

    co_return result * 2;
}

TEST_CASE("coroutines", "[stdexec]")
{
    static_thread_pool thread_pool{2};
    auto scheduler_1 = thread_pool.get_scheduler();
    auto scheduler_2 = thread_pool.get_scheduler();

    ex::sender auto sndr = example_task(scheduler_1, scheduler_2) | ex::then([](int result) {
        std::cout << "Coroutine result: " << result << std::endl;
        return result;
    });

    std::cout << "Starting sender & coroutine..." << std::endl;
    
    auto [result_value] = ex::sync_wait(std::move(sndr)).value();
}