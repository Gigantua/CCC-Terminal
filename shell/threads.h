#pragma once
// os::Thread: a std::thread look-alike that runs its function on a pooled thread. A thread whose function returns
// parks and takes the next one, so programs and tabs that come and go do not create a thread each time.
// The reason is Windows XP: there the static C runtime cannot free its per-thread data when a thread ends (no fiber
// local storage), so every ended thread leaks. The same code runs on every platform.
#include <cassert>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace os {

class ThreadPool {
public:
    // A job's end, shared by the pool and the Thread that started it.
    struct Done {
        std::mutex m;
        std::condition_variable cv;
        bool ended = false;
        void wait() {
            std::unique_lock<std::mutex> l(m);
            cv.wait(l, [this] { return ended; });
        }
        void set() {
            std::lock_guard<std::mutex> l(m);
            ended = true;
            cv.notify_all();
        }
    };

    std::shared_ptr<Done> run(std::function<void()> job) {
        auto done = std::make_shared<Done>();
        std::unique_lock<std::mutex> l(m);
        if (!parked.empty()) {
            Worker* w = parked.back();
            parked.pop_back();
            w->job = std::move(job);
            w->done = done;
            l.unlock();
            w->wake.notify_one();
            return done;
        }
        l.unlock();
        auto* w = new Worker;
        w->job = std::move(job);
        w->done = done;
        // Detached: the pool lives as long as the process, and the parked threads end with it.
        std::thread([this, w] { serve(w); }).detach();
        return done;
    }

    static ThreadPool& instance();

private:
    struct Worker {
        std::function<void()> job;
        std::shared_ptr<Done> done;
        std::condition_variable wake;
    };

    // More threads than this parked at once end instead of waiting.
    static constexpr size_t MAX_PARKED = 16;

    std::mutex m;
    std::vector<Worker*> parked;

    void serve(Worker* w) {
        for (;;) {
            std::function<void()> job = std::move(w->job);
            std::shared_ptr<Done> done = std::move(w->done);
            w->job = nullptr;
            job();
            job = nullptr;
            done->set();
            done.reset();
            std::unique_lock<std::mutex> l(m);
            if (parked.size() >= MAX_PARKED) break;
            parked.push_back(w);
            w->wake.wait(l, [w] { return w->job != nullptr; });
        }
        delete w;
    }
};

// Made before main runs (on one thread), and never destroyed: parked threads may still use it at exit.
inline ThreadPool* const threadPool = new ThreadPool;
inline ThreadPool& ThreadPool::instance() { return *threadPool; }

class Thread {
public:
    Thread() = default;
    template <class F, class = std::enable_if_t<!std::is_same<std::decay_t<F>, Thread>::value>>
    explicit Thread(F&& f) : done(ThreadPool::instance().run(std::function<void()>(std::forward<F>(f)))) {}
    Thread(Thread&& o) noexcept : done(std::move(o.done)) {}
    Thread& operator=(Thread&& o) noexcept {
        assert(!done && "a running Thread is overwritten: join or detach it first");
        done = std::move(o.done);
        return *this;
    }
    Thread(const Thread&) = delete;
    Thread& operator=(const Thread&) = delete;
    // std::thread ends the program when a running thread is destroyed; this asserts in debug builds and lets it go
    // otherwise. Detach explicitly what is meant to run on.
    ~Thread() { assert(!done && "a running Thread is destroyed: join or detach it first"); }

    bool joinable() const { return done != nullptr; }
    void join() {
        if (done) done->wait();
        done.reset();
    }
    void detach() { done.reset(); }

private:
    std::shared_ptr<ThreadPool::Done> done;
};

}
