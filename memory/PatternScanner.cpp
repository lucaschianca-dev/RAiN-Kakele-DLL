#include "PatternScanner.h"

#include "../core/Logger.h"

#include <array>
#include <limits>
#include <sstream>
#include <vector>

namespace rain
{
    namespace
    {
        constexpr size_t kMaxPatternSize = 128;

        bool IsExecutableProtection(DWORD protect)
        {
            if (protect & PAGE_GUARD)
            {
                return false;
            }

            const DWORD normalizedProtect = protect & 0xFF;
            return normalizedProtect == PAGE_EXECUTE
                || normalizedProtect == PAGE_EXECUTE_READ
                || normalizedProtect == PAGE_EXECUTE_READWRITE
                || normalizedProtect == PAGE_EXECUTE_WRITECOPY;
        }

    }

    uintptr_t PatternScanner::ScanRange(
        uintptr_t base,
        size_t size,
        const unsigned char* bytes,
        const bool* mask,
        size_t patternSize
    )
    {
        if (!bytes || !mask || patternSize == 0 || size < patternSize)
        {
            return 0;
        }

        const size_t end = size - patternSize;
        for (size_t i = 0; i <= end; ++i)
        {
            bool found = true;
            for (size_t j = 0; j < patternSize; ++j)
            {
                const auto currentByte = *reinterpret_cast<unsigned char*>(base + i + j);
                if (mask[j] && currentByte != bytes[j])
                {
                    found = false;
                    break;
                }
            }

            if (found)
            {
                return base + i;
            }
        }

        return 0;
    }

    static std::vector<uintptr_t> ScanAllInRange(
        uintptr_t base,
        size_t size,
        const unsigned char* bytes,
        const bool* mask,
        size_t patternSize
    )
    {
        std::vector<uintptr_t> matches;
        if (!bytes || !mask || patternSize == 0 || size < patternSize)
        {
            return matches;
        }

        const size_t end = size - patternSize;
        for (size_t i = 0; i <= end; ++i)
        {
            bool found = true;
            for (size_t j = 0; j < patternSize; ++j)
            {
                const auto currentByte = *reinterpret_cast<unsigned char*>(base + i + j);
                if (mask[j] && currentByte != bytes[j])
                {
                    found = false;
                    break;
                }
            }

            if (found)
            {
                matches.push_back(base + i);
            }
        }

        return matches;
    }

    bool PatternScanner::PatternToBytes(
        const std::string& pattern,
        unsigned char* bytes,
        bool* mask,
        size_t& size
    )
    {
        std::istringstream stream(pattern);
        std::string token;

        size = 0;

        while (stream >> token)
        {
            if (size >= kMaxPatternSize)
            {
                Logger::Error("PatternScanner: pattern too long.");
                return false;
            }

            if (token == "?" || token == "??")
            {
                bytes[size] = 0x00;
                mask[size] = false;
            }
            else
            {
                bytes[size] = static_cast<unsigned char>(std::stoul(token, nullptr, 16));
                mask[size] = true;
            }

            ++size;
        }

        return size > 0;
    }

    uintptr_t PatternScanner::FindPattern(HMODULE module, const std::string& pattern)
    {
        if (!module)
        {
            Logger::Error("PatternScanner: invalid module.");
            return 0;
        }

        auto dosHeader = reinterpret_cast<PIMAGE_DOS_HEADER>(module);

        if (dosHeader->e_magic != IMAGE_DOS_SIGNATURE)
        {
            Logger::Error("PatternScanner: invalid DOS header.");
            return 0;
        }

        auto ntHeaders = reinterpret_cast<PIMAGE_NT_HEADERS>(
            reinterpret_cast<std::uintptr_t>(module) + dosHeader->e_lfanew
            );

        if (ntHeaders->Signature != IMAGE_NT_SIGNATURE)
        {
            Logger::Error("PatternScanner: invalid NT header.");
            return 0;
        }

        const auto base = reinterpret_cast<std::uintptr_t>(module);
        const auto sizeOfImage = static_cast<size_t>(ntHeaders->OptionalHeader.SizeOfImage);

        std::array<unsigned char, kMaxPatternSize> patternBytes{};
        std::array<bool, kMaxPatternSize> mask{};
        size_t patternSize = 0;

        if (!PatternToBytes(pattern, patternBytes.data(), mask.data(), patternSize))
        {
            Logger::Error("PatternScanner: invalid pattern.");
            return 0;
        }

        return ScanRange(base, sizeOfImage, patternBytes.data(), mask.data(), patternSize);
    }

    uintptr_t PatternScanner::FindPatternInExecutableMemory(const std::string& pattern)
    {
        return FindPatternInExecutableMemory(pattern, 0, 0);
    }

    uintptr_t PatternScanner::FindPatternInExecutableMemory(
        const std::string& pattern,
        uintptr_t excludeBase,
        size_t excludeSize
    )
    {
        std::array<unsigned char, kMaxPatternSize> patternBytes{};
        std::array<bool, kMaxPatternSize> mask{};
        size_t patternSize = 0;

        if (!PatternToBytes(pattern, patternBytes.data(), mask.data(), patternSize))
        {
            Logger::Error("PatternScanner: invalid pattern.");
            return 0;
        }

        SYSTEM_INFO systemInfo{};
        GetSystemInfo(&systemInfo);

        uintptr_t address = reinterpret_cast<uintptr_t>(systemInfo.lpMinimumApplicationAddress);
        const uintptr_t maxAddress = reinterpret_cast<uintptr_t>(systemInfo.lpMaximumApplicationAddress);
        MEMORY_BASIC_INFORMATION mbi{};

        while (address < maxAddress)
        {
            if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &mbi, sizeof(mbi)) != sizeof(mbi))
            {
                break;
            }

            const auto regionBase = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
            const auto regionSize = static_cast<size_t>(mbi.RegionSize);
            const bool hasExclude = excludeBase != 0 && excludeSize != 0;
            const bool intersectsExclude = hasExclude
                && regionBase < (excludeBase + excludeSize)
                && excludeBase < (regionBase + regionSize);

            if (mbi.State == MEM_COMMIT && IsExecutableProtection(mbi.Protect) && !intersectsExclude)
            {
                const auto result = ScanRange(
                    regionBase,
                    regionSize,
                    patternBytes.data(),
                    mask.data(),
                    patternSize
                );
                if (result)
                {
                    return result;
                }
            }

            if (regionSize == 0 || regionBase > ((std::numeric_limits<uintptr_t>::max)() - regionSize))
            {
                break;
            }

            address = regionBase + regionSize;
        }

        return 0;
    }

    std::vector<uintptr_t> PatternScanner::FindAllPatterns(HMODULE module, const std::string& pattern)
    {
        std::vector<uintptr_t> matches;
        if (!module)
        {
            Logger::Error("PatternScanner: invalid module.");
            return matches;
        }

        auto dosHeader = reinterpret_cast<PIMAGE_DOS_HEADER>(module);
        if (dosHeader->e_magic != IMAGE_DOS_SIGNATURE)
        {
            Logger::Error("PatternScanner: invalid DOS header.");
            return matches;
        }

        auto ntHeaders = reinterpret_cast<PIMAGE_NT_HEADERS>(
            reinterpret_cast<std::uintptr_t>(module) + dosHeader->e_lfanew
            );
        if (ntHeaders->Signature != IMAGE_NT_SIGNATURE)
        {
            Logger::Error("PatternScanner: invalid NT header.");
            return matches;
        }

        const auto base = reinterpret_cast<std::uintptr_t>(module);
        const auto sizeOfImage = static_cast<size_t>(ntHeaders->OptionalHeader.SizeOfImage);

        std::array<unsigned char, kMaxPatternSize> patternBytes{};
        std::array<bool, kMaxPatternSize> mask{};
        size_t patternSize = 0;

        if (!PatternToBytes(pattern, patternBytes.data(), mask.data(), patternSize))
        {
            Logger::Error("PatternScanner: invalid pattern.");
            return matches;
        }

        return ScanAllInRange(base, sizeOfImage, patternBytes.data(), mask.data(), patternSize);
    }

    std::vector<uintptr_t> PatternScanner::FindAllPatternsInExecutableMemory(
        const std::string& pattern,
        uintptr_t excludeBase,
        size_t excludeSize
    )
    {
        std::vector<uintptr_t> matches;

        std::array<unsigned char, kMaxPatternSize> patternBytes{};
        std::array<bool, kMaxPatternSize> mask{};
        size_t patternSize = 0;

        if (!PatternToBytes(pattern, patternBytes.data(), mask.data(), patternSize))
        {
            Logger::Error("PatternScanner: invalid pattern.");
            return matches;
        }

        SYSTEM_INFO systemInfo{};
        GetSystemInfo(&systemInfo);

        uintptr_t address = reinterpret_cast<uintptr_t>(systemInfo.lpMinimumApplicationAddress);
        const uintptr_t maxAddress = reinterpret_cast<uintptr_t>(systemInfo.lpMaximumApplicationAddress);
        MEMORY_BASIC_INFORMATION mbi{};

        while (address < maxAddress)
        {
            if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &mbi, sizeof(mbi)) != sizeof(mbi))
            {
                break;
            }

            const auto regionBase = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
            const auto regionSize = static_cast<size_t>(mbi.RegionSize);
            const bool hasExclude = excludeBase != 0 && excludeSize != 0;
            const bool intersectsExclude = hasExclude
                && regionBase < (excludeBase + excludeSize)
                && excludeBase < (regionBase + regionSize);

            if (mbi.State == MEM_COMMIT && IsExecutableProtection(mbi.Protect) && !intersectsExclude)
            {
                auto regionMatches = ScanAllInRange(
                    regionBase,
                    regionSize,
                    patternBytes.data(),
                    mask.data(),
                    patternSize
                );
                matches.insert(matches.end(), regionMatches.begin(), regionMatches.end());
            }

            if (regionSize == 0 || regionBase > ((std::numeric_limits<uintptr_t>::max)() - regionSize))
            {
                break;
            }

            address = regionBase + regionSize;
        }

        return matches;
    }
}