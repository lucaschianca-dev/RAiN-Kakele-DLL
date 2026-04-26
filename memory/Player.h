#pragma once
#include <cstdint>

namespace rain
{
    class Player
    {
    public:
        static uintptr_t GetBase();
        static void      SetBase(uintptr_t base);
        static bool      TryGetHP(int& outHp);

        static uintptr_t GetManaBase();
        static void      SetManaBase(uintptr_t base);
        static bool      TryGetMana(int& outMana);

    private:
        static uintptr_t m_Base;
        static uintptr_t m_ManaBase;

        static bool ReadInt(uintptr_t address, int& out);
    };
}
