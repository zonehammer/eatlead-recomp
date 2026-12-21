// The comic look, shared by the launcher and the game's F1 menu: sunburst, halftone dots, inked
// boxes a little askew, bursts, speech bubbles, sound effects, flying shells and Matt. All drawn
// with Dear ImGui draw lists but for Matt (assets/comic/matt.png); positions are pixels.
#pragma once

#include "menu3d.h"

#include <functional>
#include <vector>

namespace el::comic
{
    using menu3d::Fade;
    using menu3d::Measure;

    inline constexpr ImU32 kInk = IM_COL32(18, 14, 20, 255), kPaper = IM_COL32(255, 243, 220, 255), kYellow = IM_COL32(255, 210, 30, 255),
                           kRed = IM_COL32(226, 50, 30, 255), kOrange = IM_COL32(255, 178, 30, 255), kDeepRed = IM_COL32(200, 32, 15, 255);

    // Fonts (SIL Open Font License, assets/fonts); any that is missing falls back to the menu's own.
    inline ImFont *s_shout = nullptr, *s_title = nullptr, *s_body = nullptr, *s_talk = nullptr;
    inline ImFont* Or(ImFont* f, ImFont* other) { return f ? f : other ? other : ImGui::GetFont(); }
    inline ImFont* Shout() { return Or(s_shout, menu3d::s_fontHead); }   // sound effects, headings (Bangers)
    inline ImFont* Title() { return Or(s_title, menu3d::s_fontHead); }   // the game's name (Anton)
    inline ImFont* Body() { return Or(s_body, menu3d::s_fontBold); }     // options (Barlow Condensed Bold)
    inline ImFont* Talk() { return Or(s_talk, menu3d::s_fontBold); }     // speech (Barlow Condensed ExtraBold Italic)

    // Textures from the host: Matt, and a tile with one halftone dot (white; it must repeat).
    struct Picture { ImTextureID id{}; float w = 0, h = 0; };
    inline Picture s_matt, s_dots;
    inline constexpr int kDotTile = 32;
    inline std::vector<uint8_t> DotTile()   // RGBA
    {
        std::vector<uint8_t> px(size_t(kDotTile * kDotTile * 4), 255);
        for (int y = 0; y < kDotTile; y++)
            for (int x = 0; x < kDotTile; x++)
            {
                const float dx = x + 0.5f - kDotTile * 0.5f, dy = y + 0.5f - kDotTile * 0.5f;
                px[size_t(y * kDotTile + x) * 4 + 3] = uint8_t(std::clamp(kDotTile * 0.29f - std::sqrt(dx * dx + dy * dy) + 0.5f, 0.0f, 1.0f) * 255);
            }
        return px;
    }

    inline float Rad(float degrees) { return degrees * 0.0174532925f; }
    inline float Ease(float t) { t = 1 - std::clamp(t, 0.0f, 1.0f); return 1 - t * t * t; }
    // Overshoots a little and settles: things that are slapped on the page.
    inline float Slap(float t)
    {
        t = std::clamp(t, 0.0f, 1.0f) - 1;
        return 1 + 2.7f * t * t * t + 1.7f * t * t;
    }
    // The same "random" number every frame.
    inline float Noise(uint32_t n)
    {
        n = (n ^ 61) ^ (n >> 16), n *= 9, n ^= n >> 4, n *= 0x27d4eb2d, n ^= n >> 15;
        return float(n % 10000) / 10000;
    }

    // How a flat drawing lies on the page: turned, leaning, moved and scaled about its middle.
    // Has the calls the menus' mouse code uses for the 3D slabs (menu3d.h Space).
    struct Tilt
    {
        ImVec2 c{ 0, 0 };
        float turn = 0, lean = 0, scale = 1;   // degrees
        ImVec2 move{ 0, 0 };
        Tilt() = default;
        Tilt(ImVec2 centre, float turnBy, float leanBy = 0, float scaleBy = 1, ImVec2 moveBy = ImVec2(0, 0))
            : c(centre), turn(turnBy), lean(leanBy), scale(scaleBy), move(moveBy) {}
        // z moves a part sideways: the lit option sticks out of its card (z < 0: to the left).
        ImVec2 Project(ImVec2 p, float z = 0) const
        {
            float x = p.x + z - c.x, y = p.y - c.y;
            x = (x - y * std::tan(Rad(lean))) * scale, y *= scale;
            const float s = std::sin(Rad(turn)), o = std::cos(Rad(turn));
            return ImVec2(c.x + move.x + x * o - y * s, c.y + move.y + x * s + y * o);
        }
        ImVec2 Unproject(ImVec2 p, float z = 0) const
        {
            const float px = p.x - c.x - move.x, py = p.y - c.y - move.y, s = std::sin(Rad(turn)), o = std::cos(Rad(turn));
            const float k = std::max(0.01f, scale), y = (-px * s + py * o) / k;
            return ImVec2(c.x - z + (px * o + py * s) / k + y * std::tan(Rad(lean)), c.y + y);
        }
        menu3d::V3 World(ImVec2 p, float z) const { return { p.x, p.y, z }; }   // what is in front: the smallest z
        void Map(ImDrawList* dl, int from, int to = -1) const
        {
            for (int i = from, n = to < 0 ? dl->VtxBuffer.Size : to; i < n; i++)
                dl->VtxBuffer[i].pos = Project(dl->VtxBuffer[i].pos);
        }
    };
    inline void MapVerts(ImDrawList* dl, int v0, int v1, const Tilt& t, float z, float alpha)
    {
        for (int i = v0; i < v1; i++)
        {
            ImDrawVert& v = dl->VtxBuffer[i];
            v.pos = t.Project(v.pos, z);
            if (alpha < 1)
                v.col = Fade(v.col, alpha);
        }
    }
    inline ImVec4 MapClip(const ImVec4& r, const Tilt& t, float z)   // the level rectangle round a tilted one
    {
        ImVec4 o(FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX);
        for (int i = 0; i < 4; i++)
        {
            const ImVec2 q = t.Project(ImVec2(i & 1 ? r.z : r.x, i & 2 ? r.w : r.y), z);
            o = ImVec4(std::min(o.x, q.x), std::min(o.y, q.y), std::max(o.z, q.x), std::max(o.w, q.y));
        }
        return o;
    }
    // Draws flat, then lays it on the page.
    inline void Laid(ImDrawList* dl, const Tilt& t, const std::function<void()>& draw)
    {
        const int from = dl->VtxBuffer.Size;
        draw();
        t.Map(dl, from);
    }

    // An inked box with its hard shadow.
    inline void Box(ImDrawList* dl, ImVec2 lo, ImVec2 hi, ImU32 fill, float ink, float shadow, float alpha = 1)
    {
        if (shadow > 0)
            dl->AddRectFilled(ImVec2(lo.x + shadow, lo.y + shadow), ImVec2(hi.x + shadow, hi.y + shadow), Fade(IM_COL32(18, 14, 20, 150), alpha));
        dl->AddRectFilled(lo, hi, Fade(kInk, alpha));
        dl->AddRectFilled(ImVec2(lo.x + ink, lo.y + ink), ImVec2(hi.x - ink, hi.y - ink), Fade(fill, alpha));
    }
    // Text with a thick ink line around it.
    inline void Inked(ImDrawList* dl, ImFont* font, float size, ImVec2 at, ImU32 fill, const char* text, float line, float alpha = 1, ImU32 ink = kInk)
    {
        const int steps = line > 5 ? 20 : 12;
        for (int i = 0; i < steps && line > 0; i++)
        {
            const float a = 6.2831853f * float(i) / float(steps);
            dl->AddText(font, size, ImVec2(at.x + std::cos(a) * line, at.y + std::sin(a) * line), Fade(ink, alpha), text);
        }
        dl->AddText(font, size, at, Fade(fill, alpha), text);
    }
    // A closed outline round a middle point, filled as a fan (any star shape), then inked.
    inline void Fan(ImDrawList* dl, ImVec2 c, const std::vector<ImVec2>& p, ImU32 fill, float ink, float alpha = 1)
    {
        const int n = int(p.size());
        const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
        const ImU32 col = Fade(fill, alpha);
        dl->PrimReserve(n * 3, n + 1);
        const unsigned base = dl->_VtxCurrentIdx;
        dl->PrimWriteVtx(c, uv, col);
        for (const ImVec2& q : p)
            dl->PrimWriteVtx(q, uv, col);
        for (int i = 0; i < n; i++)
        {
            dl->PrimWriteIdx(ImDrawIdx(base));
            dl->PrimWriteIdx(ImDrawIdx(base + 1 + i));
            dl->PrimWriteIdx(ImDrawIdx(base + 1 + (i + 1) % n));
        }
        if (ink > 0)
            dl->AddPolyline(p.data(), n, Fade(kInk, alpha), ImDrawFlags_Closed, ink);
    }
    // An explosion shape: `points` spikes between radii r and in.
    inline void Burst(ImDrawList* dl, ImVec2 c, float r, float in, int points, ImU32 fill, float ink, float turn = 0, float alpha = 1, uint32_t seed = 1,
                      float squash = 0.86f)
    {
        std::vector<ImVec2> p;
        for (int i = 0; i < points * 2; i++)
        {
            const float a = Rad(turn + 180.0f * float(i) / float(points)), q = i % 2 ? in : r * (0.86f + 0.26f * Noise(seed * 97 + uint32_t(i)));
            p.push_back(ImVec2(c.x + std::cos(a) * q, c.y + std::sin(a) * q * squash));
        }
        Fan(dl, c, p, fill, ink, alpha);
    }
    // The page's background: rays from `c`, and red dots that thicken towards the edges.
    inline void Page(ImDrawList* dl, ImVec2 lo, ImVec2 hi, ImVec2 c, float k, float turn, float alpha = 1)
    {
        dl->AddRectFilled(lo, hi, Fade(kOrange, alpha));
        dl->PushClipRect(lo, hi, true);
        const float reach = (hi.x - lo.x) + (hi.y - lo.y);
        for (int i = 0; i < 44; i++)
        {
            const float a = Rad(turn + float(i) * 360.0f / 44), b = a + Rad(3.6f);
            dl->AddTriangleFilled(c, ImVec2(c.x + std::cos(a) * reach, c.y + std::sin(a) * reach), ImVec2(c.x + std::cos(b) * reach, c.y + std::sin(b) * reach),
                                  Fade(i % 2 ? IM_COL32(255, 216, 106, 255) : IM_COL32(255, 138, 30, 255), alpha));
        }
        if (s_dots.id)
        {
            constexpr int kX = 16, kY = 9;
            const float tile = 22 * k, s = std::sin(Rad(28)) / tile, o = std::cos(Rad(28)) / tile;
            dl->PushTextureID(s_dots.id);
            dl->PrimReserve(kX * kY * 6, (kX + 1) * (kY + 1));
            const unsigned base = dl->_VtxCurrentIdx;
            for (int y = 0; y <= kY; y++)
                for (int x = 0; x <= kX; x++)
                {
                    const ImVec2 p(lo.x + (hi.x - lo.x) * float(x) / kX, lo.y + (hi.y - lo.y) * float(y) / kY);
                    const float dx = (p.x - c.x) / (hi.x - lo.x), dy = (p.y - c.y) / (hi.y - lo.y);
                    const float a = std::clamp((std::sqrt(dx * dx + dy * dy) - 0.16f) * 1.7f, 0.0f, 0.85f);
                    dl->PrimWriteVtx(p, ImVec2(p.x * o + p.y * s, p.y * o - p.x * s), Fade(kRed, a * alpha));
                }
            for (int y = 0; y < kY; y++)
                for (int x = 0; x < kX; x++)
                {
                    const unsigned a = base + unsigned(y * (kX + 1) + x);
                    for (unsigned q : { a, a + 1, a + kX + 2, a, a + kX + 2, a + kX + 1 })
                        dl->PrimWriteIdx(ImDrawIdx(q));
                }
            dl->PopTextureID();
        }
        dl->PopClipRect();
    }
    // The page with a window in it, for what is behind (the running game): its frame stands a
    // little askew, thick enough to cover the straight edges of the hole.
    inline void PageWithWindow(ImDrawList* dl, ImVec2 size, ImVec2 lo, ImVec2 hi, ImVec2 c, float k, float turn, float tilt)
    {
        const ImVec2 parts[4][2] = { { ImVec2(0, 0), ImVec2(size.x, lo.y) }, { ImVec2(0, hi.y), size },
                                     { ImVec2(0, lo.y), ImVec2(lo.x, hi.y) }, { ImVec2(hi.x, lo.y), ImVec2(size.x, hi.y) } };
        for (auto& part : parts)
            if (part[1].x > part[0].x && part[1].y > part[0].y)
            {
                dl->PushClipRect(part[0], part[1], true);
                Page(dl, ImVec2(0, 0), size, c, k, turn);
                dl->PopClipRect();
            }
        const Tilt t(ImVec2((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f), tilt);
        // How far the tilt takes an edge from the hole's own.
        const float slack = std::abs(std::tan(Rad(tilt))) * std::max(hi.x - lo.x, hi.y - lo.y) * 0.5f;
        auto ring = [&](float in, float out, ImU32 col, ImVec2 by) {   // from `in` inside the hole to `out` outside it
            const ImVec2 a[4] = { ImVec2(lo.x + in, lo.y + in), ImVec2(hi.x - in, lo.y + in), ImVec2(hi.x - in, hi.y - in), ImVec2(lo.x + in, hi.y - in) };
            const ImVec2 b[4] = { ImVec2(lo.x - out, lo.y - out), ImVec2(hi.x + out, lo.y - out), ImVec2(hi.x + out, hi.y + out), ImVec2(lo.x - out, hi.y + out) };
            for (int i = 0; i < 4; i++)
            {
                ImVec2 q[4] = { t.Project(a[i]), t.Project(a[(i + 1) % 4]), t.Project(b[(i + 1) % 4]), t.Project(b[i]) };
                for (ImVec2& v : q)
                    v.x += by.x, v.y += by.y;
                dl->AddTriangleFilled(q[0], q[1], q[2], col);
                dl->AddTriangleFilled(q[0], q[2], q[3], col);
            }
        };
        ring(-slack, slack + 24 * k, IM_COL32(18, 14, 20, 150), ImVec2(12 * k, 14 * k));   // the shadow
        ring(slack + 10 * k, slack + 24 * k, kInk, ImVec2(0, 0));
        ring(slack, slack + 15 * k, kPaper, ImVec2(0, 0));
    }
    // A speech bubble around `lo`..`hi`, its tail pointing at `tail`; the text is set in its middle,
    // smaller if it wouldn't fit.
    inline void Bubble(ImDrawList* dl, ImVec2 lo, ImVec2 hi, ImVec2 tail, const char* text, float size, float ink, float k, float alpha = 1)
    {
        const ImVec2 c((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f), r((hi.x - lo.x) * 0.5f, (hi.y - lo.y) * 0.5f);
        const float at = std::atan2((tail.y - c.y) / r.y, (tail.x - c.x) / r.x);
        std::vector<ImVec2> p;
        constexpr int kN = 56;
        bool pointed = false;
        for (int i = 0; i < kN; i++)
        {
            const float a = at - Rad(180) + Rad(360) * float(i) / kN;
            if (std::abs(a - at) < 0.13f)
            {
                if (!pointed)
                    p.push_back(tail);
                pointed = true;
                continue;
            }
            // Between a circle and a box: more room for words.
            const float x = std::cos(a), y = std::sin(a), q = 1 / std::pow(std::pow(std::abs(x), 2.6f) + std::pow(std::abs(y), 2.6f), 1 / 2.6f);
            p.push_back(ImVec2(c.x + x * q * r.x, c.y + y * q * r.y));
        }
        Fan(dl, c, p, IM_COL32_WHITE, ink, alpha);
        ImFont* font = Talk();
        const float wrap = r.x * 1.66f;
        ImVec2 m = Measure(font, size, text, wrap);
        while (m.y > r.y * 1.5f && size > 8)
            size *= 0.94f, m = Measure(font, size, text, wrap);
        // Each line in the middle.
        float y = c.y - m.y * 0.5f - 2 * k;
        for (const char* s = text; *s;)
        {
            const char* e = font->CalcWordWrapPositionA(size / font->FontSize, s, s + strlen(s), wrap);
            if (e == s)
                e++;
            const float w = font->CalcTextSizeA(size, FLT_MAX, 0, s, e).x;
            dl->AddText(font, size, ImVec2(c.x - w * 0.5f, y), Fade(kInk, alpha), s, e);
            y += size;
            for (s = e; *s == ' ' || *s == '\n'; s++) {}
        }
    }
    // Small filled arrows beside a value.
    inline void Arrow(ImDrawList* dl, ImVec2 c, float s, int dir, ImU32 col)
    {
        dl->AddTriangleFilled(ImVec2(c.x + dir * s, c.y), ImVec2(c.x - dir * s * 0.7f, c.y - s), ImVec2(c.x - dir * s * 0.7f, c.y + s), col);
    }

    // ---- What happens when Matt fires: a flash, a shove, a word and shells in the air ----
    struct Shell { ImVec2 at, by; float turn, spin; };
    struct Action
    {
        double at = -100;
        int shots = 0, word = 0;
        std::vector<Shell> shells;   // in units of a 1920 x 1080 page
        float Since(double now) const { return float(now - at); }
        void Fire(double now, int count, ImVec2 from, int newWord)
        {
            at = now, shots = count, word = newWord;
            for (int i = 0; i < count * 2; i++)
            {
                const uint32_t n = uint32_t(now * 1000) * 31 + uint32_t(i) * 7;
                shells.push_back({ from, ImVec2(-420 + 620 * Noise(n), -760 - 420 * Noise(n + 1)), 360 * Noise(n + 2), -500 + 1000 * Noise(n + 3) });
            }
            if (shells.size() > 60)
                shells.erase(shells.begin(), shells.end() - 60);
        }
        bool Flash(double now) const   // on for a moment each shot
        {
            const float t = Since(now);
            return t >= 0 && t < 0.11f * float(shots) && std::fmod(t, 0.11f) < 0.055f;
        }
        void Step(float dt)
        {
            for (Shell& s : shells)
                s.at.x += s.by.x * dt, s.at.y += s.by.y * dt, s.by.y += 2300 * dt, s.turn += s.spin * dt;
            shells.erase(std::remove_if(shells.begin(), shells.end(), [](const Shell& s) { return s.at.y > 1200; }), shells.end());
        }
        void DrawShells(ImDrawList* dl, ImVec2 origin, float k) const
        {
            for (const Shell& s : shells)
            {
                const ImVec2 c(origin.x + s.at.x * k, origin.y + s.at.y * k);
                Laid(dl, Tilt(c, s.turn), [&] {
                    dl->AddRectFilled(ImVec2(c.x - 14 * k, c.y - 33 * k), ImVec2(c.x + 14 * k, c.y + 33 * k), kInk, 6 * k);
                    dl->AddRectFilled(ImVec2(c.x - 8 * k, c.y - 27 * k), ImVec2(c.x + 8 * k, c.y + 27 * k), kYellow, 3 * k);
                    dl->AddRectFilled(ImVec2(c.x - 8 * k, c.y + 14 * k), ImVec2(c.x + 8 * k, c.y + 18 * k), kInk);
                    dl->AddRectFilled(ImVec2(c.x - 5 * k, c.y - 22 * k), ImVec2(c.x - 1 * k, c.y + 8 * k), kPaper);
                });
            }
        }
    };

    // ---- The words ----
    // One for each section, by its name; what Matt has to say, by turns.
    struct Lines { const char *section, *word, *quips[3]; };
    inline constexpr Lines kLines[] = {
        { "General", "BLAM!", { "Language? I'm fluent in one-liners.", "Back up your saves. I don't do reruns.", "Skip the intro. They know who I am." } },
        { "Display", "KA-POW!", { "4K? Great. Now you can count the bullet holes in my good vest.", "Go fullscreen. This head deserves it.", "Wider view. More targets. I like it." } },
        { "Graphics", "KRAK!", { "Smooth my edges? Good luck with that.", "Turn up the colour. My blood's in every shot.", "I don't have pores. I have texture." } },
        { "Performance", "RATATAT!", { "120 frames a second. I only need one to hit you.", "Thirty frames was plenty. In my day.", "Faster? I was born faster." } },
        { "Controls", "CLICK!", { "Point. Click. Apologise to no one.", "That rumble isn't the controller. It's me.", "Every button is the shoot button. Try it." } },
        { "Cheats", "KA-CHING!", { "It's not cheating if I'm the good guy.", "God mode? I call that Tuesday.", "Reloading is for sidekicks." } },
        { "Achievements", "TA-DA!", { "Trophies? I keep mine in the enemy.", "Put that one on the shelf. Next to the others.", "Fifty of these and I get a sequel." } },
        { "Help", "BZZT!", { "Bugs? I usually just shoot them.", "I work alone. But go ahead, press a button.", "Read the manual? I AM the manual." } },
        { "Play", "LET'S GO!", { "Finally. Lunch is served, and it's lead.", "Took you long enough.", "Lock. Load. Loading screen." } },
        { "Handheld", "SHRINK!", { "Tiny screen. Same ego.", "Now I fit in your bag. Zip it slowly.", "Pocket-sized. Still dangerous." } },
    };
    inline const Lines& LinesFor(const char* section)
    {
        for (const Lines& l : kLines)
            if (!strcmp(l.section, section))
                return l;
        return kLines[0];
    }
}
