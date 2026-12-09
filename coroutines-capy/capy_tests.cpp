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
#include <syncstream>
#include <thread>
#include <vector>
#include <boost/capy/io/any_stream.hpp>
#include <boost/capy/test/stream.hpp>

namespace capy = boost::capy;
using namespace std::literals;

inline std::osyncstream synced_cout()
{
    return std::osyncstream(std::cout);
}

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

capy::task<capy::results<int>> calculate_1()
{
    co_return capy::results{std::error_code{}, 1};
}

capy::task<capy::results<int>> calculate_2()
{
    std::error_code ec;
    int result = 0;
    try
    {
        result = co_await simple_task(3);
    }
    catch (const std::invalid_argument& e)
    {
        ec = make_error_code(std::errc::invalid_argument);
    }

    co_return capy::results{ec, result};
}

capy::task<int> do_calculations()
{
    auto [ec, r1, r2] = co_await capy::when_all(calculate_1(), calculate_2());

    if (ec)
        throw std::system_error(ec);

    co_return r1 + r2;
}

TEST_CASE("when_all")
{
    capy::thread_pool thd_pool(6);
    capy::Executor auto ex = thd_pool.get_executor();

    auto on_complete = [](int value) {
        std::cout << "Value: " << value << "\n";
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

    capy::run_async(ex, on_complete, on_error)(do_calculations());

    thd_pool.join();
}

capy::task<capy::results<int>> find_next_prime(int id, int start)
{
    synced_cout() << "Task " << id << " started searching for prime from " << start
                  << " on thread#" << std::this_thread::get_id() << "\n";

    std::stop_token stoken = co_await capy::this_coro::stop_token; // get the stop token from environment

    int candidate = start;
    while (true)
    {
        if (stoken.stop_requested())
        {
            synced_cout() << "Task " << id << " was requested to stop\n";
            co_return capy::results<int>{std::make_error_code(std::errc::operation_canceled), 0};
        }

        bool is_prime = true;
        for (int i = 2; i * i <= candidate; ++i)
        {
            if (candidate % i == 0)
            {
                is_prime = false;
                break;
            }
        }

        if (is_prime)
        {
            synced_cout() << "Task " << id << " found prime: " << candidate << "\n";
            co_return capy::results<int>{std::error_code{}, candidate};
        }

        ++candidate;
    }
}

template <typename... Ts>
struct overload : Ts...
{
    using Ts::operator()...;
};

struct A
{
	void operator()(int) { foo(); }
    void foo() { }
};

struct B
{
	void operator()(double) { bar(); }
    void bar() { }
};

template <typename... Ts>
struct match
{
    std::variant<Ts...>& v;

    explicit match(std::variant<Ts...>& var)
        : v(var)
    { }

    template <typename... Us>
    auto with(Us&&... us)
    {
        return std::visit(overload{std::forward<Us>(us)...}, v);
    }
};

struct Printer
{
    void operator()(int value) const { std::cout << "int: " << value << "\n"; }
    void operator()(const std::string& value) const { std::cout << "string: " << value << "\n"; }
    void operator()(double value) const { std::cout << "double: " << value << "\n"; }
};

TEST_CASE("overload + variant")
{
    std::variant<int, std::string, double> var = 42;
    var = "Hello"s;
    var = 3.14;

    if (std::holds_alternative<int>(var))
        std::cout << "int: " << std::get<int>(var) << "\n";
    else if (std::holds_alternative<std::string>(var))
        std::cout << "string: " << std::get<std::string>(var) << "\n";
    // else if (std::holds_alternative<double>(var))
    // 	std::cout << "double: " << std::get<double>(var) << "\n";

    std::visit(Printer{}, var);

    auto printer = overload{
        [](int value) { std::cout << "int: " << value << "\n"; },
        [](const std::string& value) { std::cout << "string: " << value << "\n"; },
        [](double value) { std::cout << "double: " << value << "\n"; }
	};

    std::visit(printer, var);
}

capy::task<int> find_prime()
{
	auto results = co_await capy::when_any(find_next_prime(1, 100'000), find_next_prime(2, 200'000), find_next_prime(3, 300'000));

	synced_cout() << "Task#" << results.index() << " is a winner!\n";

	int prime{};

	match(results).with(
		[](std::error_code ec) {
			std::cout << "Completed with error: " << ec.message() << "\n";
            throw std::system_error(ec);
		},
		[&](int value) {
			std::cout << "Found prime: " << value << "\n";
			prime = value;
		}
	);
	
	co_return prime;
}

TEST_CASE("when_any")
{
    capy::thread_pool thd_pool(6);
    capy::Executor auto ex = thd_pool.get_executor();

    auto on_complete = [](int result) {
        std::cout << "Value: " << result << "\n";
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

    capy::run_async(ex, on_complete, on_error)(find_prime());

    thd_pool.join();
}

capy::task<> echo_session(capy::any_stream& stream)
{
    char buffer[1024];

    for (;;)
    {
        // ec: std::error_code, n: std::size_t
        auto [ec, n] = co_await stream.read_some(capy::make_buffer(buffer));

        // wec: std::error_code, wn: std::size_t
        auto [wec, wn] = co_await capy::write(stream, capy::const_buffer(buffer, n));

        if (ec)
            co_return;

        if (wec)
            co_return;
    }
}

TEST_CASE("capy - echo session")
{
    auto [a, b] = capy::test::make_stream_pair();
    b.provide("Hello, ");
    b.provide("World!\n");
    b.close();

    // Using pointer construction (&a) for reference semantics - the
    // wrapper does not take ownership, so a must outlive stream.
    capy::any_stream stream{&a}; // any_stream
    capy::test::run_blocking()(echo_session(stream));

    std::cout << "Echo output: " << b.data() << "\n";
}