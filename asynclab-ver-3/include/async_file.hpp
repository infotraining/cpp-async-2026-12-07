#ifndef ASYNC_LAB_ASYNC_FILE_HPP
#define ASYNC_LAB_ASYNC_FILE_HPP

#include "io_context.hpp"

#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <fcntl.h>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <uv.h>
#include <array>
#include <filesystem>

namespace AsyncLab
{
    inline const std::error_category& uv_error_category() noexcept
    {
        class UvErrorCategory final : public std::error_category
        {
        public:
            const char* name() const noexcept override { return "libuv"; }
            std::string message(int error) const override { return uv_strerror(error); }
        };
        static const UvErrorCategory category;
        return category;
    }

    inline std::error_code make_uv_error_code(int error) noexcept
    {
        return {error, uv_error_category()};
    }

    class FileOpenAwaitable;
    class FileReadAwaitable;

    class AsyncFile
    {
    public:
        AsyncFile(const AsyncFile&) = delete;
        AsyncFile& operator=(const AsyncFile&) = delete;

        AsyncFile(AsyncFile&& other) noexcept
            : context_(other.context_), file_(std::exchange(other.file_, -1))
        {
        }

        AsyncFile& operator=(AsyncFile&& other) noexcept
        {
            if (this != &other)
            {
                close_or_terminate();
                context_ = other.context_;
                file_ = std::exchange(other.file_, -1);
            }
            return *this;
        }

        ~AsyncFile() { close_or_terminate(); }

        void close()
        {
            const int error = close_file();
            if (error < 0)
                throw std::runtime_error(uv_strerror(error));
        }

    private:
        friend class FileOpenAwaitable;
        friend class FileReadAwaitable;

        AsyncFile(IoContext& context, uv_file file) noexcept : context_(&context), file_(file) { }

        int close_file() noexcept
        {
            if (file_ == -1)
                return 0;
            uv_fs_t request{};
            const int result = uv_fs_close(nullptr, &request, std::exchange(file_, -1), nullptr);
            uv_fs_req_cleanup(&request);
            return result;
        }

        void close_or_terminate() noexcept
        {
            if (close_file() < 0)
                std::terminate();
        }

        IoContext* context_;
        uv_file file_;
    };

    namespace detail
    {
        struct FileRequest
        {
            uv_fs_t request_{};
            std::coroutine_handle<> continuation_{};
            std::int64_t result_ = 0;

            FileRequest() { request_.data = this; }
            FileRequest(const FileRequest&) = delete;
            FileRequest& operator=(const FileRequest&) = delete;

            static void complete(uv_fs_t* request)
            {
                auto& state = *static_cast<FileRequest*>(request->data);
                state.result_ = request->result;
                uv_fs_req_cleanup(request);
                state.continuation_.resume();
            }

            bool submitted(int result)
            {
                if (result >= 0)
                    return true;
                result_ = result;
                uv_fs_req_cleanup(&request_);
                return false;
            }

            void throw_if_failed() const
            {
                if (result_ < 0)
                    throw std::runtime_error(uv_strerror(static_cast<int>(result_)));
            }
        };
    } // namespace detail

    class FileOpenAwaitable
    {
    public:
        FileOpenAwaitable(IoContext& context, std::filesystem::path path)
            : context_(context), path_(std::move(path))
        {
            if (path_.u8string().find('\0') != std::string::npos)
                throw std::invalid_argument("File path contains a null character");
        }

        bool await_ready() const noexcept { return false; }

        bool await_suspend(std::coroutine_handle<> continuation)
        {
            request_.continuation_ = continuation;
            const int result = uv_fs_open(context_.get_native_handle(), &request_.request_,
                path_.string().c_str(), O_RDONLY, 0, detail::FileRequest::complete);
            return request_.submitted(result);
        }

        AsyncFile await_resume()
        {
            request_.throw_if_failed();
            return AsyncFile{context_, static_cast<uv_file>(request_.result_)};
        }

    private:
        IoContext& context_;
        std::filesystem::path path_;
        detail::FileRequest request_;
    };

    class FileReadAwaitable
    {
    public:
        FileReadAwaitable(AsyncFile& file, std::span<char> buffer, std::int64_t offset)
            : file_(file), buffer_(buffer), offset_(offset)
        {
        }

        bool await_ready() const noexcept { return false; }

        bool await_suspend(std::coroutine_handle<> continuation)
        {
            if (file_.file_ == -1)
                request_.result_ = UV_EBADF;
            else if (offset_ < -1)
                request_.result_ = UV_EINVAL;
            else if (buffer_.size() > (std::numeric_limits<unsigned int>::max)())
                request_.result_ = UV_E2BIG;
            if (request_.result_ < 0)
                return false;
            if (buffer_.empty())
                return false;

            request_.continuation_ = continuation;
            uv_buf_t buffer = uv_buf_init(buffer_.data(), static_cast<unsigned int>(buffer_.size()));
            const int result = uv_fs_read(file_.context_->get_native_handle(), &request_.request_,
                file_.file_, &buffer, 1, offset_, detail::FileRequest::complete);
            return request_.submitted(result);
        }

        std::pair<std::error_code, std::size_t> await_resume() const
        {
            if (request_.result_ < 0)
                return {make_uv_error_code(static_cast<int>(request_.result_)), 0};
            if (request_.result_ == 0 && !buffer_.empty())
                return {make_uv_error_code(UV_EOF), 0};
            return {{}, static_cast<std::size_t>(request_.result_)};
        }

    private:
        AsyncFile& file_;
        std::span<char> buffer_;
        std::int64_t offset_;
        detail::FileRequest request_;
    };

    inline FileOpenAwaitable async_open_file(IoContext& context, std::filesystem::path path)
    {
        return FileOpenAwaitable{context, std::move(path)};
    }

    inline FileReadAwaitable async_read(AsyncFile& file, std::span<char> buffer, std::int64_t offset = -1)
    {
        return FileReadAwaitable{file, buffer, offset};
    }

    inline Task<std::string> read_to_string(IoContext& io, const std::filesystem::path& path)
    {
        co_await io.switch_to();

        auto file = co_await async_open_file(io, path);

        std::array<char, 4096> buffer{};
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

} // namespace AsyncLab

#endif // ASYNC_LAB_ASYNC_FILE_HPP
