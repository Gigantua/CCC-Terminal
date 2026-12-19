#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#include "renderer.h"

// The pixel shader (shaders/cells_ps.hlsl) compiled ahead of time for the CPU: it needs no driver and no JIT, so it
// draws the first frame within milliseconds of the start, while the GPU's driver loads (150+ ms), and it keeps drawing
// when there is no GPU. Each function mirrors the shader's function of the same name, so a GPU frame of the same state
// looks the same and the handover does not show. Plain glyph cells, almost all of a terminal, take an integer path.
// Only the rows whose cells changed are drawn and shown again: a blinking cursor costs one row, an unchanged frame nothing.
class CpuRenderer : public Renderer {
public:
    // Shows a frame: width x height top-down BGRA rows, width * 4 bytes apart, of which rows [top, bottom) changed.
    using ShowPixels = void (*)(void* window, const void* bgra, uint32_t width, uint32_t height, uint32_t top, uint32_t bottom);
    // The atlas starts small, with room for ~750 glyphs of 9x19 pixels: Windows 95 runs in 8 MB. Few screens need more.
    static constexpr size_t FIRST_ATLAS_BYTES = 512 << 10;
    // Larger frames are not drawn: no screen is that big, and the buffer would not fit in memory.
    static constexpr size_t MAX_PIXELS = (size_t)1 << 26;

    CpuRenderer(ShowPixels show, void* window) : showPixels(show), windowHandle(window) {
        atlasTexels = static_cast<uint32_t*>(std::calloc(atlasSize, 1));
    }

    ~CpuRenderer() override {
        {
            std::lock_guard<std::mutex> l(poolMutex);
            stopping = true;
        }
        poolSignal.notify_all();
        for (os::Thread& t : workers) t.join();
        std::free(atlasTexels);
    }

    void* upload(Slot slot, size_t bytes) override {
        Store& s = stores[slot];
        bytes = (std::max)(bytes, (size_t)16);
        if (bytes > s.data.size()) {
            s.data.assign(bytes * 2, 0);
            s.resident.clear();
        }
        return s.data.data();
    }

    std::unordered_map<uint64_t, uint32_t>& resident(Slot slot) override { return stores[slot].resident; }
    uint32_t* atlas() const override { return atlasTexels; }
    size_t atlasBytes() const override { return atlasSize; }

    bool growAtlas() override {
        if (atlasSize >= ATLAS_BYTES) return false;
        void* larger = std::calloc(atlasSize * 2, 1);
        if (!larger) return false;
        std::memcpy(larger, atlasTexels, atlasSize);
        std::free(atlasTexels);
        atlasTexels = static_cast<uint32_t*>(larger);
        atlasSize *= 2;
        return true;
    }

    bool gpu() const override { return false; }
    void invalidate() override { full = true; }

    void resize(uint32_t w, uint32_t h) override {
        width = w;
        height = h;
    }

    void draw(const GpuConstants& constants, bool, const std::string& shot = std::string()) override {
        if (!width || !height || !atlasTexels || (size_t)width * height > MAX_PIXELS) return;
        if (!constants.cellW || !constants.cellH) return;
        // Glyph numbers past the atlas (a font change that failed half way) read the empty tile 0 instead.
        atlasTiles = (uint32_t)(atlasSize / 4 / ((size_t)constants.cellW * constants.cellH));
        if (!atlasTiles) return;
        // The constants must describe the cells uploaded with them; anything else would read past the buffers.
        size_t cellCount = stores[CELLS].data.size() / sizeof(GpuCell);
        size_t termCells = (size_t)constants.cols * constants.rows;
        if (termCells > cellCount || (size_t)constants.stripOffset + constants.stripCols > cellCount) return;
        if ((size_t)constants.pictureCount * sizeof(GpuPicture) > stores[PICTURES].data.size()) return;
        k = constants;
        cellData = reinterpret_cast<const GpuCell*>(stores[CELLS].data.data());
        pictureTexels = reinterpret_cast<const uint32_t*>(stores[TEXELS].data.data());
        texelCount = stores[TEXELS].data.size() / 4;
        pictureList = reinterpret_cast<const GpuPicture*>(stores[PICTURES].data.data());
        if (width != shownW || height != shownH) {
            pixels.assign((size_t)width * height, 0);
            full = true;
        }
        size_t dirtyRows = markDirtyRows(termCells, !shot.empty());
        shadeRows(dirtyRows);
        uint32_t top = 0, bottom = height;
        while (top < height && !dirty[top]) ++top;
        while (bottom > top && !dirty[bottom - 1]) --bottom;
        // What the next frame is compared with.
        previous.assign(cellData, cellData + (std::max)(termCells, (size_t)k.stripOffset + k.stripCols));
        previousK = k;
        shownW = width;
        shownH = height;
        full = false;
        if (!shot.empty()) {
            std::vector<uint8_t> bytes(reinterpret_cast<const uint8_t*>(pixels.data()), reinterpret_cast<const uint8_t*>(pixels.data() + pixels.size()));
            saveBmp(shot, width, height, bytes);
        }
        if (top < bottom) showPixels(windowHandle, pixels.data(), width, height, top, bottom);
    }

private:
    struct Store {
        std::vector<uint8_t> data;
        std::unordered_map<uint64_t, uint32_t> resident;
    };
    struct F3 {
        float x, y, z;
        F3 operator+(F3 o) const { return { x + o.x, y + o.y, z + o.z }; }
        F3 operator-(F3 o) const { return { x - o.x, y - o.y, z - o.z }; }
        F3 operator*(float f) const { return { x * f, y * f, z * f }; }
    };
    struct F4 {
        float x, y, z, w;
    };

    static constexpr uint32_t CURSOR_BEAM = 1, BLINK = 2, STRIKE = 4, COLOR_GLYPH = 8, CURSOR_BAR = 16, CURSOR_HOLLOW = 32;
    // Below this many pixels one thread is quicker than handing out rows.
    static constexpr size_t PARALLEL_PIXELS = 1 << 20;

    ShowPixels showPixels;
    void* windowHandle;
    Store stores[SLOTS];
    uint32_t* atlasTexels = nullptr;
    size_t atlasSize = FIRST_ATLAS_BYTES;
    uint32_t width = 0, height = 0, shownW = 0, shownH = 0;
    std::vector<uint32_t> pixels;
    // Which pixel rows this frame draws, and the cells and constants the shown pixels were drawn from.
    std::vector<uint8_t> dirty;
    std::vector<GpuCell> previous;
    GpuConstants k = {}, previousK = {};
    bool full = true;
    const GpuCell* cellData = nullptr;
    const uint32_t* pictureTexels = nullptr;
    size_t texelCount = 0;
    uint32_t atlasTiles = 0;
    const GpuPicture* pictureList = nullptr;

    std::vector<os::Thread> workers;
    std::mutex poolMutex;
    std::condition_variable poolSignal, poolDone;
    uint64_t generation = 0;
    std::atomic<uint32_t> nextRow{ 0 };
    uint32_t running = 0;
    bool stopping = false;

    // NaN becomes 0, as on a GPU.
    static float saturate(float v) { return v > 0 ? (v < 1 ? v : 1) : 0; }
    static F3 lerp(F3 a, F3 b, float t) { return a + (b - a) * t; }
    static F4 lerp4(F4 a, F4 b, float t) { return { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t }; }
    static float length(float x, float y) { return std::sqrt(x * x + y * y); }
    static F3 unpackColor(uint32_t c) { return { (float)(c & 255) / 255.0f, (float)((c >> 8) & 255) / 255.0f, (float)((c >> 16) & 255) / 255.0f }; }

    // The swapchain's UNORM conversion: round to nearest.
    static uint32_t toPixel(F3 c) {
        auto unorm = [](float v) { return (uint32_t)(saturate(v) * 255.0f + 0.5f); };
        return unorm(c.z) | unorm(c.y) << 8 | unorm(c.x) << 16 | 0xFF000000u;
    }

    static bool sameCells(const GpuCell* a, const GpuCell* b, size_t n) { return std::memcmp(a, b, n * sizeof(GpuCell)) == 0; }

    // Everything is drawn again after a resize, an atlas change, other constants (hover, scroll bar, layout) or with
    // pictures; otherwise only the cell rows that differ from the shown frame, and blinking text when the blink turns.
    size_t markDirtyRows(size_t termCells, bool all) {
        dirty.assign(height, 0);
        GpuConstants a = k, b = previousK;
        a.blinkOn = b.blinkOn = 0;
        size_t need = (std::max)(termCells, (size_t)k.stripOffset + k.stripCols);
        if (all || full || k.pictureCount || previousK.pictureCount || std::memcmp(&a, &b, sizeof a) != 0 || previous.size() != need) {
            std::fill(dirty.begin(), dirty.end(), 1);
            return height;
        }
        auto mark = [&](size_t from, size_t to) {
            for (size_t y = from; y < (std::min)(to, (size_t)height); ++y) dirty[y] = 1;
        };
        if (!sameCells(cellData + k.stripOffset, previous.data() + k.stripOffset, k.stripCols)) mark(0, k.topInset);
        bool blinkTurned = k.blinkOn != previousK.blinkOn;
        for (uint32_t cy = 0; cy < k.rows; ++cy) {
            const GpuCell* row = cellData + (size_t)cy * k.cols;
            bool changed = !sameCells(row, previous.data() + (size_t)cy * k.cols, k.cols);
            for (uint32_t cx = 0; !changed && blinkTurned && cx < k.cols; ++cx) changed = (row[cx].glyph >> 24) & BLINK;
            if (changed) mark(k.topInset + (size_t)cy * k.cellH, k.topInset + (size_t)(cy + 1) * k.cellH);
        }
        return (size_t)std::count(dirty.begin(), dirty.end(), 1);
    }

    // Rows go to every core when many change; each row is independent.
    void shadeRows(size_t rows) {
        size_t total = (size_t)width * rows;
        unsigned cores = (std::max)(1u, std::thread::hardware_concurrency());
        if (total < PARALLEL_PIXELS || cores == 1) {
            for (uint32_t y = 0; y < height; ++y)
                if (dirty[y]) shadeRow(y);
            return;
        }
        if (workers.empty())
            for (unsigned i = 1; i < (std::min)(cores, 16u); ++i) workers.emplace_back([this] { work(); });
        {
            std::lock_guard<std::mutex> l(poolMutex);
            nextRow = 0;
            running = (uint32_t)workers.size();
            ++generation;
        }
        poolSignal.notify_all();
        for (uint32_t y; (y = nextRow++) < height;)
            if (dirty[y]) shadeRow(y);
        std::unique_lock<std::mutex> l(poolMutex);
        poolDone.wait(l, [&] { return running == 0; });
    }

    void work() {
        uint64_t seen = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> l(poolMutex);
                poolSignal.wait(l, [&] { return stopping || generation != seen; });
                if (stopping) return;
                seen = generation;
            }
            for (uint32_t y; (y = nextRow++) < height;)
                if (dirty[y]) shadeRow(y);
            std::lock_guard<std::mutex> l(poolMutex);
            if (--running == 0) poolDone.notify_all();
        }
    }

    void shadeRow(uint32_t y) {
        uint32_t* out = pixels.data() + (size_t)y * width;
        if (y < k.topInset) {
            for (uint32_t x = 0; x < width; ++x) out[x] = toPixel(stripPixel(x, y));
            return;
        }
        uint32_t py = y - k.topInset;
        uint32_t barX = (std::min)(k.barX, width);
        if (barX < width) {
            uint32_t bar = toPixel(unpackColor(py >= k.thumbTop && py < k.thumbBottom ? k.thumbColor : k.barColor));
            std::fill(out + barX, out + width, bar);
        }
        uint32_t cy = py / k.cellH, ty = py % k.cellH;
        uint32_t margin = toPixel(unpackColor(k.marginColor));
        if (cy >= k.rows) {
            std::fill(out, out + barX, margin);
            return;
        }
        uint32_t x = 0;
        for (uint32_t cx = 0; cx < k.cols && x < barX; ++cx) {
            const GpuCell& cell = cellData[(size_t)cy * k.cols + cx];
            uint32_t end = (std::min)(x + k.cellW, barX);
            if (plain(cell)) blendSpan(cell, ty, out + x, end - x);
            else
                for (uint32_t px = x; px < end; ++px) out[px] = toPixel(cellPixel(cell, px, py, px - x, ty));
            x = end;
        }
        std::fill(out + x, out + barX, margin);
    }

    // A cell whose pixels are only its glyph over its background.
    bool plain(const GpuCell& cell) const {
        uint32_t flags = cell.glyph >> 24;
        if (k.pictureCount || (cell.underline >> 24)) return false;
        if (flags & (CURSOR_BEAM | CURSOR_BAR | CURSOR_HOLLOW | STRIKE)) return false;
        return !((flags & BLINK) && k.blinkOn == 0);
    }

    // blendGlyphOver in integers: lerp(bg, fg, a) and premultiplied ink over bg, rounded as the UNORM conversion does.
    void blendSpan(const GpuCell& cell, uint32_t ty, uint32_t* out, uint32_t count) const {
        const uint32_t* ink = atlasTexels + tileOf(cell) * k.cellW * k.cellH + (size_t)ty * k.cellW;
        uint32_t bgR = cell.bg & 255, bgG = (cell.bg >> 8) & 255, bgB = (cell.bg >> 16) & 255;
        uint32_t background = bgB | bgG << 8 | bgR << 16 | 0xFF000000u;
        if ((cell.glyph >> 24) & COLOR_GLYPH) {
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t t = ink[i], a = t >> 24;
                if (!a) { out[i] = background; continue; }
                auto over = [&](uint32_t inkC, uint32_t bgC) { return (std::min)(255u, (inkC * 255 + bgC * (255 - a) + 127) / 255); };
                out[i] = over(t & 255, bgB) | over((t >> 8) & 255, bgG) << 8 | over((t >> 16) & 255, bgR) << 16 | 0xFF000000u;
            }
            return;
        }
        int fgR = cell.fg & 255, fgG = (cell.fg >> 8) & 255, fgB = (cell.fg >> 16) & 255;
        int dR = fgR - (int)bgR, dG = fgG - (int)bgG, dB = fgB - (int)bgB;
        for (uint32_t i = 0; i < count; ++i) {
            int a = (int)(ink[i] >> 24);
            if (!a) { out[i] = background; continue; }
            auto mix = [&](int bgC, int d) { return (uint32_t)((bgC * 255 + d * a + 127) / 255); };
            out[i] = mix((int)bgB, dB) | mix((int)bgG, dG) << 8 | mix((int)bgR, dR) << 16 | 0xFF000000u;
        }
    }

    size_t tileOf(const GpuCell& cell) const {
        uint32_t tile = cell.glyph & 0xFFFFFF;
        return tile < atlasTiles ? tile : 0;
    }

    F3 blendGlyphOver(const GpuCell& cell, uint32_t tx, uint32_t ty, F3 bg) const {
        uint32_t t = atlasTexels[tileOf(cell) * k.cellW * k.cellH + (size_t)ty * k.cellW + tx];
        F4 ink = { (float)((t >> 16) & 255) / 255.0f, (float)((t >> 8) & 255) / 255.0f, (float)(t & 255) / 255.0f, (float)(t >> 24) / 255.0f };
        if (((cell.glyph >> 24) & COLOR_GLYPH)) return F3{ ink.x, ink.y, ink.z } + bg * (1 - ink.w);
        return lerp(bg, unpackColor(cell.fg), ink.w);
    }

    F4 pictureTexel(const GpuPicture& pic, uint32_t x, uint32_t y) const {
        uint32_t t = pictureTexels[pic.offset + y * pic.width + x];
        return { (float)(t & 255) / 255.0f, (float)((t >> 8) & 255) / 255.0f, (float)((t >> 16) & 255) / 255.0f, (float)(t >> 24) / 255.0f };
    }

    F4 samplePicture(const GpuPicture& pic, int qx, int qy) const {
        float u = ((float)(qx - pic.x0) + 0.5f) / (float)pic.w, v = ((float)(qy - pic.y0) + 0.5f) / (float)pic.h;
        float sx = u * (float)pic.srcW - 0.5f, sy = v * (float)pic.srcH - 0.5f;
        float bx = std::floor(sx), by = std::floor(sy);
        float fx = sx - bx, fy = sy - by;
        int hiX = (int)pic.srcW - 1, hiY = (int)pic.srcH - 1;
        int ax = std::clamp((int)bx, 0, hiX), ay = std::clamp((int)by, 0, hiY);
        int cx = std::clamp((int)bx + 1, 0, hiX), cy = std::clamp((int)by + 1, 0, hiY);
        uint32_t ox = pic.srcX, oy = pic.srcY;
        F4 top = lerp4(pictureTexel(pic, ox + ax, oy + ay), pictureTexel(pic, ox + cx, oy + ay), fx);
        F4 bottom = lerp4(pictureTexel(pic, ox + ax, oy + cy), pictureTexel(pic, ox + cx, oy + cy), fx);
        return lerp4(top, bottom, fy);
    }

    // A picture whose source lies outside the uploaded texels is skipped rather than read out of bounds.
    bool validPicture(const GpuPicture& pic) const {
        if (pic.w <= 0 || pic.h <= 0 || !pic.srcW || !pic.srcH || (uint64_t)pic.srcX + pic.srcW > pic.width) return false;
        if ((int64_t)pic.x0 + pic.w > INT32_MAX || (int64_t)pic.y0 + pic.h > INT32_MAX) return false;
        return (size_t)pic.offset + ((size_t)pic.srcY + pic.srcH - 1) * pic.width + pic.srcX + pic.srcW <= texelCount;
    }

    F3 overlayPictures(F3 color, int qx, int qy, bool below) const {
        for (uint32_t i = 0; i < k.pictureCount; ++i) {
            const GpuPicture& pic = pictureList[i];
            if (!validPicture(pic)) continue;
            if ((pic.z < 0) != below || qx < pic.x0 || qy < pic.y0 || qx >= pic.x0 + pic.w || qy >= pic.y0 + pic.h) continue;
            F4 c = samplePicture(pic, qx, qy);
            color = lerp(color, F3{ c.x, c.y, c.z }, c.w);
        }
        return color;
    }

    static float segment(float qx, float qy, float ax, float ay, float bx, float by) {
        float abx = bx - ax, aby = by - ay;
        float t = saturate(((qx - ax) * abx + (qy - ay) * aby) / (abx * abx + aby * aby));
        return length(qx - ax - abx * t, qy - ay - aby * t);
    }

    static float squareOutline(float qx, float qy, float cx, float cy, float extent) {
        float dx = std::fabs(qx - cx), dy = std::fabs(qy - cy);
        return std::fabs((std::max)(dx, dy) - extent);
    }

    float underlineCoverage(uint32_t style, uint32_t tx, uint32_t ty, uint32_t x) const {
        float top = (float)k.underlineTop, thick = std::clamp((float)k.underlineBottom - (float)k.underlineTop, 1.0f, (float)k.cellH);
        float y = (float)ty + 0.5f;
        bool band = y >= top && y < top + thick;
        float coverage = 0;
        if (style == 1) coverage = band;
        else if (style == 2) coverage = band || (y >= top - 2 * thick && y < top - thick);
        else if (style == 3) {
            float amplitude = (std::max)(thick, (float)k.cellH / 16.0f);
            float center = (std::min)(top + thick * 0.5f, (float)k.cellH - amplitude - thick * 0.5f);
            float phase = 6.2831853f * ((float)x + 0.5f) / (float)k.cellW;
            float wave = center + amplitude * std::sin(phase);
            float slope = amplitude * 6.2831853f / (float)k.cellW * std::cos(phase);
            coverage = saturate(thick * 0.5f + 0.5f - std::fabs(y - wave) / std::sqrt(1 + slope * slope));
        }
        else if (style == 4) coverage = band && ((x / (uint32_t)(thick * 2)) & 1) == 0;
        else if (style == 5) coverage = band && (x + k.cellW / 8) % k.cellW < k.cellW * 3 / 4;
        (void)tx;
        return coverage;
    }

    F3 captionButton(uint32_t px, uint32_t py) const {
        uint32_t which = (std::min)((px - k.buttonsX) / (std::max)(k.buttonW, 1u), 2u);
        F3 bar = unpackColor(k.stripColor);
        F3 ink = unpackColor(k.iconColor);
        F3 bg = bar;
        if (k.buttonHover == which + 1) {
            if (which == 2) {
                bg = unpackColor(k.closeColor);
                ink = { 1, 1, 1 };
            }
            else bg = lerp(bar, ink, k.buttonPressed == which + 1 ? 0.18f : 0.1f);
        }
        float centerX = (float)(k.buttonsX + which * k.buttonW + k.buttonW / 2), centerY = (float)(k.topInset / 2);
        float qx = (float)px + 0.5f - centerX, qy = (float)py + 0.5f - centerY;
        float s = (float)k.iconHalf + 0.5f;
        float d = 0;
        if (which == 0) d = segment(qx, qy, -s, 0.5f, s, 0.5f);
        else if (which == 2) d = (std::min)(segment(qx, qy, -s, -s, s, s), segment(qx, qy, -s, s, s, -s));
        else if (k.maximized != 0) {
            float o = std::round(s * 0.2f);
            float front = squareOutline(qx, qy, -o, o, s - o);
            float frx = std::fabs(qx + o), fry = std::fabs(qy - o);
            float behind = (std::max)(frx, fry) < s - o + (float)k.iconStroke ? 1e9f : squareOutline(qx, qy, o, -o, s - o);
            d = (std::min)(front, behind);
        }
        else d = squareOutline(qx, qy, 0, 0, s);
        float a = saturate((float)k.iconStroke * 0.5f + 0.5f - d);
        return lerp(bg, ink, a);
    }

    F3 stripPixel(uint32_t px, uint32_t py) const {
        if (px >= k.buttonsX) return captionButton(px, py);
        F3 bar = unpackColor(k.stripColor);
        if (px < k.stripX || py < k.stripTabTop) return bar;
        uint32_t col = (px - k.stripX) / k.cellW;
        if (col >= k.stripCols) return bar;
        const GpuCell& cell = cellData[k.stripOffset + col];
        int ty = (int)py - (int)k.stripTextTop;
        F3 color = unpackColor(cell.bg);
        if (k.closeHover > 0) {
            // Hovered tab close button: a round highlight around the x only, as in a browser.
            float centerX = (float)(k.stripX + (k.closeHover - 1) * k.cellW) + (float)k.cellW * 0.5f;
            float centerY = (float)k.stripTextTop + (float)k.cellH * 0.5f;
            float d = length((float)px + 0.5f - centerX, (float)py + 0.5f - centerY) - (float)k.cellH * 0.5f;
            color = lerp(unpackColor(k.closeHoverColor), color, saturate(d + 0.5f));
        }
        if (ty >= 0 && ty < (int)k.cellH) color = blendGlyphOver(cell, (px - k.stripX) % k.cellW, (uint32_t)ty, color);
        uint32_t stripTabCols = k.tabShape & 255, stripTabCount = (k.tabShape >> 8) & 255, tabRadius = k.tabShape >> 16;
        if (stripTabCols > 0 && col < stripTabCols * stripTabCount && tabRadius > 0) {
            uint32_t tab = col / stripTabCols;
            float left = (float)(k.stripX + tab * stripTabCols * k.cellW);
            float right = left + (float)((stripTabCols - 1) * k.cellW);
            float r = (float)tabRadius;
            float qx = (float)px + 0.5f, qy = (float)py + 0.5f;
            float cx = qx < left + r ? left + r : qx > right - r ? right - r : qx;
            float cy = (float)k.stripTabTop + r;
            if (qy < cy && cx != qx) color = lerp(bar, color, saturate(r - length(qx - cx, qy - cy) + 0.5f));
        }
        return color;
    }

    // main() for a pixel in a cell: px, py in terminal coordinates, (tx, ty) inside the cell.
    F3 cellPixel(const GpuCell& cell, uint32_t px, uint32_t py, uint32_t tx, uint32_t ty) const {
        uint32_t flags = cell.glyph >> 24;
        F3 fg = unpackColor(cell.fg);
        F3 bg = unpackColor(cell.bg);
        F3 color = blendGlyphOver(cell, tx, ty, overlayPictures(bg, (int)px, (int)py, true));
        uint32_t underlineStyle = cell.underline >> 24;
        if (underlineStyle != 0) color = lerp(color, unpackColor(cell.underline), underlineCoverage(underlineStyle, tx, ty, px));
        if ((flags & STRIKE) && ty >= k.strikeTop && ty < k.strikeBottom) color = fg;
        if ((flags & BLINK) && k.blinkOn == 0) color = bg;
        if ((flags & CURSOR_BEAM) && tx < (std::max)(2u, k.cellW / 8)) color = fg;
        if ((flags & CURSOR_BAR) && ty >= k.cellH - (std::max)(2u, k.cellH / 6)) color = fg;
        uint32_t edge = (std::max)(1u, k.cellH / 16);
        if ((flags & CURSOR_HOLLOW) && (tx < edge || ty < edge || tx >= k.cellW - edge || ty >= k.cellH - edge)) color = fg;
        return overlayPictures(color, (int)px, (int)py, false);
    }
};
