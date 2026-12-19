#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "../shell/threads.h"
#include "gpu_vulkan.h"
#include "pacing.h"

// The watchdog between the render loop and the GPU. A call into a broken driver may never return and cannot be cancelled,
// so every Vulkan call runs on a thread of its own, and the render thread waits for it only so long. Past the limit it
// abandons that thread with all its Vulkan objects, the CPU draws, and later a new thread tries a new context.

// One GPU context and the thread that alone calls Vulkan for it. Shared by both sides: either may outlive the other.
class GpuThread {
public:
    using Job = std::function<void*(Gpu&)>;
    using Start = std::function<bool(Gpu&)>;
    enum class State { STARTING, READY, ENDED };

    static std::shared_ptr<GpuThread> launch(const Start& start) {
        auto self = std::make_shared<GpuThread>();
        os::Thread([self, start] { self->run(start); }).detach();
        return self;
    }

    // Runs a job on the GPU's thread; false if it has not returned within the limit. The job may still run after that,
    // so it owns what it uses.
    bool call(Job next, std::chrono::milliseconds limit, void*& result) {
        std::unique_lock<std::mutex> l(m);
        job = std::move(next);
        done = false;
        changed.notify_all();
        if (!changed.wait_for(l, limit, [&] { return done; })) return false;
        result = answer;
        return true;
    }

    // The thread frees the context and ends, as soon as the call it is in returns.
    void close() {
        std::lock_guard<std::mutex> l(m);
        closed = true;
        changed.notify_all();
    }

    bool waitEnded(std::chrono::steady_clock::time_point until) {
        std::unique_lock<std::mutex> l(m);
        return changed.wait_until(l, until, [&] { return state == State::ENDED; });
    }

    // The Vulkan function the thread is in, or null.
    const char* vulkanFunction() const { return inCall; }
    State now() { std::lock_guard<std::mutex> l(m); return state; }
    bool isClosed() { std::lock_guard<std::mutex> l(m); return closed; }
    // Valid from READY until close(); the caller may read it only while no job runs.
    Gpu& context() { return *gpu; }

private:
    std::mutex m;
    std::condition_variable changed;
    Job job;
    void* answer = nullptr;
    bool done = false, closed = false;
    State state = State::STARTING;
    std::unique_ptr<Gpu> gpu;
    std::atomic<const char*> inCall{ nullptr };

    void run(const Start& start) {
        vulkanCall = &inCall;
        gpu = std::make_unique<Gpu>();
        if (start(*gpu)) {
            set(State::READY);
            serve();
        }
        gpu.reset();
        vulkanCall = nullptr;
        set(State::ENDED);
    }

    void set(State s) {
        {
            std::lock_guard<std::mutex> l(m);
            state = s;
            changed.notify_all();
        }
        wakeFrame();
    }

    void serve() {
        std::unique_lock<std::mutex> l(m);
        for (;;) {
            changed.wait(l, [&] { return closed || job; });
            if (closed) return;
            Job current = std::exchange(job, nullptr);
            l.unlock();
            void* r = current(*gpu);
            l.lock();
            answer = r;
            done = true;
            changed.notify_all();
        }
    }
};

// The GPU as the render loop sees it. A call past its limit makes it lost() for good. Mapped memory (the atlas, the slots)
// stays valid until this object is destroyed, also when it is lost: only then may the thread free the context.
class GuardedGpu : public Renderer {
public:
    static constexpr std::chrono::milliseconds CALL_LIMIT{ 150 };
    // The first frame of a context may still compile shaders in the driver. A limit that a healthy GPU misses here would
    // keep it from ever taking over.
    static constexpr std::chrono::milliseconds FIRST_FRAME_LIMIT{ 500 };
    // --shot waits for the frame and writes a file.
    static constexpr std::chrono::milliseconds SHOT_LIMIT{ 2000 };

    explicit GuardedGpu(std::shared_ptr<GpuThread> t) : thread(std::move(t)), texels(thread->context().atlas()) {}
    ~GuardedGpu() override { thread->close(); }

    void* upload(Slot slot, size_t bytes) override {
        return run("upload", CALL_LIMIT, [=](Gpu& g) { return g.upload(slot, bytes); });
    }
    std::unordered_map<uint64_t, uint32_t>& resident(Slot slot) override {
        if (!stuck) return thread->context().resident(slot);
        unused.clear();
        return unused;
    }
    uint32_t* atlas() const override { return texels; }
    void resize(uint32_t w, uint32_t h) override { if (!stuck) thread->context().resize(w, h); }
    void beginFrame() override {
        run("beginFrame", CALL_LIMIT, [](Gpu& g) { g.beginFrame(); return nullptr; });
    }
    void draw(const GpuConstants& k, bool vsync, const std::string& shot = std::string()) override {
        run("draw", !shot.empty() ? SHOT_LIMIT : presented() ? CALL_LIMIT : FIRST_FRAME_LIMIT,
            [=](Gpu& g) { g.draw(k, vsync, shot); return nullptr; });
    }
    void waitIdle() override {
        run("waitIdle", CALL_LIMIT, [](Gpu& g) { g.waitIdle(); return nullptr; });
    }
    bool lost() const override { return stuck || thread->context().lost(); }
    bool pacesItself() const override { return !stuck && thread->context().pacesItself(); }
    bool gpu() const override { return true; }
    bool presented() const override { return !stuck && thread->context().presented(); }

private:
    std::shared_ptr<GpuThread> thread;
    uint32_t* texels;
    bool stuck = false;
    std::unordered_map<uint64_t, uint32_t> unused;

    void* run(const char* what, std::chrono::milliseconds limit, GpuThread::Job job) {
        void* result = nullptr;
        if (stuck || thread->call(std::move(job), limit, result)) return result;
        stuck = true;
        const char* function = thread->vulkanFunction();
        trace((std::string("gpu watchdog: ") + (function ? function : what) + " did not return in " + std::to_string(limit.count()) + " ms").c_str());
        return nullptr;
    }
};

// Starts GPU contexts in the background while the CPU draws, and again some time after one was lost. Render thread only,
// except allEnded().
class GpuSupervisor {
public:
    // Not constant for the test only.
    double retrySeconds = 30, startLimitSeconds = 10;
    // Threads the driver never gave back. Each keeps its memory, so there is an end to it: then the CPU draws for good,
    // unless one of them returns.
    static constexpr size_t MAX_STUCK = 3;

    explicit GpuSupervisor(GpuThread::Start s) : start(std::move(s)) {}

    void begin() { dueAt = secondsNow(); }

    // The GPU in use was lost and is destroyed.
    void lost() { dueAt = secondsNow() + retrySeconds; }

    // A GPU that is ready to draw, or nothing.
    std::unique_ptr<Renderer> poll() {
        double now = secondsNow();
        if (starting) {
            GpuThread::State state = starting->now();
            if (state == GpuThread::State::READY) {
                worked = true;
                dueAt = NEVER;
                return std::make_unique<GuardedGpu>(std::exchange(starting, nullptr));
            }
            if (state == GpuThread::State::ENDED) {
                trace("no gpu: the CPU keeps drawing");
                starting.reset();
                // A PC without a usable GPU is not asked again; one whose GPU has worked is.
                dueAt = worked ? now + retrySeconds : NEVER;
            }
            else if (now >= dueAt) {
                const char* function = starting->vulkanFunction();
                trace((std::string("gpu watchdog: the driver does not start, in ") + (function ? function : "no Vulkan function")).c_str());
                worked = true;
                std::exchange(starting, nullptr)->close();
                dueAt = now + retrySeconds;
            }
        }
        for (size_t i = threads.size(); i-- > 0;)
            if (threads[i]->now() == GpuThread::State::ENDED) {
                repaint = true;
                threads.erase(threads.begin() + (std::ptrdiff_t)i);
            }
        if (!starting && now >= dueAt) {
            if (threads.size() >= MAX_STUCK) dueAt = now + retrySeconds;
            else {
                trace("gpu: starting");
                starting = GpuThread::launch(start);
                threads.push_back(starting);
                dueAt = now + startLimitSeconds;
            }
        }
        return nullptr;
    }

    // An abandoned thread ended: its last call may have put an old frame on the window.
    bool takeRepaint() { return std::exchange(repaint, false); }

    unsigned waitMs() const {
        if (dueAt == NEVER) return NO_LIMIT;
        return (unsigned)(std::max)(0.0, std::ceil((dueAt - secondsNow()) * 1000)) + 1;
    }

    // Ends every context. The render loop's own GPU is still open here and is not used afterwards; a context closed
    // already was abandoned and is hardly waited for.
    void finish(std::chrono::milliseconds limit = std::chrono::milliseconds(2500)) {
        bool stuck = false;
        for (auto& t : threads) stuck |= t->isClosed();
        for (auto& t : threads) t->close();
        auto until = std::chrono::steady_clock::now() + (stuck ? (std::min)(limit, std::chrono::milliseconds(200)) : limit);
        for (auto& t : threads) t->waitEnded(until);
    }

    // After the render thread ended: false if the driver still holds a thread.
    bool allEnded() {
        for (auto& t : threads) if (t->now() != GpuThread::State::ENDED) return false;
        return true;
    }

private:
    static constexpr double NEVER = 1e300;
    GpuThread::Start start;
    std::shared_ptr<GpuThread> starting;
    std::vector<std::shared_ptr<GpuThread>> threads;
    double dueAt = NEVER;
    bool worked = false, repaint = false;
};
