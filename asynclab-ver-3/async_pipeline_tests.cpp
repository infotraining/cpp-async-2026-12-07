#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX
#endif

#include "async_file.hpp"
#include "async_scope.hpp"
#include "concurrent_queue.hpp"
#include "io_context.hpp"
#include "task.hpp"
#include "thread_pool.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <future>
#include <generator>
#include <iostream>
#include <map>
#include <semaphore>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <uv.h>
#include <vector>

using namespace AsyncLab;
namespace fs = std::filesystem;

namespace Helpers
{
    template <typename Closure>
        requires std::is_nothrow_invocable_v<Closure>
    class AtExit
    {
        Closure closure_;

    public:
        AtExit(Closure closure)
            : closure_(std::move(closure))
        {
        }

        AtExit(const AtExit&) = delete;
        AtExit& operator=(const AtExit&) = delete;

        ~AtExit() noexcept
        {
            closure_();
        }
    };

    template <typename Closure>
        requires std::is_nothrow_invocable_v<Closure>
    [[nodiscard]] auto at_scope_exit(Closure closure)
    {
        return AtExit(std::move(closure));
    }

    struct TemporaryDirectory
    {
        fs::path path;
        std::vector<fs::path> entries;

        TemporaryDirectory()
        {
            const fs::path pattern = fs::temp_directory_path() / "asynclab-pipeline-XXXXXX";
            uv_fs_t request{};
            const int result = uv_fs_mkdtemp(nullptr, &request, pattern.string().c_str(), nullptr);
            if (result < 0)
            {
                uv_fs_req_cleanup(&request);
                throw std::runtime_error(uv_strerror(result));
            }
            path = fs::u8path(request.path);
            uv_fs_req_cleanup(&request);
        }

        ~TemporaryDirectory()
        {
            for (const auto& entry : entries)
                fs::remove(entry);
            fs::remove(path);
        }

        void add_file(const std::string& name, std::string_view contents)
        {
            entries.push_back(path / name);
            std::ofstream output(entries.back(), std::ios::binary);
            output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
            output.close();
            if (!output)
                throw std::runtime_error("Failed to write pipeline test file");
        }
    };

    class QuietCout
    {
        class NullBuffer : public std::streambuf
        {
            int_type overflow(int_type ch) override { return traits_type::not_eof(ch); }
            std::streamsize xsputn(const char*, std::streamsize count) override { return count; }
        };

    public:
        QuietCout()
            : original_(std::cout.rdbuf(&buffer_))
        { }
        ~QuietCout() { std::cout.rdbuf(original_); }
        QuietCout(const QuietCout&) = delete;
        QuietCout& operator=(const QuietCout&) = delete;

    private:
        NullBuffer buffer_;
        std::streambuf* original_;
    };
} // namespace Helpers

namespace
{
    std::uint64_t hash_bytes(std::string_view data)
    {
        std::uint64_t hash = 14695981039346656037ull;
        for (unsigned char byte : data)
        {
            hash ^= byte;
            hash *= 1099511628211ull;
        }
        return hash;
    }

    std::uint64_t fnv1a(std::string_view data)
    {
        std::cout << "Computing FNV-1a hash for data of size: " << data.size()
                  << " on thread " << std::this_thread::get_id()
                  << std::endl;

        const auto hash = hash_bytes(data);
        std::cout << "Computed FNV-1a hash: " << hash
                  << " on thread " << std::this_thread::get_id()
                  << std::endl;
        return hash;
    }

    using HashResult = std::pair<fs::path, std::uint64_t>;

    Task<std::vector<HashResult>> collect(IoContext& io, ConcurrentQueue<HashResult>& hashes)
    {
        std::vector<HashResult> results;
        while (auto result = co_await hashes.async_pop())
        {
            std::cout << "Collected hash for file: " << result->first
                      << " on thread " << std::this_thread::get_id()
                      << std::endl;
            results.push_back(std::move(*result));
        }
        co_return results;
    }

    Task<void> worker(IoContext& io, ThreadPool& pool, ConcurrentQueue<fs::path>& paths,
        ConcurrentQueue<HashResult>& hashes)
    {
        while (auto path = co_await paths.async_pop())
        {
            std::cout << "Processing file: " << *path
                      << " on thread " << std::this_thread::get_id()
                      << std::endl;

            co_await io.switch_to();

            auto file_content = co_await read_to_string(io, *path);

            const auto hash = co_await pool.run_async([content = std::move(file_content)] {
                return fnv1a(content);
            });

            co_await io.switch_to();

            if (!hashes.push(HashResult{std::move(*path), hash}))
                throw std::runtime_error("Hash queue closed before workers finished");
        }
        std::cout << "Worker finished processing files" << std::endl;
    }

    Task<void> supervise_workers(IoContext& io, ThreadPool& pool, ConcurrentQueue<fs::path>& paths,
        ConcurrentQueue<HashResult>& hashes, int worker_count)
    {
        AsyncScope workers{io.get_executor(), [&] { hashes.close(); }};
        for (int i = 0; i < worker_count; ++i)
        {
            if (!workers.spawn([&] { return worker(io, pool, paths, hashes); }))
                break;
        }
        workers.close();
        co_await workers.join();
    }

    std::vector<HashResult> run_file_hash_pipeline(
        const fs::path& directory,
        const size_t thread_pool_size = std::thread::hardware_concurrency(),
        const size_t worker_count = std::thread::hardware_concurrency())
    {
        using Helpers::at_scope_exit;

        IoContext io;
        ThreadPool pool{thread_pool_size};
        ConcurrentQueue<fs::path> paths;
        ConcurrentQueue<HashResult> hashes;

        auto collected = run_async(io.get_executor(), collect(io, hashes));
        auto workers = run_async(io.get_executor(), supervise_workers(io, pool, paths, hashes, worker_count));

        auto producer = std::async(std::launch::async, [&] {
            auto close_guard = at_scope_exit([&]() noexcept {
                std::cout << "Closing path queue"
                          << " on thread " << std::this_thread::get_id()
                          << std::endl;
                paths.close();
            });

            for (const auto& entry : fs::directory_iterator(directory))
            {
                if (entry.is_regular_file() && !paths.push(entry.path()))
                    throw std::runtime_error("Path queue closed before enumeration finished");
            }
        });

        io.run();
        producer.get();
        workers.get();
        std::cout << "All workers have finished" << std::endl;

        auto results = collected.get();
        pool.join();
        return results;
    }
} // namespace

TEST_CASE("File hashing pipeline collects results", "[io_context][file][concurrent_queue][pipeline]")
{
    using Helpers::TemporaryDirectory;

    TemporaryDirectory directory;
    directory.add_file("empty.txt", "");
    directory.add_file("hello.txt", "hello");
    directory.add_file("large.txt", std::string(8193, 'x'));

    const auto results = run_file_hash_pipeline(directory.path);

    const std::map<fs::path, std::uint64_t> actual(results.begin(), results.end());
    const std::map<fs::path, std::uint64_t> expected{
        {directory.path / "empty.txt", 0xcbf29ce484222325ull},
        {directory.path / "hello.txt", 0xa430d84680aabd0bull},
        {directory.path / "large.txt", 0x2b43838541599707ull},
    };

    REQUIRE(results.size() == expected.size());
    REQUIRE(actual == expected);
}

TEST_CASE("File hashing pipeline reports enumeration errors", "[io_context][file][concurrent_queue][pipeline]")
{
    using Helpers::TemporaryDirectory;

    TemporaryDirectory directory;
    REQUIRE_THROWS_AS(run_file_hash_pipeline(directory.path / "missing"), fs::filesystem_error);
}

TEST_CASE("Scoped pipeline closes results after a worker failure", "[io_context][file][concurrent_queue][pipeline]")
{
    using Helpers::TemporaryDirectory;

    TemporaryDirectory directory;
    IoContext io;
    ThreadPool pool{1};
    ConcurrentQueue<fs::path> paths;
    ConcurrentQueue<HashResult> hashes;
    paths.push(directory.path / "missing");
    paths.close();

    auto collected = run_async(io.get_executor(), collect(io, hashes));
    auto workers = run_async(io.get_executor(), supervise_workers(io, pool, paths, hashes, 2));
    io.run();

    REQUIRE(collected.get().empty());
    REQUIRE_THROWS_AS(workers.get(), AsyncScopeError);
    pool.join();
}

TEST_CASE("Asynchronous file hashing pipeline", "[io_context][file][concurrent_queue][pipeline]")
{
    using Helpers::TemporaryDirectory;

    bool remove_file = false;

    TemporaryDirectory directory;
    directory.add_file("empty.txt", "");
    directory.add_file("hello.txt", "hello");
    directory.add_file("binary.bin", std::string_view{"a\0b", 3});
    directory.add_file("large.txt", std::string(8193, 'x'));
    directory.entries.push_back(directory.path / "subdirectory");
    if (!fs::create_directory(directory.entries.back()))
        throw std::runtime_error("Failed to create pipeline test subdirectory");

    const std::map<std::string, std::uint64_t> expected{
        {"empty.txt", 0xcbf29ce484222325ull},
        {"hello.txt", 0xa430d84680aabd0bull},
        {"binary.bin", 0xe5d29919042666b2ull},
        {"large.txt", 0x2b43838541599707ull},
    };
    using HashResult = std::pair<fs::path, std::uint64_t>;

    IoContext io;
    ThreadPool pool{3};
    ConcurrentQueue<fs::path> paths;
    ConcurrentQueue<HashResult> hashes;
    constexpr int worker_count = 3;
    int remaining_workers = worker_count;
    const auto loop_thread = std::this_thread::get_id();
    std::atomic<int> producer_resumptions{0};
    std::atomic<int> hash_calls{0};
    std::atomic<bool> wrong_loop_thread{false};
    std::atomic<bool> hash_on_loop{false};
    std::binary_semaphore consumers_started{0};

    auto collect = [&]() -> Task<std::vector<HashResult>> {
        std::vector<HashResult> results;
        while (auto value = co_await hashes.async_pop())
        {
            if (std::this_thread::get_id() != loop_thread)
                wrong_loop_thread.store(true);
            results.push_back(std::move(*value));
        }
        co_return results;
    };

    auto worker = [&]() -> Task<void> {
        std::exception_ptr failure;
        try
        {
            while (auto path = co_await paths.async_pop())
            {
                if (std::this_thread::get_id() != loop_thread)
                    ++producer_resumptions;
                co_await io.switch_to();
                if (std::this_thread::get_id() != loop_thread)
                    wrong_loop_thread.store(true);

                auto file = co_await async_open_file(io, *path);
                std::string contents;
                std::array<char, 1024> buffer{};
                for (;;)
                {
                    const auto [ec, count] = co_await async_read(file, buffer);
                    if (ec == make_uv_error_code(UV_EOF))
                        break;
                    if (ec)
                        throw std::system_error(ec);
                    contents.append(buffer.data(), count);
                }
                file.close();

                const auto hash = co_await pool.run_async([&, contents = std::move(contents)] {
                    if (std::this_thread::get_id() == loop_thread)
                        hash_on_loop.store(true);
                    ++hash_calls;
                    return fnv1a(contents);
                });
                co_await io.switch_to();
                if (std::this_thread::get_id() != loop_thread)
                    wrong_loop_thread.store(true);
                if (!hashes.push(HashResult{std::move(*path), hash}))
                    throw std::runtime_error("Hash queue closed before workers finished");
            }
        }
        catch (...)
        {
            failure = std::current_exception();
        }

        co_await io.switch_to();
        if (--remaining_workers == 0)
            hashes.close();
        if (failure)
            std::rethrow_exception(failure);
    };

    auto signal_consumers_started = [&]() -> Task<void> {
        consumers_started.release();
        co_return;
    };
    auto collected = run_async(io.get_executor(), collect());
    std::vector<std::future<void>> workers;
    for (int i = 0; i < worker_count; ++i)
        workers.push_back(run_async(io.get_executor(), worker()));
    auto ready = run_async(io.get_executor(), signal_consumers_started());

    auto producer = std::async(std::launch::async, [&] {
        consumers_started.acquire();
        try
        {
            std::vector<fs::path> files;
            for (const auto& entry : fs::directory_iterator(directory.path))
            {
                if (entry.is_regular_file())
                    files.push_back(entry.path());
            }
            for (const auto& path : files)
            {
                if (remove_file && path.filename() == "binary.bin")
                {
                    if (!fs::remove(path))
                        throw std::runtime_error("Failed to remove pipeline test file");
                }
                if (!paths.push(path))
                    throw std::runtime_error("Path queue closed before enumeration finished");
            }
        }
        catch (...)
        {
            paths.close();
            throw;
        }
        paths.close();
    });

    io.run();
    producer.get();
    ready.get();
    auto results = collected.get();
    std::vector<std::string> failures;
    for (auto& worker_result : workers)
    {
        try
        {
            worker_result.get();
        }
        catch (const std::runtime_error& error)
        {
            failures.emplace_back(error.what());
        }
    }
    pool.join();

    REQUIRE(failures.size() == (remove_file ? 1 : 0));
    if (remove_file)
        REQUIRE(failures.front() == uv_strerror(UV_ENOENT));
    REQUIRE(producer_resumptions.load() > 0);
    REQUIRE_FALSE(wrong_loop_thread.load());
    REQUIRE_FALSE(hash_on_loop.load());
    REQUIRE(hash_calls.load() == static_cast<int>(results.size()));
    REQUIRE(results.size() == (remove_file ? expected.size() - 1 : expected.size()));

    std::map<std::string, std::uint64_t> actual;
    for (const auto& [path, hash] : results)
    {
        REQUIRE(path.parent_path() == directory.path);
        REQUIRE(actual.emplace(path.filename().string(), hash).second);
    }
    auto expected_results = expected;
    if (remove_file)
        expected_results.erase("binary.bin");
    REQUIRE(actual == expected_results);
}

/////////////////////////////////////////////////////////////////////////////////////////

namespace
{
    bool is_benchmark_file(const fs::directory_entry& entry)
    {
        return entry.is_regular_file() && entry.path().extension() == ".txt";
    }

    std::generator<fs::path> files_in_dir(fs::path directory, bool text_only = false)
    {
        for (const auto& entry : fs::directory_iterator(directory))
        {
            if (text_only ? is_benchmark_file(entry) : entry.is_regular_file())
                co_yield entry.path();
        }
    }

    Task<HashResult> hash_file(IoContext& io, ThreadPool& pool, fs::path path)
    {
        auto content = co_await read_to_string(io, path);

        const auto hash = co_await pool.run_async([content = std::move(content)] {
            return hash_bytes(content);
        });

        co_await io.switch_to();
        co_return {std::move(path), hash};
    }

    Task<void> hash_and_append(IoContext& io, ThreadPool& pool, fs::path path,
        std::vector<HashResult>& results)
    {
        auto result = co_await hash_file(io, pool, std::move(path));
        results.push_back(std::move(result));
    }

    Task<std::vector<HashResult>> gather_all(IoContext& io, ThreadPool& pool, fs::path directory,
        bool text_only = false)
    {
        std::vector<HashResult> results;
        AsyncScope scope{io.get_executor()};

        std::exception_ptr enumeration_error;
        try
        {
            for (auto path : files_in_dir(std::move(directory), text_only))
            {
                if (!scope.spawn([&io, &pool, &results, path = std::move(path)] {
                        return hash_and_append(io, pool, path, results);
                    }))
                    break;
            }
        }
        catch (...)
        {
            enumeration_error = std::current_exception();
        }
        scope.close();
        co_await scope.join();
        if (enumeration_error)
            std::rethrow_exception(enumeration_error);
        co_return results;
    }
} // namespace

TEST_CASE("Run all files in directory", "[generator]")
{
    using Helpers::TemporaryDirectory;

    TemporaryDirectory directory;
    directory.add_file("empty.txt", "");
    directory.add_file("hello.txt", "hello");

    IoContext ioc;
    ThreadPool pool{2};

    fs::path books_dir("d:\\tmp\\Doyle, Arthur Conan\\");

    auto fresults = run_async(ioc.get_executor(), gather_all(ioc, pool, books_dir));
    ioc.run();

    const auto results = fresults.get();

    std::cout << "Results:\n";
    for (const auto& [path, hash] : results)
    {
        std::cout << path << ": " << hash << "\n";
    }
}

namespace
{
    constexpr std::size_t benchmark_buffer_size = 64 * 1024;
    const size_t benchmark_pool_size = std::max<size_t>(1, std::thread::hardware_concurrency());

    std::string read_file_sync(const fs::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        if (!input)
            throw std::runtime_error("Failed to open file: " + path.string());

        std::array<char, benchmark_buffer_size> buffer;
        std::string contents;
        while (input.read(buffer.data(), static_cast<std::streamsize>(buffer.size())) || input.gcount() != 0)
            contents.append(buffer.data(), static_cast<std::size_t>(input.gcount()));
        if (input.bad() || !input.eof())
            throw std::runtime_error("Failed to read file: " + path.string());
        return contents;
    }

    Task<std::string> read_file_async(IoContext& io, const fs::path& path)
    {
        auto file = co_await async_open_file(io, path.string());
        std::array<char, benchmark_buffer_size> buffer;
        std::string contents;
        for (;;)
        {
            const auto [ec, count] = co_await async_read(file, buffer);
            if (ec == make_uv_error_code(UV_EOF))
                break;
            if (ec)
                throw std::system_error(ec);
            contents.append(buffer.data(), count);
        }
        file.close();
        co_return contents;
    }

    Task<void> benchmark_file(IoContext& io, ThreadPool& pool, fs::path path,
        std::vector<HashResult>& results)
    {
        auto contents = co_await read_file_async(io, path);
        const auto hash = co_await pool.run_async([contents = std::move(contents)] {
            return hash_bytes(contents);
        });
        co_await io.switch_to();
        results.emplace_back(std::move(path), hash);
    }

    Task<void> benchmark_queue_worker(IoContext& io, ThreadPool& pool,
        ConcurrentQueue<fs::path>& paths, std::vector<HashResult>& results)
    {
        while (auto path = co_await paths.async_pop())
            co_await benchmark_file(io, pool, std::move(*path), results);
    }

    Task<void> benchmark_queue_supervisor(IoContext& io, ThreadPool& pool,
        ConcurrentQueue<fs::path>& paths, std::vector<HashResult>& results, int worker_count)
    {
        AsyncScope scope{io.get_executor(), [] { }};
        for (int i = 0; i < worker_count; ++i)
        {
            if (!scope.spawn([&] { return benchmark_queue_worker(io, pool, paths, results); }))
                break;
        }
        scope.close();
        co_await scope.join();
    }

    Task<void> benchmark_per_file_supervisor(IoContext& io, ThreadPool& pool,
        const fs::path& directory, std::vector<HashResult>& results)
    {
        AsyncScope scope{io.get_executor(), [] { }};
        std::exception_ptr enumeration_error;
        try
        {
            for (const auto& entry : fs::directory_iterator(directory))
            {
                if (is_benchmark_file(entry) && !scope.spawn([&] { return benchmark_file(io, pool, entry.path(), results); }))
                    break;
            }
        }
        catch (...)
        {
            enumeration_error = std::current_exception();
        }
        scope.close();
        co_await scope.join();
        if (enumeration_error)
            std::rethrow_exception(enumeration_error);
    }

    std::vector<HashResult> hash_files_synchronous(const fs::path& directory)
    {
        std::vector<HashResult> results;
        for (const auto& entry : fs::directory_iterator(directory))
        {
            if (is_benchmark_file(entry))
                results.emplace_back(entry.path(), hash_bytes(read_file_sync(entry.path())));
        }
        return results;
    }

    std::vector<HashResult> hash_files_with_queue(const fs::path& directory, int worker_count)
    {
        std::vector<HashResult> results;
        IoContext io;
        ThreadPool pool{benchmark_pool_size};
        ConcurrentQueue<fs::path> paths;
        for (const auto& entry : fs::directory_iterator(directory))
        {
            if (is_benchmark_file(entry) && !paths.push(entry.path()))
                throw std::runtime_error("Benchmark path queue closed unexpectedly");
        }
        paths.close();
        auto operation = run_async(io.get_executor(), benchmark_queue_supervisor(io, pool, paths, results, worker_count));
        io.run();
        operation.get();
        pool.join();
        return results;
    }

    std::vector<HashResult> hash_files_per_file(const fs::path& directory)
    {
        std::vector<HashResult> results;
        IoContext io;
        ThreadPool pool{benchmark_pool_size};
        auto operation = run_async(io.get_executor(), benchmark_per_file_supervisor(io, pool, directory, results));
        io.run();
        operation.get();
        pool.join();
        return results;
    }

    std::vector<HashResult> hash_files_with_generator(const fs::path& directory)
    {
        IoContext ioc;
        ThreadPool pool{benchmark_pool_size};

        auto fresults = run_async(ioc.get_executor(), gather_all(ioc, pool, directory, true));
        ioc.run();

        auto results = fresults.get();
        pool.join();
        return results;
    }

    void sort_results(std::vector<HashResult>& results)
    {
        std::sort(results.begin(), results.end());
    }

    struct BenchmarkCase
    {
        const char* name;
        std::vector<HashResult> (*run)(const fs::path&);
    };

    constexpr std::array benchmark_cases{
        BenchmarkCase{"synchronous", hash_files_synchronous},
        BenchmarkCase{"async, 3 queue workers", [](const fs::path& directory) {
                          return hash_files_with_queue(directory, 3);
                      }},
        BenchmarkCase{"async, 6 queue workers", [](const fs::path& directory) {
                          return hash_files_with_queue(directory, 6);
                      }},
        BenchmarkCase{"async, 12 queue workers", [](const fs::path& directory) {
                          return hash_files_with_queue(directory, 12);
                      }},
        BenchmarkCase{"async, one task per file", hash_files_per_file}, BenchmarkCase{"async with generator", hash_files_with_generator}};

} // namespace

TEST_CASE("Benchmark hashing approaches produce identical results", "[pipeline]")
{
    using Helpers::TemporaryDirectory;

    const auto approach = GENERATE(Catch::Generators::from_range(benchmark_cases.begin() + 1, benchmark_cases.end()));
    INFO("approach: " << approach.name);
    TemporaryDirectory directory;
    directory.add_file("empty.txt", "");
    directory.add_file("binary.txt", std::string_view{"a\0b", 3});
    directory.add_file("large.txt", std::string(benchmark_buffer_size + 1, 'x'));
    directory.add_file("ignored.bin", "not a text file");
    directory.entries.push_back(directory.path / "subdirectory.txt");
    REQUIRE(fs::create_directory(directory.entries.back()));
    auto expected = hash_files_synchronous(directory.path);
    REQUIRE(expected.size() == 3);
    sort_results(expected);
    auto actual = approach.run(directory.path);
    sort_results(actual);
    REQUIRE(actual == expected);

    directory.add_file("new.txt", "new");
    expected.emplace_back(directory.path / "new.txt", hash_bytes("new"));
    sort_results(expected);
    actual = approach.run(directory.path);
    sort_results(actual);
    REQUIRE(actual == expected);
}

TEST_CASE("Benchmark hashing approaches handle empty directories", "[pipeline]")
{
    using Helpers::TemporaryDirectory;

    const auto approach = GENERATE(Catch::Generators::from_range(benchmark_cases));
    INFO("approach: " << approach.name);
    TemporaryDirectory directory;
    REQUIRE(approach.run(directory.path).empty());
}

TEST_CASE("Benchmark hashing approaches report directory failures", "[pipeline]")
{
    using Helpers::TemporaryDirectory;

    const auto approach = GENERATE(Catch::Generators::from_range(benchmark_cases));
    INFO("approach: " << approach.name);
    TemporaryDirectory directory;
    REQUIRE_THROWS(approach.run(directory.path / "missing"));
}

TEST_CASE("Benchmark real file hashing pipelines", "[.benchmark][pipeline]")
{
    const char* configured_directory = std::getenv("ASYNCLAB_BENCHMARK_DIR");
    const fs::path directory = configured_directory
        ? fs::u8path(configured_directory)
        : fs::path{R"(D:\tmp\Doyle, Arthur Conan)"};
    std::uintmax_t total_bytes = 0;
    auto expected = hash_files_synchronous(directory);
    REQUIRE_FALSE(expected.empty());
    for (const auto& [path, hash] : expected)
        total_bytes += fs::file_size(path);
    sort_results(expected);
    std::cout << "Corpus: " << expected.size() << " files, " << total_bytes << " bytes\n";

    for (const auto& approach : benchmark_cases)
    {
        BENCHMARK_ADVANCED(approach.name)(Catch::Benchmark::Chronometer meter)
        {
            std::vector<std::vector<HashResult>> results(static_cast<std::size_t>(meter.runs()));
            {
                Helpers::QuietCout quiet;
                meter.measure([&](int iteration) {
                    results[static_cast<std::size_t>(iteration)] = approach.run(directory);
                });
            }
            for (auto& result : results)
            {
                sort_results(result);
                if (result != expected)
                    throw std::runtime_error(std::string{"Benchmark results differ for "} + approach.name);
            }
        };
    }
}