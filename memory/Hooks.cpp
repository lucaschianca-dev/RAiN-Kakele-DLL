#include "Hooks.h"
#include "../core/Logger.h"
#include "Player.h"
#include "PatternScanner.h"

#include <MinHook.h>
#include <Windows.h>
#include <array>
#include <sstream>
#include <string>
#include <vector>

namespace rain
{
    constexpr size_t kStartupCandidateIndex = 0;
    // CE Extra Info showed the internal HP value as 999 when the user had ~714
    // display HP (using pots, no mobs). The game likely stores HP in an internal
    // unit that differs from the display value. Allow up to 1500 to be safe.
    constexpr int kMinPlausiblePlayerHp = 1;   // exclude dead/empty objects (HP=0)
    constexpr int kMaxPlausiblePlayerHp = 1500;

    // Consecutive-hit counter: require the same base N times before accepting.
    // Prevents capturing a passing entity whose HP happens to be in range.
    constexpr int kStreakRequired = 6;

    enum class HpRegisterSource
    {
        Unknown,
        Rdx,
        R8
    };

    typedef int(__fastcall* tGetHP)(void* rcx, void* rdx, void* r8);

    tGetHP oGetHP = nullptr;
    HpRegisterSource g_Source = HpRegisterSource::Unknown;
    volatile LONG g_HookHitCount = 0;
    uintptr_t g_CurrentTarget = 0;
    bool g_HookEnabled = false;
    std::vector<uintptr_t> g_UsedTargets;

    // Candidate streak state (reset on each Reinitialize).
    static uintptr_t s_StreakBase = 0;
    static int s_StreakCount = 0;

    bool WasTargetUsed(uintptr_t target)
    {
        for (const auto used : g_UsedTargets)
        {
            if (used == target)
                return true;
        }
        return false;
    }

    bool IsReadableAddress(const uintptr_t address)
    {
        if (!address)
            return false;

        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &mbi, sizeof(mbi)) != sizeof(mbi))
            return false;

        if (mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_GUARD))
            return false;

        const DWORD p = mbi.Protect & 0xFF;
        return p == PAGE_READONLY
            || p == PAGE_READWRITE
            || p == PAGE_WRITECOPY
            || p == PAGE_EXECUTE_READ
            || p == PAGE_EXECUTE_READWRITE
            || p == PAGE_EXECUTE_WRITECOPY;
    }

    // Returns true once the same candidate has been seen kStreakRequired times
    // in a row with plausible HP, then keeps the base updated on every hit.
    bool TryCaptureBase(uintptr_t candidate)
    {
        if (!IsReadableAddress(candidate + 0x0C))
        {
            s_StreakBase = 0;
            s_StreakCount = 0;
            return false;
        }

        const int hp = *reinterpret_cast<int*>(candidate + 0x0C);
        if (hp < kMinPlausiblePlayerHp || hp > kMaxPlausiblePlayerHp)
        {
            s_StreakBase = 0;
            s_StreakCount = 0;
            return false;
        }

        if (candidate == s_StreakBase)
        {
            ++s_StreakCount;
        }
        else
        {
            s_StreakBase = candidate;
            s_StreakCount = 1;
        }

        if (s_StreakCount >= kStreakRequired)
        {
            if (Player::GetBase() != candidate)
                Logger::Info("playerBase capturado: 0x" + [&] {
                    std::ostringstream o; o << std::hex << candidate; return o.str();
                }() + " | HP: " + std::to_string(hp));
            Player::SetBase(candidate);
            return true;
        }

        return false;
    }

    int __fastcall hkGetHP(void* rcx, void* rdx, void* r8)
    {
        // We do NOT call oGetHP (the MinHook trampoline). The original function
        // only does: mov eax,[rdx+0C] + JVM safepoint poll + ret.
        // Calling through the trampoline means it jumps back into the original
        // JIT code at original+5. The JVM can deoptimize/recompile that region
        // at any time, turning that return address into garbage -> crash.
        //
        // Instead we replicate the read here and return the correct value.
        // The JVM safepoint poll is intentionally skipped; GC safepoints are
        // still reached through the thousands of other polls in JIT code.

        InterlockedIncrement(&g_HookHitCount);

        const auto rdxBase = reinterpret_cast<uintptr_t>(rdx);
        const auto r8Base  = reinterpret_cast<uintptr_t>(r8);

        uintptr_t entityBase = 0;

        if (g_Source == HpRegisterSource::R8)
            entityBase = r8Base;
        else
            entityBase = rdxBase; // Rdx or Unknown: prefer rdx

        if (!entityBase || !IsReadableAddress(entityBase + 0x0C))
        {
            // Try the other register as fallback for Unknown source.
            if (g_Source == HpRegisterSource::Unknown && r8Base && IsReadableAddress(r8Base + 0x0C))
                entityBase = r8Base;
            else
                return 0;
        }

        const int hp = *reinterpret_cast<int*>(entityBase + 0x0C);
        TryCaptureBase(entityBase);
        return hp;
    }

    std::string ToHex(uintptr_t value)
    {
        std::ostringstream stream;
        stream << std::hex << value;
        return stream.str();
    }

    bool Hooks::Initialize()
    {
        Logger::Info("Initializing hooks...");

        HMODULE mainModule = GetModuleHandle(nullptr);
        if (!mainModule)
        {
            Logger::Error("Failed to get main module handle.");
            return false;
        }

        struct PatternCandidate
        {
            const char* pattern;
            HpRegisterSource source;
        };

        const std::array<PatternCandidate, 3> hpPatterns = {
            PatternCandidate{
                "44 8B 52 08 49 BC ?? ?? ?? ?? ?? ?? ?? ?? 4D 03 D4 4D 33 E4 4C 3B D0 0F 85 ?? ?? ?? ?? 66 66 90 89 84 24 00 70 00 00 55 48 83 EC 30 8B 42 0C 48 83 C4 30 5D",
                HpRegisterSource::Rdx
            },
            PatternCandidate{ "55 48 83 EC 30 8B 42 0C 48 83 C4 30 5D 4D 8B 97 08 01 00 00 41 85 02 C3", HpRegisterSource::Rdx },
            PatternCandidate{ "8B 42 0C", HpRegisterSource::Rdx }
        };

        uintptr_t target = 0;
        uintptr_t moduleBase = reinterpret_cast<uintptr_t>(mainModule);
        size_t moduleSize = 0;
        {
            auto dosHeader = reinterpret_cast<PIMAGE_DOS_HEADER>(mainModule);
            auto ntHeaders = reinterpret_cast<PIMAGE_NT_HEADERS>(
                reinterpret_cast<uintptr_t>(mainModule) + dosHeader->e_lfanew);
            moduleSize = static_cast<size_t>(ntHeaders->OptionalHeader.SizeOfImage);
        }

        for (const auto& candidate : hpPatterns)
        {
            std::vector<uintptr_t> candidates;
            auto execMatches   = PatternScanner::FindAllPatternsInExecutableMemory(candidate.pattern, moduleBase, moduleSize);
            auto moduleMatches = PatternScanner::FindAllPatterns(mainModule, candidate.pattern);
            candidates.insert(candidates.end(), execMatches.begin(), execMatches.end());
            candidates.insert(candidates.end(), moduleMatches.begin(), moduleMatches.end());

            if (!candidates.empty())
            {
                Logger::Info(
                    "Pattern " + std::string(candidate.pattern) +
                    " matches: " + std::to_string(candidates.size()));
            }

            if (!candidates.empty())
            {
                size_t selectedIndex = kStartupCandidateIndex;
                if (selectedIndex >= candidates.size())
                    selectedIndex = 0;

                while (selectedIndex < candidates.size() && WasTargetUsed(candidates[selectedIndex]))
                    ++selectedIndex;
                if (selectedIndex >= candidates.size())
                    selectedIndex = 0;

                target   = candidates[selectedIndex];
                g_Source = candidate.source;
                Logger::Info(std::string("HP pattern matched: ") + candidate.pattern);
                Logger::Info(
                    "HP candidate index selected: " +
                    std::to_string(selectedIndex) + " / " +
                    std::to_string(candidates.size() - 1));
            }

            if (target)
                break;
        }

        if (!target)
        {
            Logger::Error("HP pattern not found in module or executable memory.");
            return false;
        }

        Logger::Info("HP pattern found at: 0x" + ToHex(target));

        if (MH_CreateHook((LPVOID)target, &hkGetHP, reinterpret_cast<LPVOID*>(&oGetHP)) != MH_OK)
        {
            Logger::Error("Failed to create hook.");
            return false;
        }

        if (MH_EnableHook((LPVOID)target) != MH_OK)
        {
            Logger::Error("Failed to enable hook.");
            return false;
        }

        g_CurrentTarget = target;
        g_HookEnabled   = true;
        Logger::Info("Hook installed!");
        Logger::Info("Aguardando hit do callback do hook...");
        return true;
    }

    bool Hooks::Reinitialize()
    {
        if (g_HookEnabled && g_CurrentTarget)
        {
            g_UsedTargets.push_back(g_CurrentTarget);

            // Clear oGetHP BEFORE RemoveHook so that any concurrent hkGetHP
            // call that survives the DisableHook failure takes the null-guard
            // path and reads HP directly instead of calling a freed trampoline.
            oGetHP        = nullptr;
            g_HookEnabled = false;

            MH_DisableHook((LPVOID)g_CurrentTarget);
            MH_RemoveHook((LPVOID)g_CurrentTarget);

            g_CurrentTarget = 0;
            g_Source        = HpRegisterSource::Unknown;
        }

        // Reset streak so the new hook doesn't inherit stale streak state.
        s_StreakBase  = 0;
        s_StreakCount = 0;
        InterlockedExchange(&g_HookHitCount, 0);

        if (!Initialize())
        {
            g_UsedTargets.clear();
            Logger::Info("Historico de alvos limpo. Reiniciando ciclo de candidatos.");
            return Initialize();
        }

        return true;
    }

    long Hooks::GetHitCount()
    {
        return static_cast<long>(InterlockedCompareExchange(&g_HookHitCount, 0, 0));
    }

    void Hooks::Shutdown()
    {
        Logger::Info("Hook hits: " + std::to_string(g_HookHitCount));

        oGetHP        = nullptr;
        g_HookEnabled = false;

        MH_DisableHook(MH_ALL_HOOKS);

        g_CurrentTarget = 0;
        g_UsedTargets.clear();
        s_StreakBase  = 0;
        s_StreakCount = 0;
    }
}
