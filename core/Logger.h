#pragma once

#include <string>

namespace rain
{
    class Logger
    {
    public:
        static void Initialize();
        static void Shutdown();

        static void Info(const std::string& message);
        static void Error(const std::string& message);

    private:
        static void Write(const std::string& level, const std::string& message);
    };
}