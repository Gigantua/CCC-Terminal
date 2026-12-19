#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>
#include "gpu_data.h"

// What the render loop draws with: the GPU (Vulkan) or the CPU (the same pixel shader compiled ahead of time). Each frame
// fills the cells, picture texels and pictures, then draws them with the glyph atlas.
class Renderer {
public:
    static constexpr size_t ATLAS_BYTES = 32 << 20;
    enum Slot { CELLS, TEXELS, PICTURES, SLOTS };

    virtual ~Renderer() = default;

    // Room for a slot's data this frame. Growing a slot loses its contents and what resident() says about them.
    virtual void* upload(Slot slot, size_t bytes) = 0;
    // What the slot already holds, so unchanged pictures are not copied again.
    virtual std::unordered_map<uint64_t, uint32_t>& resident(Slot slot) = 0;
    virtual uint32_t* atlas() const = 0;
    virtual size_t atlasBytes() const { return ATLAS_BYTES; }
    // Makes the atlas larger and keeps its tiles, at a new address; false if it is as large as it gets.
    virtual bool growAtlas() { return false; }
    virtual void resize(uint32_t w, uint32_t h) = 0;
    virtual void beginFrame() {}
    virtual void draw(const GpuConstants& k, bool vsync, const std::string& shot = std::string()) = 0;
    virtual void waitIdle() {}
    // True after a driver reset (TDR), a removed GPU or a lost surface, or a call that did not return
    // (gpu_guard.h). It stays lost: the CPU draws until a new GPU context is ready.
    virtual bool lost() const { return false; }
    // FIFO waits for the display by itself; otherwise the caller paces frames to the compositor.
    virtual bool pacesItself() const { return false; }
    virtual bool gpu() const = 0;
    // A frame has reached the screen: until then the CPU's frame stays up.
    virtual bool presented() const { return true; }
    // The atlas or the window lost what was drawn: the next frame draws everything.
    virtual void invalidate() {}

    GpuCell* cells(size_t count) { return static_cast<GpuCell*>(upload(CELLS, count * sizeof(GpuCell))); }
};
