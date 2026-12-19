// The GPU watchdog (src/gpu_guard.h) against a fake Vulkan driver: no window and no GPU. Hangs every function of the
// lists in src/vulkan_api.h in turn, at its first call and again after the first frame is on screen. Each time the render
// side must get control back within its limit, a new context must take over while the old thread still hangs, and
// quitting must not wait for it. Run with tests\gpu_watchdog.cmd or sh tests/gpu_watchdog.sh.
#include "../shell/thunks9x.h"
#include "../src/gpu_guard.h"
#include <cstdio>

namespace fake {

template <class H> H handle() {
    static std::atomic<uintptr_t> next{ 0x1000 };
    return (H)(next += 16);
}

// What most functions do: succeed, and make a handle where the last parameter asks for one.
template <class T> void fill(T) {}
#define HANDLE(T) inline void fill(T* p) { if (p) *p = handle<T>(); }
HANDLE(VkInstance) HANDLE(VkDevice) HANDLE(VkQueue) HANDLE(VkCommandBuffer) HANDLE(VkBuffer) HANDLE(VkDeviceMemory) HANDLE(VkFence)
HANDLE(VkSemaphore) HANDLE(VkSwapchainKHR) HANDLE(VkImageView) HANDLE(VkFramebuffer) HANDLE(VkRenderPass) HANDLE(VkPipeline)
HANDLE(VkPipelineLayout) HANDLE(VkPipelineCache) HANDLE(VkDescriptorSetLayout) HANDLE(VkDescriptorPool) HANDLE(VkDescriptorSet)
HANDLE(VkCommandPool) HANDLE(VkShaderModule)
#undef HANDLE

template <class T> T last(T t) { return t; }
template <class T, class... More> auto last(T, More... more) { return last(more...); }

template <class F> struct Plain;
template <class R, class... A> struct Plain<R(VKAPI_PTR*)(A...)> {
    static R VKAPI_CALL call(A... a) {
        fill(last(a...));
        return R();
    }
};

template <class T> VkResult one(uint32_t* n, T* out, T value) {
    if (out && *n) *out = value;
    *n = 1;
    return VK_SUCCESS;
}

VkResult VKAPI_CALL noExtensions(const char*, uint32_t* n, VkExtensionProperties*) { *n = 0; return VK_SUCCESS; }
VkResult VKAPI_CALL noDeviceExtensions(VkPhysicalDevice, const char*, uint32_t* n, VkExtensionProperties*) { *n = 0; return VK_SUCCESS; }
VkResult VKAPI_CALL devices(VkInstance, uint32_t* n, VkPhysicalDevice* out) { return one(n, out, (VkPhysicalDevice)(uintptr_t)16); }
void VKAPI_CALL families(VkPhysicalDevice, uint32_t* n, VkQueueFamilyProperties* out) { one(n, out, { VK_QUEUE_GRAPHICS_BIT, 1, 0, {} }); }
void VKAPI_CALL properties(VkPhysicalDevice, VkPhysicalDeviceProperties* p) { *p = {}; p->deviceType = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU; }
VkResult VKAPI_CALL supported(VkPhysicalDevice, uint32_t, VkSurfaceKHR, VkBool32* yes) { *yes = VK_TRUE; return VK_SUCCESS; }
VkResult VKAPI_CALL formats(VkPhysicalDevice, VkSurfaceKHR, uint32_t* n, VkSurfaceFormatKHR* out) {
    return one(n, out, { VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR });
}
VkResult VKAPI_CALL modes(VkPhysicalDevice, VkSurfaceKHR, uint32_t* n, VkPresentModeKHR* out) { return one(n, out, VK_PRESENT_MODE_FIFO_KHR); }
VkResult VKAPI_CALL capabilities(VkPhysicalDevice, VkSurfaceKHR, VkSurfaceCapabilitiesKHR* c) {
    *c = {};
    c->minImageCount = 1;
    c->currentExtent = { UINT32_MAX, UINT32_MAX };
    c->minImageExtent = { 1, 1 };
    c->maxImageExtent = { 4096, 4096 };
    return VK_SUCCESS;
}
void VKAPI_CALL memoryTypes(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* p) {
    *p = {};
    p->memoryTypeCount = 1;
    p->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
}
void VKAPI_CALL requirements(VkDevice, VkBuffer, VkMemoryRequirements* r) { *r = { 16, 16, 1 }; }
// All buffers share this memory: nobody reads it back but --shot, which writes whatever is there.
VkResult VKAPI_CALL map(VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, VkMemoryMapFlags, void** p) {
    static std::vector<uint32_t> memory(Renderer::ATLAS_BYTES / 4);
    *p = memory.data();
    return VK_SUCCESS;
}
VkResult VKAPI_CALL images(VkDevice, VkSwapchainKHR, uint32_t* n, VkImage* out) { return one(n, out, (VkImage)(uintptr_t)16); }
VkResult VKAPI_CALL acquire(VkDevice, VkSwapchainKHR, uint64_t, VkSemaphore, VkFence, uint32_t* i) { *i = 0; return VK_SUCCESS; }
VkResult VKAPI_CALL cacheData(VkDevice, VkPipelineCache, size_t* n, void*) { *n = 0; return VK_SUCCESS; }

PFN_vkVoidFunction VKAPI_CALL getProc(VkInstance, const char* name) {
#define SPECIAL(vk, f) if (!std::strcmp(name, #vk)) { PFN_##vk p = f; return reinterpret_cast<PFN_vkVoidFunction>(p); }
    SPECIAL(vkEnumerateInstanceExtensionProperties, noExtensions)
    SPECIAL(vkEnumerateDeviceExtensionProperties, noDeviceExtensions)
    SPECIAL(vkEnumeratePhysicalDevices, devices)
    SPECIAL(vkGetPhysicalDeviceQueueFamilyProperties, families)
    SPECIAL(vkGetPhysicalDeviceProperties, properties)
    SPECIAL(vkGetPhysicalDeviceSurfaceSupportKHR, supported)
    SPECIAL(vkGetPhysicalDeviceSurfaceFormatsKHR, formats)
    SPECIAL(vkGetPhysicalDeviceSurfacePresentModesKHR, modes)
    SPECIAL(vkGetPhysicalDeviceSurfaceCapabilitiesKHR, capabilities)
    SPECIAL(vkGetPhysicalDeviceMemoryProperties, memoryTypes)
    SPECIAL(vkGetBufferMemoryRequirements, requirements)
    SPECIAL(vkMapMemory, map)
    SPECIAL(vkGetSwapchainImagesKHR, images)
    SPECIAL(vkAcquireNextImageKHR, acquire)
    SPECIAL(vkGetPipelineCacheData, cacheData)
#define PLAIN(vk) SPECIAL(vk, Plain<PFN_##vk>::call)
    CCC_VULKAN_GLOBAL(PLAIN)
    CCC_VULKAN_INSTANCE(PLAIN)
    return nullptr;
}

VkSurfaceKHR surface(VkInstance, PFN_vkGetInstanceProcAddr, void*, const char*) { return handle<VkSurfaceKHR>(); }

}

static bool startFake(Gpu& g) {
    VulkanLibrary library;
    library.getProc = fake::getProc;
    // A cache file that cannot be made: the pipeline cache is asked for its data, and nothing is written.
    return g.start(library, {}, "no-such-folder/pipeline.bin", true) && g.attach(fake::surface, nullptr, 64, 64);
}

constexpr double SLACK = 0.1;

struct Case {
    const char* function;
    const std::string shotFile;
    std::string error;

    void expect(bool ok, const std::string& what) { if (!ok && error.empty()) error = what; }

    // The render thread's work of one step: how long it was held up must stay within the limit.
    template <class F> void timed(const char* what, std::chrono::milliseconds limit, F f) {
        double t = secondsNow();
        f();
        t = secondsNow() - t;
        expect(t < limit.count() / 1000.0 + SLACK, std::string(what) + " held the render thread for " + std::to_string((int)(t * 1000)) + " ms");
    }

    // afterFrame: the fault comes after the first frame is on screen. Returns whether the function was called at all.
    bool run(bool afterFrame) {
        VulkanFault& fault = VulkanFault::get();
        GpuSupervisor gpus(startFake);
        gpus.retrySeconds = 0.1;
        gpus.startLimitSeconds = 0.3;
        std::unique_ptr<Renderer> gpu;
        if (!afterFrame) fault.arm(function, 1);
        gpus.begin();
        int contexts = 0, frames = 0;
        double end = secondsNow() + 10;
        // Until 6 frames came from one context, with all that a window does: first frame, upload, resize, shot.
        while (frames < 6 && secondsNow() < end) {
            timed("poll", std::chrono::milliseconds(0), [&] {
                if (gpu && gpu->lost()) { gpu.reset(); gpus.lost(); }
                if (auto next = gpus.poll()) { gpu = std::move(next); ++contexts; frames = 0; }
            });
            if (!gpu) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); continue; }
            if (afterFrame && frames == 1 && contexts == 1) fault.arm(function, 1);
            GpuConstants k = {};
            uint32_t side = frames >= 3 ? 96 : 64;
            bool shot = frames == 4;
            auto drawLimit = shot ? GuardedGpu::SHOT_LIMIT : gpu->presented() ? GuardedGpu::CALL_LIMIT : GuardedGpu::FIRST_FRAME_LIMIT;
            timed("resize", std::chrono::milliseconds(0), [&] { gpu->resize(side, side); });
            timed("beginFrame", GuardedGpu::CALL_LIMIT, [&] { gpu->beginFrame(); });
            timed("upload", GuardedGpu::CALL_LIMIT, [&] { gpu->cells((size_t)64 << frames); });
            timed("draw", drawLimit, [&] { gpu->draw(k, true, shot ? shotFile : std::string()); });
            timed("waitIdle", GuardedGpu::CALL_LIMIT, [&] { gpu->waitIdle(); });
            if (!gpu->lost()) ++frames;
        }
        expect(frames == 6, "no new context took over");
        if (fault.fired()) expect(contexts == (afterFrame ? 2 : 1) || contexts == 2, "contexts: " + std::to_string(contexts));
        timed("finish", std::chrono::milliseconds(300), [&] { gpus.finish(std::chrono::milliseconds(300)); });
        bool fired = fault.fired() > 0;
        if (fired) expect(!gpus.allEnded(), "the hanging thread ended by itself");
        gpu.reset();
        // The driver comes back to life: the abandoned thread frees its context and ends.
        fault.release();
        gpus.finish(std::chrono::milliseconds(2000));
        for (int i = 0; i < 2000 && !gpus.allEnded(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        expect(gpus.allEnded(), "the abandoned thread did not end");
        return fired;
    }
};

// Threads that never return are not made without end.
static std::string capTest() {
    VulkanFault& fault = VulkanFault::get();
    GpuSupervisor gpus(startFake);
    gpus.retrySeconds = 0.02;
    gpus.startLimitSeconds = 0.05;
    fault.arm("vkCreateInstance", 1, true);
    gpus.begin();
    for (double end = secondsNow() + 1; secondsNow() < end;) {
        if (gpus.poll()) return "a GPU from a driver that hangs";
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    long made = fault.fired();
    gpus.finish(std::chrono::milliseconds(0));
    fault.release();
    gpus.finish(std::chrono::milliseconds(2000));
    for (int i = 0; i < 2000 && !gpus.allEnded(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (made != (long)GpuSupervisor::MAX_STUCK) return std::to_string(made) + " threads";
    return gpus.allEnded() ? "" : "threads left";
}

// The cases mostly wait for limits, and a process can simulate one fault at a time: without arguments the test runs
// itself in PARTS processes side by side.
constexpr int PARTS = 8;

static int runAll(const std::string& self) {
    std::vector<std::thread> parts;
    std::atomic<int> failed{ 0 };
    for (int i = 0; i < PARTS; ++i)
        parts.emplace_back([&, i] { failed += std::system((self + " " + std::to_string(i)).c_str()) != 0; });
    for (std::thread& t : parts) t.join();
    std::printf(failed ? "FAILED\n" : "all Vulkan functions passed\n");
    return failed != 0;
}

int main(int argc, char** argv) {
    if (argc < 2) return runAll(argv[0]);
    int part = std::atoi(argv[1]);
    std::string shot = std::string(argv[0]) + "." + argv[1] + ".bmp";
#define NAME(vk) #vk,
    const char* functions[] = { CCC_VULKAN_GLOBAL(NAME) CCC_VULKAN_INSTANCE(NAME) };
    int failed = 0;
    auto report = [&](const char* what, const std::string& error) {
        std::printf("%-4s %-45s %s\n", error.empty() ? "ok" : "FAIL", what, error.c_str());
        std::fflush(stdout);
        failed += !error.empty();
    };
    for (size_t i = part; i < std::size(functions); i += PARTS) {
        Case first{ functions[i], shot, {} }, later{ functions[i], shot, {} };
        bool atStart = first.run(false), running = later.run(true);
        report(functions[i], !first.error.empty() ? "first call: " + first.error : !later.error.empty() ? "after the first frame: " + later.error :
                             !atStart && !running ? "never called, so not tested" : "");
    }
    if (part == 0) report("at most 3 stuck threads", capTest());
    std::remove(shot.c_str());
    return failed != 0;
}
