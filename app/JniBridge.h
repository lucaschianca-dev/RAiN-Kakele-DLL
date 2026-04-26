#pragma once

namespace rain
{
    class JniBridge
    {
    public:
        static bool Initialize();
        static void Shutdown();
        static bool IsReady();
    };
}
