#include "Navigation.h"
#include "../memory/Player.h"
#include "../core/Logger.h"

#include <Windows.h>
#include <string>

namespace rain
{
    // -------------------------------------------------------------------------
    // Minimap content area in client coordinates (3440x1440 maximized window,
    // minimap panel anchored top-right). Tune if the layout differs.
    // -------------------------------------------------------------------------
    static constexpr int   kMinimapLeft   = 2705;
    static constexpr int   kMinimapTop    = 3;
    static constexpr int   kMinimapRight  = 3434;
    static constexpr int   kMinimapBottom = 911;

    // Pixels per tile on the minimap — empirically tune until clicks land correctly.
    static constexpr float kPixelsPerTile = 10.0f;

    static constexpr int kMinimapCenterX = (kMinimapLeft + kMinimapRight)  / 2;
    static constexpr int kMinimapCenterY = (kMinimapTop  + kMinimapBottom) / 2;

    bool Navigation::MoveTo(int tileX, int tileY)
    {
        HWND hwnd = FindWindowA(nullptr, "Kakele");
        if (!hwnd)
        {
            Logger::Error("Navigation: janela do jogo nao encontrada.");
            return false;
        }

        int px = 0, py = 0, pz = 0;
        if (!Player::TryGetCoords(px, py, pz))
        {
            Logger::Error("Navigation: coords do player nao disponiveis.");
            return false;
        }

        const int dx = static_cast<int>(static_cast<float>(tileX - px) * kPixelsPerTile);
        const int dy = static_cast<int>(static_cast<float>(tileY - py) * kPixelsPerTile);

        int clickX = kMinimapCenterX + dx;
        int clickY = kMinimapCenterY + dy;

        if (clickX < kMinimapLeft)   clickX = kMinimapLeft;
        if (clickX > kMinimapRight)  clickX = kMinimapRight;
        if (clickY < kMinimapTop)    clickY = kMinimapTop;
        if (clickY > kMinimapBottom) clickY = kMinimapBottom;

        // Convert client coords → screen coords for SendInput.
        // SendInput uses the virtual desktop coordinate space (MOUSEEVENTF_ABSOLUTE
        // maps 0-65535 to the full virtual desktop width/height).
        POINT pt{ clickX, clickY };
        ClientToScreen(hwnd, &pt);

        const int vdW = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        const int vdH = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        const int vdX = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int vdY = GetSystemMetrics(SM_YVIRTUALSCREEN);

        const LONG absX = ((pt.x - vdX) * 65535) / (vdW - 1);
        const LONG absY = ((pt.y - vdY) * 65535) / (vdH - 1);

        INPUT inputs[3]{};

        // Move cursor to target position first.
        inputs[0].type           = INPUT_MOUSE;
        inputs[0].mi.dx          = absX;
        inputs[0].mi.dy          = absY;
        inputs[0].mi.dwFlags     = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;

        // Left button down.
        inputs[1].type           = INPUT_MOUSE;
        inputs[1].mi.dx          = absX;
        inputs[1].mi.dy          = absY;
        inputs[1].mi.dwFlags     = MOUSEEVENTF_LEFTDOWN | MOUSEEVENTF_ABSOLUTE;

        // Left button up.
        inputs[2].type           = INPUT_MOUSE;
        inputs[2].mi.dx          = absX;
        inputs[2].mi.dy          = absY;
        inputs[2].mi.dwFlags     = MOUSEEVENTF_LEFTUP | MOUSEEVENTF_ABSOLUTE;

        SendInput(3, inputs, sizeof(INPUT));

        Logger::Info("Navigation: MoveTo(" + std::to_string(tileX) + ","
                     + std::to_string(tileY) + ") player=(" + std::to_string(px) + ","
                     + std::to_string(py) + ") click=(" + std::to_string(clickX)
                     + "," + std::to_string(clickY) + ") screen=(" + std::to_string(pt.x)
                     + "," + std::to_string(pt.y) + ")");
        return true;
    }
}
