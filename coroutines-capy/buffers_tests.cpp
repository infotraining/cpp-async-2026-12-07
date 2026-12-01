#include "boost/capy/test/stream.hpp"

#include <boost/capy.hpp>
#include <catch2/catch_test_macros.hpp>
#include <iostream>

using namespace std::literals;
namespace capy = boost::capy;

TEST_CASE("Buffer types")
{
    SECTION("const_buffer")
    {
        const char data[] = "Hello, Capy!";

        capy::const_buffer buf(data, sizeof(data));

        size_t len = buf.size();
        const void* ptr = buf.data();

        REQUIRE(len == sizeof(data));
        REQUIRE(ptr == data);

        // prefix removal
        buf += 7;
        REQUIRE(buf.size() == 6);
        REQUIRE(buf.data() == data + 7);
        REQUIRE(std::string_view(static_cast<const char*>(buf.data())) == "Capy!");
    }

    SECTION("mutable_buffer")
    {
        char data[] = "Hello, Capy!";

        capy::mutable_buffer mbuf(data, sizeof(data));

        size_t len = mbuf.size();
        void* ptr = mbuf.data();

        REQUIRE(len == sizeof(data));
        REQUIRE(ptr == data);

        SECTION("implicit conversion to const_buffer")
        {
            capy::const_buffer cbuf = mbuf;
            REQUIRE(cbuf.size() == sizeof(data));
            REQUIRE(cbuf.data() == data);
        }
    }

    SECTION("make_buffer creates buffer from various sources")
    {
        const char* txt = "Hello, Capy!";
        auto buf = capy::make_buffer(txt, 13); // const_buffer from C-string
        REQUIRE(buf.size() == 13);
        REQUIRE(buf.data() == txt);

        std::vector<char> vec = {'H', 'e', 'l', 'l', 'o'};
        auto buf1 = capy::make_buffer(vec);
        REQUIRE(buf1.size() == vec.size());
        REQUIRE(buf1.data() == vec.data());

        std::string str = "Hello, Capy!";
        auto buf2 = capy::make_buffer(str);
        REQUIRE(buf2.size() == str.size());
        REQUIRE(buf2.data() == str.data());

        std::string_view sv = "Hello, Capy!";
        auto buf3 = capy::make_buffer(sv);
        REQUIRE(buf3.size() == sv.size());
        REQUIRE(buf3.data() == sv.data());

        char arr1[] = "Hello";
        auto buf4 = capy::make_buffer(arr1);
        REQUIRE(buf4.size() == sizeof(arr1));
        REQUIRE(buf4.data() == arr1);

        std::array<char, 5> arr2 = {'H', 'e', 'l', 'l', 'o'};
        auto buf5 = capy::make_buffer(arr2);
        REQUIRE(buf5.size() == arr2.size());
        REQUIRE(buf5.data() == arr2.data());
    }
}

namespace Explain
{
    template <typename T>
    concept ConstBufferSequence = std::is_convertible_v<T, capy::const_buffer>
        || (std::ranges::bidirectional_range<T> && std::is_convertible_v<std::ranges::range_value_t<T>, capy::const_buffer>);

    template <typename T>
    concept MutableBufferSequence = std::is_convertible_v<T, capy::mutable_buffer> || (std::ranges::bidirectional_range<T> && std::is_convertible_v<std::ranges::range_value_t<T>, capy::mutable_buffer>);
} // namespace Explain

TEST_CASE("Buffer sequences")
{
    SECTION("Buffer is a degenerated sequence")
    {
        const char data[] = "Hello, Capy!";

        capy::const_buffer buf(data, sizeof(data));
        static_assert(capy::ConstBufferSequence<decltype(buf)>);

        std::vector<std::byte> vec{std::byte{'H'}, std::byte{'e'}, std::byte{'l'}, std::byte{'l'}, std::byte{'o'}};
        auto mbuf = capy::make_buffer(vec);
        static_assert(capy::MutableBufferSequence<decltype(mbuf)>);
    }

    SECTION("Standard containers of buffers")
    {
        std::vector<capy::const_buffer> vec{capy::const_buffer("Hello", 5), capy::const_buffer("Capy", 4)};
        static_assert(capy::ConstBufferSequence<decltype(vec)>);

        std::array<capy::mutable_buffer, 2> arr{};
        static_assert(capy::MutableBufferSequence<decltype(arr)>);
    }

    SECTION("String types")
    {
        std::string str = "Hello, Capy!";
        auto buf = capy::make_buffer(str);
        static_assert(capy::MutableBufferSequence<decltype(buf)>);

        std::string_view sv = "Hello, Capy!";
        auto buf2 = capy::make_buffer(sv);
        static_assert(capy::ConstBufferSequence<decltype(buf2)>);
    }
}

TEST_CASE("Heterogeneous buffer sequences")
{
    auto send = []<capy::ConstBufferSequence Buffers>(const Buffers& seq) {
        for (auto it = capy::buffer_sequence_begin(seq); it != capy::buffer_sequence_end(seq); ++it)
        {
            capy::const_buffer buf = *it;

            std::cout << "Sending buffer of size " << buf.size() << " at address " << buf.data() << "\n";
        }
    };

    std::vector<capy::const_buffer> vec_buffers{capy::const_buffer("Hello", 5), capy::const_buffer("Capy", 4)};
    send(vec_buffers);

    auto buf1 = capy::make_buffer("Hello, Capy!");
    auto buf2 = capy::make_buffer(std::string("Hello, Capy!"));
    std::array<capy::const_buffer, 2> arr{buf1, buf2};
    send(arr);

    std::string_view text = "Hello, Capy!";
    send(capy::make_buffer(text));
}

template <capy::MutableBufferSequence Buffers>
capy::task<size_t> read_all(capy::Stream auto& stream, Buffers buffers)
{
    capy::detail::consuming_buffers<Buffers> remaining(buffers);
    size_t total = 0;

    while (buffer_size(remaining) > 0)
    {
        auto [ec, n] = co_await stream.read_some(remaining);

        if (ec.failed())
            break;

        remaining.consume(n); // Mark n bytes as consumed (remove from a front)
        total += n;
    }

    co_return total;
}

TEST_CASE("Consuming buffers")
{
    SUCCEED();
}

TEST_CASE("Zero-Allocation Composition - cat")
{
    std::array<std::byte, 512> header_1{};
    capy::mutable_buffer header_buf_1 = capy::make_buffer(header_1);

    std::array<std::byte, 1024> header_2{};
    auto header_buf_2 = capy::make_buffer(header_2);

    auto header_buffers = std::array{header_buf_1, header_buf_2};

    std::vector<char> body(2048);
    auto body_buffer = capy::make_buffer(body);

    // auto combined_buffers = capy::cat(header_buffers, body_buffer);

    // auto it = capy::begin(combined_buffers);
    // REQUIRE(it->size() == 512);
}

TEST_CASE("Buffer algorithms")
{
    std::array<std::byte, 512> header_1{};
    capy::mutable_buffer header_buf_1 = capy::make_buffer(header_1);

    std::array<std::byte, 1024> header_2{};
    auto header_buf_2 = capy::make_buffer(header_2);

    auto header_buffers = std::array{header_buf_1, header_buf_2};

    SECTION("buffer_size - returns total size of buffers in a sequence")
    {
        REQUIRE(capy::buffer_size(header_buffers) == 1536);
    }

    SECTION("buffer_length - returns the number of buffers in a sequence")
    {
        REQUIRE(capy::buffers_count(header_buffers) == 2);
    }

    SECTION("buffer_empty - checks if all buffers in a sequence are empty")
    {
        REQUIRE(capy::buffers_empty(header_buffers) == false);

        std::array<std::byte, 0> empty_buf{};
        auto empty_buffer_1 = capy::make_buffer(empty_buf);
        capy::mutable_buffer empty_buffer_2{};

        auto empty_buffers = std::array{empty_buffer_1, empty_buffer_2};

        REQUIRE(capy::buffers_empty(empty_buffers) == true);
    }

    SECTION("buffer_copy - copies data from a buffer sequence to another")
    {
        std::vector<char> dest(1536);
        auto dest_buffer = capy::make_buffer(dest);

        // Fill header buffers with test data
        std::fill_n(static_cast<char*>(header_buf_1.data()), header_buf_1.size(), 'A');
        std::fill_n(static_cast<char*>(header_buf_2.data()), header_buf_2.size(), 'B');

        capy::buffer_copy(dest_buffer, header_buffers);

        REQUIRE(std::equal(dest.begin(), dest.begin() + 512, static_cast<char*>(header_buf_1.data())));
        REQUIRE(std::equal(dest.begin() + 512, dest.end(), static_cast<char*>(header_buf_2.data())));
    }
}

namespace Explain
{
    template<typename T>
    concept DynamicBuffer = requires(T& t, std::size_t n) {
            // Producer side writes data into buffer
            { t.prepare(n) } -> MutableBufferSequence;
            { t.commit(n) };

            // Consumer side reads and processes data
            { t.data() } -> ConstBufferSequence;
            { t.consume(n) };

            // Capacity
            { t.size() } -> std::same_as<std::size_t>;
            { t.max_size() } -> std::same_as<std::size_t>;
            { t.capacity() } -> std::same_as<std::size_t>;
    };
}

class TrackedBuffer
{
    std::vector<std::byte> storage_;
    std::size_t read_pos_ = 0;
    std::size_t write_pos_ = 0;
    std::size_t max_size_;

    // Statistics
    std::size_t total_prepared_ = 0;
    std::size_t total_committed_ = 0;
    std::size_t total_consumed_ = 0;
public:
    explicit TrackedBuffer(std::size_t max_size = 65536) : max_size_(max_size)
    {
        storage_.reserve(1024);
    }
    
    // DynamicBuffer interface
    capy::const_buffer data() const noexcept
    {
        return capy::const_buffer(storage_.data() + read_pos_, write_pos_ - read_pos_);
    }
    
    std::size_t size() const noexcept
    {
        return write_pos_ - read_pos_;
    }
    
    std::size_t max_size() const noexcept
    {
        return max_size_;
    }
    
    std::size_t capacity() const noexcept
    {
        return storage_.capacity() - read_pos_;
    }
    
    // Producer: prepare space for writing
    capy::mutable_buffer prepare(std::size_t n)
    {
        total_prepared_ += n;
        
        if (storage_.size() + n > storage_.capacity() && read_pos_ > 0)
        {
            compact();
        }
        
        std::size_t required = write_pos_ + n;
        
        if (required > max_size_)
            throw std::length_error("tracked_buffer: max_size exceeded");
        
        if (required > storage_.size())
            storage_.resize(required);
        
        return capy::mutable_buffer(storage_.data() + write_pos_, n);
    }
    
    // Producer: mark bytes as written
    void commit(std::size_t n)
    {
        total_committed_ += n;
        write_pos_ += n;
    }
    
    // Consumer: mark bytes as processed
    void consume(std::size_t n)
    {
        std::size_t actual = std::min(n, size());
        total_consumed_ += actual;
        read_pos_ += actual;
        
        if (read_pos_ == write_pos_)
        {
            // buffer is empty, reset positions
            read_pos_ = 0;
            write_pos_ = 0;
        }
    }
    
    void print_stats() const
    {
        std::cout << "TrackedBuffer statistics:\n"
                  << "  Total prepared: " << total_prepared_ << " bytes\n"
                  << "  Total committed: " << total_committed_ << " bytes\n"
                  << "  Total consumed: " << total_consumed_ << " bytes\n"
                  << "  Current size: " << size() << " bytes\n"
                  << "  Capacity: " << capacity() << " bytes\n";
    }
private:
    void compact()
    {
        if (read_pos_ == 0)
            return;
        
        std::size_t len = write_pos_ - read_pos_;
        std::memmove(storage_.data(), storage_.data() + read_pos_, len);
        read_pos_ = 0;
        write_pos_ = len;
    }
};

capy::task<> read_into_tracked_buffer(capy::any_stream& stream, TrackedBuffer& buffer)
{
    while (true)
    {
        auto space = buffer.prepare(256);
        
        auto [ec, n] = co_await stream.read_some(space);
        
        buffer.commit(n);
        
        if (n > 0)
            std::cout << "Read " << n << " bytes into tracked buffer. Buffer size is now: " << buffer.size() << " bytes\n";
        
        if (ec)
            break;
    }
}

TEST_CASE("Dynamic buffers - TrackedBuffer")
{
    auto [reader, writer] = capy::test::make_stream_pair();
    writer.provide("Hello, ");
    writer.provide("World!");
    writer.provide("This is a test of the custom buffer.\n");
    writer.close();
    
    TrackedBuffer buffer;

    capy::any_stream stream{&reader};
    capy::test::run_blocking()(read_into_tracked_buffer(stream, buffer));

    buffer.print_stats();
    REQUIRE(buffer.size() > 0);

    // Consume some data
    buffer.consume(10);
    buffer.print_stats();
}