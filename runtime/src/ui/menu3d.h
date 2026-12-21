// Drawing shared by the game's overlay (gpu/xenia_bridge.cpp) and the launcher: text, button
// prompts, and the steel frames and brown plates of the pop-ups and the on-screen keyboard.
// The menus themselves are comic pages (comic.h). Dear ImGui draw lists; positions are pixels.
#pragma once

#include "third_party/imgui/imgui.h"
#include "third_party/imgui/imgui_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace el::menu3d
{
    inline ImFont* s_fontRegular = nullptr;
    inline ImFont* s_fontBold = nullptr;
    inline ImFont* s_fontTitle = nullptr;   // labels (Saira SemiBold, rasterised large)
    inline ImFont* s_fontHead = nullptr;    // the big headings (Teko SemiBold)

    // ---- Drawing in the style of the game's own menus (main menu, Select Difficulty, pop-ups) ----
    // kTeal / kTealLit keep their names from the template; here they are the warm gold of the
    // game's lit plates.
    inline constexpr ImU32 kTeal = IM_COL32(226, 190, 128, 255), kTealLit = IM_COL32(255, 238, 200, 255),
                           kWhite = IM_COL32(239, 233, 221, 255), kGrey = IM_COL32(176, 166, 150, 255),
                           kInk = IM_COL32(58, 52, 48, 255);   // text on a lit (cream) plate
    inline ImU32 Fade(ImU32 c, float a)
    {
        return (c & ~IM_COL32_A_MASK) | (ImU32(((c >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(a, 0.0f, 1.0f)) << IM_COL32_A_SHIFT);
    }
    inline ImFont* TitleFont() { return s_fontTitle ? s_fontTitle : ImGui::GetFont(); }
    inline std::string Upper(const char* text)
    {
        std::string out(text);
        for (auto& c : out)
            if (c >= 'a' && c <= 'z')
                c -= 32;
        return out;
    }
    inline ImVec2 Measure(ImFont* font, float size, const char* text, float wrap = 0)
    {
        return font->CalcTextSizeA(size, FLT_MAX, wrap, text);
    }
    // Letter-spaced text; returns its width.
    inline float Spaced(ImDrawList* dl, ImFont* font, float size, ImVec2 at, ImU32 col, const char* text, float gap)
    {
        float x = at.x;
        for (const char* p = text; *p; p++)
        {
            char ch[2] = { *p, 0 };
            dl->AddText(font, size, ImVec2(x, at.y), col, ch);
            x += Measure(font, size, ch).x + gap;
        }
        return x - at.x;
    }
    // The game's double arrow at either side of a value.
    inline void Chevrons(ImDrawList* dl, ImVec2 c, float s, int dir, ImU32 col)
    {
        for (int i = 0; i < 2; i++)
        {
            float x = c.x + (i - 0.5f) * s * 0.8f;
            ImVec2 p[3] = { ImVec2(x - dir * s * 0.35f, c.y - s * 0.75f), ImVec2(x + dir * s * 0.35f, c.y),
                            ImVec2(x - dir * s * 0.35f, c.y + s * 0.75f) };
            dl->AddPolyline(p, 3, col, 0, std::max(1.5f, s * 0.26f));
        }
    }
    // A rivet: a small domed steel button.
    inline void Rivet(ImDrawList* dl, ImVec2 c, float r)
    {
        dl->AddCircleFilled(ImVec2(c.x, c.y + r * 0.35f), r * 1.1f, IM_COL32(20, 16, 12, 150), 16);
        dl->AddCircleFilled(c, r, IM_COL32(126, 118, 106, 255), 16);
        dl->AddCircleFilled(ImVec2(c.x - r * 0.25f, c.y - r * 0.25f), r * 0.55f, IM_COL32(214, 206, 192, 255), 16);
        dl->AddCircle(c, r, IM_COL32(52, 46, 40, 255), 16, std::max(1.0f, r * 0.25f));
    }
    // The slider's knob: a rivet, lit when its row is.
    inline void Node(ImDrawList* dl, ImVec2 c, float r, bool lit)
    {
        if (lit)
            for (int i = 3; i > 0; i--)
                dl->AddCircleFilled(c, r * (1 + i * 0.4f), Fade(kTealLit, 0.12f), 32);
        Rivet(dl, c, r);
    }
    // Worn steel, as the frames of the game's menus: a brushed gradient, a lit top edge, a dark
    // lower one, cut corners and a rivet in each.
    inline void Steel(ImDrawList* dl, ImVec2 lo, ImVec2 hi, float cut, bool rivets = true, float alpha = 1)
    {
        float em = ImGui::GetFontSize(), u = std::max(1.0f, em / 16.0f);
        ImVec2 p[8] = { ImVec2(lo.x + cut, lo.y), ImVec2(hi.x - cut, lo.y), ImVec2(hi.x, lo.y + cut), ImVec2(hi.x, hi.y - cut),
                        ImVec2(hi.x - cut, hi.y), ImVec2(lo.x + cut, hi.y), ImVec2(lo.x, hi.y - cut), ImVec2(lo.x, lo.y + cut) };
        int v0 = dl->VtxBuffer.Size;
        dl->AddConvexPolyFilled(p, 8, IM_COL32(255, 255, 255, int(255 * alpha)));
        ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, v0, dl->VtxBuffer.Size, lo, ImVec2(lo.x, hi.y), IM_COL32(128, 130, 134, 255),
                                                      IM_COL32(50, 51, 54, 255));
        // Brushing and a few bullet holes, fixed so they don't crawl.
        dl->PushClipRect(lo, hi, true);
        uint32_t seed = 0x9E3779B9u ^ uint32_t(hi.x - lo.x) * 131u;
        for (float y = lo.y + 2 * u; y < hi.y; y += 3 * u)
        {
            seed = seed * 1664525u + 1013904223u;
            int a = int((seed >> 24) % 18) + 4;
            dl->AddLine(ImVec2(lo.x, y), ImVec2(hi.x, y), seed & 0x100 ? IM_COL32(255, 250, 240, a) : IM_COL32(40, 30, 20, a), u);
        }
        for (int i = 0; i < 6; i++)
        {
            seed = seed * 1664525u + 1013904223u;
            float x = lo.x + (hi.x - lo.x) * float(seed % 1000) / 1000, y = lo.y + (hi.y - lo.y) * float((seed >> 10) % 1000) / 1000;
            if (i < 4 && (hi.x - lo.x) > em * 12 && (hi.y - lo.y) > em * 6)
            {
                float r = em * (0.13f + float((seed >> 20) % 6) / 60);
                dl->AddCircleFilled(ImVec2(x, y), r * 2.0f, IM_COL32(150, 152, 156, int(60 * alpha)), 16);
                dl->AddCircle(ImVec2(x, y), r * 1.5f, IM_COL32(30, 30, 32, int(120 * alpha)), 16, u);
                dl->AddCircleFilled(ImVec2(x, y), r, IM_COL32(10, 9, 8, int(255 * alpha)), 16);
            }
        }
        dl->PopClipRect();
        dl->AddPolyline(p, 8, IM_COL32(20, 20, 22, int(255 * alpha)), ImDrawFlags_Closed, 1.5f * u);
        dl->AddLine(ImVec2(lo.x + cut, lo.y + u), ImVec2(hi.x - cut, lo.y + u), IM_COL32(222, 224, 228, int(200 * alpha)), u);
        if (rivets && hi.y - lo.y > em * 2.2f && hi.x - lo.x > em * 4)
        {
            float r = em * 0.2f, in = cut * 0.5f + em * 0.45f;
            Rivet(dl, ImVec2(lo.x + in, lo.y + in), r);
            Rivet(dl, ImVec2(hi.x - in, lo.y + in), r);
            Rivet(dl, ImVec2(lo.x + in, hi.y - in), r);
            Rivet(dl, ImVec2(hi.x - in, hi.y - in), r);
        }
    }
    // One of the game's menu plates: dark brown, its top edge stepping up near the right as the
    // game's do; the chosen one is lit cream.
    // A plate is a thick slab: its face, the edge below it and its shadow; the lit one
    // stands proud of the others.
    inline void PlateFace(ImDrawList* dl, ImVec2 lo, ImVec2 hi, bool lit, bool hot, float alpha, bool edge);
    inline void Plate(ImDrawList* dl, ImVec2 lo, ImVec2 hi, bool lit, bool hot = false, float alpha = 1)
    {
        float h = hi.y - lo.y, th = std::max(2.0f, h * 0.13f), lift = lit ? th * 0.7f : hot ? th * 0.3f : 0;
        dl->AddRectFilled(ImVec2(lo.x + th * 0.6f, lo.y + th * 1.4f - lift * 0.3f), ImVec2(hi.x + th * 0.8f, hi.y + th * 0.5f),
                          IM_COL32(0, 0, 0, int((lit ? 110 : 70) * alpha)), th);
        PlateFace(dl, ImVec2(lo.x, lo.y + th - lift), ImVec2(hi.x, hi.y - lift), lit, hot, alpha, true);   // the edge
        PlateFace(dl, ImVec2(lo.x, lo.y - lift), ImVec2(hi.x, hi.y - th - lift), lit, hot, alpha, false);
    }
    inline void PlateFace(ImDrawList* dl, ImVec2 lo, ImVec2 hi, bool lit, bool hot, float alpha, bool edge)
    {
        float em = ImGui::GetFontSize(), u = std::max(1.0f, em / 16.0f), h = hi.y - lo.y;
        float step = std::min(h * 0.32f, em * 0.55f), sx = lo.x + (hi.x - lo.x) * 0.66f;
        ImVec2 p[6] = { ImVec2(lo.x, lo.y + step), ImVec2(sx, lo.y + step), ImVec2(sx + step * 1.6f, lo.y), ImVec2(hi.x, lo.y), hi,
                        ImVec2(lo.x, hi.y) };
        ImU32 top = lit ? IM_COL32(250, 238, 206, 255) : hot ? IM_COL32(104, 74, 56, 255) : IM_COL32(86, 60, 45, 255);
        ImU32 bottom = lit ? IM_COL32(196, 172, 128, 255) : hot ? IM_COL32(70, 48, 36, 255) : IM_COL32(56, 38, 29, 255);
        if (edge)
        {
            top = lit ? IM_COL32(150, 118, 76, 255) : IM_COL32(40, 26, 19, 255);
            bottom = lit ? IM_COL32(104, 80, 50, 255) : IM_COL32(24, 15, 11, 255);
        }
        if (lit && !edge)   // the glow the game's lit plate has
            for (int i = 1; i <= 3; i++)
                dl->AddRectFilled(ImVec2(lo.x - i * 2.5f * u, lo.y - i * 2.5f * u), ImVec2(hi.x + i * 2.5f * u, hi.y + i * 2.5f * u),
                                  IM_COL32(255, 226, 170, int(18 * alpha * (0.7f + 0.6f * std::sin(float(ImGui::GetTime()) * 3.2f) * 0.5f + 0.3f))), em * 0.2f);
        // The two halves: ImGui's convex fill wants the shape split at the step.
        ImVec2 a[4] = { p[0], p[1], ImVec2(sx, hi.y), p[5] };
        ImVec2 b[5] = { p[1], p[2], p[3], p[4], ImVec2(sx, hi.y) };
        int v0 = dl->VtxBuffer.Size;
        const ImDrawListFlags flags = dl->Flags;
        dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;   // no hairline where the halves meet
        dl->AddConvexPolyFilled(a, 4, IM_COL32(255, 255, 255, int(255 * alpha)));
        dl->AddConvexPolyFilled(b, 5, IM_COL32(255, 255, 255, int(255 * alpha)));
        dl->Flags = flags;
        ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, v0, dl->VtxBuffer.Size, lo, ImVec2(lo.x, hi.y), top, bottom);
        if (edge)
            return;
        dl->AddPolyline(p, 4, lit ? IM_COL32(255, 250, 232, int(255 * alpha)) : IM_COL32(150, 116, 90, int(170 * alpha)), 0, 1.5f * u);
        dl->AddLine(ImVec2(lo.x, hi.y), hi, IM_COL32(24, 16, 12, int(255 * alpha)), 1.5f * u);
        dl->AddLine(hi, ImVec2(hi.x, lo.y), IM_COL32(30, 20, 14, int(200 * alpha)), u);
    }
    // The game's round button prompt, as on its own screens (green A and so on).
    inline float PromptKey(ImDrawList* dl, ImVec2 c, float r, const char* text, ImU32 col)
    {
        ImFont* font = s_fontBold ? s_fontBold : ImGui::GetFont();
        dl->AddCircleFilled(c, r * 1.12f, IM_COL32(30, 30, 30, 200), 32);
        dl->AddCircleFilled(c, r, col, 32);
        dl->AddCircleFilled(ImVec2(c.x, c.y - r * 0.35f), r * 0.62f, IM_COL32(255, 255, 255, 60), 32);
        dl->AddCircle(c, r, IM_COL32(230, 230, 230, 200), 32, std::max(1.0f, r * 0.12f));
        float ks = r * 1.25f, w = Measure(font, ks, text).x;
        dl->AddText(font, ks, ImVec2(c.x - w * 0.5f, c.y - ks * 0.55f), IM_COL32_WHITE, text);
        return r * 2;
    }


    // A place on the page and how far in front it is (comic.h Tilt).
    struct V3 { float x = 0, y = 0, z = 0; };
}
