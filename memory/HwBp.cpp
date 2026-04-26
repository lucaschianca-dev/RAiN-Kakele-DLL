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
    // -------------------------------------------------------------------------
    // HP pattern  (DR0 — execution breakpoint, fires BEFORE instruction)
    //
    //   2AA808B4C06: 48 83 87 A8 05 00 00 01  add qword ptr [rdi+5A8h],1
    //   2AA808B4C0E: 8B 46 0C                 mov eax,[rsi+0C]   <- DR0 here
    //   2AA808B4C11: 49 8B F0                 mov rsi,r8
    //
    //   Register captured: RSI = player entity base
    //   Offset+8 within pattern = target instruction
    // -------------------------------------------------------------------------
    static constexpr const char* kHpPattern = "48 83 87 A8 05 00 00 01 8B 46 0C 49 8B F0";
    static constexpr int         kHpOffset  = 8;

    // -------------------------------------------------------------------------
    // Mana pattern  (DR1 — execution breakpoint, fires BEFORE read, ~7 hits/cycle)
    //
    //   2AA880190E7: 55                       push rbp
    //   2AA880190E8: 48 83 EC 30              sub rsp,30
    //   2AA880190EC: 8B 42 64                 mov eax,[rdx+64]   <- DR1 here
    //   2AA880190EF: 48 83 C4 30              add rsp,30
    //   2AA880190F3: 5D                       pop rbp
    //   2AA880190F4: 4D 8B 97 08 01 00 00     mov r10,[r15+108]  (safepoint poll)
    //   2AA880190FB: 41 85 02                 test [r10],eax
    //   2AA880190FE: C3                       ret
    //
    //   Register captured: RDX = mana entity base
    //   Mana offset within entity: 0x64
    //   Read-based: fires every ~7 cycles — no mana spend required
    //   Offset+5 within pattern = target instruction
    // -------------------------------------------------------------------------
    static constexpr const char* kManaPattern = "55 48 83 EC 30 8B 42 64 48 83 C4 30 5D 4D 8B 97 08 01 00 00 41 85 02 C3";
    static constexpr int         kManaOffset  = 5;

    static uintptr_t s_HpAddr   = 0;
    static uintptr_t s_ManaAddr = 0;
    static PVOID     s_VehHandle = nullptr;

    // Per-thread bitmask: bit0 = waiting for HP single-step re-arm,
    //                     bit1 = waiting for Mana single-step re-arm.
    thread_local static int tl_WaitRearm = 0;

    // -------------------------------------------------------------------------
    // Helpers
    // -------------------------------------------------------------------------
    static std::string ToHex(uintptr_t v)
    {
        std::ostringstream o; o << std::hex << v; return o.str();
    }

    static bool IsReadable(uintptr_t addr)
    {
        if (!addr) return false;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) != sizeof(mbi))
            return false;
        if (mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_GUARD)) return false;
        const DWORD p = mbi.Protect & 0xFF;
        return p == PAGE_READONLY || p == PAGE_READWRITE || p == PAGE_WRITECOPY
            || p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE
            || p == PAGE_EXECUTE_WRITECOPY;
    }

    // -------------------------------------------------------------------------
    // VEH handler — shared for both breakpoints
    // -------------------------------------------------------------------------
    static LONG CALLBACK VehHandler(EXCEPTION_POINTERS* pEx)
    {
        if (pEx->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP)
            return EXCEPTION_CONTINUE_SEARCH;

        CONTEXT* ctx = pEx->ContextRecord;

        // ---- DR0: HP read (mov eax,[rsi+0C]) --------------------------------
        if ((ctx->Dr6 & 1) && ctx->Rip == s_HpAddr)
        {
            const uintptr_t base = ctx->Rsi; // RSI = player entity base
            if (base && IsReadable(base + 0x0C))
            {
                const int hp = *reinterpret_cast<int*>(base + 0x0C);
                if (hp > 0)
                {
                    if (Player::GetBase() != base)
                        Logger::Info("HwBp HP: base=0x" + ToHex(base) + " HP=" + std::to_string(hp));
                    Player::SetBase(base);
                }
            }
            ctx->Dr7 &= ~1ULL;   // disable DR0
            ctx->Dr6  = 0;
            ctx->EFlags |= 0x100; // set TF
            tl_WaitRearm |= 1;
            return EXCEPTION_CONTINUE_EXECUTION;
        }

        // ---- DR1: Mana read (mov eax,[rdx+64]) -----------------------------
        if ((ctx->Dr6 & 2) && ctx->Rip == s_ManaAddr)
        {
            const uintptr_t manaBase = ctx->Rdx; // RDX = mana entity base
            if (manaBase && IsReadable(manaBase + 0x64))
            {
                const int mana = *reinterpret_cast<int*>(manaBase + 0x64);
                if (mana >= 0)
                {
                    if (Player::GetManaBase() != manaBase)
                        Logger::Info("HwBp Mana: base=0x" + ToHex(manaBase) + " Mana=" + std::to_string(mana));
                    Player::SetManaBase(manaBase);
                }
            }
            ctx->Dr7 &= ~4ULL;   // disable DR1 (bit 2 in DR7)
            ctx->Dr6  = 0;
            ctx->EFlags |= 0x100;
            tl_WaitRearm |= 2;
            return EXCEPTION_CONTINUE_EXECUTION;
        }

        // ---- TF single-step: re-arm whichever DR(s) were pending ------------
        if (tl_WaitRearm)
        {
            if (tl_WaitRearm & 1) { ctx->Dr0 = s_HpAddr;   ctx->Dr7 |= 1; }
            if (tl_WaitRearm & 2) { ctx->Dr1 = s_ManaAddr; ctx->Dr7 |= 4; }
            tl_WaitRearm = 0;
            ctx->EFlags &= ~0x100ULL;
            return EXCEPTION_CONTINUE_EXECUTION;
        }

        return EXCEPTION_CONTINUE_SEARCH;
    }

    // -------------------------------------------------------------------------
    // Thread-level DR helpers
    // -------------------------------------------------------------------------
    static void SetDrsOnThread(DWORD tid)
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
                if (s_HpAddr)   { ctx.Dr0 = s_HpAddr;   ctx.Dr7 |= 1; }
                if (s_ManaAddr) { ctx.Dr1 = s_ManaAddr; ctx.Dr7 |= 4; }
                SetThreadContext(h, &ctx);
            }
            ResumeThread(h);
        }
        CloseHandle(h);
    }

    static void ClearDrsOnThread(DWORD tid)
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
                ctx.Dr7 &= ~(1ULL | 4ULL); // clear enable bits for DR0 and DR1
                SetThreadContext(h, &ctx);
            }
            ResumeThread(h);
        }
        CloseHandle(h);
    }

    static void ForAllThreads(void(*fn)(DWORD))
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
                    fn(te.th32ThreadID);
            } while (Thread32Next(snap, &te));
        }
        CloseHandle(snap);
    }

    static void SetDrsOnCurrentThread()
    {
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        GetThreadContext(GetCurrentThread(), &ctx);
        if (s_HpAddr)   { ctx.Dr0 = s_HpAddr;   ctx.Dr7 |= 1; }
        if (s_ManaAddr) { ctx.Dr1 = s_ManaAddr; ctx.Dr7 |= 4; }
        SetThreadContext(GetCurrentThread(), &ctx);
    }

    static void ClearDrsOnCurrentThread()
    {
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        GetThreadContext(GetCurrentThread(), &ctx);
        ctx.Dr7 &= ~(1ULL | 4ULL);
        SetThreadContext(GetCurrentThread(), &ctx);
    }

    // -------------------------------------------------------------------------
    // Public API
    // -------------------------------------------------------------------------
    bool HwBp::Install()
    {
        bool anyInstalled = false;

        // HP breakpoint (DR0)
        {
            auto matches = PatternScanner::FindAllPatternsInExecutableMemory(kHpPattern, 0, 0);
            if (!matches.empty())
            {
                s_HpAddr = matches[0] + kHpOffset;
                Logger::Info("HwBp HP  : 0x" + ToHex(s_HpAddr)
                             + " (" + std::to_string(matches.size()) + " match(es))");
                anyInstalled = true;
            }
            else
            {
                Logger::Info("HwBp HP: pattern not found.");
            }
        }

        // Mana breakpoint (DR1)
        {
            auto matches = PatternScanner::FindAllPatternsInExecutableMemory(kManaPattern, 0, 0);
            if (!matches.empty())
            {
                s_ManaAddr = matches[0] + kManaOffset;
                Logger::Info("HwBp Mana: 0x" + ToHex(s_ManaAddr)
                             + " (" + std::to_string(matches.size()) + " match(es))");
                anyInstalled = true;
            }
            else
            {
                Logger::Info("HwBp Mana: pattern not found (will capture on first mana spend).");
            }
        }

        if (!anyInstalled)
            return false;

        s_VehHandle = AddVectoredExceptionHandler(1, VehHandler);
        if (!s_VehHandle)
        {
            Logger::Error("HwBp: failed to register VEH.");
            s_HpAddr = s_ManaAddr = 0;
            return false;
        }

        ForAllThreads(SetDrsOnThread);
        SetDrsOnCurrentThread();
        Logger::Info("HwBp: breakpoints installed on all threads.");
        return true;
    }

    void HwBp::Remove()
    {
        s_HpAddr   = 0;
        s_ManaAddr = 0;

        ForAllThreads(ClearDrsOnThread);
        ClearDrsOnCurrentThread();

        if (s_VehHandle)
        {
            RemoveVectoredExceptionHandler(s_VehHandle);
            s_VehHandle = nullptr;
        }

        Logger::Info("HwBp: breakpoints removed.");
    }

    bool HwBp::IsInstalled()
    {
        return s_VehHandle != nullptr;
    }

    void HwBp::RefreshThreads()
    {
        if (!s_HpAddr && !s_ManaAddr) return;
        ForAllThreads(SetDrsOnThread);
    }
}
