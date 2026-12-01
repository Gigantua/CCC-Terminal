#pragma once
// DirectWrite and WRL declarations for SDKs that predate Windows 8.1 (the 7.1A SDK of the Windows XP toolset).
// Only what glyphs_directwrite.h uses; the types and vtable order follow the Windows 8.1 headers.
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <utility>

#if __has_include(<dwrite_2.h>)
#include <dwrite_2.h>
#else
enum DWRITE_GRID_FIT_MODE { DWRITE_GRID_FIT_MODE_DEFAULT, DWRITE_GRID_FIT_MODE_DISABLED, DWRITE_GRID_FIT_MODE_ENABLED };
enum DWRITE_TEXT_ANTIALIAS_MODE { DWRITE_TEXT_ANTIALIAS_MODE_CLEARTYPE, DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE };
constexpr DWRITE_RENDERING_MODE DWRITE_RENDERING_MODE_GDI_CLASSIC = (DWRITE_RENDERING_MODE)2, DWRITE_RENDERING_MODE_GDI_NATURAL = (DWRITE_RENDERING_MODE)3,
                                DWRITE_RENDERING_MODE_NATURAL = (DWRITE_RENDERING_MODE)4, DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC = (DWRITE_RENDERING_MODE)5;
constexpr D2D1_DRAW_TEXT_OPTIONS D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT = (D2D1_DRAW_TEXT_OPTIONS)4;

interface DECLSPEC_UUID("30572f99-dac6-41db-a16e-0486307e606a") DECLSPEC_NOVTABLE IDWriteFactory1 : public IDWriteFactory {
    virtual HRESULT STDMETHODCALLTYPE GetEudcFontCollection(void**, BOOL) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateCustomRenderingParams(FLOAT, FLOAT, FLOAT, FLOAT, DWRITE_PIXEL_GEOMETRY, DWRITE_RENDERING_MODE, void**) = 0;
};

interface DECLSPEC_UUID("0439fc60-ca44-4994-8dee-3a9af7b732ec") DECLSPEC_NOVTABLE IDWriteFactory2 : public IDWriteFactory1 {
    virtual HRESULT STDMETHODCALLTYPE GetSystemFontFallback(void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateFontFallbackBuilder(void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE TranslateColorGlyphRun(FLOAT, FLOAT, const DWRITE_GLYPH_RUN*, const void*, DWRITE_MEASURING_MODE, const DWRITE_MATRIX*, UINT32, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateCustomRenderingParams(FLOAT, FLOAT, FLOAT, FLOAT, DWRITE_PIXEL_GEOMETRY, DWRITE_RENDERING_MODE, DWRITE_GRID_FIT_MODE, void**) = 0;
    using IDWriteFactory::CreateGlyphRunAnalysis;
    virtual HRESULT STDMETHODCALLTYPE CreateGlyphRunAnalysis(const DWRITE_GLYPH_RUN*, const DWRITE_MATRIX*, DWRITE_RENDERING_MODE, DWRITE_MEASURING_MODE, DWRITE_GRID_FIT_MODE,
                                                             DWRITE_TEXT_ANTIALIAS_MODE, FLOAT, FLOAT, IDWriteGlyphRunAnalysis**) = 0;
};
#endif

#if __has_include(<wrl/client.h>)
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
#else
// The part of WRL's ComPtr that ccc uses.
template <class T> class ComPtr {
public:
    ComPtr() = default;
    ComPtr(const ComPtr& o) : p(o.p) { if (p) p->AddRef(); }
    ComPtr(ComPtr&& o) noexcept : p(o.p) { o.p = nullptr; }
    ~ComPtr() { Reset(); }
    ComPtr& operator=(ComPtr o) noexcept { std::swap(p, o.p); return *this; }
    T* Get() const { return p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
    T** GetAddressOf() { return &p; }
    T** ReleaseAndGetAddressOf() { Reset(); return &p; }
    ComPtr& operator=(T* q) { if (q) q->AddRef(); Reset(); p = q; return *this; }
    // &ptr: as T** it releases the pointer first, for an out parameter; as ComPtr* it is the address of ptr.
    struct Ref {
        ComPtr* c;
        operator T**() const { return c->ReleaseAndGetAddressOf(); }
        operator ComPtr*() const { return c; }
    };
    Ref operator&() { return { this }; }
    void Reset() { if (p) { T* q = p; p = nullptr; q->Release(); } }
    template <class U> HRESULT As(ComPtr<U>* to) const { return p ? p->QueryInterface(__uuidof(U), reinterpret_cast<void**>(to->ReleaseAndGetAddressOf())) : E_POINTER; }
    template <class R> HRESULT As(R ref) const { return As(ref.c); }
private:
    T* p = nullptr;
};
#endif
