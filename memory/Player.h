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

        static uintptr_t GetCoordBase();
        static void      SetCoordBase(uintptr_t base);
        static bool      TryGetCoords(int& x, int& y, int& z);

    private:
        static uintptr_t m_Base;
        static uintptr_t m_ManaBase;
        static uintptr_t m_CoordBase;

        static bool ReadInt(uintptr_t address, int& out);
    };
}
