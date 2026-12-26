#pragma once
// The frontend's window work, resumable: starting it runs up to the first frame, and each resume
// takes the queued events and does one frame. Its locals live in the coroutine.
#include <SDL3/SDL.h>

#include <coroutine>
#include <deque>
#include <exception>
#include <utility>

namespace frontend {

class Session {
public:
    struct promise_type {
        bool drawn = false;
        std::exception_ptr error;
        Session get_return_object() { return Session(std::coroutine_handle<promise_type>::from_promise(*this)); }
        std::suspend_never initial_suspend() { return {}; }
        std::suspend_always final_suspend() noexcept { return {}; }
        std::suspend_always yield_value(bool d) { return drawn = d, std::suspend_always{}; }
        void return_void() {}
        void unhandled_exception() { error = std::current_exception(); }
    };
    Session() = default;
    Session(Session &&o) : work(std::exchange(o.work, {})) {}
    Session &operator=(Session &&o) { return std::swap(work, o.work), *this; }
    ~Session() {
        if (work) work.destroy();
    }

    bool running() const { return work && !work.done(); }
    void resume() {
        if (running()) work.resume();
    }
    // whether the last frame drew something; throws what ended the work
    bool result() const {
        if (work && work.done() && work.promise().error) std::rethrow_exception(work.promise().error);
        return running() && work.promise().drawn;
    }

private:
    explicit Session(std::coroutine_handle<promise_type> w) : work(w) {}
    std::coroutine_handle<promise_type> work;
};

inline std::deque<SDL_Event> queued_events;

inline bool next_event(SDL_Event *e) {
    if (queued_events.empty()) return false;
    *e = queued_events.front();
    queued_events.pop_front();
    return true;
}

} // namespace frontend
