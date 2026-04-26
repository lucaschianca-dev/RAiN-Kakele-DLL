#include "HwBp.h"
#include "Player.h"
#include "PatternScanner.h"
#include "../core/Logger.h"

#include <Windows.h>
#include <TlHelp32.h>
#include <sstream>
#include <string>

namespace rain
{
    // Bytes around the player-specific HP read in JIT code:
    //   2AA808B4C06: 48 83 87 A8 05 00 00 01  add qword ptr [rdi+5A8h],1
    //   2AA808B4C0E: 8B 46 0C                 mov eax,[rsi+0C]   <- target
    //   2AA808B4C11: 49 8B F0                 mov rsi,r8
    //
    // The absolute mov-rdi before it (48 BF xx...) changes per session, so the
    // pattern starts at the stable "add [rdi+5A8h],1" instruction.
    // Offset of "8B 46 0C" within this pattern: +8.
    static constexpr const char* kHpPattern  = "48 83 87 A8 05 00 00 01 8B 46 0C 49 8B F0";
    static constexpr int         kHpOffset   = 8;

    static uintptr_t s_BpAddress = 0;
    static PVOID     s_VehHandle = nullptr;

    // Per-thread flag: true while we are waiting for the TF single-step that
    // fires after the breakpointed instruction executes.
    thread_local static bool tl_WaitSingleStep = false;

    static std::string ToHex(uintptr_t v)
    {
        std::ostringstream o;
        o << std::hex << v;
        return o.str();
    }

    static bool IsReadable(uintptr_t addr)
    {
        if (!addr) return false;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) != sizeof(mbi))
            return false;
        if (mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_GUARD))
            return false;
        const DWORD p = mbi.Protect & 0xFF;
        return p == PAGE_READONLY || p == PAGE_READWRITE || p == PAGE_WRITECOPY
            || p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE
            || p == PAGE_EXECUTE_WRITECOPY;
    }

    static LONG CALLBACK VehHandler(EXCEPTION_POINTERS* pEx)
    {
        if (pEx->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP)
            return EXCEPTION_CONTINUE_SEARCH;

        CONTEXT* ctx = pEx->ContextRecord;

        // DR0 execution breakpoint: fired BEFORE the instruction at s_BpAddress.
        // Dr6 bit 0 = DR0 condition met.
        if ((ctx->Dr6 & 1) && ctx->Rip == s_BpAddress)
        {
            // RSI holds the player entity base (instruction has not executed yet).
            const uintptr_t base = ctx->Rsi;
            if (base && IsReadable(base + 0x0C))
            {
                const int hp = *reinterpret_cast<int*>(base + 0x0C);
                if (hp > 0)
                {
                    if (Player::GetBase() != base)
                        Logger::Info("HwBp: playerBase=0x" + ToHex(base)
                                     + " HP=" + std::to_string(hp));
                    Player::SetBase(base);
                }
            }

            // Disable DR0 to prevent re-triggering on the same instruction,
            // and enable the trap flag so we can re-arm after one step.
            ctx->Dr7 &= ~1ULL;
            ctx->Dr6  = 0;
            ctx->EFlags |= 0x100; // set TF
            tl_WaitSingleStep = true;
            return EXCEPTION_CONTINUE_EXECUTION;
        }

        // TF single-step: fired AFTER the instruction we just stepped over.
        // Re-arm DR0 so the next call to the player HP getter is caught.
        if (tl_WaitSingleStep)
        {
            tl_WaitSingleStep = false;
            ctx->Dr0    = s_BpAddress;
            ctx->Dr7   |= 1;
            ctx->EFlags &= ~0x100ULL; // clear TF (it auto-clears, but be explicit)
            return EXCEPTION_CONTINUE_EXECUTION;
        }

        return EXCEPTION_CONTINUE_SEARCH;
    }

    static void SetDr0OnThread(DWORD tid, uintptr_t addr, bool enable)
    {
        if (tid == GetCurrentThreadId()) return;

        HANDLE h = OpenThread(
            THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME,
            FALSE, tid);
        if (!h) return;

        if (SuspendThread(h) != static_cast<DWORD>(-1))
        {
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (GetThreadContext(h, &ctx))
            {
                if (enable) { ctx.Dr0 = addr; ctx.Dr7 = (ctx.Dr7 & ~0xFULL) | 1ULL; }
                else        { ctx.Dr7 &= ~1ULL; }
                SetThreadContext(h, &ctx);
            }
            ResumeThread(h);
        }
        CloseHandle(h);
    }

    static void ApplyToAllThreads(uintptr_t addr, bool enable)
    {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) return;

        const DWORD pid = GetCurrentProcessId();
        THREADENTRY32 te{ sizeof(te) };
        if (Thread32First(snap, &te))
        {
            do
            {
                if (te.th32OwnerProcessID == pid)
                    SetDr0OnThread(te.th32ThreadID, addr, enable);
            } while (Thread32Next(snap, &te));
        }
        CloseHandle(snap);
    }

    static void SetDr0OnCurrentThread(uintptr_t addr, bool enable)
    {
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        GetThreadContext(GetCurrentThread(), &ctx);
        if (enable) { ctx.Dr0 = addr; ctx.Dr7 = (ctx.Dr7 & ~0xFULL) | 1ULL; }
        else        { ctx.Dr7 &= ~1ULL; }
        SetThreadContext(GetCurrentThread(), &ctx);
    }

    bool HwBp::Install()
    {
        auto matches = PatternScanner::FindAllPatternsInExecutableMemory(kHpPattern, 0, 0);
        if (matches.empty())
        {
            Logger::Info("HwBp: player HP pattern not found in executable memory.");
            return false;
        }

        s_BpAddress = matches[0] + kHpOffset;
        Logger::Info("HwBp: player HP instruction at 0x" + ToHex(s_BpAddress)
                     + " (" + std::to_string(matches.size()) + " pattern match(es))");

        s_VehHandle = AddVectoredExceptionHandler(1, VehHandler);
        if (!s_VehHandle)
        {
            Logger::Error("HwBp: failed to register VEH.");
            s_BpAddress = 0;
            return false;
        }

        ApplyToAllThreads(s_BpAddress, true);
        SetDr0OnCurrentThread(s_BpAddress, true);

        Logger::Info("HwBp: hardware breakpoint installed on all threads.");
        return true;
    }

    void HwBp::Remove()
    {
        s_BpAddress = 0;

        ApplyToAllThreads(0, false);
        SetDr0OnCurrentThread(0, false);

        if (s_VehHandle)
        {
            RemoveVectoredExceptionHandler(s_VehHandle);
            s_VehHandle = nullptr;
        }

        Logger::Info("HwBp: hardware breakpoint removed.");
    }

    bool HwBp::IsInstalled()
    {
        return s_BpAddress != 0 && s_VehHandle != nullptr;
    }

    void HwBp::RefreshThreads()
    {
        if (!s_BpAddress) return;
        ApplyToAllThreads(s_BpAddress, true);
    }
}
