// The launcher's window, drawn like the F1 menu (xenia_bridge.cpp, DrawSettings),
// which is drawn from the game's own menus: the blueprint page, the heading on a
// worn steel tab, the sections as the main menu's brown plates (the open one lit
// cream), the options in a steel frame, a steel hint bar and the buttons under it.
// Positions are in units of a 1920 x 1080 page; K() scales them to the window.
//
// Every option is one child control of the class below, so Tab, the arrow keys and
// the mouse work as in any window. A row answers the messages of the control it
// stands for: CB_* (a list), BM_*CHECK (on / off) and TBM_* (a slider).
#pragma once

#include "theme.h"

#include <objidl.h>

#include <map>
#include <memory>
#include <tuple>
#include <windowsx.h>

#ifdef NOMINMAX
namespace Gdiplus
{
    using std::max;
    using std::min;
}
#endif
#include <gdiplus.h>

namespace el::ui
{
    enum class Kind { Tab, List, Check, Slider, Button, Foot, Play, Help, Note };

    constexpr wchar_t kClass[] = L"EatLeadRow";
    // kTeal / kTealLit keep the template's names; here they are the gold of the game's lit plates.
    constexpr COLORREF kTeal = RGB(226, 190, 128), kTealLit = RGB(255, 238, 200), kWhite = RGB(239, 233, 221), kGrey = RGB(196, 186, 170),
                       kBlack = RGB(22, 16, 12), kOrange = RGB(170, 52, 30), kOff = RGB(140, 128, 114), kInk = RGB(58, 52, 48);
    constexpr float kPi = 3.14159265f;

    inline float s_k = 0.5625f;   // pixels per unit of the 1920 x 1080 layout
    inline int K(float v) { return int(std::lround(v * s_k)); }

    inline Gdiplus::Color C(COLORREF c, float a = 1)
    {
        return Gdiplus::Color(BYTE(std::clamp(a, 0.0f, 1.0f) * 255), GetRValue(c), GetGValue(c), GetBValue(c));
    }

    // ---- A picture to draw on (top-down 32-bit DIB with its own DC); positions in pixels ----
    struct Canvas
    {
        int w, h;
        HDC dc;
        HBITMAP bmp;
        HGDIOBJ old;
        uint8_t* bits = nullptr;
        std::unique_ptr<Gdiplus::Graphics> g;
        Canvas(int w_, int h_) : w(std::max(1, w_)), h(std::max(1, h_))
        {
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
            bi.bmiHeader.biWidth = w;
            bi.bmiHeader.biHeight = -h;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            dc = CreateCompatibleDC(nullptr);
            void* p = nullptr;
            bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &p, nullptr, 0);
            bits = static_cast<uint8_t*>(p);
            old = SelectObject(dc, bmp);
            g = std::make_unique<Gdiplus::Graphics>(dc);
            g->SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g->SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
            g->SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
        }
        Canvas(const Canvas&) = delete;
        Canvas& operator=(const Canvas&) = delete;
        ~Canvas()
        {
            g.reset();
            SelectObject(dc, old);
            DeleteObject(bmp);
            DeleteDC(dc);
        }
        void Finish()   // before the pixels are read or written directly
        {
            g->Flush(Gdiplus::FlushIntentionSync);
            GdiFlush();
        }
        void Copy(const Canvas& from, int x, int y)
        {
            Finish();
            BitBlt(dc, 0, 0, w, h, from.dc, x, y, SRCCOPY);
            GdiFlush();
        }
        void Blend(int x, int y, COLORREF c, float a)
        {
            if (x < 0 || y < 0 || x >= w || y >= h || a <= 0 || !bits)
                return;
            a = std::min(a, 1.0f);
            uint8_t* p = bits + (size_t(y) * w + x) * 4;
            p[0] = uint8_t(p[0] + (GetBValue(c) - p[0]) * a);
            p[1] = uint8_t(p[1] + (GetGValue(c) - p[1]) * a);
            p[2] = uint8_t(p[2] + (GetRValue(c) - p[2]) * a);
        }
        void Line(float x0, float y0, float x1, float y1, float width, COLORREF c, float a = 1)
        {
            Gdiplus::Pen pen(C(c, a), width);
            g->DrawLine(&pen, x0, y0, x1, y1);
        }
        void Rect(float x, float y, float w_, float h_, COLORREF c, float a = 1)
        {
            Gdiplus::SolidBrush brush(C(c, a));
            g->FillRectangle(&brush, x, y, w_, h_);
        }
        void Shade(float x, float y, float w_, float h_, COLORREF c0, float a0, COLORREF c1, float a1)   // top to bottom
        {
            Gdiplus::LinearGradientBrush brush(Gdiplus::PointF(0, y - 0.5f), Gdiplus::PointF(0, y + h_ + 0.5f), C(c0, a0), C(c1, a1));
            g->FillRectangle(&brush, x, y, w_, h_);
        }
        void Disc(float x, float y, float r, COLORREF c, float a = 1)
        {
            Gdiplus::SolidBrush brush(C(c, a));
            g->FillEllipse(&brush, x - r, y - r, r * 2, r * 2);
        }
        // from, to: in half turns, clockwise from the right.
        void Arc(float x, float y, float r, float width, COLORREF c, float a = 1, float from = 0, float to = 2)
        {
            Gdiplus::Pen pen(C(c, a), width);
            if (to - from >= 2)
                g->DrawEllipse(&pen, x - r, y - r, r * 2, r * 2);
            else
                g->DrawArc(&pen, x - r, y - r, r * 2, r * 2, from * 180, (to - from) * 180);
        }
        // A rivet: a small domed steel button.
        void Rivet(float x, float y, float r)
        {
            Disc(x, y + r * 0.35f, r * 1.1f, RGB(20, 16, 12), 0.6f);
            Disc(x, y, r, RGB(126, 118, 106));
            Disc(x - r * 0.25f, y - r * 0.25f, r * 0.55f, RGB(214, 206, 192));
            Arc(x, y, r, std::max(1.0f, r * 0.25f), RGB(52, 46, 40));
        }
        // The slider's knob: a rivet, lit when its row is.
        void Node(float x, float y, float r, bool lit)
        {
            for (int i = 3; lit && i > 0; i--)
                Disc(x, y, r * (1 + i * 0.4f), kTealLit, 0.12f);
            Rivet(x, y, r);
        }
        // Worn steel, as the frames of the game's menus: brushed, a lit top edge, cut corners
        // and a rivet in each.
        void Steel(float x, float y, float w_, float h_, float cut, bool rivets = true)
        {
            const float u = std::max(1.0f, 2 * s_k);
            const Gdiplus::PointF p[8] = { { x + cut, y }, { x + w_ - cut, y }, { x + w_, y + cut }, { x + w_, y + h_ - cut },
                                           { x + w_ - cut, y + h_ }, { x + cut, y + h_ }, { x, y + h_ - cut }, { x, y + cut } };
            Gdiplus::LinearGradientBrush grad(Gdiplus::PointF(0, y - 1), Gdiplus::PointF(0, y + h_ + 1), C(RGB(178, 168, 152)), C(RGB(112, 102, 88)));
            g->FillPolygon(&grad, p, 8);
            Gdiplus::GraphicsPath path;
            path.AddPolygon(p, 8);
            g->SetClip(&path);
            uint32_t seed = 0x9E3779B9u ^ uint32_t(w_) * 131u;
            for (float ly = y + u; ly < y + h_; ly += 1.5f * u)
            {
                seed = seed * 1664525u + 1013904223u;
                const float a = float((seed >> 24) % 18 + 4) / 255;
                Line(x, ly, x + w_, ly, u / 2, seed & 0x100 ? RGB(255, 250, 240) : RGB(40, 30, 20), a);
            }
            for (int i = 0; i < 6; i++)
            {
                seed = seed * 1664525u + 1013904223u;
                Disc(x + w_ * float(seed % 1000) / 1000, y + h_ * float((seed >> 10) % 1000) / 1000, (5 + float((seed >> 20) % 10)) * s_k,
                     RGB(96, 60, 36), 0.12f);
            }
            g->ResetClip();
            // The bevel: a chamfer round the face, lit at the top and left, shaded at the bottom and right.
            {
                const float b = std::min(cut * 0.45f, 9 * s_k);
                const Gdiplus::PointF in[8] = { { x + cut, y + b }, { x + w_ - cut, y + b }, { x + w_ - b, y + cut }, { x + w_ - b, y + h_ - cut },
                                                { x + w_ - cut, y + h_ - b }, { x + cut, y + h_ - b }, { x + b, y + h_ - cut }, { x + b, y + cut } };
                for (int i = 0; i < 8; i++)
                {
                    const int j = (i + 1) % 8;
                    const Gdiplus::PointF q[4] = { p[i], p[j], in[j], in[i] };
                    const float lit = (i == 0 || i == 7) ? 0.5f : (i == 1 || i == 6) ? 0.25f : (i == 2 || i == 5) ? -0.25f : -0.5f;
                    Gdiplus::SolidBrush face(lit > 0 ? C(RGB(255, 250, 238), lit * 0.55f) : C(RGB(20, 14, 10), -lit * 0.75f));
                    g->FillPolygon(&face, q, 4);
                }
            }
            Gdiplus::Pen dark(C(RGB(38, 32, 26)), 1.5f * u);
            g->DrawPolygon(&dark, p, 8);
            Line(x + cut, y + u, x + w_ - cut, y + u, u / 2, RGB(236, 228, 214), 0.86f);
            if (rivets && h_ > 60 * s_k && w_ > 90 * s_k)
            {
                const float r = 6 * s_k, in = cut * 0.5f + 14 * s_k;
                for (int i = 0; i < 4; i++)
                    Rivet(i & 1 ? x + w_ - in : x + in, i & 2 ? y + h_ - in : y + in, r);
            }
        }
        // A dark recess cut into steel, where the options sit.
        void Recess(float x, float y, float w_, float h_)
        {
            const float u = std::max(1.0f, 2 * s_k);
            Rect(x, y, w_, h_, RGB(28, 20, 15), 0.96f);
            Shade(x, y, w_, 18 * s_k, RGB(0, 0, 0), 0.47f, RGB(0, 0, 0), 0);
            Gdiplus::Pen edge(C(RGB(16, 10, 8)), 1.5f * u);
            g->DrawRectangle(&edge, x, y, w_, h_);
            Line(x, y + h_ + u, x + w_, y + h_ + u, u / 2, RGB(236, 228, 214), 0.47f);
        }
        // One of the game's menu plates: dark brown, its top edge stepping up near the right as
        // the game's do; the chosen one lit cream.
        void Plate(float x, float y, float w_, float h_, bool lit, bool hot = false)
        {
            // A thick slab: a shadow, the edge below the face, then the face; the lit one stands proud.
            const float th = std::max(2.0f, h_ * 0.13f), lift = lit ? th * 0.7f : hot ? th * 0.3f : 0;
            Rect(x + th * 0.6f, y + th * 1.2f, w_ - th * 0.6f, h_ - th * 1.2f, RGB(0, 0, 0), lit ? 0.45f : 0.3f);
            PlateFace(x, y + th - lift, w_ - th * 0.6f, h_ - th, lit, hot, true);
            PlateFace(x, y - lift + th * 0.7f, w_ - th * 0.6f, h_ - th * 1.7f, lit, hot, false);
        }
        void PlateFace(float x, float y, float w_, float h_, bool lit, bool hot, bool edge)
        {
            const float u = std::max(1.0f, 2 * s_k), step = std::min(h_ * 0.32f, 16 * s_k), sx = x + w_ * 0.66f;
            const Gdiplus::PointF p[6] = { { x, y + step }, { sx, y + step }, { sx + step * 1.6f, y }, { x + w_, y }, { x + w_, y + h_ }, { x, y + h_ } };
            if (lit && !edge)
                for (int i = 1; i <= 2; i++)
                    Rect(x - i * u * 0.5f, y - i * u * 0.5f, w_ + i * u, h_ + i * u, RGB(255, 236, 190), 0.08f);
            COLORREF top = lit ? RGB(250, 238, 206) : hot ? RGB(104, 74, 56) : RGB(86, 60, 45);
            COLORREF bottom = lit ? RGB(196, 172, 128) : hot ? RGB(70, 48, 36) : RGB(56, 38, 29);
            if (edge)
                top = lit ? RGB(150, 118, 76) : RGB(40, 26, 19), bottom = lit ? RGB(104, 80, 50) : RGB(24, 15, 11);
            Gdiplus::LinearGradientBrush grad(Gdiplus::PointF(0, y - 1), Gdiplus::PointF(0, y + h_ + 1), C(top), C(bottom));
            g->FillPolygon(&grad, p, 6);
            if (edge)
                return;
            Gdiplus::Pen rim(lit ? C(RGB(255, 250, 232)) : C(RGB(150, 116, 90), 0.67f), 1.5f * u);
            g->DrawLines(&rim, p, 4);
            Line(x, y + h_, x + w_, y + h_, 1.5f * u, RGB(24, 16, 12));
            Line(x + w_, y + h_, x + w_, y, u, RGB(30, 20, 14), 0.8f);
        }
        // The game's double arrow at either side of a value.
        void Chevrons(float x, float y, float s, int dir, COLORREF c, float a = 1)
        {
            Gdiplus::Pen pen(C(c, a), std::max(1.2f, s * 0.26f));
            for (int i = 0; i < 2; i++)
            {
                const float at = x + (i - 0.5f) * s * 0.8f;
                const Gdiplus::PointF p[3] = { { at - dir * s * 0.35f, y - s * 0.75f }, { at + dir * s * 0.35f, y }, { at - dir * s * 0.35f, y + s * 0.75f } };
                g->DrawLines(&pen, p, 3);
            }
        }
        // A flat button with a cut corner.
        void Cut(float x, float y, float w_, float h_, float cut, COLORREF line, float fill, float edge)
        {
            const Gdiplus::PointF p[5] = { { x, y }, { x + w_ - cut, y }, { x + w_, y + cut }, { x + w_, y + h_ }, { x, y + h_ } };
            Gdiplus::SolidBrush brush(C(line, fill));
            Gdiplus::Pen pen(C(line, edge), std::max(1.0f, 2 * s_k));
            g->FillPolygon(&brush, p, 5);
            g->DrawPolygon(&pen, p, 5);
        }
    };

    // ---- Lettering: Segoe UI Semibold for headings and labels (as F1, close to the game's), Segoe UI for values ----
    inline Gdiplus::Font& Font(float px, bool title)
    {
        static std::map<std::pair<int, bool>, std::unique_ptr<Gdiplus::Font>> cache;
        auto& f = cache[{ int(px * 4), title }];
        for (const wchar_t* name : { title ? L"Segoe UI Semibold" : L"Segoe UI", L"Segoe UI", L"Arial" })
            if (!f)
            {
                Gdiplus::FontFamily family(name);
                if (family.IsAvailable())
                    f = std::make_unique<Gdiplus::Font>(&family, px, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
            }
        if (!f)
            f = std::make_unique<Gdiplus::Font>(Gdiplus::FontFamily::GenericSansSerif(), px, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        return *f;
    }
    inline Gdiplus::StringFormat& Format()
    {
        static std::unique_ptr<Gdiplus::StringFormat> f;
        if (!f)
        {
            f.reset(Gdiplus::StringFormat::GenericTypographic()->Clone());
            f->SetFormatFlags(f->GetFormatFlags() | Gdiplus::StringFormatFlagsMeasureTrailingSpaces);
        }
        return *f;
    }
    struct Style { float size; bool title; float gap; };   // units; gap: between letters
    inline float Width(const std::wstring& text, const Style& s)
    {
        static Canvas c(1, 1);
        Gdiplus::RectF box;
        float w = 0;
        if (s.gap <= 0)
        {
            c.g->MeasureString(text.c_str(), INT(text.size()), &Font(s.size * s_k, s.title), Gdiplus::PointF(0, 0), &Format(), &box);
            return box.Width;
        }
        for (wchar_t ch : text)
        {
            c.g->MeasureString(&ch, 1, &Font(s.size * s_k, s.title), Gdiplus::PointF(0, 0), &Format(), &box);
            w += box.Width + s.gap * s_k;
        }
        return w;
    }
    // y is the middle of the capitals; smaller if it is wider than `room` (0: no limit). Returns the width.
    inline float Text(Canvas& c, Style s, float x, float y, float room, const Gdiplus::Brush& brush, const std::wstring& text, UINT align = TA_LEFT)
    {
        float w = Width(text, s);
        while (room > 0 && w > room && s.size > 15)
            s.size -= 1, s.gap *= 0.95f, w = Width(text, s);
        Gdiplus::Font& font = Font(s.size * s_k, s.title);
        Gdiplus::FontFamily family;
        font.GetFamily(&family);
        const float px = s.size * s_k, ascent = px * family.GetCellAscent(0) / std::max<float>(1, family.GetEmHeight(0));
        const float top = std::round(y + px * 0.355f) - ascent;   // on a whole pixel: crisp feet
        x = align == TA_CENTER ? x - w / 2 : align == TA_RIGHT ? x - w : x;
        if (s.gap <= 0)
            c.g->DrawString(text.c_str(), INT(text.size()), &font, Gdiplus::PointF(x, top), &Format(), &brush);
        else
            for (wchar_t ch : text)
            {
                Gdiplus::RectF box;
                c.g->DrawString(&ch, 1, &font, Gdiplus::PointF(x, top), &Format(), &brush);
                c.g->MeasureString(&ch, 1, &font, Gdiplus::PointF(0, 0), &Format(), &box);
                x += box.Width + s.gap * s_k;
            }
        return w;
    }
    inline float Text(Canvas& c, Style s, float x, float y, float room, COLORREF col, const std::wstring& text, UINT align = TA_LEFT, float a = 1)
    {
        Gdiplus::SolidBrush brush(C(col, a));
        return Text(c, s, x, y, room, brush, text, align);
    }
    // ---- The page behind it all ----
    constexpr float kHeadY = 28, kHeadH = 120, kColX = 40, kColW = 520, kBodyY = 175, kBodyB = 868;
    constexpr float kHintY = 885, kFootY = 950;
    constexpr float kArtX = 618, kArtY = 40, kArtH = 96, kArtW = kArtH * 2.7f;   // the logo (launcher_banner.jpg), if there is one
    constexpr float kOptX = 590, kOptW = 1290, kInset = 26;
    constexpr float kPanelX = kOptX + kInset + 20, kPanelY = kBodyY + kInset + 13, kRowW = kOptW - kInset * 2 - 40, kRowH = 61;
    // Where a row's value starts and how wide it is; how long a slider is.
    constexpr float kValueX = 520, kValueW = 660, kSliderW = 500;
    // The section plates in the left column.
    constexpr float kTabX = kColX + 26, kTabW = kColW - 52, kTabTop = kBodyY + 36;
    inline float TabPitch(int count) { return std::min(78.0f, (kBodyB - kTabTop - 40) / float(std::max(1, count))); }
    inline float ItemY(int i, int count) { return kTabTop + TabPitch(count) * (float(i) + 0.5f); }

    inline std::unique_ptr<Canvas> s_page, s_wall;   // without / with the open section

    // art: a banner for the heading bar (kArtW x kArtH units), or null.
    inline void PaintPage(HBITMAP art, const std::wstring& version)
    {
        s_page = std::make_unique<Canvas>(K(1920), K(1080));
        s_wall = std::make_unique<Canvas>(K(1920), K(1080));
        Canvas& c = *s_page;
        const float k = s_k, W = float(c.w), H = float(c.h), u = std::max(1.0f, 2 * k);

        // The blueprint page the game shows behind its menus.
        c.Shade(0, 0, W, H, RGB(64, 76, 90), 1, RGB(30, 37, 46), 1);
        for (int i = 1; i * 48 < 1920; i++)
            c.Line(i * 48 * k, 0, i * 48 * k, H, u / 2, RGB(205, 222, 236), i % 4 == 0 ? 0.13f : 0.055f);
        for (int i = 1; i * 48 < 1080; i++)
            c.Line(0, i * 48 * k, W, i * 48 * k, u / 2, RGB(205, 222, 236), i % 4 == 0 ? 0.13f : 0.055f);

        // The frames' shadows on the page, soft, below and to the right.
        auto shadow = [&](float x, float y, float w, float h) {
            for (int i = 4; i >= 1; i--)
                c.Rect((x + 4 + i * 3) * k, (y + 8 + i * 3) * k, w * k, h * k, RGB(0, 0, 0), 0.09f);
        };
        shadow(kOptX, kHeadY, kOptW, kHeadH);
        shadow(kColX, kHeadY, kColW, kHeadH);
        shadow(kColX, kBodyY, kColW, kBodyB - kBodyY);
        shadow(kOptX, kBodyY, kOptW, kBodyB - kBodyY);
        shadow(kColX, kHintY, 1920 - kColX * 2, kFootY - kHintY - 4);
        // The heading bar: the banner if there is one, else the game's name and the version.
        c.Steel(kOptX * k, kHeadY * k, kOptW * k, kHeadH * k, 22 * k);
        DIBSECTION d{};
        const std::wstring name = L"Eat Lead Recompiled";
        if (art && c.bits && GetObjectW(art, sizeof(d), &d) && d.dsBm.bmBits && d.dsBm.bmBitsPixel == 32)
        {
            // The logo set into the bar, then "Recompiled" and the version beside it.
            c.Recess((kArtX - 3) * k, (kArtY - 3) * k, (kArtW + 6) * k, (kArtH + 6) * k);
            c.Finish();
            const uint8_t* from = static_cast<const uint8_t*>(d.dsBm.bmBits);
            for (int y = 0; y < d.dsBm.bmHeight; y++)
                for (int x = 0; x < d.dsBm.bmWidth; x++)
                {
                    const uint8_t* q = from + size_t(y) * d.dsBm.bmWidthBytes + size_t(x) * 4;
                    c.Blend(K(kArtX) + x, K(kArtY) + y, RGB(q[2], q[1], q[0]), 1);
                }
            const float tx = (kArtX + kArtW + 34) * k, ty = (kHeadY + kHeadH / 2) * k;
            Text(c, { 44, true, 0 }, tx + u, ty + u, 0, RGB(255, 250, 240), L"Recompiled", TA_LEFT, 0.4f);
            Text(c, { 44, true, 0 }, tx, ty, 0, kInk, L"Recompiled");
            Text(c, { 26, true, 0 }, (kOptX + kOptW - 52) * k, ty, 0, kInk, version, TA_RIGHT);
        }
        else
        {
            Text(c, { 40, true, 0 }, (kOptX + 52) * k + u, (kHeadY + kHeadH / 2) * k + u, 0, RGB(255, 250, 240), name, TA_LEFT, 0.4f);
            Text(c, { 40, true, 0 }, (kOptX + 52) * k, (kHeadY + kHeadH / 2) * k, 0, kInk, name);
            Text(c, { 26, true, 0 }, (kOptX + kOptW - 52) * k, (kHeadY + kHeadH / 2) * k, 0, kInk, version, TA_RIGHT);
        }

        // The sections' frame.
        c.Steel(kColX * k, kBodyY * k, kColW * k, (kBodyB - kBodyY) * k, 26 * k);
        // The options' frame.
        c.Steel(kOptX * k, kBodyY * k, kOptW * k, (kBodyB - kBodyY) * k, 26 * k);
        c.Recess((kOptX + kInset) * k, (kBodyY + kInset) * k, (kOptW - kInset * 2) * k, (kBodyB - kBodyY - kInset * 2) * k);
        // The hint bar.
        c.Steel(kColX * k, kHintY * k, (1920 - kColX * 2) * k, (kFootY - kHintY - 4) * k, 14 * k, false);
        c.Finish();
    }

    // The page with its section open: its name on the heading's steel tab, and the dark slot
    // the section plates sit in.
    inline void PaintSection(const std::wstring& name, int, int count)
    {
        if (!s_page || !s_wall)
            return;
        Canvas& c = *s_wall;
        c.Copy(*s_page, 0, 0);
        const float k = s_k, u = std::max(1.0f, 2 * k);
        c.Rect((kTabX - 6) * k, (kTabTop - 6) * k, (kTabW + 12) * k, (TabPitch(count) * float(count) + 10) * k, RGB(22, 16, 12));
        c.Steel(kColX * k, kHeadY * k, kColW * k, kHeadH * k, 22 * k);
        const Style big{ 64, true, 0 };
        const float x = (kColX + 48) * k, y = (kHeadY + kHeadH / 2 - 3) * k;
        Text(c, big, x + 2 * u, y + 2 * u, (kColW - 90) * k, RGB(30, 24, 18), name, TA_LEFT, 0.8f);
        Text(c, big, x, y, (kColW - 90) * k, kWhite, name);
        c.Finish();
    }

    // ---- Rows ----
    struct RowData
    {
        Kind kind = Kind::Button;
        std::wstring button, help, suffix;
        std::vector<std::wstring> items;
        int value = 0, lo = 0, hi = 100;
        bool on = false;   // a tab: its section is the open one
        bool dragging = false;
    };
    inline RowData* Data(HWND h) { return reinterpret_cast<RowData*>(GetWindowLongPtrW(h, GWLP_USERDATA)); }

    inline HWND s_lit = nullptr, s_help = nullptr;   // the chosen row; where its help goes
    inline std::wstring s_sectionHelp;

    inline void Light(HWND row)
    {
        if (row == s_lit)
            return;
        HWND before = s_lit;
        s_lit = row;
        for (HWND h : { before, row })
            if (h && IsWindow(h))
                InvalidateRect(h, nullptr, FALSE);
        RowData* d = row ? Data(row) : nullptr;
        if (s_help)
            SetWindowTextW(s_help, d && !d->help.empty() ? d->help.c_str() : s_sectionHelp.c_str());
    }

    inline std::wstring TextOf(HWND h)
    {
        std::wstring s(size_t(GetWindowTextLengthW(h)) + 1, L'\0');
        s.resize(size_t(GetWindowTextW(h, s.data(), int(s.size()))));
        return s;
    }

    inline void PaintRow(HWND hwnd, Canvas& c)
    {
        RowData& d = *Data(hwnd);
        RECT r;
        GetWindowRect(hwnd, &r);
        MapWindowPoints(nullptr, GetParent(hwnd), reinterpret_cast<POINT*>(&r), 2);
        if (s_wall)
            c.Copy(*s_wall, r.left, r.top);
        const bool enabled = IsWindowEnabled(hwnd), lit = hwnd == s_lit && enabled;
        const float k = s_k, u = std::max(1.0f, 2 * k), w = float(c.w), h = float(c.h), mid = h / 2;
        const std::wstring text = TextOf(hwnd);

        if (d.kind == Kind::Help)
        {
            // One line, or two smaller ones.
            const COLORREF ink = RGB(16, 20, 22);
            if (Style s{ 28, false, 0 }; Width(text, s) <= w)
                Text(c, s, w / 2, mid, 0, ink, text, TA_CENTER);
            else
            {
                s.size = 23;
                size_t cut = text.rfind(L' ', text.size() / 2 + 8);
                cut = cut == std::wstring::npos ? text.size() : cut;
                Text(c, s, w / 2, mid - 12.5f * k, w, ink, text.substr(0, cut), TA_CENTER);
                Text(c, s, w / 2, mid + 12.5f * k, w, ink, text.substr(std::min(cut + 1, text.size())), TA_CENTER);
            }
            return;
        }
        if (d.kind == Kind::Note)
        {
            Text(c, { 23, false, 0 }, 0, mid, w, kWhite, text, TA_LEFT, 0.85f);
            return;
        }
        if (d.kind == Kind::Tab)
        {
            // A plate of the game's main menu; the open section's lit cream.
            c.Plate(u, 3 * u, w - 2 * u, h - 6 * u, d.on, lit);
            const Style s{ 36, true, 0 };
            Text(c, s, 20 * k, mid + u, w - 30 * k, d.on ? kInk : lit ? RGB(255, 255, 255) : kWhite, text);
            if (lit)
            {
                Gdiplus::Pen pen(C(kTealLit), 1.5f * u);
                c.g->DrawRectangle(&pen, u, u, w - 2 * u, h - 2 * u);
            }
            return;
        }
        if (d.kind == Kind::Foot || d.kind == Kind::Play)
        {
            const bool play = d.kind == Kind::Play;
            if (play)
            {
                // Play: the game's lit cream plate, glowing when chosen.
                c.Plate(4 * u, 4 * u, w - 8 * u, h - 8 * u, enabled, lit);
                if (lit)
                {
                    Gdiplus::Pen pen(C(kTealLit), 2 * u);
                    c.g->DrawRectangle(&pen, u, u, w - 2 * u, h - 2 * u);
                }
                Text(c, { 58, true, 0 }, w / 2, mid, w - 30 * k, enabled ? kInk : kOff, text, TA_CENTER);
                return;
            }
            c.Steel(2 * u, 2 * u, w - 4 * u, h - 4 * u, 12 * k, false);
            if (lit)
            {
                Gdiplus::Pen pen(C(RGB(255, 244, 214)), 2 * u);
                c.g->DrawRectangle(&pen, u, u, w - 2 * u, h - 2 * u);
            }
            Text(c, { 27, true, 0 }, w / 2 + u / 2, mid + u / 2, w - 30 * k, RGB(255, 250, 240), text, TA_CENTER, 0.35f);
            Text(c, { 27, true, 0 }, w / 2, mid, w - 30 * k, enabled ? RGB(44, 38, 32) : kOff, text, TA_CENTER);
            return;
        }

        // An option: a brown plate, the label and the value; the chosen one lit cream.
        const float vx = kValueX * k, vw = kValueW * k;
        c.Plate(0, 0, w - u, h - 5 * k, lit, false);
        const float y = mid - 3 * k;
        Text(c, { 30, true, 0 }, 18 * k, y, vx - 30 * k, !enabled ? kOff : lit ? kInk : kWhite, text);
        const COLORREF ink = lit ? kInk : kWhite;
        const Style plain{ 27, false, 0 };
        if (d.kind == Kind::Slider)
        {
            const float x1 = vx + kSliderW * k, x = vx + kSliderW * k * float(d.value - d.lo) / float(std::max(1, d.hi - d.lo));
            c.Line(vx, y, x1, y, 5 * u, RGB(20, 14, 10), 0.8f);
            c.Line(vx, y + 2 * u, x1, y + 2 * u, u / 2, RGB(255, 240, 210), 0.2f);
            c.Line(vx, y, x, y, 3 * u, lit ? RGB(150, 106, 60) : kTeal);
            c.Node(x, y, (lit ? 12 : 10) * k, lit);
            Text(c, plain, vx + vw - 12 * k, y, 0, ink, std::to_wstring(d.value) + d.suffix, TA_RIGHT);
            return;
        }
        if (d.kind == Kind::Button)
        {
            const Style s{ 25, true, 0 };
            const float bw = Width(d.button, s) + 50 * k, bh = 42 * k;
            c.Steel(vx, y - bh / 2, bw, bh, 10 * k, false);
            Text(c, s, vx + bw / 2, y, 0, enabled ? RGB(44, 38, 32) : kOff, d.button, TA_CENTER);
            return;
        }
        const bool off = d.kind == Kind::Check && !d.value;
        const std::wstring value = d.kind == Kind::Check ? (d.value ? L"On" : L"Off")
                                   : d.value >= 0 && size_t(d.value) < d.items.size() ? d.items[size_t(d.value)] : L"";
        Text(c, plain, vx + vw / 2, y, vw - 100 * k, off ? (lit ? RGB(120, 104, 84) : kOff) : ink, value, TA_CENTER);
        for (int side : { -1, 1 })
            c.Chevrons(vx + (side < 0 ? 22 * k : vw - 22 * k), y, 12 * k, side, lit ? RGB(110, 80, 54) : RGB(190, 170, 140), lit ? 1 : 0.45f);
    }

    // ---- The list that opens from a row (an owner-drawn menu) ----
    struct MenuItem { int id; std::wstring text; bool current; };   // id 0: a line
    inline std::vector<MenuItem> s_menuItems;
    inline int PickFrom(HWND owner, const std::vector<MenuItem>& items, POINT at, UINT align)
    {
        s_menuItems = items;
        HMENU menu = CreatePopupMenu();
        MENUINFO mi{ sizeof(mi) };
        mi.fMask = MIM_BACKGROUND;
        mi.hbrBack = theme::Brush(RGB(10, 14, 15));
        SetMenuInfo(menu, &mi);
        for (size_t i = 0; i < s_menuItems.size(); i++)
            AppendMenuW(menu, MF_OWNERDRAW | (s_menuItems[i].id ? 0 : MF_DISABLED), UINT_PTR(s_menuItems[i].id), LPCWSTR(i));
        const int pick = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_TOPALIGN | align, at.x, at.y, 0, owner, nullptr);
        DestroyMenu(menu);
        return pick;
    }
    inline POINT BelowValue(HWND row)
    {
        RECT r;
        GetWindowRect(row, &r);
        return { r.left + K(kValueX) + (Data(row)->kind == Kind::Button ? 0 : K(kValueW) / 2), r.bottom - K(4) };
    }
    // For the window's WM_MEASUREITEM / WM_DRAWITEM.
    inline bool MenuMessage(UINT msg, LPARAM lp)
    {
        if (msg == WM_MEASUREITEM)
        {
            auto& m = *reinterpret_cast<MEASUREITEMSTRUCT*>(lp);
            if (m.CtlType != ODT_MENU || m.itemData >= s_menuItems.size())
                return false;
            m.itemWidth = UINT(std::max(int(Width(s_menuItems[m.itemData].text, { 27, false, 0 })) + K(30), K(300)));
            m.itemHeight = UINT(s_menuItems[m.itemData].id ? K(48) : K(14));
            return true;
        }
        if (msg == WM_DRAWITEM)
        {
            auto& d = *reinterpret_cast<DRAWITEMSTRUCT*>(lp);
            if (d.CtlType != ODT_MENU || d.itemData >= s_menuItems.size())
                return false;
            const MenuItem& item = s_menuItems[d.itemData];
            const int w = d.rcItem.right - d.rcItem.left, h = d.rcItem.bottom - d.rcItem.top;
            Canvas c(w, h);
            RECT all{ 0, 0, w, h };
            FillRect(c.dc, &all, theme::Brush(RGB(46, 34, 27)));
            const bool hot = item.id && (d.itemState & ODS_SELECTED);
            if (!item.id)
                c.Line(float(K(16)), h * 0.5f, float(w - K(16)), h * 0.5f, 1, kTeal, 0.5f);
            else
            {
                if (hot)
                    c.Shade(0, 0, float(w), float(h), RGB(250, 238, 206), 1, RGB(196, 172, 128), 1);
                Text(c, { 27, false, 0 }, float(K(22)), h * 0.5f, float(w - K(30)), hot ? kInk : item.current ? kTeal : kWhite, item.text);
            }
            c.Finish();
            BitBlt(d.hDC, d.rcItem.left, d.rcItem.top, w, h, c.dc, 0, 0, SRCCOPY);
            return true;
        }
        return false;
    }

    inline void Clicked(HWND h) { SendMessageW(GetParent(h), WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(h), BN_CLICKED), LPARAM(h)); }

    inline void Change(HWND h, int by)
    {
        RowData& d = *Data(h);
        if (d.kind == Kind::Check)
            d.value = !d.value;
        else if (d.kind == Kind::List && !d.items.empty())
            d.value = (d.value + by + int(d.items.size())) % int(d.items.size());
        else if (d.kind == Kind::Slider)
            d.value = std::clamp(d.value + by * std::max(1, (d.hi - d.lo) / 100), d.lo, d.hi);
        InvalidateRect(h, nullptr, FALSE);
    }
    inline void Press(HWND h)
    {
        RowData& d = *Data(h);
        if (d.kind == Kind::Check)
            Change(h, 1);
        else if (d.kind == Kind::List)
        {
            std::vector<MenuItem> items;
            for (size_t i = 0; i < d.items.size(); i++)
                items.push_back({ int(i) + 1, d.items[i], int(i) == d.value });
            if (int pick = PickFrom(GetParent(h), items, BelowValue(h), TPM_CENTERALIGN))
                d.value = pick - 1;
            InvalidateRect(h, nullptr, FALSE);
        }
        else if (d.kind != Kind::Slider)
            Clicked(h);
    }

    // Between the ring and the options.
    inline void FocusRing(HWND from)
    {
        for (HWND h = GetWindow(GetParent(from), GW_CHILD); h; h = GetWindow(h, GW_HWNDNEXT))
            if (RowData* d = Data(h); d && d->kind == Kind::Tab && d->on)
                SetFocus(h);
    }
    inline void FocusOptions(HWND from)
    {
        for (HWND h = GetWindow(GetParent(from), GW_CHILD); h; h = GetWindow(h, GW_HWNDNEXT))
            if (RowData* d = Data(h); d && d->kind != Kind::Tab && IsWindowVisible(h))
            {
                SetFocus(h);
                return;
            }
    }

    inline LRESULT CALLBACK RowProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
    {
        RowData* d = Data(h);
        if (!d)
            return DefWindowProcW(h, msg, wp, lp);
        const bool still = d->kind == Kind::Help || d->kind == Kind::Note;
        auto drag = [&](int x) {
            const float w = float(K(kSliderW)), t = std::clamp((x - K(kValueX)) / w, 0.0f, 1.0f);
            d->value = d->lo + int(std::lround(t * float(d->hi - d->lo)));
            InvalidateRect(h, nullptr, FALSE);
        };
        switch (msg)
        {
        case WM_NCDESTROY:
            if (s_lit == h) s_lit = nullptr;
            if (s_help == h) s_help = nullptr;
            SetWindowLongPtrW(h, GWLP_USERDATA, 0);
            delete d;
            break;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT:
        {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT r;
            GetClientRect(h, &r);
            Canvas c(r.right, r.bottom);
            PaintRow(h, c);
            c.Finish();
            BitBlt(dc, 0, 0, r.right, r.bottom, c.dc, 0, 0, SRCCOPY);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_SETTEXT:
        case WM_ENABLE:
            InvalidateRect(h, nullptr, FALSE);
            break;
        case WM_NCHITTEST: return still ? HTTRANSPARENT : HTCLIENT;
        case WM_GETDLGCODE:
        {
            LRESULT code = DLGC_WANTARROWS;
            if (lp && reinterpret_cast<MSG*>(lp)->message == WM_KEYDOWN && wp == VK_RETURN)
                code |= DLGC_WANTMESSAGE;
            return code;
        }
        case WM_SETFOCUS:
            Light(h);
            return 0;
        case WM_MOUSEMOVE:
        {
            // Only when the mouse really moved: a list closing over a row must not choose it.
            static POINT last{ -1, -1 };
            POINT now;
            GetCursorPos(&now);
            if (now.x != last.x || now.y != last.y)
                Light(h);
            last = now;
            if (d->dragging)
                drag(GET_X_LPARAM(lp));
            return 0;
        }
        case WM_LBUTTONDBLCLK:
        case WM_LBUTTONDOWN:
        {
            SetFocus(h);
            const int x = GET_X_LPARAM(lp), left = K(kValueX), w = K(kValueW);
            if (d->kind == Kind::Slider)
            {
                if (x >= left - K(16) && x <= left + K(kSliderW) + K(16))
                {
                    d->dragging = true;
                    SetCapture(h);
                    drag(x);
                }
            }
            else if (d->kind == Kind::List && x < left + K(45) && x > left - K(20))
                Change(h, -1);
            else if (d->kind == Kind::List && x > left + w - K(45))
                Change(h, 1);
            else
                Press(h);
            return 0;
        }
        case WM_LBUTTONUP:
            if (d->dragging)
                ReleaseCapture();
            return 0;
        case WM_CAPTURECHANGED:
            d->dragging = false;
            return 0;
        case WM_KEYDOWN:
            switch (wp)
            {
            case VK_LEFT:
            case VK_RIGHT:
                if (d->kind == Kind::Tab)
                {
                    if (wp == VK_RIGHT)
                        FocusOptions(h);
                }
                else if (d->kind == Kind::Foot || d->kind == Kind::Play)
                    SetFocus(GetNextDlgTabItem(GetParent(h), h, wp == VK_LEFT));
                else if (d->kind != Kind::Button)
                    Change(h, wp == VK_LEFT ? -1 : 1);
                else if (wp == VK_LEFT)
                    FocusRing(h);
                return 0;
            case VK_UP:
            case VK_DOWN:
            {
                HWND next = GetNextDlgTabItem(GetParent(h), h, wp == VK_UP);
                RowData* n = next ? Data(next) : nullptr;
                if (d->kind == Kind::Tab)   // along the ring, showing each section
                {
                    if (n && n->kind == Kind::Tab)
                    {
                        SetFocus(next);
                        Clicked(next);
                    }
                }
                else if (n && n->kind == Kind::Tab)   // up from the first option
                    FocusRing(h);
                else if (n)
                    SetFocus(next);
                return 0;
            }
            case VK_RETURN:
            case VK_SPACE:
                if (d->kind == Kind::Tab)
                    FocusOptions(h);
                else
                    Press(h);
                return 0;
            }
            break;
        // What the rows stand for.
        case CB_ADDSTRING:
            d->items.push_back(reinterpret_cast<const wchar_t*>(lp));
            return LRESULT(d->items.size()) - 1;
        case CB_GETCURSEL:
        case BM_GETCHECK:
        case TBM_GETPOS: return d->value;
        case CB_SETCURSEL:
        case BM_SETCHECK:
            d->value = int(wp);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case TBM_SETRANGE:
            d->lo = short(LOWORD(lp)), d->hi = short(HIWORD(lp));
            return 0;
        case TBM_SETPOS:
            d->value = std::clamp(int(lp), d->lo, d->hi);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }

    inline void Register(HINSTANCE instance)
    {
        static ULONG_PTR token;
        Gdiplus::GdiplusStartupInput input;
        Gdiplus::GdiplusStartup(&token, &input, nullptr);
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = RowProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        RegisterClassExW(&wc);
    }

    // x, y, w, h: units of the 1920 x 1080 layout.
    inline HWND Make(HWND parent, Kind kind, int id, const wchar_t* text, float x, float y, float w, float h, const wchar_t* help = L"")
    {
        const bool still = kind == Kind::Help || kind == Kind::Note;
        HWND c = CreateWindowExW(0, kClass, text, WS_CHILD | WS_VISIBLE | (still ? 0 : WS_TABSTOP), K(x), K(y), K(x + w) - K(x), K(y + h) - K(y), parent,
                                 reinterpret_cast<HMENU>(intptr_t(id)), GetModuleHandleW(nullptr), nullptr);
        auto* d = new RowData;
        d->kind = kind;
        d->help = help;
        SetWindowLongPtrW(c, GWLP_USERDATA, LONG_PTR(d));
        if (kind == Kind::Help)
            s_help = c;
        return c;
    }
}
