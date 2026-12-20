// Eat Lead: field of view (field_of_view in eatlead.ini, horizontal degrees at 16:9).
//
// The camera keeps its view as a frustum: six planes, 16 bytes each, from +0 (near distance at
// +12, far at +28, the four side planes' normals at +32.. +92). Everything that needs the
// projection reads the frustum's extents through one function, sub_822605A0(frustum, &near,
// &far, &left, &right, &bottom, &top): the projection matrices (sub_820ADB28, sub_820E0640),
// culling (sub_820B61C8) and picking (sub_82172450). The extents that come back are widened here,
// so the camera's own angle stays as the game set it and nothing adds up from frame to frame.
#include "game.h"

#if GAME_EL
#include "log.h"
#include "options.h"

#include "ppc_context.h"

#include <atomic>
#include <cmath>
#include <cstring>

extern "C" void __imp__sub_822605A0(PPCContext& ctx, uint8_t* base);

namespace
{
    constexpr double kDeg = 3.14159265358979 / 180.0;

    float LoadFloat(uint8_t* base, uint32_t address)
    {
        uint32_t v = PPC_LOAD_U32(address);
        float f;
        std::memcpy(&f, &v, 4);
        return f;
    }
    void StoreFloat(uint8_t* base, uint32_t address, float f)
    {
        uint32_t v;
        std::memcpy(&v, &f, 4);
        PPC_STORE_U32(address, v);
    }

    // One line for each new frustum and angle (square ones - shadows, reflections - only once each).
    void Note(uint8_t* base, uint32_t frustum, uint32_t lr, uint32_t lr2, float n, float l, float r, float b, float t)
    {
        static std::atomic<uint64_t> s_seen[256];
        static std::atomic<int> s_lines{ 0 };
        double h = (std::atan(std::fabs(l) / n) + std::atan(std::fabs(r) / n)) / kDeg;
        double v = (std::atan(std::fabs(b) / n) + std::atan(std::fabs(t) / n)) / kDeg;
        bool square = std::fabs(h - v) < 0.5;
        uint64_t key = (uint64_t(frustum) << 32 | lr) * 1000003ull + (square ? 0 : uint64_t(h * 10 + 0.5)) + 1;
        auto& slot = s_seen[key % 256];
        if (slot.exchange(key, std::memory_order_relaxed) == key || s_lines.fetch_add(1) >= 200)
            return;
        el::Log("FOV: frustum %08X from %08X (%08X): %.2f horizontal, %.2f vertical (near %.3f, l %.3f r %.3f b %.3f t %.3f)%s",
                frustum, lr, lr2, h, v, n, l, r, b, t, square ? "" : ", before the slider");
    }

    // The play camera is 75 degrees wide at 16:9 (kGameCameraFov). Square frusta (shadow maps,
    // reflections, cube faces) keep theirs. Aiming narrows the camera's own angle, so the zoom stays
    // the same proportion of the wider view.
    const double kGameTan = std::tan(75.0 * kDeg / 2);

    void Widen(uint8_t* base, uint32_t pl, uint32_t pr, uint32_t pb, uint32_t pt)
    {
        int fov = el::options::CameraFov();
        if (fov == el::options::kGameCameraFov)
            return;
        float l = LoadFloat(base, pl), r = LoadFloat(base, pr), b = LoadFloat(base, pb), t = LoadFloat(base, pt);
        if (std::fabs(std::fabs(r - l) - std::fabs(t - b)) < 1e-4f * std::fabs(r - l))
            return;   // square
        float k = float(std::tan(fov * kDeg / 2) / kGameTan);
        StoreFloat(base, pl, l * k);
        StoreFloat(base, pr, r * k);
        StoreFloat(base, pb, b * k);
        StoreFloat(base, pt, t * k);
        static std::atomic<int> s_last{ -1 };
        if (s_last.exchange(fov) != fov)
            el::Log("FOV: field of view %d (play camera's extents x%.3f)", fov, k);
    }
}

PPC_FUNC(sub_822605A0)
{
    uint32_t frustum = ctx.r3.u32, lr = uint32_t(ctx.lr);
    uint32_t pn = ctx.r4.u32, pl = ctx.r6.u32, pr = ctx.r7.u32, pb = ctx.r8.u32, pt = ctx.r9.u32;
    // The caller's caller, from the back chain (the callers are ordinary framed functions).
    uint32_t lr2 = PPC_LOAD_U32(PPC_LOAD_U32(ctx.r1.u32) - 8);
    __imp__sub_822605A0(ctx, base);
    Note(base, frustum, lr, lr2, LoadFloat(base, pn), LoadFloat(base, pl), LoadFloat(base, pr), LoadFloat(base, pb),
         LoadFloat(base, pt));
    Widen(base, pl, pr, pb, pt);
}
#endif
