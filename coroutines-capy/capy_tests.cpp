#include <algorithm>
#include <boost/capy.hpp>
#include <catch2/catch_test_macros.hpp>
#include <expected>
#include <iostream>
#include <list>
#include <map>
#include <numeric>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace capy = boost::capy;
using namespace std::literals;

capy::task<int> simple_task(int arg)
{
    if (arg == 13)
        throw std::invalid_argument("Error#13");

    co_return 42;
}

TEST_CASE("Simple task")
{
    capy::thread_pool thd_pool(6);
    capy::Executor auto ex = thd_pool.get_executor();

    auto on_complete = [](int value) {
        std::cout << "Result: " << value << "\n";
    };

    auto on_error = [](std::exception_ptr eptr) {
        try
        {
            if (eptr)
                std::rethrow_exception(eptr);
        }
        catch (const std::invalid_argument& e)
        {
            std::cout << e.what() << "\n";
        }
    };

    capy::run_async(ex, on_complete, on_error)(simple_task(42));
    capy::run_async(ex, on_complete, on_error)(simple_task(13));
    thd_pool.join();
}

capy::task<std::string> nested_task(int arg)
{
    int value = co_await simple_task(arg);

    co_return std::string("Value: ") + std::to_string(value);
}

TEST_CASE("Nested task")
{
    capy::thread_pool thd_pool(6);
    capy::Executor auto ex = thd_pool.get_executor();

    auto on_complete = [](const std::string& value) {
        std::cout << value << "\n";
    };

    auto on_error = [](std::exception_ptr eptr) {
        try
        {
            if (eptr)
                std::rethrow_exception(eptr);
        }
        catch (const std::invalid_argument& e)
        {
            std::cout << e.what() << "\n";
        }
    };

    capy::task<std::string> tsk = nested_task(42); // lazy coroutine

    capy::run_async(ex, on_complete, on_error)(std::move(tsk));
    capy::run_async(ex, on_complete, on_error)(nested_task(13));
    thd_pool.join();
}

capy::task<std::expected<int, std::error_code>> long_running_work(int n)
{
    std::stop_token stop_token = co_await capy::this_coro::stop_token;

    std::cout << "Work started in thread#" << std::this_thread::get_id() << "\n";

    for (int i = 0; i < n; ++i)
    {
        if (i % 100 == 0 && stop_token.stop_requested())
        {
            std::cout << "Stop requested. Thread#" << std::this_thread::get_id() << " cancelled\n";
            co_return std::unexpected(std::make_error_code(std::errc::operation_canceled));
        }

        std::this_thread::sleep_for(10ms);
    }

    co_return n* n;
}

TEST_CASE("Cancel task")
{
    capy::thread_pool thd_pool(6);
    capy::Executor auto ex = thd_pool.get_executor();

    auto on_complete = [](std::expected<int, std::error_code> result) {
        if (result)
            std::cout << "Result: " << *result << "\n";
        else
            std::cout << "Task was cancelled with error: " << result.error().message() << "\n";
    };

    std::stop_source stop_source;

    capy::run_async(ex, stop_source.get_token(), on_complete)(long_running_work(1000));
    capy::run_async(ex, stop_source.get_token(), on_complete)(long_running_work(1000));

    std::jthread([&stop_source] {
        std::this_thread::sleep_for(1s);
        stop_source.request_stop();
    }).detach();

    thd_pool.join();
}