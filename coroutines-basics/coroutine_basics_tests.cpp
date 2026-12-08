#include "thread_pool.hpp"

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
} // namespace Details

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

        if constexpr (!std::is_same_v<T, void>)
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

struct ValueAwaiter
{
    int value;

    bool await_ready()
    {
        return true;
    }

    void await_suspend(std::coroutine_handle<> awaiting_coroutine)
    { }

    std::string await_resume()
    {
        return std::to_string(value);
    }
};

TaskResumer<int> value_coroutine(std::string name)
{
    std::cout << "Coroutine " << name << " started...\n";

    std::string value = co_await ValueAwaiter{42};

    std::cout << "Coroutine " << name << "resumed\n";

    co_await std::suspend_always{};

    std::cout << "Coroutine " << name << "resumed\n";

    // throw std::runtime_error("Error#13");

    std::cout << "Coroutine finshed\n";

    co_return value.size();
}

TEST_CASE("simple coroutine")
{
    TaskResumer tsk = simple_coroutine("Coro#1"); // frame coroutine is allocated with promise (promise -> coroutine_handle -> TaskResumer)

    std::cout << "Coroutine Coro#1 created\n";

    do
    {
        std::cout << "Main thread resuming corotine\n";
    } while (tsk.resume());

    std::cout << "Coro#1 has been completed...\n";
}

TEST_CASE("value coroutine")
{
    TaskResumer<int> tsk = value_coroutine("Coro#1"); // frame coroutine is allocated with promise (promise -> coroutine_handle -> TaskResumer)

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
    catch (const std::runtime_error& e)
    {
        std::cout << "Exception: " << e.what() << "\n";
    }
}

/////////////////////////////////////////////////////////////////////////////////////////////

class FireAndForget
{
public:
    struct promise_type
    {
        FireAndForget get_return_object() { return {}; }
        std::suspend_never initial_suspend() { return {}; }
        std::suspend_never final_suspend() noexcept { return {}; }
        void return_void() { }
        void unhandled_exception() { std::terminate(); }
    };
};

auto on_new_thread()
{
    struct Awaiter
    {
        bool await_ready() { return false; }

        void await_suspend(std::coroutine_handle<> awaiting_coroutine)
        {
            std::jthread([awaiting_coroutine]() mutable {
                awaiting_coroutine.resume();
            }).detach();
        }

        std::thread::id await_resume() { return std::this_thread::get_id(); }
    };

    return Awaiter{};
}

auto on_thread_pool(AsyncLab::ThreadPool& pool)
{
    struct Awaiter
    {
        AsyncLab::ThreadPool& pool_;

        Awaiter(AsyncLab::ThreadPool& pool)
            : pool_(pool)
        { }

        bool await_ready() { return false; }

        void await_suspend(std::coroutine_handle<> awaiting_coroutine)
        {
            pool_.submit([awaiting_coroutine]() mutable {
                awaiting_coroutine.resume();
            });
        }

        std::thread::id await_resume() { return std::this_thread::get_id(); }
    };

    return Awaiter{pool};
}

FireAndForget context_change_demo(AsyncLab::ThreadPool& pool)
{
    std::cout << "Coro started on thread#" << std::this_thread::get_id() << "\n";

    std::thread::id current_thread_id = co_await on_new_thread();

    std::cout << "Coro running on thread#" << current_thread_id << "\n";

    current_thread_id = co_await on_thread_pool(pool);

    std::string text = "Maybe dangling....................";

    current_thread_id = co_await on_thread_pool(pool);

    std::cout << "Running on thread#" << current_thread_id << "\n";
    std::this_thread::sleep_for(std::chrono::seconds(1));
    std::cout << text << "\n";
    std::cout << "Finished on thread#" << current_thread_id << std::endl;

    // pool.submit([current_thread_id, &text]() {
    //     std::cout << "Running on thread#" << current_thread_id << "\n";
    //     std::this_thread::sleep_for(std::chrono::seconds(1));
    //     std::cout << text << "\n";
    //     std::cout << "Finished on thread#" << current_thread_id << std::endl;
    // });

    co_return;
}

TEST_CASE("Context change with co_await")
{
    using namespace std::chrono_literals;

    AsyncLab::ThreadPool pool;

    context_change_demo(pool);

    std::this_thread::sleep_for(3s); // give some time for the coroutine to run on different threads
}

///////////////////////////////////////////////////////////////////////////

class Timer
{
public:
    struct Awaiter
    {
        Timer& timer_;
        std::coroutine_handle<> awaiting_coroutine_{};
        Awaiter* next_ = nullptr;

        bool await_ready() { return false; }

        void await_suspend(std::coroutine_handle<> awaiting_coroutine)
        {
            awaiting_coroutine_ = awaiting_coroutine;
            next_ = std::exchange(timer_.head_, this);
        }

        void await_resume() { }
    };

    auto operator co_await()
    {
        return Awaiter{*this};
    }

    void tick()
    {
        auto current = std::exchange(head_, nullptr);

        while(current)
        {
            auto next = current->next_;
            current->awaiting_coroutine_.resume();
            current = next;
        }
    }
    Awaiter* head_ = nullptr;
};

struct Sprite
{
    std::string name;
    int x;
    int y;
};

FireAndForget sprite_patrol(Timer& timer, Sprite& s, int x_delta = 1, int y_delta = 1)
{
    for(int i = 0; i < 10; ++i)
    {
        co_await timer;
        
        std::cout << s.name << " at (" << s.x << ", " << s.y << ")\n";
        s.x += x_delta;
        s.y += y_delta;
    }
}

TEST_CASE("Sprite patrol")
{
    Timer timer;
    
    Sprite s1{"Sprite1", 0, 0};
    Sprite s2{"Sprite2", 0, 0};
    Sprite s3{"Sprite3", 0, 0};
    Sprite s4{"Sprite4", 0, 0};

    sprite_patrol(timer, s1);
    sprite_patrol(timer, s2, 2, 2);
    sprite_patrol(timer, s3, -1, 1);
    sprite_patrol(timer, s4, 1, -1);

    for(int i = 0; i < 10; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        std::cout << "Tick from main thread\n";
        timer.tick();
    }
}

