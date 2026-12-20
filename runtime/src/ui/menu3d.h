// The F1 menu's look, shared by the game's overlay (gpu/xenia_bridge.cpp) and the
// launcher: worn steel frames, the game's brown menu plates, and the slabs floating in
// 3D in the half-built blueprint city. Dear ImGui draw lists; positions are pixels.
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


    // ---- The menu in 3D: slabs floating in the game's half-built blueprint city ----
    // Each part of the menu (every section plate, the options panel) is laid out flat,
    // then turned about its own centre and pushed back into a scene seen through one
    // shared camera, so the parts face each other at different depths. A Space is one
    // such part; every vertex drawn for it goes through Project(), and the mouse comes
    // back through Unproject() so it lands on what it points at.
    struct V3 { float x = 0, y = 0, z = 0; };
    inline ImVec2 s_camC{ 0, 0 };   // the camera's centre on the screen
    inline float s_camD = 1000;     // its distance from the screen, in pixels
    struct Space
    {
        ImVec2 pivot{ 0, 0 };
        float zoff = 0;   // how far behind the screen its centre sits
        ImVec2 move{ 0, 0 };   // slid sideways, in the scene
        V3 ex{ 1, 0, 0 }, ey{ 0, 1, 0 }, ez{ 0, 0, 1 };
        Space() = default;
        Space(ImVec2 centre, float depth, float yawDeg, float pitchDeg = 0) : pivot(centre), zoff(depth)
        {
            // Yaw about the vertical axis (positive turns the right side away), then pitch.
            float y = yawDeg * 0.0174533f, p = pitchDeg * 0.0174533f, cy = std::cos(y), sy = std::sin(y), cp = std::cos(p), sp = std::sin(p);
            ex = { cy, -sy * sp, sy * cp };
            ey = { 0, cp, sp };
            ez = { -sy, -cy * sp, cy * cp };
        }
        // z: depth behind the face, in the part's own terms.
        V3 World(ImVec2 p, float z = 0) const
        {
            float x = p.x - pivot.x, y = p.y - pivot.y;
            return { pivot.x + move.x - s_camC.x + x * ex.x + y * ey.x + z * ez.x, pivot.y + move.y - s_camC.y + x * ex.y + y * ey.y + z * ez.y,
                     zoff + x * ex.z + y * ey.z + z * ez.z };
        }
        ImVec2 Project(ImVec2 p, float z = 0) const
        {
            V3 w = World(p, z);
            float f = s_camD / std::max(s_camD * 0.1f, s_camD + w.z);
            return ImVec2(s_camC.x + w.x * f, s_camC.y + w.y * f);
        }
        // The point of the part's face (or the plane z behind it) that shows at q.
        ImVec2 Unproject(ImVec2 q, float z = 0) const
        {
            const float U = q.x - s_camC.x, V = q.y - s_camC.y, D = s_camD;
            const V3 w0 = { pivot.x + move.x - s_camC.x + z * ez.x, pivot.y + move.y - s_camC.y + z * ez.y, zoff + z * ez.z };
            float a11 = U * ex.z - D * ex.x, a12 = U * ey.z - D * ey.x, b1 = D * w0.x - U * (D + w0.z);
            float a21 = V * ex.z - D * ex.y, a22 = V * ey.z - D * ey.y, b2 = D * w0.y - V * (D + w0.z);
            float det = a11 * a22 - a12 * a21;
            if (std::fabs(det) < 1e-6f)
                return ImVec2(-FLT_MAX, -FLT_MAX);
            return ImVec2(pivot.x + (b1 * a22 - a12 * b2) / det, pivot.y + (a11 * b2 - a21 * b1) / det);
        }
        // Nearer is a touch brighter, as in the game's own lit menus.
        float Light(ImVec2 p, float z = 0) const
        {
            return std::clamp(1.15f - 0.8f * World(p, z).z / s_camD, 0.62f, 1.15f);
        }
    };

    inline void MapVerts(ImDrawList* dl, int v0, int v1, const Space& s, float z, float alpha)
    {
        for (int i = v0; i < v1; i++)
        {
            ImDrawVert& v = dl->VtxBuffer[i];
            float l = s.Light(v.pos, z);
            auto ch = [&](int shift) { return ImU32(std::min(255.0f, float((v.col >> shift) & 0xFF) * l)) << shift; };
            ImU32 a = ImU32(float((v.col >> IM_COL32_A_SHIFT) & 0xFF) * alpha) << IM_COL32_A_SHIFT;
            v.col = ch(IM_COL32_R_SHIFT) | ch(IM_COL32_G_SHIFT) | ch(IM_COL32_B_SHIFT) | a;
            v.pos = s.Project(v.pos, z);
        }
    }
    inline ImVec4 MapClip(const ImVec4& r, const Space& s, float z)
    {
        const ImVec2 screen = ImGui::GetIO().DisplaySize;
        if (r.x <= 0 && r.y <= 0 && r.z >= screen.x && r.w >= screen.y)
            return r;   // the whole screen: nothing to clip
        ImVec2 lo(FLT_MAX, FLT_MAX), hi(-FLT_MAX, -FLT_MAX);
        for (int i = 0; i < 4; i++)
        {
            ImVec2 q = s.Project(ImVec2(i & 1 ? r.z : r.x, i & 2 ? r.w : r.y), z);
            lo = ImMin(lo, q), hi = ImMax(hi, q);
        }
        return ImVec4(std::max(0.0f, lo.x), std::max(0.0f, lo.y), std::min(screen.x, hi.x + 1), std::min(screen.y, hi.y + 1));
    }

    // A slab's sides: the outline (clockwise on the screen) pushed back by depth; only the
    // sides that face the camera, shaded by which way they face. Drawn already in place.
    inline void SlabSides(ImDrawList* dl, const Space& s, const ImVec2* o, int n, float depth, ImU32 col, float alpha)
    {
        for (int i = 0; i < n; i++)
        {
            int j = (i + 1) % n;
            ImVec2 q[4] = { s.Project(o[i]), s.Project(o[j]), s.Project(o[j], depth), s.Project(o[i], depth) };
            float cross = (q[1].x - q[0].x) * (q[2].y - q[0].y) - (q[1].y - q[0].y) * (q[2].x - q[0].x);
            if (cross >= 0)
                continue;   // turned away
            ImVec2 e(o[j].x - o[i].x, o[j].y - o[i].y);
            float len = std::max(1.0f, std::sqrt(e.x * e.x + e.y * e.y)), nx = e.y / len, ny = -e.x / len;
            float lit = std::clamp(0.75f - 0.25f * nx - 0.35f * ny, 0.35f, 1.1f) * s.Light(o[i], depth * 0.5f);
            auto ch = [&](int shift) { return int(std::min(255.0f, float((col >> shift) & 0xFF) * lit)); };
            dl->AddConvexPolyFilled(q, 4, IM_COL32(ch(IM_COL32_R_SHIFT), ch(IM_COL32_G_SHIFT), ch(IM_COL32_B_SHIFT), int(255 * alpha)));
            dl->AddLine(q[0], q[1], IM_COL32(255, 240, 220, int(40 * alpha)), 1);
        }
    }
    // A soft shadow under a slab, cast towards the lower right.
    inline void SlabShadow(ImDrawList* dl, const Space& s, ImVec2 lo, ImVec2 hi, float depth, float alpha, float spread)
    {
        for (int k = 4; k >= 1; k--)
        {
            float g = spread * k * 0.25f;
            ImVec2 q[4] = { s.Project(ImVec2(lo.x + g * 0.4f, lo.y + g), depth), s.Project(ImVec2(hi.x + g, lo.y + g), depth),
                            s.Project(ImVec2(hi.x + g, hi.y + g * 1.6f), depth), s.Project(ImVec2(lo.x + g * 0.4f, hi.y + g * 1.6f), depth) };
            dl->AddConvexPolyFilled(q, 4, IM_COL32(0, 0, 0, int(26 * alpha)));
        }
    }

    // ---- Behind it all: the game's half-built blueprint city, in 3D, hazy, with embers ----
    inline void DrawCity(ImDrawList* bg, float k, ImVec2 origin, ImVec2 look, float alpha)
    {
        const ImVec2 screen = ImGui::GetIO().DisplaySize;
        const float t = float(ImGui::GetTime());
        auto A = [&](float a) { return int(std::clamp(a, 0.0f, 255.0f) * alpha); };
        // The sky: pale and hazy, as the game's menu backdrops.
        auto band = [&](float y0, float y1, ImU32 a, ImU32 b) {
            bg->AddRectFilledMultiColor(ImVec2(0, screen.y * y0), ImVec2(screen.x, screen.y * y1 + 1), a, a, b, b);
        };
        band(0.00f, 0.38f, IM_COL32(143, 164, 184, A(255)), IM_COL32(196, 206, 216, A(255)));
        band(0.38f, 0.62f, IM_COL32(196, 206, 216, A(255)), IM_COL32(125, 136, 150, A(255)));
        band(0.62f, 1.00f, IM_COL32(125, 136, 150, A(255)), IM_COL32(46, 53, 62, A(255)));
        for (int i = 12; i >= 1; i--)   // the sun's haze, upper right
            bg->AddCircleFilled(ImVec2(screen.x * 0.82f, screen.y * 0.06f), screen.x * 0.035f * i, IM_COL32(255, 232, 196, A(9)), 48);

        // The camera: the scene's own units are the 1920 x 1080 layout's pixels.
        // It turns with the menu's view (look), never on its own.
        const float D = 1250, camX = look.x * 1.6f, camY = look.y * 1.6f;
        const ImVec2 C(origin.x + (960 + look.x) * k, origin.y + (486 + look.y) * k);
        auto P = [&](float x, float y, float z) {
            float f = D / std::max(40.0f, D + z) * k;
            return ImVec2(C.x + (x - 960 - camX) * f, C.y + (y - 486 - camY) * f);
        };
        const ImU32 haze = IM_COL32(178, 190, 202, 255);
        auto mix = [&](ImU32 c, float f) {   // towards the haze with distance
            auto ch = [&](int s) { return int(float((c >> s) & 0xFF) * (1 - f) + float((haze >> s) & 0xFF) * f); };
            return IM_COL32(ch(IM_COL32_R_SHIFT), ch(IM_COL32_G_SHIFT), ch(IM_COL32_B_SHIFT), A(255));
        };
        float see = 1;   // the block being drawn: how solid
        // The floor: a grid running away to the horizon.
        {
            const float fy = 1160, z0 = -700, z1 = 5200;
            ImVec2 q[4] = { P(-6000, fy, z0), P(8000, fy, z0), P(8000, fy, z1), P(-6000, fy, z1) };
            int v0 = bg->VtxBuffer.Size;
            bg->AddConvexPolyFilled(q, 4, IM_COL32_WHITE);
            ImGui::ShadeVertsLinearColorGradientKeepAlpha(bg, v0, bg->VtxBuffer.Size, ImVec2(0, P(0, fy, z1).y), ImVec2(0, screen.y),
                                                          IM_COL32(120, 132, 146, A(255)), IM_COL32(40, 47, 56, A(255)));
            for (int i = -60; i <= 80; i++)
            {
                float x = i * 96.0f;
                bg->AddLine(P(x, fy, z0), P(x, fy, z1), IM_COL32(255, 255, 255, A(i % 4 ? 22 : 40)), std::max(1.0f, k));
            }
            for (float z = z0; z <= z1; z += 96)
                bg->AddLine(P(-6000, fy, z), P(8000, fy, z), IM_COL32(255, 255, 255, A(int(z / 96) % 4 ? 18 : 34)), std::max(1.0f, k));
        }
        // The blocks: grey, gridded, unfinished, far ones first.
        struct Block { float x, w, h, d, z; };
        static std::vector<Block> blocks;
        if (blocks.empty())
        {
            uint32_t seed = 3;
            auto rnd = [&](int lo, int hi) { seed = seed * 1664525u + 1013904223u; return float(lo + int((seed >> 8) % uint32_t(hi - lo + 1))); };
            for (int i = 0; i < 52; i++)   // three layers: near, middle, far
            {
                Block b;
                b.w = rnd(160, 460), b.h = rnd(380, 1500), b.d = rnd(160, 460), b.x = rnd(-1600, 3500);
                b.z = i < 10 ? rnd(420, 1100) : i < 26 ? rnd(1200, 2300) : rnd(2400, 3800);
                blocks.push_back(b);
            }
            std::sort(blocks.begin(), blocks.end(), [](const Block& a, const Block& b) { return a.z > b.z; });
        }
        const float eyeX = 960 + camX, eyeY = 486 + camY, gy = 1160, cell = 48, lw = std::max(1.0f, k);
        for (const Block& b : blocks)
        {
            const float x0 = b.x, x1 = b.x + b.w, y0 = gy - b.h, z0 = b.z, z1 = b.z + b.d;
            const float fog = std::clamp((b.z - 400) / 3000, 0.0f, 0.8f);
            see = 1 - fog * 0.55f;   // far ones fade into the haze
            auto face = [&](ImVec2 q0, ImVec2 q1, ImVec2 q2, ImVec2 q3, ImU32 top, ImU32 bottom) {
                ImVec2 q[4] = { q0, q1, q2, q3 };
                int v0 = bg->VtxBuffer.Size;
                bg->AddConvexPolyFilled(q, 4, IM_COL32_WHITE);
                float ya = std::min({ q0.y, q1.y, q2.y, q3.y }), yb = std::max({ q0.y, q1.y, q2.y, q3.y });
                ImGui::ShadeVertsLinearColorGradientKeepAlpha(bg, v0, bg->VtxBuffer.Size, ImVec2(0, ya), ImVec2(0, yb), mix(top, fog), mix(bottom, fog));
                for (int vi = v0; vi < bg->VtxBuffer.Size; vi++)   // see-through with distance
                    bg->VtxBuffer[vi].col = (bg->VtxBuffer[vi].col & ~IM_COL32_A_MASK) |
                                            (ImU32(float((bg->VtxBuffer[vi].col >> IM_COL32_A_SHIFT) & 0xFF) * see) << IM_COL32_A_SHIFT);
            };
            const ImU32 grid = IM_COL32(255, 255, 255, A(46 * (1 - fog)));
            // A side, if the camera can see it.
            if (eyeX > x1 || eyeX < x0)
            {
                float sx = eyeX > x1 ? x1 : x0;
                face(P(sx, y0, z0), P(sx, y0, z1), P(sx, gy, z1), P(sx, gy, z0), IM_COL32(91, 101, 114, 255), IM_COL32(53, 61, 72, 255));
                for (float z = z0 + cell; z < z1; z += cell)
                    bg->AddLine(P(sx, y0, z), P(sx, gy, z), grid, lw);
                for (float y = gy - cell; y > y0; y -= cell)
                    bg->AddLine(P(sx, y, z0), P(sx, y, z1), grid, lw);
            }
            // The top, if it is below the eye.
            if (y0 > eyeY)
                face(P(x0, y0, z1), P(x1, y0, z1), P(x1, y0, z0), P(x0, y0, z0), IM_COL32(150, 160, 172, 255), IM_COL32(120, 130, 142, 255));
            // The front.
            face(P(x0, y0, z0), P(x1, y0, z0), P(x1, gy, z0), P(x0, gy, z0), IM_COL32(125, 135, 148, 255), IM_COL32(79, 89, 102, 255));
            for (float x = x0 + cell; x < x1; x += cell)
                bg->AddLine(P(x, y0, z0), P(x, gy, z0), grid, lw);
            for (float y = gy - cell; y > y0; y -= cell)
                bg->AddLine(P(x0, y, z0), P(x1, y, z0), grid, lw);
            bg->AddLine(P(x0, y0, z0), P(x1, y0, z0), IM_COL32(255, 255, 255, A(90 * (1 - fog))), lw);
        }
        // Floating script, as the game's menus show its code.
        static const char* kCode[] = { "11126", "11103", "string UIName", "float Pos", "ChangeState( CHAR_Biped.Idle )",
                                       "<TempObject3>.Activate( )", "1117", "TEXCOORD0", "[Temp1] += Heading", "11125" };
        ImFont* font = s_fontRegular ? s_fontRegular : ImGui::GetFont();
        uint32_t seed = 7;
        for (int i = 0; i < 18; i++)
        {
            auto rnd = [&](int lo, int hi) { seed = seed * 1664525u + 1013904223u; return float(lo + int((seed >> 8) % uint32_t(hi - lo + 1))); };
            float x = rnd(-100, 2000), y = rnd(0, 1000), z = rnd(-300, 1200), size = rnd(22, 40);
            y -= std::fmod(t * 6 + i * 57.0f, 1100.0f) - 550;   // rising slowly
            float f = D / (D + z);
            float a = 70 * std::clamp(1 - std::fabs(y - 500) / 650, 0.0f, 1.0f);
            bg->AddText(font, size * f * k, P(x, y, z), IM_COL32(230, 240, 252, A(a)), kCode[i % std::size(kCode)]);
        }
        // Shafts of light from the sun, breathing slowly.
        for (int i = 0; i < 6; i++)
        {
            float a = (0.55f + 0.45f * std::sin(t * 0.6f + i * 1.7f)) * 26;
            float ang = (28 + i * 7) * 0.0174533f, len = screen.y * 1.9f, w0 = screen.x * (0.012f + 0.01f * (i % 3)), w1 = w0 * 5;
            ImVec2 o(screen.x * (0.78f + i * 0.021f), -screen.y * 0.25f), d(-std::sin(ang), std::cos(ang)), n(d.y, -d.x);
            ImVec2 q[4] = { ImVec2(o.x - n.x * w0, o.y - n.y * w0), ImVec2(o.x + n.x * w0, o.y + n.y * w0),
                            ImVec2(o.x + d.x * len + n.x * w1, o.y + d.y * len + n.y * w1), ImVec2(o.x + d.x * len - n.x * w1, o.y + d.y * len - n.y * w1) };
            int v0 = bg->VtxBuffer.Size;
            bg->AddConvexPolyFilled(q, 4, IM_COL32_WHITE);
            for (int vi = v0; vi < bg->VtxBuffer.Size; vi++)
            {
                ImDrawVert& v = bg->VtxBuffer[vi];
                float along = ((v.pos.x - o.x) * d.x + (v.pos.y - o.y) * d.y) / len;
                v.col = IM_COL32(255, 236, 200, A(a * std::clamp(1 - along * 1.25f, 0.0f, 1.0f) * float(v.col >> IM_COL32_A_SHIFT) / 255));
            }
        }
        // Embers and dust drifting up.
        {
            uint32_t es = 21;
            auto r01 = [&]() { es = es * 1664525u + 1013904223u; return float((es >> 8) & 0xFFFF) / 65535.0f; };
            for (int i = 0; i < 90; i++)
            {
                float x0 = r01(), y0 = r01(), sp = 0.03f + r01() * 0.05f, size = 1.5f + r01() * 4.5f, ph = r01() * 6.28f, br = 0.4f + r01() * 0.6f;
                float y = std::fmod(y0 + 1.1f - std::fmod(t * sp, 1.1f), 1.1f) - 0.05f;
                float x = x0 + 0.012f * std::sin(t * 0.9f + ph) - look.x * 0.0004f * size;
                ImVec2 c(x * screen.x, y * screen.y);
                float flick = 0.7f + 0.3f * std::sin(t * 7 + ph * 3);
                float r = size * k;
                bg->AddCircleFilled(c, r * 3.5f, IM_COL32(255, 120, 30, A(22 * br * flick)), 12);
                bg->AddCircleFilled(c, r * 1.6f, IM_COL32(255, 150, 50, A(70 * br * flick)), 12);
                bg->AddCircleFilled(c, r * 0.7f, IM_COL32(255, 214, 140, A(230 * br * flick)), 8);
            }
            for (int i = 0; i < 140; i++)
            {
                float x0 = r01(), y0 = r01(), sp = 0.008f + r01() * 0.015f, size = 0.8f + r01() * 1.6f;
                float y = std::fmod(y0 + 1 - std::fmod(t * sp, 1.0f), 1.0f);
                bg->AddCircleFilled(ImVec2(x0 * screen.x, y * screen.y), size * k, IM_COL32(255, 250, 235, A(110)), 6);
            }
        }
        // A vignette, so the edges fall away.
        const ImU32 dark = IM_COL32(12, 10, 8, A(150)), clear = IM_COL32(12, 10, 8, 0);
        bg->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(screen.x * 0.22f, screen.y), dark, clear, clear, dark);
        bg->AddRectFilledMultiColor(ImVec2(screen.x * 0.78f, 0), screen, clear, dark, dark, clear);
        bg->AddRectFilledMultiColor(ImVec2(0, screen.y * 0.7f), screen, clear, clear, dark, dark);
    }
}
