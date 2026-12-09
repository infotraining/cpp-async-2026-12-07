#include <uv.h>

#include <iostream>

namespace {

struct TimerState {
    uv_timer_t timer{};
    int ticks = 0;
};

void on_timer(uv_timer_t* timer)
{
    auto& state = *static_cast<TimerState*>(timer->data);
    std::cout << "Timer tick " << ++state.ticks << '\n';
    if (state.ticks == 3) {
        uv_timer_stop(timer);
        uv_close(reinterpret_cast<uv_handle_t*>(timer), nullptr);
    }
}

} // namespace

int main()
{
    uv_loop_t loop{};
    int result = uv_loop_init(&loop);
    if (result < 0) {
        std::cerr << "uv_loop_init: " << uv_strerror(result) << '\n';
        return 1;
    }

    TimerState state;
    result = uv_timer_init(&loop, &state.timer);
    if (result < 0) {
        std::cerr << "uv_timer_init: " << uv_strerror(result) << '\n';
        const int close_result = uv_loop_close(&loop);
        if (close_result < 0) {
            std::cerr << "uv_loop_close: " << uv_strerror(close_result) << '\n';
        }
        return 1;
    }

    state.timer.data = &state;
    result = uv_timer_start(&state.timer, on_timer, 0, 100);
    if (result < 0) {
        std::cerr << "uv_timer_start: " << uv_strerror(result) << '\n';
        uv_close(reinterpret_cast<uv_handle_t*>(&state.timer), nullptr);
    }

    uv_run(&loop, UV_RUN_DEFAULT);
    const int close_result = uv_loop_close(&loop);
    if (close_result < 0) {
        std::cerr << "uv_loop_close: " << uv_strerror(close_result) << '\n';
        return 1;
    }
    return result < 0 ? 1 : 0;
}
