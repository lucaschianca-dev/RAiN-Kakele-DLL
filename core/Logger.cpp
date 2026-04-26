#include "Logger.h"

#include <Windows.h>
#include <iostream>
#include <mutex>

namespace rain
{
    namespace
    {
        std::mutex g_LogMutex;
        bool g_Initialized = false;
    }

    void Logger::Initialize()
    {
        if (g_Initialized)
            return;

        AllocConsole();

        FILE* file = nullptr;
        freopen_s(&file, "CONOUT$", "w", stdout);
        freopen_s(&file, "CONIN$", "r", stdin);

        g_Initialized = true;

        Info("Logger initialized.");
    }

    void Logger::Shutdown()
    {
        if (!g_Initialized)
            return;

        Info("Logger shutdown.");

        FreeConsole();
        g_Initialized = false;
    }

    void Logger::Info(const std::string& message)
    {
        Write("INFO", message);
    }

    void Logger::Error(const std::string& message)
    {
        Write("ERROR", message);
    }

    void Logger::Write(const std::string& level, const std::string& message)
    {
        std::lock_guard<std::mutex> lock(g_LogMutex);

        if (!g_Initialized)
            return;

        std::cout << "[RainBot][" << level << "] " << message << std::endl;
    }
}