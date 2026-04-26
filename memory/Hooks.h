#pragma once

namespace rain
{
    namespace Hooks
    {
        bool Initialize();
        bool Reinitialize();
        long GetHitCount();
        void Shutdown();
    }
}