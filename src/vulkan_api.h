#pragma once
// Every Vulkan call goes through a table loaded at run time, so ccc starts, and draws on the CPU, without any Vulkan
// library, and loads the GPU's drivers in the background.
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>
#include "../shell/trace.h"
#ifdef _WIN32
#include "../shell/win_compat.h"
#else
#include <dlfcn.h>
#endif

#ifdef __APPLE__
// MoltenVK is linked statically: its entry point is in the executable.
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char* name);
#endif

// Every Vulkan function ccc calls. The lists are also the watchdog's: each function is loaded behind WatchedCall and runs on
// a GPU thread (gpu_guard.h) that the render thread waits for only so long. One that is not here cannot be called, and
// tests/gpu_watchdog.cpp hangs each of them in turn.
#define CCC_VULKAN_GLOBAL(X) X(vkCreateInstance) X(vkEnumerateInstanceExtensionProperties)

#define CCC_VULKAN_INSTANCE(X)                                                                                                  \
    X(vkAcquireNextImageKHR) X(vkAllocateCommandBuffers) X(vkAllocateDescriptorSets) X(vkAllocateMemory)                       \
    X(vkBeginCommandBuffer) X(vkBindBufferMemory) X(vkCmdBeginRenderPass) X(vkCmdBindDescriptorSets)      \
    X(vkCmdBindPipeline) X(vkCmdCopyImageToBuffer) X(vkCmdDraw) X(vkCmdEndRenderPass) X(vkCmdPipelineBarrier)                  \
    X(vkCmdSetScissor) X(vkCmdSetViewport) X(vkCreateBuffer) X(vkCreateCommandPool) X(vkCreateDescriptorPool)                  \
    X(vkCreateDescriptorSetLayout) X(vkCreateDevice) X(vkCreateFence) X(vkCreateFramebuffer) X(vkCreateGraphicsPipelines)      \
    X(vkCreateImageView) X(vkCreatePipelineCache) X(vkCreatePipelineLayout) X(vkCreateRenderPass)             \
    X(vkCreateSemaphore) X(vkCreateShaderModule) X(vkCreateSwapchainKHR) X(vkDestroyBuffer) X(vkDestroyCommandPool)            \
    X(vkDestroyDescriptorPool) X(vkDestroyDescriptorSetLayout) X(vkDestroyDevice) X(vkDestroyFence) X(vkDestroyFramebuffer)    \
    X(vkDestroyImageView) X(vkDestroyInstance) X(vkDestroyPipeline) X(vkDestroyPipelineCache)                \
    X(vkDestroyPipelineLayout) X(vkDestroyRenderPass) X(vkDestroySemaphore) X(vkDestroyShaderModule) X(vkDestroySurfaceKHR)    \
    X(vkDestroySwapchainKHR) X(vkDeviceWaitIdle) X(vkEndCommandBuffer) X(vkEnumerateDeviceExtensionProperties)                 \
    X(vkEnumeratePhysicalDevices) X(vkFreeMemory) X(vkGetBufferMemoryRequirements) X(vkGetDeviceQueue)                         \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceProperties)                    \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)                                   \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR) X(vkGetPhysicalDeviceSurfacePresentModesKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR) \
    X(vkGetPipelineCacheData) X(vkGetSwapchainImagesKHR) X(vkMapMemory) X(vkQueuePresentKHR) X(vkQueueSubmit)                  \
    X(vkResetCommandBuffer) X(vkResetFences) X(vkUpdateDescriptorSets) X(vkWaitForFences)

// The system's Vulkan loader, which finds the GPU's drivers.
struct VulkanLibrary {
    PFN_vkGetInstanceProcAddr getProc = nullptr;
    std::string path;

    explicit operator bool() const { return getProc != nullptr; }

    static VulkanLibrary system() {
#ifdef __APPLE__
        VulkanLibrary l;
        l.getProc = vkGetInstanceProcAddr;
        l.path = "MoltenVK";
        return l;
#elif defined(_WIN32)
        return open("vulkan-1.dll");
#else
        VulkanLibrary l = open("libvulkan.so.1");
        return l ? l : open("libvulkan.so");
#endif
    }

private:
    static VulkanLibrary open(const std::string& file) {
        VulkanLibrary l;
        l.path = file;
#ifdef _WIN32
        // From System32 only: a vulkan-1.dll in the current folder or on PATH would otherwise be loaded, on a PC
        // without a Vulkan runtime too. CCC_FORCE_XP_PATHS: no Vulkan, as on Windows XP.
        HMODULE h = winx::forceXp() ? nullptr : winx::systemLibrary(std::filesystem::path(file).wstring().c_str());
        auto sym = [&](const char* name) { return h ? reinterpret_cast<void*>(GetProcAddress(h, name)) : nullptr; };
#else
        void* h = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
        auto sym = [&](const char* name) { return h ? dlsym(h, name) : nullptr; };
#endif
        // The library stays loaded for the life of the process: Vulkan objects may outlive any one user of it.
        l.getProc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(sym("vkGetInstanceProcAddr"));
        return l;
    }
};

// A broken driver, simulated: the n-th call of one Vulkan function hangs. CCC_GPU_FAULT=<function>:<n>[+][:<ms>], with +
// every call from the n-th on, for ms milliseconds or without ms forever. vkQueueSubmit:200 hangs in the 200th frame.
class VulkanFault {
public:
    static VulkanFault& get() {
        static VulkanFault f;
        return f;
    }

    // The name must outlive the fault.
    void arm(const char* function, long nth, bool every = false, long ms = -1) {
        release();
        name = function;
        from = nth;
        repeat = every;
        duration = ms;
        calls = hits = 0;
        armed = true;
    }

    // No more hangs, and the calls that hang now return.
    void release() {
        armed = false;
        while (hanging) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    long fired() const { return hits; }

    void pass(const char* function) {
        if (!armed || std::strcmp(name, function) != 0) return;
        long n = ++calls;
        if (repeat ? n < from : n != from) return;
        ++hanging;
        ++hits;
        trace((std::string("gpu fault: ") + function + " hangs").c_str());
        auto begun = std::chrono::steady_clock::now();
        while (armed && (duration < 0 || std::chrono::steady_clock::now() - begun < std::chrono::milliseconds(duration)))
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        --hanging;
    }

private:
    const char* name = "";
    std::string given;
    long from = 0, duration = -1;
    bool repeat = false;
    std::atomic<bool> armed{ false };
    std::atomic<long> calls{ 0 }, hits{ 0 }, hanging{ 0 };

    VulkanFault() {
        const char* v = std::getenv("CCC_GPU_FAULT");
        const char* colon = v ? std::strchr(v, ':') : nullptr;
        if (!colon) return;
        given.assign(v, colon);
        char* end = nullptr;
        long nth = std::strtol(colon + 1, &end, 10);
        bool every = *end == '+';
        if (every) ++end;
        arm(given.c_str(), nth, every, *end == ':' ? std::strtol(end + 1, nullptr, 10) : -1);
    }
};

// Where this thread notes the Vulkan function it is in, so the watchdog can name the one that hangs.
inline thread_local std::atomic<const char*>* vulkanCall = nullptr;

// Stands before one function of the lists above. Tag makes it unique: functions may share a signature.
template <class Tag, class F> struct WatchedCall;
template <class Tag, class R, class... A> struct WatchedCall<Tag, R(VKAPI_PTR*)(A...)> {
    static inline std::atomic<R(VKAPI_PTR*)(A...)> real{ nullptr };
    struct Note {
        Note() { if (vulkanCall) *vulkanCall = Tag::text(); }
        ~Note() { if (vulkanCall) *vulkanCall = nullptr; }
    };
    static R VKAPI_CALL call(A... a) {
        Note note;
        VulkanFault::get().pass(Tag::text());
        return real.load(std::memory_order_relaxed)(a...);
    }
};

template <class Tag, class F> F watched(F f) {
    if (!f) return nullptr;
    WatchedCall<Tag, F>::real = f;
    return WatchedCall<Tag, F>::call;
}

// The functions one Gpu calls, loaded from its library. Members carry the API's names, so calls read as usual.
struct VulkanApi {
#define CCC_VULKAN_MEMBER(name)                                          \
    struct Tag_##name { static const char* text() { return #name; } }; \
    PFN_##name name = nullptr;
    CCC_VULKAN_GLOBAL(CCC_VULKAN_MEMBER)
    CCC_VULKAN_INSTANCE(CCC_VULKAN_MEMBER)
#undef CCC_VULKAN_MEMBER
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;

    bool loadGlobal(PFN_vkGetInstanceProcAddr getProc) {
        vkGetInstanceProcAddr = getProc;
        if (!getProc) return false;
#define CCC_VULKAN_LOAD(name) name = watched<Tag_##name>(reinterpret_cast<PFN_##name>(getProc(VK_NULL_HANDLE, #name)));
        CCC_VULKAN_GLOBAL(CCC_VULKAN_LOAD)
#undef CCC_VULKAN_LOAD
        return vkCreateInstance && vkEnumerateInstanceExtensionProperties;
    }

    bool loadInstance(VkInstance instance) {
#define CCC_VULKAN_LOAD(name) name = watched<Tag_##name>(reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(instance, #name)));
        CCC_VULKAN_INSTANCE(CCC_VULKAN_LOAD)
#undef CCC_VULKAN_LOAD
        return vkCreateDevice && vkQueueSubmit && vkCreateGraphicsPipelines && vkCreateSwapchainKHR;
    }
};
