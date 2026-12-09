#include "async_file.hpp"
#include "task.hpp"

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <future>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <uv.h>
#include <vector>

using namespace AsyncLab;

namespace
{
    struct TemporaryFile
    {
        std::string path;

        TemporaryFile(const std::string_view content = "0123456789\n")
        {
            const auto directory = std::filesystem::temp_directory_path().u8string();
            const std::string pattern = std::string(directory.begin(), directory.end()) + "/asynclab-XXXXXX";
            uv_fs_t request{};
            const int file = uv_fs_mkstemp(nullptr, &request, pattern.c_str(), nullptr);
            if (file < 0)
            {
                uv_fs_req_cleanup(&request);
                throw std::runtime_error(uv_strerror(file));
            }
            path = request.path;
            uv_fs_req_cleanup(&request);
            const int result = uv_fs_close(nullptr, &request, file, nullptr);
            uv_fs_req_cleanup(&request);
            if (result < 0)
                throw std::runtime_error(uv_strerror(result));

            std::ofstream output(std::filesystem::u8path(path), std::ios::binary);
            output << content;
            output.close();
            if (!output)
            {
                std::filesystem::remove(std::filesystem::u8path(path));
                throw std::runtime_error("Failed to write temporary file");
            }
        }

        ~TemporaryFile()
        {
            std::filesystem::remove(std::filesystem::u8path(path));
        }
    };
} // namespace

TEST_CASE("Asynchronous file open and reads", "[io_context][file]")
{
    TemporaryFile input;
    IoContext io_context;
    const auto loop_thread = std::this_thread::get_id();
    std::thread::id open_thread;
    std::thread::id read_thread;
    std::array<char, 4> first{};
    std::array<char, 4> second{};
    std::array<char, 4> last{};
    std::size_t first_size = 0;
    std::size_t second_size = 0;
    std::size_t last_size = 0;
    std::size_t eof_size = 1;
    std::size_t empty_size = 1;
    std::array<std::error_code, 5> errors{};

    auto task = [&]() -> Task<void> {
        auto file = co_await async_open_file(io_context, input.path);
        open_thread = std::this_thread::get_id();
        std::tie(errors[0], first_size) = co_await async_read(file, first);
        read_thread = std::this_thread::get_id();
        std::tie(errors[1], second_size) = co_await async_read(file, second);
        std::tie(errors[2], last_size) = co_await async_read(file, last, 8);
        std::tie(errors[3], eof_size) = co_await async_read(file, last, 11);
        std::tie(errors[4], empty_size) = co_await async_read(file, std::span<char>{});
        file.close();
    };

    auto result = run_async(io_context.get_executor(), task());
    io_context.run();
    result.get();

    REQUIRE(open_thread == loop_thread);
    REQUIRE(read_thread == loop_thread);
    REQUIRE(first_size == 4);
    REQUIRE(second_size == 4);
    REQUIRE(last_size == 3);
    REQUIRE(eof_size == 0);
    REQUIRE(empty_size == 0);
    REQUIRE_FALSE(errors[0]);
    REQUIRE_FALSE(errors[1]);
    REQUIRE_FALSE(errors[2]);
    REQUIRE(errors[3] == make_uv_error_code(UV_EOF));
    REQUIRE_FALSE(errors[4]);
    REQUIRE(std::string(first.data(), first_size) == "0123");
    REQUIRE(std::string(second.data(), second_size) == "4567");
    REQUIRE(std::string(last.data(), last_size) == "89\n");
}

TEST_CASE("Asynchronous file failures propagate to the task", "[io_context][file]")
{
    TemporaryFile input;
    IoContext io_context;

    SECTION("opening a nonexistent file")
    {
        auto task = [&]() -> Task<void> {
            auto file = co_await async_open_file(io_context, input.path + "/missing");
        };
        auto result = run_async(io_context.get_executor(), task());
        io_context.run();
        REQUIRE_THROWS_AS(result.get(), std::runtime_error);
    }

    SECTION("reading a closed file reports an error code")
    {
        auto task = [&]() -> Task<std::pair<std::error_code, std::size_t>> {
            auto file = co_await async_open_file(io_context, input.path);
            file.close();
            std::array<char, 1> buffer{};
            co_return co_await async_read(file, buffer);
        };
        auto result = run_async(io_context.get_executor(), task());
        io_context.run();
        const auto [ec, count] = result.get();
        REQUIRE(ec == make_uv_error_code(UV_EBADF));
        REQUIRE(ec.message() == uv_strerror(UV_EBADF));
        REQUIRE(count == 0);
    }

    SECTION("reading with an invalid offset reports an error code")
    {
        auto task = [&]() -> Task<std::pair<std::error_code, std::size_t>> {
            auto file = co_await async_open_file(io_context, input.path);
            std::array<char, 1> buffer{};
            co_return co_await async_read(file, buffer, -2);
        };
        auto result = run_async(io_context.get_executor(), task());
        io_context.run();
        const auto [ec, count] = result.get();
        REQUIRE(ec == make_uv_error_code(UV_EINVAL));
        REQUIRE(count == 0);
    }

#if defined(_WIN32) || defined(__linux__)
    SECTION("libuv read failure reports an error code")
    {
        const auto directory = std::filesystem::temp_directory_path().u8string();
        const std::string path(directory.begin(), directory.end());
        auto task = [&]() -> Task<std::pair<std::error_code, std::size_t>> {
            auto file = co_await async_open_file(io_context, path);
            std::array<char, 1> buffer{};
            co_return co_await async_read(file, buffer);
        };
        auto result = run_async(io_context.get_executor(), task());
        io_context.run();
        const auto [ec, count] = result.get();
        REQUIRE(ec);
        REQUIRE(ec.category() == uv_error_category());
        REQUIRE(ec != make_uv_error_code(UV_EOF));
        REQUIRE(count == 0);
    }
#endif

    SECTION("opening a path containing a null character")
    {
        auto task = [&]() -> Task<void> {
            auto file = co_await async_open_file(io_context, std::string{"a\0b", 3});
        };
        auto result = run_async(io_context.get_executor(), task());
        io_context.run();
        REQUIRE_THROWS_AS(result.get(), std::invalid_argument);
    }
}

TEST_CASE("Asynchronous file ownership can be transferred", "[io_context][file]")
{
    TemporaryFile input;
    IoContext io_context;
    auto open = [&]() -> Task<AsyncFile> {
        co_return co_await async_open_file(io_context, input.path);
    };
    auto opened = run_async(io_context.get_executor(), open());
    io_context.run();
    auto original = opened.get();
    auto file = std::move(original);

    auto read = [&]() -> Task<std::string> {
        std::array<char, 4> buffer{};
        const auto [ec, count] = co_await async_read(file, buffer);
        if (ec)
            throw std::system_error(ec);
        co_return std::string(buffer.data(), count);
    };
    auto result = run_async(io_context.get_executor(), read());
    io_context.run();
    REQUIRE(result.get() == "0123");
}

TEST_CASE("Multiple asynchronous file reads complete", "[io_context][file]")
{
    TemporaryFile input;
    IoContext io_context;
    auto task = [&]() -> Task<std::string> {
        auto file = co_await async_open_file(io_context, input.path);
        std::array<char, 4> buffer{};
        const auto [ec, count] = co_await async_read(file, buffer);
        if (ec)
            throw std::system_error(ec);
        co_return std::string(buffer.data(), count);
    };

    std::vector<std::future<std::string>> results;
    for (int i = 0; i < 8; ++i)
        results.push_back(run_async(io_context.get_executor(), task()));
    io_context.run();

    for (auto& result : results)
        REQUIRE(result.get() == "0123");
}

Task<std::string> read_to_string(IoContext& io_context, const std::string& path)
{
    auto file = co_await async_open_file(io_context, path);
    std::array<char, 4096> buffer{};

    std::string result;

    while (true)
    {
        const auto [ec, count] = co_await async_read(file, buffer);
        if (ec)
        {
            if (ec == make_uv_error_code(UV_EOF))
                break;
            throw std::system_error(ec);
        }
        result.append(buffer.data(), count);

        if (count == 0)
            break;
    }
    co_return result;
}

TEST_CASE("Reading file to string", "[io_context][file]")
{
    SECTION("Read entire file to string")
    {
        TemporaryFile input("0123\n456\n789\n");
        IoContext io_context;
        auto result = run_async(io_context.get_executor(), read_to_string(io_context, input.path));
        io_context.run();
        REQUIRE(result.get() == "0123\n456\n789\n");
    }

    SECTION("Read empty file to string")
    {
        TemporaryFile input("");
        IoContext io_context;
        auto result = run_async(io_context.get_executor(), read_to_string(io_context, input.path));
        io_context.run();
        REQUIRE(result.get() == "");
    }

    SECTION("Read large file to string")
    {
        std::string content(100'000, 'x');
        TemporaryFile input(content);
        IoContext io_context;
        auto result = run_async(io_context.get_executor(), read_to_string(io_context, input.path));
        io_context.run();
        REQUIRE(result.get() == content);
    }
}