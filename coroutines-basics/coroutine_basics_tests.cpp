#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <coroutine>
#include <iostream>
#include <list>
#include <map>
#include <numeric>
#include <set>
#include <string>
#include <vector>

class TaskResumer
{
    struct promise_type;

    std::coroutine_handle<promise_type> handle_; // pointer to coroutine frame with promise object

public:
    struct promise_type
    {
        TaskResumer get_return_object()
        {
            return TaskResumer(std::coroutine_handle<promise_type>::from_promise(*this));
        }

        std::suspend_always initial_suspend() { return {}; }

        std::suspend_always final_suspend() noexcept { return {}; }

        void unhandled_exception()
        {
            std::terminate();
        }

        void return_void() { }
    };

    TaskResumer(std::coroutine_handle<promise_type> h)
        : handle_{h}
    { }

    TaskResumer(const TaskResumer&) = delete;
    TaskResumer& operator=(const TaskResumer&) = delete;

    ~TaskResumer()
    {
        if (handle_)
            handle_.destroy(); // deallocation of coroutine frame
    }

    bool resume()
    {
        if (!handle_ || handle_.done())
            return false;

        handle_.resume(); // resuming suspended coroutine
        return true;
    }
};

TaskResumer simple_coroutine(std::string name)
{
    std::cout << "Coroutine " << name << " started...\n";

    co_await std::suspend_always{};

    std::cout << "Coroutine " << name << "resumed\n";

    co_await std::suspend_always{};

    std::cout << "Coroutine " << name << "resumed\n";

    std::cout << "Coroutine finshed\n";

    co_return;
}

TEST_CASE("simple coroutine")
{
    TaskResumer tsk = simple_coroutine("Coro#1");  // frame coroutine is allocated with promise (promise -> coroutine_handle -> TaskResumer)

    std::cout << "Coroutine Coro#1 created\n";

    do
    {
        std::cout << "Main thread resuming corotine\n";
    } while (tsk.resume());

    std::cout << "Coro#1 has been completed...\n";
}
