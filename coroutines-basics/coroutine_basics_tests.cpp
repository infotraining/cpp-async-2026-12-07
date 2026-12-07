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

namespace Details
{
	template <typename T>
	struct PromiseBase
	{
		std::optional<T> result_;

		void return_value(T value)
		{
			result_ = std::move(value);
		}

		T&& result() noexcept
		{
			return std::move(result_.value());
		}
	};

	template <>
	struct PromiseBase<void>
	{
		void return_void() { }
	};
}

template <typename T = void>
class TaskResumer
{
public:
    struct promise_type : Details::PromiseBase<T>
    {
		std::exception_ptr eptr_;

        TaskResumer<T> get_return_object()
        {
            return TaskResumer(std::coroutine_handle<promise_type>::from_promise(*this));
        }

        std::suspend_always initial_suspend() { return {}; }

        std::suspend_always final_suspend() noexcept { return {}; }

        void unhandled_exception()
        {
			eptr_ = std::current_exception();
        }
    };

    explicit TaskResumer(std::coroutine_handle<promise_type> h)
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

	T result()
	{
		auto& promise = handle_.promise();

		if (promise.eptr_)
		{
			std::rethrow_exception(promise.eptr_);
		}

		if constexpr(!std::is_same_v<T, void>)
			return promise.result();
		else
			return;
	}
private:
	std::coroutine_handle<promise_type> handle_; // pointer to coroutine frame with promise object
};

TaskResumer<void> simple_coroutine(std::string name)
{
    std::cout << "Coroutine " << name << " started...\n";

    co_await std::suspend_always{};

    std::cout << "Coroutine " << name << "resumed\n";

    co_await std::suspend_always{};

    std::cout << "Coroutine " << name << "resumed\n";

    std::cout << "Coroutine finshed\n";

    co_return;
}

TaskResumer<int> value_coroutine(std::string name)
{
	std::cout << "Coroutine " << name << " started...\n";

    co_await std::suspend_always{};

    std::cout << "Coroutine " << name << "resumed\n";

    co_await std::suspend_always{};

    std::cout << "Coroutine " << name << "resumed\n";

	throw std::runtime_error("Error#13");

    std::cout << "Coroutine finshed\n";

    co_return 42;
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

TEST_CASE("value coroutine")
{
    TaskResumer<int> tsk = value_coroutine("Coro#1");  // frame coroutine is allocated with promise (promise -> coroutine_handle -> TaskResumer)

    std::cout << "Coroutine Coro#1 created\n";

    do
    {
        std::cout << "Main thread resuming corotine\n";
    } while (tsk.resume());

    std::cout << "Coro#1 has been completed...\n";

	try
	{
		int result = tsk.result();
		std::cout << "Result: " << result << "\n";
	}
	catch(const std::runtime_error& e)
	{
		std::cout << "Exception: " << e.what() << "\n";
	}
}