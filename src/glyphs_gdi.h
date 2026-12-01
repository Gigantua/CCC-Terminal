#pragma once
// Glyphs drawn with GDI, for Windows without DirectWrite (XP): TextOut into a DIB section, read back as grayscale
// coverage. It fills the same atlas as the DirectWrite path, with white ink.
#include "../shell/win_compat.h"
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

struct FontMetrics {
    int cellW = 8, cellH = 16;
    int baseline = 12;
    int underlineTop = 14, underlineBottom = 15;
    int strikeTop = 8, strikeBottom = 9;
};

class GdiText {
public:
    static constexpr int STYLES = 4;

    GdiText() { dc = CreateCompatibleDC(nullptr); }
    ~GdiText() {
        dropFonts();
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
    }
    GdiText(const GdiText&) = delete;
    GdiText& operator=(const GdiText&) = delete;

    bool ready() const { return dc != nullptr; }

    // The requested family if it is installed, else Lucida Console, else Courier New. Fills the cell metrics.
    bool setFont(const std::wstring& requested, float pixelSize, FontMetrics& m, std::wstring& chosen) {
        if (!dc) return false;
        int height = -(std::max)(1, (int)std::lround(pixelSize));
        const wchar_t* candidates[] = { requested.c_str(), L"Lucida Console", L"Courier New" };
        for (const wchar_t* name : candidates) {
            if (!*name) continue;
            dropFonts();
            for (int s = 0; s < STYLES; ++s)
                fonts[s] = CreateFontW(height, 0, 0, 0, s & 1 ? FW_BOLD : FW_NORMAL, (s & 2) != 0, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                                       CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, FIXED_PITCH | FF_MODERN, name);
            if (!fonts[0]) continue;
            SelectObject(dc, fonts[0]);
            wchar_t face[LF_FACESIZE] = {};
            GetTextFaceW(dc, LF_FACESIZE, face);
            // GDI maps a missing family to some other font: take only the one asked for.
            if (_wcsicmp(face, name) != 0 && name != candidates[2]) continue;
            chosen = face;
            measure(m);
            return true;
        }
        return false;
    }

    // Draws text in style into coverage (w x h bytes, row by row), with the transform (scale, dx, dy) applied to
    // layout coordinates whose baseline is at y = baseline.
    void draw(const std::wstring& text, int style, int baseline, float scale, float dx, float dy, int w, int h, std::vector<uint8_t>& coverage) {
        coverage.assign((size_t)w * h, 0);
        if (!dc || text.empty() || !surface(w, h)) return;
        std::memset(bits, 0, (size_t)bitsW * bitsH * 4);
        SelectObject(dc, fonts[style >= 0 && style < STYLES && fonts[style] ? style : 0]);
        SetTextColor(dc, RGB(255, 255, 255));
        SetBkMode(dc, TRANSPARENT);
        SetTextAlign(dc, TA_BASELINE | TA_LEFT | TA_NOUPDATECP);
        bool transformed = scale != 1.0f || dx != 0 || dy != 0;
        // World transforms are Windows NT only: looked up, so Windows 95 loads ccc without them.
        static const auto setTransform = winx::proc9x<BOOL(WINAPI*)(HDC, const XFORM*)>(L"gdi32.dll", "SetWorldTransform");
        static const auto modifyTransform = winx::proc9x<BOOL(WINAPI*)(HDC, const XFORM*, DWORD)>(L"gdi32.dll", "ModifyWorldTransform");
        if (transformed && setTransform && modifyTransform && SetGraphicsMode(dc, GM_ADVANCED)) {
            XFORM x = { scale, 0, 0, scale, dx, dy };
            setTransform(dc, &x);
            TextOutW(dc, 0, baseline, text.data(), (int)text.size());
            modifyTransform(dc, nullptr, MWT_IDENTITY);
            SetGraphicsMode(dc, GM_COMPATIBLE);
        }
        else TextOutW(dc, (int)std::lround(dx), (int)std::lround(dy) + baseline, text.data(), (int)text.size());
        GdiFlush();
        for (int y = 0; y < h; ++y) {
            const uint8_t* src = static_cast<const uint8_t*>(bits) + (size_t)y * bitsW * 4;
            for (int x = 0; x < w; ++x) {
                const uint8_t* p = src + x * 4;
                coverage[(size_t)y * w + x] = (std::max)(p[0], (std::max)(p[1], p[2]));
            }
        }
    }

    // The advance width of text in style, in pixels.
    float width(const std::wstring& text, int style) {
        if (!dc || text.empty()) return 0;
        SelectObject(dc, fonts[style >= 0 && style < STYLES && fonts[style] ? style : 0]);
        SIZE size = {};
        GetTextExtentPoint32W(dc, text.data(), (int)text.size(), &size);
        return (float)size.cx;
    }

private:
    HDC dc = nullptr;
    HFONT fonts[STYLES] = {};
    HBITMAP bitmap = nullptr;
    void* bits = nullptr;
    int bitsW = 0, bitsH = 0;

    void dropFonts() {
        if (dc) SelectObject(dc, GetStockObject(SYSTEM_FONT));
        for (HFONT& f : fonts) {
            if (f) DeleteObject(f);
            f = nullptr;
        }
    }

    void measure(FontMetrics& m) {
        TEXTMETRICW tm = {};
        GetTextMetricsW(dc, &tm);
        SIZE zero = {};
        GetTextExtentPoint32W(dc, L"0", 1, &zero);
        m.cellW = (std::max)(1, (int)zero.cx);
        int gap = tm.tmExternalLeading;
        m.cellH = (std::max)(1, (int)(tm.tmAscent + tm.tmDescent + gap));
        m.baseline = tm.tmAscent + gap / 2;
        int underlinePos = -(std::max)(1, (int)tm.tmDescent / 2), underlineH = (std::max)(1, (int)tm.tmHeight / 14);
        int strikePos = tm.tmAscent / 3, strikeH = underlineH;
        UINT size = GetOutlineTextMetricsW(dc, 0, nullptr);
        if (size >= sizeof(OUTLINETEXTMETRICW)) {
            std::vector<char> buffer(size);
            auto* otm = reinterpret_cast<OUTLINETEXTMETRICW*>(buffer.data());
            if (GetOutlineTextMetricsW(dc, size, otm)) {
                underlinePos = otm->otmsUnderscorePosition;
                underlineH = (std::max)(1, (int)otm->otmsUnderscoreSize);
                strikePos = otm->otmsStrikeoutPosition;
                strikeH = (std::max)(1, (int)otm->otmsStrikeoutSize);
            }
        }
        m.underlineTop = (std::min)(m.cellH - underlineH, m.baseline - underlinePos);
        m.underlineBottom = m.underlineTop + underlineH;
        m.strikeTop = m.baseline - strikePos;
        m.strikeBottom = m.strikeTop + strikeH;
    }

    // A top-down 32-bit DIB section of at least w x h.
    bool surface(int w, int h) {
        if (bitmap && w <= bitsW && h <= bitsH) return true;
        if (bitmap) { DeleteObject(bitmap); bitmap = nullptr; }
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = (std::max)(w, bitsW);
        bi.bmiHeader.biHeight = -(std::max)(h, bitsH);
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        bitmap = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bitmap) { bitsW = bitsH = 0; return false; }
        bitsW = bi.bmiHeader.biWidth;
        bitsH = -bi.bmiHeader.biHeight;
        SelectObject(dc, bitmap);
        return true;
    }
};
