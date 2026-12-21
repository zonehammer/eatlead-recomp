// Eat Lead: the same game speed at every frame rate.
//
// The engine counts time in ticks of 1/600 s and steps the world by a fixed number of them
// each frame, chosen once at start-up for 30 FPS (sub_820A19F0; it has a 60 FPS mode too):
//     0x824B4C40  int     ticks a frame (600 / 30 = 20)
//     0x824114A8  double  seconds a frame (1/29.97), used while presenting (sub_820E3DC0)
//     0x82419348  float   the world's time scale (1, less in slow motion)
//     0x824FA83C  int     ticks a frame x time scale: what a level steps by (sub_8225E028) and
//                         what the scripts get as their frame time (sub_82216D28). Worked out
//                         only when the time scale is set (sub_82167DC8).
// Above 30 FPS that ran everything faster. Each frame all of them are set for the frame rate
// the runtime is running at; what doesn't make a whole tick is carried to the next frame, so
// the game's clock keeps real time at rates that don't divide 600 as well.
//
// The game's loops read the ticks once, before they start, and pass that on every frame:
// the functions they pass it to get the current value instead.
//
// EL_NO_FRAME_STEP=1 leaves the game's own fixed step. EL_STEP_TRACE=1 logs the camera's
// position and the steps ten times a second.
#include "game.h"

#if GAME_EL
#include "log.h"
#include "memory.h"
#include "options.h"

#include "ppc_context.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <mutex>
#include <tuple>

namespace
{
    constexpr uint32_t kTicks = 0x824B4C40, kSeconds = 0x824114A8, kTimeScale = 0x82419348, kScaledTicks = 0x824FA83C;

    bool Off()
    {
        static const bool off = std::getenv("EL_NO_FRAME_STEP") != nullptr;
        return off;
    }

    float LoadFloat(uint8_t* base, uint32_t address)
    {
        uint32_t bits = PPC_LOAD_U32(address);
        float value;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    // Whole ticks out of what has built up, at least one: a step of 0 would be a division by
    // zero to code that works out speeds.
    int Take(double& carry, double add)
    {
        carry += add;
        int ticks = std::max(1, int(carry + 1e-6));
        carry = std::max(-1.0, carry - ticks);
        return ticks;
    }
}

namespace el
{
    // This frame's length, in the game's own frames of 1/30 s: for scripts that move by a
    // fixed amount every frame (el_mouselook.cpp).
    double ElFrameLength()
    {
        uint8_t* base = g_mem.base;
        const uint32_t ticks = PPC_LOAD_U32(kTicks);
        return Off() || ticks == 0 ? 1.0 : ticks / 20.0;
    }

    // Once a frame, as the game presents it (kernel/gpu.cpp).
    void ElFrameStep()
    {
        uint8_t* base = g_mem.base;
        static const bool s_trace = std::getenv("EL_STEP_TRACE") != nullptr;
        if (s_trace)
        {
            static auto next = std::chrono::steady_clock::now();
            if (auto now = std::chrono::steady_clock::now(); now >= next)
            {
                next = now + std::chrono::milliseconds(100);
                Log("StepTrace: cam %.3f %.3f %.3f ticks %u scaled %u", LoadFloat(base, 0x825D0690), LoadFloat(base, 0x825D0694),
                    LoadFloat(base, 0x825D0698), PPC_LOAD_U32(kTicks), PPC_LOAD_U32(kScaledTicks));
            }
        }
        // Not before the game has set its own up.
        if (Off() || PPC_LOAD_U32(kTicks) == 0)
            return;
        int fps = options::Fps();
        if (fps <= 0)
            fps = options::MonitorRefreshRate();
        fps = std::max(fps, 30);
        static double s_carry = 0, s_scaledCarry = 0;
        static int s_fpsBefore = 0;
        if (fps != s_fpsBefore)
        {
            s_fpsBefore = fps;
            s_carry = s_scaledCarry = 0;
            Log("Game step: %.2f ticks of 1/600 s a frame for %d FPS", 600.0 / fps, fps);
        }
        int ticks = Take(s_carry, 600.0 / fps);
        PPC_STORE_U32(kTicks, uint32_t(ticks));
        double seconds = 1.001 / fps;   // the game's 1/29.97 at 30
        uint64_t bits;
        std::memcpy(&bits, &seconds, sizeof(bits));
        PPC_STORE_U64(kSeconds, bits);
        float scale = LoadFloat(base, kTimeScale);
        if (scale > 0)
            PPC_STORE_U32(kScaledTicks, uint32_t(Take(s_scaledCarry, ticks * double(scale))));
    }
}

// Values the level scripts change by a fixed amount every frame, whatever the frame's length.
// Every float a script stores comes through here (sub_821FC1D8, el_mouselook.cpp); a change by
// exactly that amount is scaled by the frame's length, and still stops at exactly 0. Other
// changes to them (a hit adding to the damage) are left alone. EL_VAR_LOG=1 runs at 30 and 60
// show others: the same step at both, twice as often at 60.
void ElScriptFrameStep(uint32_t owner, uint32_t d0, uint32_t d1, double& value)
{
    struct Step { uint32_t script, variable; double step; };
    static constexpr Step kSteps[] = {
        { 0x021C, 0x72D90009, -1 },           // the player: 60 after a shot
        { 0x021C, 0x29A5000E, -1 },           // the player: damage taken lately
        { 0x021C, 0x7F71000D, -4 },           // the player: the pain effect
        { 0x0379, 0x5F830002, 1.0 / 30 },     // the HUD: a clock in seconds
        { 0x0228, 0x056F0001, -0.25 },        // characters under computer control
    };
    const Step* step = std::find_if(std::begin(kSteps), std::end(kSteps),
                                    [&](const Step& t) { return t.script == d0 && t.variable == d1; });
    if (step == std::end(kSteps))
        return;
    static std::mutex m;
    static std::map<std::tuple<uint32_t, uint32_t, uint32_t>, double> s_last;
    std::lock_guard lock(m);
    auto [it, added] = s_last.try_emplace({ owner, d0, d1 }, value);
    const double last = it->second, length = el::ElFrameLength();
    if (!added && length < 1 && std::abs(last + step->step - value) < 1e-3)
    {
        value = double(float(last + step->step * length));
        if (step->step < 0 && last > 0 && value < 1e-3)
            value = 0;
    }
    it->second = value;
}

// The per-frame functions of the game's loops: r4 = ticks (sub_8225F3A8 / sub_8225F8A8 play
// a level, sub_8224F438 .. sub_8224F780 run its menus and waits).
#define EL_CURRENT_STEP(name)                                  \
    extern "C" void __imp__##name(PPCContext& ctx, uint8_t* base); \
    PPC_FUNC(name)                                             \
    {                                                          \
        if (!Off())                                            \
            ctx.r4.u64 = PPC_LOAD_U32(kTicks);                 \
        __imp__##name(ctx, base);                              \
    }
EL_CURRENT_STEP(sub_8225F2D0)
EL_CURRENT_STEP(sub_8225E028)
EL_CURRENT_STEP(sub_82245C10)
EL_CURRENT_STEP(sub_82245CF0)
EL_CURRENT_STEP(sub_82245DB0)
EL_CURRENT_STEP(sub_82245E70)
EL_CURRENT_STEP(sub_82245F38)
EL_CURRENT_STEP(sub_82245FF8)
#endif
