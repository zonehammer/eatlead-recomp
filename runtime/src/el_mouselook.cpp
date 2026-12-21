// Eat Lead: how far the player's camera turns each frame, by stick and by mouse.
//
// The camera's update (sub_8222F428) runs a script event. It reads the right stick
// (sub_8216E468, query 5: control 1 = right X, 3 = right Y), puts it through the game's own
// curve and sensitivity, and stores the turn in DEGREES THIS FRAME in a local variable, one
// for the turn and one for the tilt:
//     turn = look(stick x)     tilt = look(stick y)      (right is minus, up is plus)
// It adds them to the camera's angles, applies its up / down limits and hands the engine the
// result as the WANTED angles. sub_82172020 then moves the camera towards those, at no more
// than 180 degrees a second. sub_821882B0 runs a script's assignments, so the outermost
// one in the camera's update whose expression read the stick is where both are changed:
//   - Frame rate: the script turns by the same angle every frame, so above 30 FPS the stick
//     turned faster. The angle is scaled by the length of the frame (el_fps.cpp).
//   - Mouse: its angle is added as it is. One count is always the same angle, with no dead
//     zone, curve or ramp-up. So that the speed limit doesn't swallow a quick flick, the
//     camera is first moved towards the wanted angles by as much as the mouse turned, never
//     past them: the game's own limits still apply.
// Where the script doesn't run (menus, scenes) the mouse goes back to the right stick after
// 300 ms (input.cpp NativeLookActive).
//
// EL_NO_NATIVE_LOOK=1 turns the mouse part off, EL_NO_FRAME_STEP=1 the frame rate part.
// EL_MOUSE_TRACE=1 logs every turn. EL_VAR_LOG=1 logs what the scripts store.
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
#include <utility>

extern "C" void __imp__sub_8216E468(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_821882B0(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_8222F428(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_82172020(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_821FC1D8(PPCContext& ctx, uint8_t* base);
void ElCheatsScriptFloat(uint32_t owner, uint32_t d0, uint32_t d1, double& value);   // el_cheats.cpp
void ElScriptFrameStep(uint32_t owner, uint32_t d0, uint32_t d1, double& value);    // el_fps.cpp

namespace el { double ElFrameLength(); }   // el_fps.cpp: 1 at 30 FPS, 0.5 at 60

namespace
{
    constexpr uint32_t kStickQuery = 5, kRightX = 1, kRightY = 3;
    constexpr uint32_t kReadX = 1, kReadY = 2;

    thread_local int t_camera = 0;        // inside the camera's update
    thread_local uint32_t t_cameraAt = 0; // and which camera
    std::atomic<uint32_t> s_player{ 0 };
    thread_local int t_assignments = 0;   // assignments running in it
    thread_local uint32_t t_read = 0;     // stick axes read by the outermost one
    thread_local double t_tilt = 0;       // the mouse's, for the tilt after the turn
    thread_local double t_mouse[2] = {};  // what the mouse added this frame (turn, tilt), for the camera to follow

    // The character the camera follows. The camera has layers of 576 bytes from +48, their
    // number at +32; the last one is in use, and +160 in it is the handle of its target
    // (0x82420300 is the table of objects, +68 in an object its own handle).
    uint32_t Followed(uint8_t* base)
    {
        const uint32_t layers = PPC_LOAD_U32(t_cameraAt + 32);
        if (layers == 0 || layers > 10)
            return 0;
        const uint32_t handle = PPC_LOAD_U32(t_cameraAt + 48 + (layers - 1) * 576 + 160);
        const uint32_t object = handle ? PPC_LOAD_U32(0x82420300 + ((handle << 2) & 0x3FFFC)) : 0;
        return object && PPC_LOAD_U32(object + 68) == handle ? object : 0;
    }

    bool MouseOn()
    {
        static const bool s_off = std::getenv("EL_NO_NATIVE_LOOK") != nullptr;
        return !s_off && el::options::MouseAim() && el::options::MouseNative();
    }

    // The mouse since the last frame, in degrees.
    bool MouseAngle(double& turn, double& tilt)
    {
        double dx, dy;
        turn = tilt = 0;
        if (!el::TakeLookDelta(dx, dy) || (dx == 0 && dy == 0))
            return false;
        // Sensitivity 50 (the default) = 0.066 degrees a count, as in our other games.
        const double perCount = 0.066 * el::options::MouseSensitivity() / 50.0;
        constexpr double kMax = 170;   // degrees in one frame (a stall, a jump of the cursor)
        turn = -std::clamp(dx * perCount, -kMax, kMax);
        tilt = std::clamp(-dy * perCount, -kMax, kMax);
        if (el::options::MouseInvertY())
            tilt = -tilt;
        return true;
    }
}

// The player's character, as sub_821FC1D8 names the owner of a script's variables (0: not known yet).
uint32_t ElPlayer()
{
    return s_player.load(std::memory_order_relaxed);
}

PPC_FUNC(sub_8222F428)
{
    const int assignments = t_assignments;
    t_assignments = 0;
    t_camera++;
    t_tilt = t_mouse[0] = t_mouse[1] = 0;
    t_cameraAt = ctx.r3.u32;
    __imp__sub_8222F428(ctx, base);
    t_mouse[0] = t_mouse[1] = 0;
    t_camera--;
    t_assignments = assignments;
}

PPC_FUNC(sub_8216E468)
{
    if (t_assignments > 0 && ctx.r4.u32 == kStickQuery)
        t_read |= ctx.r5.u32 == kRightX ? kReadX : ctx.r5.u32 == kRightY ? kReadY : 0;
    __imp__sub_8216E468(ctx, base);
}

// A script's assignment: r3 -> +12 the operator (0 is plain =), +16 the target, +20 the
// expression. The target's virtual functions at +52 and +108 read and write it.
PPC_FUNC(sub_821882B0)
{
    if (t_camera == 0)
    {
        __imp__sub_821882B0(ctx, base);
        return;
    }
    const uint32_t node = ctx.r3.u32;
    if (t_assignments++ == 0)
        t_read = 0;
    __imp__sub_821882B0(ctx, base);
    if (--t_assignments > 0 || (t_read != kReadX && t_read != kReadY) || PPC_LOAD_U32(node + 12) != 0)
        return;
    // The stick turns this camera, so whoever it follows is the player.
    if (const uint32_t player = Followed(base); player != 0 && s_player.exchange(player) != player)
        el::Log("Player: %08X", player);
    const bool turning = t_read == kReadX;
    const uint32_t target = PPC_LOAD_U32(node + 16);
    if (target == 0 || (target & 1) != 0)
        return;

    double mouse = 0;
    if (MouseOn())
    {
        if (turning)
            MouseAngle(mouse, t_tilt);
        else
            mouse = std::exchange(t_tilt, 0);
    }
    const double length = el::ElFrameLength();
    if (mouse == 0 && length == 1)
        return;
    const uint32_t functions = PPC_LOAD_U32(target);
    PPCContext call = ctx;
    call.r3.u64 = target;
    (PPC_LOOKUP_FUNC(base, PPC_LOAD_U32(functions + 52)))(call, base);
    const double was = call.f1.f64;
    const double now = double(float(was * length + mouse));
    if (now == was)
        return;
    call = ctx;
    call.r3.u64 = target;
    call.f1.f64 = now;
    (PPC_LOOKUP_FUNC(base, PPC_LOAD_U32(functions + 108)))(call, base);

    t_mouse[turning ? 0 : 1] = mouse;
    static bool s_said = false;
    if (mouse != 0 && !std::exchange(s_said, true))
        el::Log("Mouse: turns the camera itself (sensitivity %d)", el::options::MouseSensitivity());
    static const bool s_trace = std::getenv("EL_MOUSE_TRACE") != nullptr;
    if (s_trace)
        el::Log("Look trace: %s %.4f x %.3f + mouse %.4f = %.4f", turning ? "turn" : "tilt", was, length, mouse, now);
}

// Moves three angles (turn, tilt, roll) towards the wanted ones: r3 = +0 the angles, +16 the
// wanted ones, +32 their speeds, +52 gain, +56 top speed; f1 = the frame in seconds.
PPC_FUNC(sub_82172020)
{
    for (int axis = 0; axis < 2 && t_camera > 0; axis++)
    {
        if (t_mouse[axis] == 0)
            continue;
        const uint32_t at = ctx.r3.u32 + axis * 4;
        auto load = [&](uint32_t address) { uint32_t bits = PPC_LOAD_U32(address); float f; std::memcpy(&f, &bits, 4); return double(f); };
        const double angle = load(at), left = std::remainder(load(at + 16) - angle, 360.0);
        if (left == 0 || (left > 0) != (t_mouse[axis] > 0))
            continue;   // not the camera's angles, or the game's limits stopped it
        const double step = std::abs(left) < std::abs(t_mouse[axis]) ? left : t_mouse[axis];
        const float now = float(axis == 0 ? std::remainder(angle + step, 360.0) : angle + step);
        uint32_t bits;
        std::memcpy(&bits, &now, 4);
        PPC_STORE_U32(at, bits);
        static const bool s_trace = std::getenv("EL_MOUSE_TRACE") != nullptr;
        if (s_trace)
            el::Log("Look trace: camera %08X %s %.4f + %.4f of %.4f (lr %08X)", ctx.r3.u32, axis ? "tilt" : "turn", angle, step, t_mouse[axis], uint32_t(ctx.lr));
        t_mouse[axis] = 0;
    }
    __imp__sub_82172020(ctx, base);
}

PPC_FUNC(sub_821FC1D8)
{
    const uint32_t descriptor = ctx.r4.u32;
    const uint32_t d0 = PPC_LOAD_U32(descriptor) & 0xFFFF, d1 = PPC_LOAD_U32(descriptor + 4);
    ElScriptFrameStep(ctx.r3.u32, d0, d1, ctx.f1.f64);
    ElCheatsScriptFloat(ctx.r3.u32, d0, d1, ctx.f1.f64);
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
    __imp__sub_821FC1D8(ctx, base);
}
#endif
