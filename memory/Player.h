#pragma once
#include <cstdint>

namespace rain
{
    class Player
    {
    public:
        static uintptr_t GetBase();
        static void SetBase(uintptr_t base);

        static int GetHP();
        static bool TryGetHP(int& outHp);

    private:
        static uintptr_t m_Base;
    };
}