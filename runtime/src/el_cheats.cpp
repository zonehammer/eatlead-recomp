// Eat Lead cheats. The player's guns keep their rounds as script variables, written through
// sub_821FC1D8 (el_mouselook.cpp passes every float the scripts store here):
//     rounds in the gun   descriptor ....0212 12D30000
//     rounds carried      descriptor ....0212 7A070001
// The script works each one out from the value it stored before, so keeping a count from
// going down keeps it there: shooting and reloading never use any up. Picking up rounds
// still adds them.
#include "game.h"

#if GAME_EL
#include "log.h"
#include "options.h"

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>

namespace
{
    constexpr uint32_t kGun = 0x0212, kRounds = 0x12D30000, kCarried = 0x7A070001;
}

void ElCheatsScriptFloat(uint32_t owner, uint32_t d0, uint32_t d1, double& value)
{
    if (d0 != kGun || (d1 != kRounds && d1 != kCarried))
        return;
    static std::mutex m;
    static std::map<uint64_t, double> s_last;   // (owner, which) -> the count stored last
    std::lock_guard lock(m);
    double& last = s_last.try_emplace((uint64_t(owner) << 1) | (d1 == kCarried), -1).first->second;
    if (el::options::InfiniteAmmo() && last >= 0 && value < last)
    {
        static std::atomic<bool> s_said{ false };
        if (!s_said.exchange(true))
            el::Log("Cheats: infinite ammo at work (%.0f kept at %.0f)", value, last);
        value = last;
    }
    last = value;
}
#endif
