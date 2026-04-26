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

### HwBp patterns (DR0 = HP, DR1 = Mana)

**HP — DR0, execution BP fires BEFORE `mov eax,[rsi+0C]` (READ, ~4 hits/cycle):**
```
48 83 87 A8 05 00 00 01  8B 46 0C  49 8B F0
│   add [rdi+5A8h],1    │mov eax,[rsi+0C]│mov rsi,r8│
                          ↑ offset +8 = DR0 target
```
Captured: `ctx->Rsi` = player entity base → read HP from `[base + 0x0C]`.

**Mana — DR1, execution BP fires BEFORE `mov eax,[rdx+64]` (READ, ~7 hits/cycle, fires continuously):**
```
55  48 83 EC 30  8B 42 64  48 83 C4 30  5D  4D 8B 97 08 01 00 00  41 85 02  C3
push│ sub rsp,30 │mov eax,[rdx+64]│add rsp,30│pop│ mov r10,[r15+108] │test│ret
                  ↑ offset +5 = DR1 target
```
Captured: `ctx->Rdx` = mana entity base → read mana from `*reinterpret_cast<int*>(ctx->Rdx + 0x64)`.
- Fires ~7 times/cycle regardless of mana spend — mana base captured immediately on load
- Safepoint poll bytes (`4D 8B 97 08 01 00 00 41 85 02`) make pattern uniquely identifiable
- Produces **1 unique match** in executable memory

- HP pattern produces **1 unique match**; HP and mana are **different Java objects** (different entity bases)
- Both bases change every session restart; GC can move them mid-session

### HwBp execution flow (VEH + DR0/DR1)

VEH checks `ctx->Dr6` bits to distinguish which DR fired:
- **Bit 0** (DR0, HP read): capture RSI, disable DR0, set TF → re-arm on TF
- **Bit 1** (DR1, Mana write): capture RDX, disable DR1, set TF → re-arm on TF
- `tl_WaitRearm` is `thread_local int` bitmask (bit0=HP, bit1=Mana) so both can be pending simultaneously on independent threads
- `HwBp::RefreshThreads()` called every 5 s re-applies DR0+DR1 to new threads

This approach **does not modify JIT code at all**, immune to JVM deoptimization.

### Player entity facts (Kakele)

- HP offset from player base: `0x0C` — internal value = display value (714 max confirmed)
- Mana offset from mana base: `0x64` — confirmed via CE write scan (3 hits = 3 mana spends)
- HP base ≠ mana base — two separate Java objects on the GC heap
- Both bases change every session restart; GC can move them mid-session
- `Player::SetBase()` updated on every HP HwBp hit; `Player::SetManaBase()` on every mana spend
- `kMaxExpectedPlayerHp = 1500` in Application.cpp

### Memory Safety Pattern

Before reading any game memory, `Player::TryGetHP()` calls `VirtualQuery` to confirm the page is readable. **Note**: this guard is insufficient for Java heap pointers (GC keeps pages committed), but it protects against completely unmapped regions.

## Key Preprocessor Defines

- `RAINBOT_EXPORTS` — marks symbols for DLL export
- `DEBUG` / `NDEBUG` — controls debug logging verbosity
- `_WINDOWS`, `_USRDLL` — standard Windows DLL defines
