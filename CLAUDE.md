# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

RAiN_Bot is a Windows DLL written in C++20 injected into **Kakele** (a Java MMORPG running on HotSpot JVM). It captures the player's HP, Mana, and X/Y/Z tile coordinates in real time using hardware breakpoints. Third-party dependency: **MinHook 1.3.4** (`third_party/minhook-1.3.4/`).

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
        ├─ Loop (500ms): read HP/Mana/Coords, log, refresh DRs, retry HwBp, check F6/END
        └─ Shutdown: HwBp::Remove() | Hooks::Shutdown() → JVM detach → MinHook uninit → free DLL
```

### Component Responsibilities

| Component | Files | Role |
|---|---|---|
| DLL entry | `dllmain.cpp` | Spawns background thread; calls `FreeLibraryAndExitThread` on shutdown |
| Application | `app/Application.h/cpp` | Main lifecycle and 500 ms poll loop; chooses HwBp vs MinHook; retries HwBp every 3 s |
| **HwBp** | `memory/HwBp.h/cpp` | **Primary capture** — DR0 (HP) + DR1 (Mana) + DR2 (Coords) via hardware breakpoints + VEH |
| Hooks | `memory/Hooks.h/cpp` | Fallback HP-only capture via MinHook when HwBp patterns are not found |
| PatternScanner | `memory/PatternScanner.h/cpp` | Wildcard byte-pattern search over all executable memory regions (`VirtualQuery` walk); supports `??` tokens |
| Player | `memory/Player.h/cpp` | Stores three entity bases (HP, Mana, Coord); exposes `TryGetHP`, `TryGetMana`, `TryGetCoords` |
| JniBridge | `app/JniBridge.h/cpp` | Optionally attaches to in-process JVM (`jvm.dll`); non-fatal if absent |
| Logger | `core/Logger.h/cpp` | Allocates a debug console; thread-safe writes to stdout as `[RainBot][LEVEL] message` |

---

## Critical: How Capture Works (Hard-Won Knowledge)

### The game is a Java/HotSpot JVM process

- All game logic runs as JIT-compiled Java bytecode inside `jvm.dll`
- JIT code is allocated in dynamic heap regions — addresses change every session and the JVM can **deoptimize/recompile** any method at any time
- Java objects live on the GC heap; the GC is a **moving collector** — raw pointers to Java objects become stale after any GC cycle
- `VirtualQuery` always returns `MEM_COMMIT | PAGE_READWRITE` for the Java heap, so it **cannot detect stale Java object pointers**

### Why MinHook alone is unreliable here

The original MinHook approach hooked a pattern (`55 48 83 EC 30 8B 42 0C...`) with 37 matches across JIT regions. Two fatal problems:

1. **JIT invalidation crash**: MinHook patches 5 bytes at the function entry with a `JMP`. The trampoline then jumps back to `original+5` inside the JIT region. When the JVM deoptimizes that method, `original+5` becomes garbage code → access violation on the next call through the trampoline.

2. **Wrong entity captured**: That function is called for **all** entities (player, mobs, NPCs) using RDX as the base. The player cannot be reliably distinguished from enemies by HP range alone.

> **Do NOT call `oGetHP` (the trampoline) from `hkGetHP`** — it will eventually crash when the JVM reclaims the JIT page.

### JIT Pattern Instability — The Wildcard Fix

JIT-compiled code surrounding target instructions contains **JVM profiling counters** like `add qword ptr [rdi+5A8h],1`. The displacement (`0x5A8`) is a field offset within a JVM internal object at RDI. This value is **not stable across sessions** — the JIT may compile the same bytecode with a different counter offset (e.g., `0x5B0`, `0x5A0`).

**Rule**: Always wildcard the lower 2 bytes of these counter displacements with `?? ??`. Keep the upper 2 bytes (`00 00`) fixed since counters are always at small offsets.

Additionally, the JIT may not have compiled the target methods yet at injection time. The `Application::Update()` loop retries `HwBp::Install()` every 3 seconds until all patterns are found.

### The three hardware breakpoints

**HP — DR0, execution BP fires BEFORE `mov eax,[rsi+0C]` (READ, ~4 hits/cycle):**
```
48 83 87 ?? ?? 00 00 01  8B 46 0C  49 8B F0
│ add [rdi+???h],1       │mov eax,[rsi+0C]│mov rsi,r8│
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

**Coords — DR2, execution BP fires BEFORE `mov esi,[rsi+20]` (READ, ~18 hits/cycle):**
```
48 83 83 ?? ?? 00 00 01  8B 76 20  8B 7A 1C  48 C1 E7 03  48 3B 07  48 8B DF
│ add [rbx+???h],1       │mov esi,[rsi+20]│mov edi,[rdx+1C]│shl rdi,3│cmp│mov│
                          ↑ offset +8 = DR2 target
```
Captured: `ctx->Rsi` = coord entity base → read X/Y/Z from `[base+0x20]`, `[base+0x24]`, `[base+0x28]`.

### HwBp execution flow (VEH + triple DR)

1. `HwBp::Install()` scans for all three patterns; any found → installs VEH
2. `ForAllThreads(SetDrsOnThread)` + `SetDrsOnCurrentThread()` — applies DR0/DR1/DR2 to every thread
3. When a thread hits a DR, `EXCEPTION_SINGLE_STEP` fires in VEH **before** the instruction executes:
   - Read the relevant register (`RSI` for HP/Coord, `RDX` for Mana)
   - Disable that DR, set TF (trap flag), set `tl_WaitRearm` bitmask bit
4. TF fires after one step → re-arm the DR(s) indicated by `tl_WaitRearm`, clear TF
5. `RefreshThreads()` called aggressively every 500 ms tick until all three bases captured; then every 5 s
6. If `Install()` fails at init (JIT not compiled yet), `Update()` retries every 3 s automatically

**DR7 enable bit mapping:**
- Bit 0 (`0x01`) = local enable DR0 (HP)
- Bit 2 (`0x04`) = local enable DR1 (Mana)
- Bit 4 (`0x10`) = local enable DR2 (Coords)

**DR6 condition bit mapping:**
- Bit 0 = DR0 triggered, Bit 1 = DR1 triggered, Bit 2 = DR2 triggered

**`tl_WaitRearm` bitmask (thread_local int):**
- Bit 0 = HP re-arm pending, Bit 1 = Mana re-arm pending, Bit 2 = Coord re-arm pending

### Player entity facts (Kakele)

Three **separate Java objects** on the GC heap — all three bases change every session restart and can move mid-session via GC. The VEH updates them on every hit.

| Stat | Entity base | Offset | Notes |
|---|---|---|---|
| HP | `Player::m_Base` | `+0x0C` | RSI at DR0 hit. ~4 hits/cycle. Max observed: 714 |
| Mana | `Player::m_ManaBase` | `+0x64` | RDX at DR1 hit. ~7 hits/cycle |
| X coord | `Player::m_CoordBase` | `+0x20` | RSI at DR2 hit. Tile coordinate (integer) |
| Y coord | `Player::m_CoordBase` | `+0x24` | Same object as X |
| Z coord | `Player::m_CoordBase` | `+0x28` | Floor/level (usually 0) |

- HP offset `0x0C` = standard HotSpot compressed OOPs layout (12-byte object header, first int field at offset 12)
- Mana entity ≠ HP entity ≠ Coord entity — all different Java objects
- The coord DR2 may initially fire for multiple entities (18 hits/cycle); the log may show 2 bases before settling on the correct one. Add coordinate plausibility checks if this becomes a problem.

### Memory Safety Pattern

`Player::ReadInt()` calls `VirtualQuery` before dereferencing any game pointer. **Note**: this guard is insufficient for Java heap pointers (GC keeps pages committed even after freeing objects), but it protects against completely unmapped regions.

---

## Movement Automation (Research Phase)

### Internal coordinate system

Kakele stores world positions internally as **32-bit floats** with a `+16384` bias:

```
tile_x  = floor(float_x + 16384.0)
float_x = tile_x - 16384.0
```

Example: player at tile X=150 → internal float = `-16234.0`.
The JIT code uses SSE instructions (`vmovss`, `vsubss`, `vcvtss2sd`, `vcvttsd2si`) to convert between float world-space and integer tile coordinates before writing to the coord entity.

### Movement executor (confirmed via CE)

The instruction that **applies each position step** to the coord entity:

```
230083FEAA8: 47 89 4C DC 20 - mov [r12+r11*8+20],r9d   ← writes X
230083FEAD5:                  mov [r12+r11*8+28],r10d  ← writes Z
230083FEADF:                  mov [r12+r11*8+24],r10d  ← writes Y (from [rsp+3C])
```

- `r11` = compressed OOP reference for coord entity → `r11 * 8` = entity base address
- `r9d` = new X step, loaded from `[rsp+38]` (parameter from pathfinding caller)
- `r10d` = new Y step, loaded from `[rsp+3C]`
- This function is the **executor** — the destination itself is stored upstream by the caller

This is a step-by-step movement function, NOT the destination setter. 25 writes/movement = one write per tile crossed.

### Approaches for triggering movement

**Option A — Simulate minimap click (recommended starting point)**
- Find the game window `HWND` via `FindWindow`
- Calculate the minimap bounding rect on screen (requires knowing the minimap position/scale)
- Convert target tile (X, Y) → minimap pixel via the tile↔pixel scale
- Inject `WM_LBUTTONDOWN` + `WM_LBUTTONUP` via `PostMessage` to the game window
- Pros: uses the game's native pathfinding; no need to implement routing
- Cons: requires window to be in correct state; minimap must be visible

**Option B — Call the pathfinding function directly**
- Trace the call chain above the movement executor to find the function that accepts (destX, destY) as parameters
- Call it from the DLL (complex — requires finding stable pattern for the function entry, correct calling convention)
- Pros: works without window focus; no minimap required
- Cons: significant RE effort; function address is session-specific JIT code

**Option C — Write destination coordinates and trigger via JNI**
- Find the Java class/method that handles pathfinding (e.g., `moveTo(x, y)`)
- Call via `JniBridge` with `jni->CallVoidMethod(...)`
- Pros: most robust long-term
- Cons: requires identifying the Java class/method name

**Current recommendation: Option A** — simulate a minimap click. Simplest to implement, uses the game's own pathfinding (handles obstacles, routing, multi-floor), and can be prototyped quickly. If the window-focus constraint becomes a problem, revisit Option B/C.

### Cheat Engine Workflow for Finding New Offsets

1. **"Find what accesses [player stat address]"** — look for instructions with low hit counts (< 20/cycle = likely player-specific)
2. **Extra Info** → note registers AFTER execution to identify the entity base register and value
3. **Memory Viewer** at the instruction address → capture ~20 bytes before and after the target to build a stable pattern
4. **Exclude absolute addresses** (`48 BF xx...`, `48 BB xx...`, `48 BE xx...`) — these are session-specific `mov reg, imm64` loads
5. **Wildcard JVM counter bytes** — any `add qword ptr [reg+disp32],1` where the displacement fits in 16 bits: use `?? ??` for bytes 3-4 of the displacement
6. **"Find what writes to [address]"** — use from the CE address list (not Memory Viewer disassembly panel); shows the movement executor and other writers

## Key Preprocessor Defines

- `RAINBOT_EXPORTS` — marks symbols for DLL export
- `DEBUG` / `NDEBUG` — controls debug logging verbosity
- `_WINDOWS`, `_USRDLL` — standard Windows DLL defines
