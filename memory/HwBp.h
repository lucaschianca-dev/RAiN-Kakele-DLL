#pragma once

namespace rain
{
    // Hardware breakpoint + VEH for player-specific stat capture.
    // DR0 = HP  (mov eax,[rsi+0C],  ~4 hits/cycle)
    // DR1 = Mana (mov eax,[rdx+64], ~7 hits/cycle)
    // DR2 = Coords (mov esi,[rsi+20], ~18 hits/cycle)
    // Does not modify JIT code — immune to JVM deoptimization crashes.
    namespace HwBp
    {
        bool Install();
        void Remove();
        bool IsInstalled();

        // Re-apply DRs to threads created after Install().
        // Called aggressively until all bases are captured, then every 5 s.
        void RefreshThreads();
    }
}
