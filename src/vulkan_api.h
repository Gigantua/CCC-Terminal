#pragma once
// Every Vulkan call goes through a table loaded at run time, so ccc starts, and draws on the CPU, without any Vulkan
// library, and loads the GPU's drivers in the background.
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#ifdef __APPLE__
// MoltenVK is linked statically: its entry point is in the executable.
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char* name);
#endif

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
        // without a Vulkan runtime too.
        HMODULE h = LoadLibraryExW(std::filesystem::path(file).wstring().c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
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

// The functions one Gpu calls, loaded from its library. Members carry the API's names, so calls read as usual.
struct VulkanApi {
#define CCC_VULKAN_MEMBER(name) PFN_##name name = nullptr;
    CCC_VULKAN_GLOBAL(CCC_VULKAN_MEMBER)
    CCC_VULKAN_INSTANCE(CCC_VULKAN_MEMBER)
#undef CCC_VULKAN_MEMBER
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;

    bool loadGlobal(PFN_vkGetInstanceProcAddr getProc) {
        vkGetInstanceProcAddr = getProc;
        if (!getProc) return false;
#define CCC_VULKAN_LOAD(name) name = reinterpret_cast<PFN_##name>(getProc(VK_NULL_HANDLE, #name));
        CCC_VULKAN_GLOBAL(CCC_VULKAN_LOAD)
#undef CCC_VULKAN_LOAD
        return vkCreateInstance && vkEnumerateInstanceExtensionProperties;
    }

    bool loadInstance(VkInstance instance) {
#define CCC_VULKAN_LOAD(name) name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(instance, #name));
        CCC_VULKAN_INSTANCE(CCC_VULKAN_LOAD)
#undef CCC_VULKAN_LOAD
        return vkCreateDevice && vkQueueSubmit && vkCreateGraphicsPipelines && vkCreateSwapchainKHR;
    }
};
