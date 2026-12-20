// Camera finder for direct mouse aim (diagnostics, F7). See camscan.cpp.
#pragma once
#include <cstdint>

namespace el::camscan
{
    void Start();
    // Shift+F7: which instructions read the pad object's sticks (padreaders.txt).
    void StartPadReaders();
    // Ctrl+F7: find the projection matrices and who writes them (projscan.txt), for the FOV.
    void StartProjScan();
    // Test scripts (EL_AUTOPRESS SNAP / WATCH): all readable guest memory to a file
    // (records of be32 guest address, be32 size, bytes), and write watchpoints on a few
    // guest addresses for some seconds, the writers going to eatlead.log.
    void Snapshot(const char* path);
    void WatchWrites(const uint32_t* addrs, int count, double seconds);
}
