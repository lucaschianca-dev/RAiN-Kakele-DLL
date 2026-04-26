#pragma once

namespace rain
{
    // Hardware breakpoint + VEH approach for player-specific HP capture.
    // Targets the instruction "mov eax,[rsi+0C]" that has only 4 hits per cycle
    // and exclusively reads the player entity's HP (RSI = player base).
    // Does not modify JIT code, so it is immune to JVM deoptimization crashes.
    namespace HwBp
    {
        bool Install();
        void Remove();
        bool IsInstalled();

        // Re-apply DR0 to any threads created after Install().
        // Call periodically from the main loop (every few seconds is enough).
        void RefreshThreads();
    }
}
