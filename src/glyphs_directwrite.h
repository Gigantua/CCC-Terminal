#pragma once
#include "dwrite_compat.h"
#include "glyphs_gdi.h"
#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include "../shell/console.h"
#include "boxdraw.h"

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

// Collects the glyph runs a text layout draws (after font fallback and shaping), so they can be rasterized without
// Direct2D: its render target takes ~30 ms to create, longer than everything else before the first frame.
class GlyphRuns : public IDWriteTextRenderer {
public:
    struct Run {
        ComPtr<IDWriteFontFace> face;
        float size = 0, x = 0, y = 0;
        BOOL sideways = FALSE;
        UINT32 bidiLevel = 0;
        std::vector<UINT16> indices;
        std::vector<FLOAT> advances;
        std::vector<DWRITE_GLYPH_OFFSET> offsets;
    };
    std::vector<Run> runs;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (id == __uuidof(IUnknown) || id == __uuidof(IDWritePixelSnapping) || id == __uuidof(IDWriteTextRenderer)) {
            *out = this;
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    // Lives on the stack for one Draw call.
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* disabled) override { *disabled = FALSE; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* m) override { *m = { 1, 0, 0, 1, 0, 0 }; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* p) override { *p = 1; return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE, const DWRITE_GLYPH_RUN* g, const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) override {
        Run r;
        r.face = g->fontFace;
        r.size = g->fontEmSize;
        r.x = x;
        r.y = y;
        r.sideways = g->isSideways;
        r.bidiLevel = g->bidiLevel;
        r.indices.assign(g->glyphIndices, g->glyphIndices + g->glyphCount);
        if (g->glyphAdvances) r.advances.assign(g->glyphAdvances, g->glyphAdvances + g->glyphCount);
        if (g->glyphOffsets) r.offsets.assign(g->glyphOffsets, g->glyphOffsets + g->glyphCount);
        runs.push_back(std::move(r));
        return S_OK;
    }
};

class GlyphCache {
public:
    static constexpr uint32_t COLOR_GLYPH = 8;
    static constexpr int STYLES = 4, MAX_CELLS = 8;

    // Direct2D and WIC draw color glyphs (emoji) only, and start with the first one. Without DirectWrite (Windows XP)
    // GDI draws every glyph.
    bool init() {
        if (FAILED(winx::comInit(COINIT_MULTITHREADED))) return false;
        // dwrite.dll and d2d1.dll are looked up at run time: Windows XP has neither.
        auto createFactory = winx::proc<HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**)>(L"dwrite.dll", "DWriteCreateFactory");
        if (createFactory && SUCCEEDED(createFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dwrite.GetAddressOf())))) {
            dwrite.As(&dwrite2);
            if (SUCCEEDED(dwrite->CreateRenderingParams(&rendering))) return true;
        }
        dwrite.Reset();
        dwrite2.Reset();
        gdi = std::make_unique<GdiText>();
        return gdi->ready();
    }

    bool setFont(const std::string& name, float pixelSize) {
        std::wstring requested = ccc::W(name);
        if (gdi) {
            std::wstring chosen;
            if (!gdi->setFont(requested, pixelSize, m, chosen)) return false;
            fontFamily = ccc::U(chosen);
            return true;
        }
        std::wstring family = installed(requested) ? requested : installed(L"Cascadia Mono") ? L"Cascadia Mono" : L"Consolas";
        if (!measure(family, pixelSize)) return false;
        static const DWRITE_FONT_WEIGHT weights[STYLES] = { DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_WEIGHT_BOLD };
        static const DWRITE_FONT_STYLE styles[STYLES] = { DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STYLE_ITALIC, DWRITE_FONT_STYLE_ITALIC };
        for (int s = 0; s < STYLES; ++s) {
            formats[s].Reset();
            if (FAILED(dwrite->CreateTextFormat(family.c_str(), nullptr, weights[s], styles[s], DWRITE_FONT_STRETCH_NORMAL, pixelSize, L"en-us", &formats[s]))) return false;
            formats[s]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            formats[s]->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, (float)m.cellH, (float)m.baseline);
        }
        bitmap.Reset();
        target.Reset();
        brush.Reset();
        fontFamily = ccc::U(family);
        return true;
    }

    const FontMetrics& metrics() const { return m; }
    const std::string& family() const { return fontFamily; }
    uint32_t tileTexels() const { return (uint32_t)(m.cellW * m.cellH); }

    void attach(uint32_t* atlasTexels, uint32_t tileCapacity) {
        atlas = atlasTexels;
        capacity = tileCapacity;
        reset();
    }

    // Another Gpu took over: copy the tiles in use to its atlas, so glyph numbers stay valid.
    void moveAtlas(uint32_t* to, uint32_t tileCapacity) {
        if (atlas && to) std::memcpy(to, atlas, (size_t)nextTile * tileTexels() * 4);
        placeAtlas(to, tileCapacity);
    }

    // The atlas is at another address, its tiles unchanged.
    void placeAtlas(uint32_t* to, uint32_t tileCapacity) {
        atlas = to;
        capacity = tileCapacity;
        overflowed = false;
    }

    uint32_t tilesUsed() const { return nextTile; }

    void reset() {
        ascii.fill(0);
        singles.clear();
        clusters.clear();
        std::memset(atlas, 0, (size_t)tileTexels() * 4);
        nextTile = 1;
        overflowed = false;
    }

    bool overflow() const { return overflowed; }
    // Starting over would soon be needed again.
    bool crowded() const { return nextTile > capacity / 2; }

    uint32_t glyph(uint32_t id, const Console::Frame& f, int style) {
        if (id == ' ') return 0;
        if (id < 128) {
            uint32_t& slot = ascii[style * 128 + id];
            if (slot) return slot - 1;
            uint32_t g = rasterize(std::u32string(1, (char32_t)id), style, 1);
            // A glyph that found no room is not remembered as blank: the atlas may grow.
            if (!overflowed) slot = g + 1;
            return g;
        }
        if (id < Console::CLUSTER_BASE) {
            uint64_t key = (uint64_t)id | (uint64_t)style << 32;
            auto it = singles.find(key);
            if (it != singles.end()) return it->second;
            char32_t cp = (char32_t)id;
            uint32_t g = boxdraw::drawable(cp) ? rasterizeBox(cp) : rasterize(std::u32string(1, cp), style, Console::clusterWidth(&cp, 1));
            if (!overflowed) singles.emplace(key, g);
            return g;
        }
        const std::u32string& text = f.clusters[id - Console::CLUSTER_BASE];
        std::u32string key = text;
        key += (char32_t)(0x110000 + style);
        auto it = clusters.find(key);
        if (it != clusters.end()) return it->second;
        uint32_t g = rasterize(text, style, Console::clusterWidth(text.data(), text.size()));
        if (!overflowed) clusters.emplace(std::move(key), g);
        return g;
    }

private:
    ComPtr<ID2D1Factory> d2d;
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<IDWriteFactory2> dwrite2;
    ComPtr<IDWriteRenderingParams> rendering;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IDWriteTextFormat> formats[STYLES];
    ComPtr<IWICBitmap> bitmap;
    ComPtr<ID2D1RenderTarget> target;
    ComPtr<ID2D1SolidColorBrush> brush;
    std::unique_ptr<GdiText> gdi;
    std::string fontFamily;
    FontMetrics m;
    uint32_t* atlas = nullptr;
    uint32_t capacity = 0;
    uint32_t nextTile = 1;
    bool overflowed = false;
    std::array<uint32_t, 128 * STYLES> ascii{};
    std::unordered_map<uint64_t, uint32_t> singles;
    std::unordered_map<std::u32string, uint32_t> clusters;

    bool installed(const std::wstring& family) {
        if (family.empty()) return false;
        ComPtr<IDWriteFontCollection> fonts;
        dwrite->GetSystemFontCollection(&fonts);
        UINT32 index;
        BOOL exists = FALSE;
        fonts->FindFamilyName(family.c_str(), &index, &exists);
        return exists != FALSE;
    }

    bool measure(const std::wstring& family, float pixelSize) {
        ComPtr<IDWriteFontCollection> fonts;
        dwrite->GetSystemFontCollection(&fonts);
        UINT32 index;
        BOOL exists = FALSE;
        fonts->FindFamilyName(family.c_str(), &index, &exists);
        if (!exists) return false;
        ComPtr<IDWriteFontFamily> fam;
        ComPtr<IDWriteFont> font;
        ComPtr<IDWriteFontFace> face;
        fonts->GetFontFamily(index, &fam);
        fam->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font);
        font->CreateFontFace(&face);
        DWRITE_FONT_METRICS fm;
        face->GetMetrics(&fm);
        UINT32 zero = '0';
        UINT16 index0 = 0;
        face->GetGlyphIndices(&zero, 1, &index0);
        DWRITE_GLYPH_METRICS gm;
        face->GetDesignGlyphMetrics(&index0, 1, &gm, FALSE);
        float scale = pixelSize / fm.designUnitsPerEm;
        m.cellW = (std::max)(1, (int)std::lround(gm.advanceWidth * scale));
        float gap = fm.lineGap * scale;
        m.cellH = (std::max)(1, (int)std::ceil((fm.ascent + fm.descent) * scale + gap));
        m.baseline = (int)std::lround(fm.ascent * scale + gap / 2);
        int underlineH = (std::max)(1, (int)std::lround(fm.underlineThickness * scale));
        m.underlineTop = (std::min)(m.cellH - underlineH, m.baseline - (int)std::lround(fm.underlinePosition * scale));
        m.underlineBottom = m.underlineTop + underlineH;
        int strikeH = (std::max)(1, (int)std::lround(fm.strikethroughThickness * scale));
        m.strikeTop = m.baseline - (int)std::lround(fm.strikethroughPosition * scale);
        m.strikeBottom = m.strikeTop + strikeH;
        return true;
    }

    uint32_t rasterizeBox(char32_t cp) {
        if (nextTile + 1 > capacity) { overflowed = true; return 0; }
        uint32_t tile = nextTile++;
        std::vector<uint8_t> coverage(tileTexels());
        boxdraw::draw(cp, m.cellW, m.cellH, coverage.data());
        uint32_t* dst = atlas + (size_t)tile * tileTexels();
        for (size_t i = 0; i < coverage.size(); ++i) dst[i] = coverage[i] * 0x01010101u;
        return tile;
    }

    // The bitmap and render target color glyphs are drawn into, made with the first one.
    bool colorTarget() {
        if (target) return true;
        if (!d2d) {
            auto createFactory = winx::proc<HRESULT(WINAPI*)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**)>(L"d2d1.dll", "D2D1CreateFactory");
            if (!createFactory || FAILED(createFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, reinterpret_cast<void**>(d2d.GetAddressOf())))) return false;
        }
        if (!wic && FAILED(winx::comCreate(CLSID_WICImagingFactory, __uuidof(IWICImagingFactory), reinterpret_cast<void**>(wic.ReleaseAndGetAddressOf())))) return false;
        if (FAILED(wic->CreateBitmap(MAX_CELLS * m.cellW, m.cellH, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap))) return false;
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        if (FAILED(d2d->CreateWicBitmapRenderTarget(bitmap.Get(), props, &target))) return false;
        target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        target->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush);
        return true;
    }

    // Monochrome text without Direct2D: DirectWrite's grayscale coverage of each glyph run, as white premultiplied ink.
    // transform maps layout coordinates to the tiles, which lie side by side from x = 0.
    bool rasterizeRuns(IDWriteTextLayout* layout, const DWRITE_MATRIX& transform, uint32_t tile, int width) {
        if (!dwrite2) return false;
        GlyphRuns collected;
        if (FAILED(layout->Draw(nullptr, &collected, 0, 0))) return false;
        int w = width * m.cellW, h = m.cellH;
        std::vector<uint8_t> coverage((size_t)w * h);
        std::vector<uint8_t> texture;
        FLOAT gamma = 1, contrast = 0, clearType = 0;
        for (GlyphRuns::Run& r : collected.runs) {
            DWRITE_GLYPH_RUN run = {};
            run.fontFace = r.face.Get();
            run.fontEmSize = r.size;
            run.glyphCount = (UINT32)r.indices.size();
            run.glyphIndices = r.indices.data();
            run.glyphAdvances = r.advances.empty() ? nullptr : r.advances.data();
            run.glyphOffsets = r.offsets.empty() ? nullptr : r.offsets.data();
            run.isSideways = r.sideways;
            run.bidiLevel = r.bidiLevel;
            DWRITE_RENDERING_MODE mode = DWRITE_RENDERING_MODE_DEFAULT;
            r.face->GetRecommendedRenderingMode(r.size * std::fabs(transform.m22), 1.0f, DWRITE_MEASURING_MODE_NATURAL, rendering.Get(), &mode);
            // Large sizes get OUTLINE, which glyph run analysis does not take: it would fall back to slow Direct2D.
            if (mode == DWRITE_RENDERING_MODE_DEFAULT || mode == DWRITE_RENDERING_MODE_CLEARTYPE_NATURAL || mode == DWRITE_RENDERING_MODE_OUTLINE)
                mode = DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC;
            if (mode == DWRITE_RENDERING_MODE_CLEARTYPE_GDI_CLASSIC) mode = DWRITE_RENDERING_MODE_GDI_CLASSIC;
            if (mode == DWRITE_RENDERING_MODE_CLEARTYPE_GDI_NATURAL) mode = DWRITE_RENDERING_MODE_GDI_NATURAL;
            ComPtr<IDWriteGlyphRunAnalysis> analysis;
            if (FAILED(dwrite2->CreateGlyphRunAnalysis(&run, &transform, mode, DWRITE_MEASURING_MODE_NATURAL, DWRITE_GRID_FIT_MODE_DEFAULT,
                                                       DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE, r.x, r.y, &analysis)))
                return false;
            analysis->GetAlphaBlendParams(rendering.Get(), &gamma, &contrast, &clearType);
            RECT b;
            if (FAILED(analysis->GetAlphaTextureBounds(DWRITE_TEXTURE_ALIASED_1x1, &b))) return false;
            if (b.right <= b.left || b.bottom <= b.top) continue;
            int bw = b.right - b.left, bh = b.bottom - b.top;
            texture.assign((size_t)bw * bh, 0);
            if (FAILED(analysis->CreateAlphaTexture(DWRITE_TEXTURE_ALIASED_1x1, &b, texture.data(), (UINT32)texture.size()))) return false;
            for (int y = (std::max)(0, (int)b.top); y < (std::min)(h, (int)b.bottom); ++y)
                for (int x = (std::max)(0, (int)b.left); x < (std::min)(w, (int)b.right); ++x) {
                    uint8_t a = texture[(size_t)(y - b.top) * bw + (x - b.left)];
                    uint8_t& c = coverage[(size_t)y * w + x];
                    c = (uint8_t)(std::min)(255, c + a - c * a / 255);
                }
        }
        // Direct2D's grayscale text raises the contrast of the coverage by the rendering parameters' amount.
        uint8_t curve[256];
        for (int a = 0; a < 256; ++a) {
            float f = a / 255.0f;
            float v = contrast > 0 ? f * (contrast + 1) / (f * contrast + 1) : f;
            curve[a] = (uint8_t)std::lround((std::min)(1.0f, v) * 255.0f);
        }
        for (int t = 0; t < width; ++t) {
            uint32_t* dst = atlas + (size_t)(tile + t) * tileTexels();
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < m.cellW; ++x) dst[y * m.cellW + x] = curve[coverage[(size_t)y * w + t * m.cellW + x]] * 0x01010101u;
        }
        return true;
    }

    uint32_t rasterize(const std::u32string& text, int style, int width) {
        if (nextTile + width > capacity) { overflowed = true; return 0; }
        uint32_t tile = nextTile;
        nextTile += width;
        std::wstring utf16;
        for (char32_t cp : text) if (cp < Console::SIZED) unicode::appendUtf16(utf16, cp);
        if (gdi) return rasterizeGdi(text, utf16, style, width, tile);
        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(dwrite->CreateTextLayout(utf16.data(), (UINT32)utf16.size(), formats[style].Get(), (float)(MAX_CELLS * m.cellW), (float)m.cellH, &layout))) return tile;
        Console::Sizing z;
        bool scaled = Console::sizingOf(text.data(), text.size(), z) && z.scaled();
        float k = scaled ? z.s * (z.d ? (float)z.n / z.d : 1.0f) : 1.0f, ox = 0, oy = 0;
        int cells = scaled ? z.w : width;
        bool emoji = cells == 2 || text.find(unicode::VS_EMOJI) != std::u32string::npos;
        DWRITE_OVERHANG_METRICS om = {};
        layout->GetOverhangMetrics(&om);
        float room = (float)(cells * m.cellW), inkRight = (float)(MAX_CELLS * m.cellW) + om.right;
        float fit = inkRight > room + 0.5f ? room / inkRight : 1.0f;
        if (scaled) {
            ox = alignedOffset(z.h, width * m.cellW - room * k);
            oy = alignedOffset(z.v, (z.s - k) * m.cellH) - z.row * m.cellH;
        }
        // Direct2D's transform below: scale by fit around the baseline, then by k, then move by (ox, oy).
        DWRITE_MATRIX transform = { fit * k, 0, 0, fit * k, ox, k * (1 - fit) * m.baseline + oy };
        if (!emoji && rasterizeRuns(layout.Get(), transform, tile, width)) return tile;
        if (!colorTarget()) return tile;
        bool colored = false;
        for (int first = 0; first < width; first += MAX_CELLS) {
            target->BeginDraw();
            target->Clear(D2D1::ColorF(0, 0, 0, 0));
            target->SetTransform(D2D1::Matrix3x2F::Scale(fit, fit, D2D1::Point2F(0, (float)m.baseline)) * D2D1::Matrix3x2F::Scale(k, k) *
                                 D2D1::Matrix3x2F::Translation(ox - first * m.cellW, oy));
            target->DrawTextLayout(D2D1::Point2F(0, 0), layout.Get(), brush.Get(),
                                   emoji ? D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT | D2D1_DRAW_TEXT_OPTIONS_CLIP : D2D1_DRAW_TEXT_OPTIONS_CLIP);
            target->SetTransform(D2D1::Matrix3x2F::Identity());
            target->EndDraw();
            WICRect rect = { 0, 0, MAX_CELLS * m.cellW, m.cellH };
            ComPtr<IWICBitmapLock> lock;
            if (FAILED(bitmap->Lock(&rect, WICBitmapLockRead, &lock))) return tile;
            UINT stride = 0, size = 0;
            BYTE* pixels = nullptr;
            lock->GetStride(&stride);
            lock->GetDataPointer(&size, &pixels);
            for (int t = first; t < (std::min)(width, first + MAX_CELLS); ++t) {
                uint32_t* dst = atlas + (size_t)(tile + t) * tileTexels();
                for (int y = 0; y < m.cellH; ++y) {
                    const uint32_t* src = reinterpret_cast<const uint32_t*>(pixels + (size_t)y * stride) + (t - first) * m.cellW;
                    for (int x = 0; x < m.cellW; ++x) {
                        uint32_t p = src[x];
                        int b = p & 255, g = p >> 8 & 255, r = p >> 16 & 255;
                        if (std::abs(r - g) > 8 || std::abs(g - b) > 8) colored = true;
                        dst[y * m.cellW + x] = p;
                    }
                }
            }
        }
        return tile | (colored ? COLOR_GLYPH << 24 : 0);
    }

    // The same placement as the DirectWrite path, with the advance width standing in for the ink's right edge.
    uint32_t rasterizeGdi(const std::u32string& text, const std::wstring& utf16, int style, int width, uint32_t tile) {
        Console::Sizing z;
        bool scaled = Console::sizingOf(text.data(), text.size(), z) && z.scaled();
        float k = scaled ? z.s * (z.d ? (float)z.n / z.d : 1.0f) : 1.0f, ox = 0, oy = 0;
        int cells = scaled ? z.w : width;
        float room = (float)(cells * m.cellW), ink = gdi->width(utf16, style);
        float fit = ink > room + 0.5f ? room / ink : 1.0f;
        if (scaled) {
            ox = alignedOffset(z.h, width * m.cellW - room * k);
            oy = alignedOffset(z.v, (z.s - k) * m.cellH) - z.row * m.cellH;
        }
        int w = width * m.cellW, h = m.cellH;
        std::vector<uint8_t> coverage;
        gdi->draw(utf16, style, m.baseline, fit * k, ox, k * (1 - fit) * m.baseline + oy, w, h, coverage);
        for (int t = 0; t < width; ++t) {
            uint32_t* dst = atlas + (size_t)(tile + t) * tileTexels();
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < m.cellW; ++x) dst[y * m.cellW + x] = coverage[(size_t)y * w + t * m.cellW + x] * 0x01010101u;
        }
        return tile;
    }

    static float alignedOffset(int align, float room) { return align == 1 ? room : align == 2 ? room / 2 : 0;
    }
};
