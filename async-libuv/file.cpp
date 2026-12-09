#include <array>
#include <fcntl.h>
#include <iostream>
#include <uv.h>
#include <vector>

namespace
{
    struct FileState
    {
        uv_fs_t request{};
        uv_file file = -1;
        std::array<char, 4096> buffer{};
        bool failed = false;
        const char* path = nullptr;
    };

    void report_error(FileState& state, const char* operation, int error)
    {
        std::cerr << state.path << ": " << operation << ": " << uv_strerror(error) << '\n';
        state.failed = true;
    }

    void on_close(uv_fs_t* request)
    {
        auto& state = *static_cast<FileState*>(request->data);
        if (request->result < 0)
        {
            report_error(state, "uv_fs_close", static_cast<int>(request->result));
        }
        uv_fs_req_cleanup(request);
    }

    void close_file(uv_loop_t& loop, FileState& state)
    {
        state.request.data = &state;
        const int result = uv_fs_close(&loop, &state.request, state.file, on_close);
        if (result < 0)
        {
            report_error(state, "uv_fs_close", result);
            uv_fs_req_cleanup(&state.request);
            const int cleanup_result = uv_fs_close(&loop, &state.request, state.file, nullptr);
            if (cleanup_result < 0)
            {
                report_error(state, "uv_fs_close cleanup", cleanup_result);
            }
            uv_fs_req_cleanup(&state.request);
        }
    }

    void read_file(uv_loop_t& loop, FileState& state);

    void on_read(uv_fs_t* request)
    {
        auto& state = *static_cast<FileState*>(request->data);
        auto& loop = *request->loop;
        const auto bytes_read = request->result;
        if (bytes_read < 0)
        {
            report_error(state, "uv_fs_read", static_cast<int>(bytes_read));
        }
        else if (bytes_read > 0)
        {
            std::cout.write(state.buffer.data(), static_cast<std::streamsize>(bytes_read));
            if (!std::cout)
            {
                std::cerr << "Failed to write file contents to stdout\n";
                state.failed = true;
            }
        }
        uv_fs_req_cleanup(request);

        if (bytes_read > 0 && !state.failed)
        {
            read_file(loop, state);
        }
        else
        {
            close_file(loop, state);
        }
    }

    void read_file(uv_loop_t& loop, FileState& state)
    {
        uv_buf_t buffer = uv_buf_init(state.buffer.data(), static_cast<unsigned int>(state.buffer.size()));
        state.request.data = &state;
        const int result = uv_fs_read(&loop, &state.request, state.file, &buffer, 1, -1, on_read);
        if (result < 0)
        {
            report_error(state, "uv_fs_read", result);
            uv_fs_req_cleanup(&state.request);
            close_file(loop, state);
        }
    }

    void on_open(uv_fs_t* request)
    {
        auto& state = *static_cast<FileState*>(request->data);
        auto& loop = *request->loop;
        const auto result = request->result;
        if (result < 0)
        {
            report_error(state, "uv_fs_open", static_cast<int>(result));
        }
        else
        {
            state.file = static_cast<uv_file>(result);
        }
        uv_fs_req_cleanup(request);

        if (result >= 0)
        {
            read_file(loop, state);
        }
    }

    void open_file(uv_loop_t& loop, FileState& state, const char* path)
    {
        state.path = path;
        state.request.data = &state;
        const int result = uv_fs_open(&loop, &state.request, path, O_RDONLY, 0, on_open);
        if (result < 0)
        {
            report_error(state, "uv_fs_open", result);
            uv_fs_req_cleanup(&state.request);
        }
    }

} // namespace

int main(int argc, char* argv[])
{
    if (argc < 2)
    {
        std::cerr << "Usage: libuv_file <path> [path ...]\n";
        return 1;
    }

    std::vector<FileState> files(static_cast<std::size_t>(argc - 1));
    uv_loop_t loop{};
    const int loop_result = uv_loop_init(&loop);
    if (loop_result < 0)
    {
        std::cerr << "uv_loop_init: " << uv_strerror(loop_result) << '\n';
        return 1;
    }

    for (int i = 1; i < argc; ++i)
    {
        open_file(loop, files[static_cast<std::size_t>(i - 1)], argv[i]);
    }

    uv_run(&loop, UV_RUN_DEFAULT);
    
    bool failed = false;
    for (const auto& file : files)
    {
        failed = failed || file.failed;
    }
    std::cout.flush();
    if (!std::cout)
    {
        std::cerr << "Failed to flush file contents to stdout\n";
        failed = true;
    }
    const int close_result = uv_loop_close(&loop);
    if (close_result < 0)
    {
        std::cerr << "uv_loop_close: " << uv_strerror(close_result) << '\n';
        failed = true;
    }
    return failed ? 1 : 0;
}
