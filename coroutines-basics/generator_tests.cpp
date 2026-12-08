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

template <typename T>
class Generator
{
public:
    struct promise_type
    {
        T value_;
        std::exception_ptr eptr_;

        Generator get_return_object()
        {
            return Generator{std::coroutine_handle<promise_type>::from_promise(*this)};
        }

        std::suspend_always initial_suspend() { return { }; }

        std::suspend_always final_suspend() noexcept { return { }; }

        void unhandled_exception() 
        {
            eptr_ = std::current_exception();
        }
        
        std::suspend_always yield_value(T value)
        {
            value_ = std::move(value);
        }

        void return_void()
        {}
    };

    Generator(std::coroutine_handle<promise_type> handle) : handle_{handle}
    {}

    ~Generator()
    {
        if (handle_)
            handle_.destroy();
    }

private:
    std::coroutine_handle<promise_type> handle_;
};

Generator<int> sequence(int start, int end, int step = 1)
{
    for(int i = start; i <= end; i += step)
    {
        co_yield i;
    }

    co_return;
}

TEST_CASE("Generator basics")
{
    Generator<int> gen = sequence(1, 10, 1);

    for(int n : gen)
    {
        std::cout << n << " ";
    }
    std::cout << "\n";
}