// Eat Lead cheats. The player's health and rounds are script variables, written through
// sub_821FC1D8 (el_mouselook.cpp passes every float the scripts store here):
//     health              descriptor ....021C 66FF0001   (the player's script; 175 when full)
//     rounds in the gun   descriptor ....0212 12D30000
//     rounds carried      descriptor ....0212 7A070001
// The script works each one out from the value it stored before, so keeping it from going down
// keeps it there: hits take no health, and shooting and reloading never use rounds up. Healing
// and picking up rounds still add to them. Other characters keep their health elsewhere.
#include "game.h"

#if GAME_EL
#include "log.h"
#include "options.h"

#include <cstdint>
#include <map>
#include <mutex>
#include <utility>

namespace
{
    struct Kept
    {
        uint32_t script, variable;
        bool (*on)();
        const char* name;
        bool said = false;
    };
    Kept s_kept[] = {
        { 0x021C, 0x66FF0001, el::options::GodMode, "god mode" },
        { 0x0212, 0x12D30000, el::options::InfiniteAmmo, "infinite ammo" },
        { 0x0212, 0x7A070001, el::options::InfiniteAmmo, "infinite ammo (carried)" },
    };
}

void ElCheatsScriptFloat(uint32_t owner, uint32_t d0, uint32_t d1, double& value)
{
    for (Kept& kept : s_kept)
    {
        if (d0 != kept.script || d1 != kept.variable)
            continue;
        static std::mutex m;
        static std::map<std::pair<uint32_t, uint32_t>, double> s_last;   // (owner, variable) -> the value stored last
        std::lock_guard lock(m);
        double& last = s_last.try_emplace({ owner, d1 }, -1).first->second;
        if (kept.on() && last >= 0 && value < last)
        {
            if (!std::exchange(kept.said, true))
                el::Log("Cheats: %s at work (%.0f kept at %.0f)", kept.name, value, last);
            value = last;
        }
        last = value;
        return;
    }
}
#endif
