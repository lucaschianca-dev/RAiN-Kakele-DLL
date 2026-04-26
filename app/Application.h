#pragma once

#include <Windows.h>
#include <atomic>

namespace rain
{
    class Application
    {
    public:
        explicit Application(HMODULE module);
        void Run();

    private:
        void Initialize();
        void Update();
        void Shutdown();

    private:
        HMODULE m_Module;
        std::atomic<bool> m_Running;
        bool m_UseHwBp;
    };
}