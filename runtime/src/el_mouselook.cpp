// Eat Lead: native mouse look, NOT FINISHED. options.cpp keeps mouse_native off for Eat Lead, so
// players get the mouse as the right stick; EL_NATIVE_LOOK_TEST=1 runs this in a test.
//
// The player's control script reads the right stick (sub_8216E468, query 5: control 1 = right X,
// 3 = right Y, from 8224CBDC), turns it into this frame's turn and stores the view as script
// variables in degrees through sub_821FC1D8 (r3 = owner, r4 = descriptor, f1 = value):
//     heading  ....022F 1E450004      pitch  ....022F 7D690005 (-48 .. 44)
// Adding the mouse's angle there does not last: the next frame is worked out from the stick again
// (see docs/HANDOVER.md, "Mouse aim"). The sub_821FC1D8 hook also feeds el_cheats.cpp.
//
// EL_NO_NATIVE_LOOK=1 turns it off. EL_MOUSE_TRACE=1 logs what the mouse adds. EL_VAR_LOG=1 logs
// what the scripts store.
#include "game.h"

#if GAME_EL
#include "input.h"
#include "log.h"
#include "options.h"

#include "ppc_context.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <tuple>

extern "C" void __imp__sub_8216E468(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_821FC1D8(PPCContext& ctx, uint8_t* base);
void ElCheatsScriptFloat(uint32_t owner, uint32_t d0, uint32_t d1, double& value);   // el_cheats.cpp

namespace
{
    constexpr uint32_t kStickReader = 0x8224CBDC;   // the player's control script reading a stick
    constexpr uint32_t kStickQuery = 5, kRightX = 1;
    constexpr uint32_t kAim = 0x0215, kYaw = 0x1C9D0000, kPitch = 0x4E250001;   // the angles the script keeps
    constexpr uint32_t kView = 0x022F, kHeading = 0x1E450004;
    constexpr double kPitchMin = -48, kPitchMax = 44;

    // This frame's mouse, from the right stick X read until both angles are written.
    struct Frame { bool on = false, owned = false; uint32_t owner = 0; double turn = 0, tilt = 0; };
    thread_local Frame t_frame;
    int s_traceFrames = 0;

    bool On()
    {
        // Not finished: options.cpp keeps mouse_native off for Eat Lead, so only test runs
        // (EL_NATIVE_LOOK_TEST=1) get here.
        static const bool s_off = std::getenv("EL_NO_NATIVE_LOOK") != nullptr;
        static const bool s_test = std::getenv("EL_NATIVE_LOOK_TEST") != nullptr;
        return !s_off && el::options::MouseAim() && (el::options::MouseNative() || s_test);
    }
}

PPC_FUNC(sub_8216E468)
{
    const uint32_t query = ctx.r4.u32, control = ctx.r5.u32, lr = uint32_t(ctx.lr);
    __imp__sub_8216E468(ctx, base);
    if (lr != kStickReader || query != kStickQuery || control != kRightX || !On())
        return;
    Frame& f = t_frame;
    f = {};
    f.on = true;
    double dx, dy;
    if (!el::TakeLookDelta(dx, dy) || (dx == 0 && dy == 0))
        return;
    // Sensitivity 50 (the default) = 0.066 degrees a count, as in our other games.
    const double perCount = 0.066 * el::options::MouseSensitivity() / 50.0;
    constexpr double kMax = 70;   // degrees in one frame (a stall, a jump of the cursor)
    f.turn = -std::clamp(dx * perCount, -kMax, kMax);   // the stick to the right turns it down
    f.tilt = std::clamp(-dy * perCount, -kMax, kMax);
    if (el::options::MouseInvertY())
        f.tilt = -f.tilt;
}

PPC_FUNC(sub_821FC1D8)
{
    const uint32_t descriptor = ctx.r4.u32;
    const uint32_t d0 = PPC_LOAD_U32(descriptor) & 0xFFFF, d1 = PPC_LOAD_U32(descriptor + 4);
    static const bool s_trace = std::getenv("EL_MOUSE_TRACE") != nullptr;
    if (s_traceFrames > 0 && d0 == kView && d1 == kHeading)
    {
        s_traceFrames--;
        el::Log("Mouse trace: heading written %.3f", ctx.f1.f64);
    }
    static const bool s_varLog = std::getenv("EL_VAR_LOG") != nullptr;   // diagnostics: what the scripts store
    if (s_varLog)
    {
        static std::mutex m;
        static std::map<std::tuple<uint32_t, uint32_t, uint32_t>, double> last;
        std::lock_guard lock(m);
        auto [it, added] = last.try_emplace({ ctx.r3.u32, d0, d1 }, ctx.f1.f64);
        if (added)
            el::Log("Var new: %08X %04X %08X = %.4f", ctx.r3.u32, d0, d1, ctx.f1.f64);
        else if (it->second != ctx.f1.f64)
            el::Log("Var: %08X %04X %08X %.4f -> %.4f", ctx.r3.u32, d0, d1, it->second, ctx.f1.f64);
        it->second = ctx.f1.f64;
    }
    ElCheatsScriptFloat(ctx.r3.u32, d0, d1, ctx.f1.f64);
    Frame& f = t_frame;
    if (f.on && d0 == kAim && (d1 == kYaw || d1 == kPitch))
    {
        const uint32_t owner = ctx.r3.u32;
        if (d1 == kYaw && !f.owned)   // the first one after the stick was read: the player's
        {
            f.owned = true;
            f.owner = owner;
            static std::atomic<uint32_t> s_owner{ 0 };
            if (s_owner.exchange(owner) != owner)
                el::Log("Mouse: turns the player's view itself (player %08X, sensitivity %d)", owner,
                        el::options::MouseSensitivity());
        }
        if (owner == f.owner)
        {
            if (s_trace && (f.turn != 0 || f.tilt != 0))
            {
                el::Log("Mouse trace: %s %.3f + %.3f", d1 == kYaw ? "yaw" : "pitch", ctx.f1.f64, d1 == kYaw ? f.turn : f.tilt);
                s_traceFrames = 4;
            }
            if (d1 == kYaw && f.turn != 0)
            {
                ctx.f1.f64 = double(float(ctx.f1.f64 + f.turn));
                f.turn = 0;
            }
            else if (d1 == kPitch && f.tilt != 0)
            {
                // The game's own limits; never pulls a pitch that is already outside them back in.
                const double was = ctx.f1.f64;
                ctx.f1.f64 = double(float(std::clamp(was + f.tilt, std::min(was, kPitchMin), std::max(was, kPitchMax))));
                f.tilt = 0;
            }
        }
    }
    __imp__sub_821FC1D8(ctx, base);
}
#endif

