#include "Application.h"
#include "JniBridge.h"
#include "../core/Logger.h"
#include "../memory/Hooks.h"
#include "../memory/HwBp.h"
#include "../memory/Player.h"
#include "../features/Navigation.h"

#include <Windows.h>
#include <MinHook.h>
#include <sstream>
#include <string>

namespace rain
{
    namespace
    {
        std::string ToHex(uintptr_t value)
        {
            std::ostringstream stream;
            stream << std::hex << value;
            return stream.str();
        }
    }

    Application::Application(HMODULE module)
        : m_Module(module),
        m_Running(true),
        m_UseHwBp(false)
    {
    }

    void Application::Run()
    {
        Initialize();

        while (m_Running)
        {
            Update();
            Sleep(500);
        }

        Shutdown();
    }

    void Application::Initialize()
    {
        Logger::Initialize();
        Logger::Info("Application initialized.");

        if (MH_Initialize() == MH_OK)
            Logger::Info("MinHook initialized.");
        else
            Logger::Error("Failed to initialize MinHook.");

        if (JniBridge::Initialize())
            Logger::Info("JNI bridge initialized.");
        else
            Logger::Info("JNI bridge not initialized (continuing).");

        // Prefer the hardware breakpoint approach: it targets the player-specific
        // "mov eax,[rsi+0C]" instruction (4 hits/cycle, RSI = player base).
        // Does not modify JIT code, so it is immune to JVM deoptimization crashes.
        if (HwBp::Install())
        {
            Logger::Info("HwBp active (player-specific, RSI-based). MinHook not used.");
            m_UseHwBp = true;
        }
        else
        {
            // Fall back to the MinHook generic approach.
            Logger::Info("HwBp pattern not found. Falling back to MinHook.");
            if (Hooks::Initialize())
                Logger::Info("Hooks initialized.");
            else
                Logger::Error("Failed to initialize hooks.");
            m_UseHwBp = false;
        }

        Logger::Info("Press F6 to rehook/reinstall.");
        Logger::Info("Press F7 to test minimap MoveTo (player+20 tiles X).");
        Logger::Info("Press F8 to log mouse client coords (minimap calibration).");
        Logger::Info("Press END to unload.");
    }

    void Application::Update()
    {
        constexpr int   kMaxExpectedPlayerHp = 1500;
        constexpr long  kRehookAfterTicks    = 20;    // ~10 s at 500 ms/tick
        constexpr DWORD kRefreshThreadsMs    = 5000;  // maintenance refresh every 5 s
        constexpr int   kHwBpRetryTicks      = 6;     // retry HwBp every 3 s

        static DWORD lastHpLogTick     = 0;
        static DWORD lastNoBaseLogTick = 0;
        static DWORD lastThreadRefresh = 0;
        static long  lastHitCount      = 0;
        static int   noHitTicks        = 0;
        static int   rehookAttempts    = 0;
        static int   hwBpRetryTick     = 0;

        const DWORD now = GetTickCount();

        if (GetAsyncKeyState(VK_END) & 1)
        {
            Logger::Info("Unload requested.");
            m_Running = false;
            return;
        }

        // F6: reinstall whichever approach is active.
        if (GetAsyncKeyState(VK_F6) & 1)
        {
            Logger::Info("Reinstall solicitado (F6).");
            Player::SetBase(0);
            Player::SetManaBase(0);
            Player::SetCoordBase(0);
            if (m_UseHwBp)
            {
                HwBp::Remove();
                if (HwBp::Install())
                    Logger::Info("HwBp reinstalado com sucesso.");
                else
                    Logger::Error("HwBp reinstall falhou.");
            }
            else
            {
                if (Hooks::Reinitialize())
                    Logger::Info("Rehook aplicado com sucesso.");
                else
                    Logger::Error("Rehook falhou.");
            }
            noHitTicks    = 0;
            rehookAttempts = 0;
            lastHitCount  = 0;
            return;
        }

        // F8: log current mouse client coords for minimap calibration.
        if (GetAsyncKeyState(VK_F8) & 1)
        {
            HWND hwnd = FindWindowA(nullptr, "Kakele");
            if (hwnd)
            {
                POINT pt{};
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                Logger::Info("Mouse client: (" + std::to_string(pt.x) + "," + std::to_string(pt.y) + ")");
            }
            else
                Logger::Error("F8: janela nao encontrada.");
            return;
        }

        // F7: navigate to kNavTargetX / kNavTargetY — change these to test any destination.
        static constexpr int kNavTargetX = 242;
        static constexpr int kNavTargetY = 482;
        if (GetAsyncKeyState(VK_F7) & 1)
        {
            Navigation::MoveTo(kNavTargetX, kNavTargetY);
            return;
        }

        // HwBp lazy retry: JIT may not have compiled the patterns at inject time.
        // Every 3 s, try again until installed.
        if (!m_UseHwBp && ++hwBpRetryTick >= kHwBpRetryTicks)
        {
            hwBpRetryTick = 0;
            if (HwBp::Install())
            {
                Logger::Info("HwBp instalado (retry). Desativando MinHook.");
                Hooks::Shutdown();
                Player::SetBase(0);
                m_UseHwBp = true;
                return;
            }
        }

        // HwBp: aggressive refresh until all bases captured; maintenance every 5 s after.
        if (m_UseHwBp)
        {
            const bool allCaptured = Player::GetBase() && Player::GetManaBase() && Player::GetCoordBase();
            if (!allCaptured)
                HwBp::RefreshThreads();
            else if (now - lastThreadRefresh >= kRefreshThreadsMs)
            {
                HwBp::RefreshThreads();
                lastThreadRefresh = now;
            }
        }

        // MinHook fallback: auto-rehook when hook stops firing.
        if (!m_UseHwBp && !Player::GetBase())
        {
            const long currentHits = Hooks::GetHitCount();
            if (currentHits == lastHitCount)
            {
                if (++noHitTicks >= kRehookAfterTicks)
                {
                    ++rehookAttempts;
                    Logger::Info("Sem hits no hook. Re-scan/rehook tentativa #" +
                                 std::to_string(rehookAttempts));
                    if (Hooks::Reinitialize())
                        Logger::Info("Rehook aplicado com sucesso.");
                    else
                        Logger::Error("Rehook falhou.");
                    noHitTicks   = 0;
                    lastHitCount = 0;
                }
            }
            else
            {
                noHitTicks   = 0;
                lastHitCount = currentHits;
            }
        }

        const auto base = Player::GetBase();

        if (!base)
        {
            if (now - lastNoBaseLogTick >= 2000)
            {
                Logger::Info("Aguardando captura de playerBase...");
                lastNoBaseLogTick = now;
            }
            return;
        }

        noHitTicks    = 0;
        rehookAttempts = 0;

        int hp = 0;
        if (!Player::TryGetHP(hp))
        {
            Player::SetBase(0);
            return;
        }

        if (hp <= 0 || hp > kMaxExpectedPlayerHp)
        {
            Logger::Info("HP fora da faixa (" + std::to_string(hp) + "). Ignorando.");
            Player::SetBase(0);
            return;
        }

        if (now - lastHpLogTick >= 1000)
        {
            std::string line = "HP: " + std::to_string(hp);

            int mana = 0;
            if (Player::TryGetMana(mana))
                line += " | Mana: " + std::to_string(mana);
            else
                line += " | Mana: aguardando...";

            int x = 0, y = 0, z = 0;
            if (Player::TryGetCoords(x, y, z))
                line += " | Pos: " + std::to_string(x) + "," + std::to_string(y) + "," + std::to_string(z);
            else
                line += " | Pos: aguardando...";

            Logger::Info(line);
            lastHpLogTick = now;
        }
    }

    void Application::Shutdown()
    {
        if (m_UseHwBp)
            HwBp::Remove();
        else
            Hooks::Shutdown();

        JniBridge::Shutdown();
        MH_Uninitialize();

        Logger::Info("Application shutdown.");
        Logger::Shutdown();
    }
}
