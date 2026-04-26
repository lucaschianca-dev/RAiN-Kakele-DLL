#pragma once

namespace rain
{
    namespace Navigation
    {
        // Single minimap click to target tile.
        bool MoveTo(int tileX, int tileY);

        // Start/stop continuous navigation: re-clicks minimap every kClickIntervalMs
        // until player is within kArrivalTiles of the target.
        void StartAutoNav(int tileX, int tileY);
        void StopAutoNav();
        bool IsNavigating();

        // Call once per Application::Update() tick.
        void Tick();
    }
}
