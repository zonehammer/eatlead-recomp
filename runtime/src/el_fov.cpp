// Eat Lead: field of view (field_of_view in eatlead.ini, horizontal degrees at 16:9).
//
// The camera keeps its view as a frustum: six planes, 16 bytes each, from +0 (near distance at
// +12, far at +28, the four side planes' normals at +32.. +92). sub_820EB300(frustum, width)
// (orthographic) and sub_8210E450(frustum, horizontal angle, near, far) (perspective) build it,
// and sub_820EB138 keeps it in the camera and turns a copy into the world for culling. The
// projection matrices (sub_820ADB28, sub_820E0640) and picking (sub_82172450) read it back
// through sub_822605A0.
//
// The play camera's angle (+3516 in the camera, in degrees) is widened as it goes into
// sub_8210E450, so the picture, the culling and picking all see the same view. Widening only
// what sub_822605A0 returned (as before) left culling on the game's 75 degrees: things outside
// that narrower view popped in and out at the edges of the picture. The angle the game keeps
// is never changed, and the frustum is rebuilt from it each time, so nothing adds up from frame
// to frame.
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
                frustum, lr, lr2, h, v, n, l, r, b, t, square ? "" : ", play camera");
    }

    // The play camera is 75 degrees wide at 16:9 (kGameCameraFov). Aiming narrows the camera's own
    // width, so the zoom stays the same proportion of the wider view.
    const double kGameTan = std::tan(75.0 * kDeg / 2);
}

extern "C" void __imp__sub_8210E450(PPCContext& ctx, uint8_t* base);

// sub_8210E450(frustum, horizontal angle in degrees, near, far): the perspective frustum builder.
// Its only callers are the play camera's (sub_82135F38 when it is set up, sub_821726D0 and
// sub_821729A8 each time its angle changes, aiming included).
PPC_FUNC(sub_8210E450)
{
    const int fov = el::options::CameraFov();
    if (fov != el::options::kGameCameraFov)
    {
        const double k = std::tan(fov * kDeg / 2) / kGameTan;
        const double angle = ctx.f1.f64;   // degrees
        ctx.f1.f64 = double(float(2 * std::atan(k * std::tan(angle * kDeg / 2)) / kDeg));
        static std::atomic<int> s_last{ -1 };
        if (s_last.exchange(fov) != fov)
            el::Log("FOV: field of view %d: play camera %.2f degrees wide, now %.2f (from %08X)", fov, angle, ctx.f1.f64,
                    uint32_t(ctx.lr));
    }
    __imp__sub_8210E450(ctx, base);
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
}
#endif
