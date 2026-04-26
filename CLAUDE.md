# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

RAiN_Bot is a Windows DLL written in C++20 injected into **Kakele** (a Java MMORPG running on HotSpot JVM). It captures the player's HP in real time. Third-party dependency: **MinHook 1.3.4** (`third_party/minhook-1.3.4/`).

## Build

Open in Visual Studio 2022 or build via MSBuild:

```
# x64 Debug (most common during development)
msbuild RAiN_Bot.vcxproj /p:Configuration=Debug /p:Platform=x64

# x64 Release
msbuild RAiN_Bot.vcxproj /p:Configuration=Release /p:Platform=x64
```

Output: `x64/Debug/RAiN_Bot.dll` or `x64/Release/RAiN_Bot.dll`.

There are no automated tests or lint commands configured.

## Architecture

### Lifecycle

```
DllMain (dllmain.cpp)
  └─ spawns thread → Application::Run()
        ├─ Init: Console → MinHook → JniBridge → HwBp (primary) | Hooks (fallback)
        ├─ Loop (500ms): read HP, log, refresh DR0 threads, check F6/END keys
        └─ Shutdown: HwBp::Remove() | Hooks::Shutdown() → JVM detach → MinHook uninit → free DLL
```

### Component Responsibilities

| Component | Files | Role |
|---|---|---|
| DLL entry | `dllmain.cpp` | Spawns background thread; calls `FreeLibraryAndExitThread` on shutdown |
| Application | `app/Application.h/cpp` | Main lifecycle and 500 ms poll loop; chooses HwBp vs MinHook at init |
| **HwBp** | `memory/HwBp.h/cpp` | **Primary HP capture** — hardware breakpoint + VEH on player-specific instruction |
| Hooks | `memory/Hooks.h/cpp` | Fallback HP capture via MinHook when HwBp pattern is not found |
| PatternScanner | `memory/PatternScanner.h/cpp` | Wildcard byte-pattern search over all executable memory regions (`VirtualQuery` walk) |
| Player | `memory/Player.h/cpp` | Stores captured base address; reads HP at `base + 0x0C` after validating page protection |
| JniBridge | `app/JniBridge.h/cpp` | Optionally attaches to in-process JVM (`jvm.dll`); non-fatal if absent |
| Logger | `core/Logger.h/cpp` | Allocates a debug console; thread-safe writes to stdout as `[RainBot][LEVEL] message` |

---

## Critical: How HP Capture Works (Hard-Won Knowledge)

### The game is a Java/HotSpot JVM process

- All game logic runs as JIT-compiled Java bytecode inside `jvm.dll`
- JIT code is allocated in dynamic heap regions — addresses change every session and the JVM can **deoptimize/recompile** any method at any time
- Java objects live on the GC heap; the GC is a **moving collector** — raw pointers to Java objects become stale after any GC cycle
- `VirtualQuery` always returns `MEM_COMMIT | PAGE_READWRITE` for the Java heap, so it **cannot detect stale Java object pointers**

### Why MinHook alone is unreliable here

The original MinHook approach hooked a pattern (`55 48 83 EC 30 8B 42 0C...`) with 37 matches across JIT regions. Two fatal problems:

1. **JIT invalidation crash**: MinHook patches 5 bytes at the function entry with a `JMP`. The trampoline then jumps back to `original+5` inside the JIT region. When the JVM deoptimizes that method, `original+5` becomes garbage code → access violation on the next call through the trampoline. This is the root cause of all the crashes observed.

2. **Wrong entity captured**: That function is called for **all** entities (player, mobs, NPCs) using RDX as the base. The player cannot be reliably distinguished from enemies by HP range alone.

> **Do NOT call `oGetHP` (the trampoline) from `hkGetHP`** — it will eventually crash when the JVM reclaims the JIT page. Instead, replicate the read directly (`return *reinterpret_cast<int*>(entityBase + 0x0C)`) and skip the JVM safepoint poll. GC still runs fine via thousands of other polls in JIT code.

### The correct instruction to target

Cheat Engine's "Find what accesses" on the player HP address (`61021529C`) revealed:

```
2AA808B4C0E: 8B 46 0C  →  mov eax,[rsi+0C]    ← only 4 hits/cycle = PLAYER ONLY
```

- **Register: RSI** (not RDX). RSI = player entity base. HP = `[RSI + 0x0C]`.
- Only **4 accesses per cycle** — this instruction is called exclusively by the player's update loop, not for mobs.
- The high-hit instructions (`mov eax,[rdx+0C]` with 7563 hits, `mov r11d,[rdx+0C]`) are for all entities and should be ignored.

### HwBp pattern (player-specific)

```
48 83 87 A8 05 00 00 01  8B 46 0C  49 8B F0
│ add qword ptr [rdi+5A8h],1 │mov eax,[rsi+0C]│mov rsi,r8 │
                              ↑ offset +8 = target
```

- The `mov rdi, <absolute_addr>` before this is session-specific (excluded from pattern)
- The `A8 05 00 00` is an instruction-relative offset (stable across sessions)
- **1 unique match** found across all executable memory — no ambiguity

### HwBp execution flow (VEH + DR0)

1. `HwBp::Install()` scans for the pattern, sets DR0 = instruction address on all threads
2. When any Java thread reaches `mov eax,[rsi+0C]`, DR0 fires a `EXCEPTION_SINGLE_STEP` **before** the instruction executes
3. VEH reads `ctx->Rsi` = player base, reads HP from `[Rsi+0x0C]`, updates `Player::SetBase()`
4. Clears DR0, sets TF (trap flag) — the instruction executes normally
5. TF fires after one step → re-arms DR0 for the next call
6. `HwBp::RefreshThreads()` re-applies DR0 every 5 s for threads created after install

This approach **does not modify JIT code at all**, making it immune to JVM deoptimization.

### Player entity facts (Kakele)

- HP offset from entity base: `0x0C` (first int field — standard HotSpot object layout with compressed OOPs: 12-byte header, first field at offset 12)
- Internal HP = display HP (confirmed: RAX = 0x2CA = 714 = displayed max HP)
- Player base is stable within a session but changes every restart (GC can also move it, so `Player::SetBase()` must be updated on every HwBp hit)
- Max HP observed: 714 (may grow with levels); `kMaxExpectedPlayerHp = 1500` in Application.cpp

### Memory Safety Pattern

Before reading any game memory, `Player::TryGetHP()` calls `VirtualQuery` to confirm the page is readable. **Note**: this guard is insufficient for Java heap pointers (GC keeps pages committed), but it protects against completely unmapped regions.

## Key Preprocessor Defines

- `RAINBOT_EXPORTS` — marks symbols for DLL export
- `DEBUG` / `NDEBUG` — controls debug logging verbosity
- `_WINDOWS`, `_USRDLL` — standard Windows DLL defines
