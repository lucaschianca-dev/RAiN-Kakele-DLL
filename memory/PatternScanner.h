#pragma once

#include <Windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace rain
{
    class PatternScanner
    {
    public:
        static uintptr_t FindPattern(HMODULE module, const std::string& pattern);
        static uintptr_t FindPatternInExecutableMemory(const std::string& pattern);
        static uintptr_t FindPatternInExecutableMemory(
            const std::string& pattern,
            uintptr_t excludeBase,
            size_t excludeSize
        );
        static std::vector<uintptr_t> FindAllPatterns(HMODULE module, const std::string& pattern);
        static std::vector<uintptr_t> FindAllPatternsInExecutableMemory(
            const std::string& pattern,
            uintptr_t excludeBase,
            size_t excludeSize
        );

    private:
        static uintptr_t ScanRange(
            uintptr_t base,
            size_t size,
            const unsigned char* bytes,
            const bool* mask,
            size_t patternSize
        );

        static bool PatternToBytes(
            const std::string& pattern,
            unsigned char* bytes,
            bool* mask,
            size_t& size
        );
    };
}