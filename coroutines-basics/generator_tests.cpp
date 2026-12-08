#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <coroutine>
#include <iostream>
#include <list>
#include <map>
#include <numeric>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <generator>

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

        std::suspend_always initial_suspend()
        {
            return {};
        }

        std::suspend_always final_suspend() noexcept
        {
            return {};
        }

        void unhandled_exception()
        {
            eptr_ = std::current_exception();
        }

        std::suspend_always yield_value(T value)
        {
            value_ = std::move(value);

            return {};
        }

        void return_void()
        { }

        void rethrow_if_failed() const
        {
            if (eptr_)
                std::rethrow_exception(eptr_);
        }
    };

    Generator(std::coroutine_handle<promise_type> handle)
        : handle_{handle}
    { }

    ~Generator()
    {
        if (handle_)
            handle_.destroy();
    }

    struct Iterator
    {
        using reference = T&;
        using value_type = T;

        std::coroutine_handle<promise_type> handle_;

        Iterator()
            : handle_{nullptr}
        { }

        explicit Iterator(std::coroutine_handle<promise_type> handle)
            : handle_{handle}
        { }

        reference operator*() const
        {
            return handle_.promise().value_;
        }

        Iterator& operator++() // ++it
        {
            handle_.resume();

            if (handle_.done())
            {
                handle_.promise().rethrow_if_failed();

                handle_ = nullptr;
            }

            return *this;
        }

        Iterator operator++(int) = delete;

        bool operator==(const Iterator& other) const
        {
            return handle_ == other.handle_;
        }

        
    };

    Iterator begin()
    {
        handle_.resume();

        if (handle_.done())
        {
            handle_.promise().rethrow_if_failed();

            handle_ = nullptr;
        }

        return Iterator{handle_};
    }

    Iterator end()
    {
        return Iterator{};
    }

private:
    std::coroutine_handle<promise_type> handle_;
};

int long_op(int i)
{
    using namespace std::literals;
    std::this_thread::sleep_for(1s);
    return i;
}

std::generator<int> sequence(int start, int end, int step = 1)
{
    std::cout << "Starting sequence...\n";

    for (int i = start; i <= end; i += step)
    {
        co_yield long_op(i);
    }

    co_return;
}

TEST_CASE("Generator basics")
{
    {
        std::generator<int> gen = sequence(1, 10, 1);

        for (auto it = gen.begin(); it != gen.end(); ++it)
        {
            std::cout << *it << " ";
        }
        std::cout << "\n";
    }
}

TEST_CASE("zip")
{
    std::vector<std::string> words = {"one", "two", "three"};
    std::vector numbers = {1, 2, 3};

    for (auto [v1, v2] : zip(words, numbers))
    {
        std::cout << "v1: " << v1 << " v2: " << v2 << "\n";
    }
}