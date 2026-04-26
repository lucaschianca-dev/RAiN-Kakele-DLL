#include "Player.h"

#include <Windows.h>

namespace rain
{
    uintptr_t Player::m_Base      = 0;
    uintptr_t Player::m_ManaBase  = 0;
    uintptr_t Player::m_CoordBase = 0;

    static constexpr uintptr_t kHpOffset    = 0x0C;
    static constexpr uintptr_t kManaOffset  = 0x64;
    static constexpr uintptr_t kXOffset     = 0x20;
    static constexpr uintptr_t kYOffset     = 0x24;
    static constexpr uintptr_t kZOffset     = 0x28;

    bool Player::ReadInt(uintptr_t address, int& out)
    {
        out = 0;
        if (!address) return false;

        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &mbi, sizeof(mbi)) != sizeof(mbi))
            return false;
        if (mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_GUARD))
            return false;

        const DWORD p = mbi.Protect & 0xFF;
        const bool readable = p == PAGE_READONLY || p == PAGE_READWRITE
            || p == PAGE_WRITECOPY || p == PAGE_EXECUTE_READ
            || p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY;
        if (!readable) return false;

        out = *reinterpret_cast<int*>(address);
        return true;
    }

    uintptr_t Player::GetBase()                    { return m_Base; }
    void      Player::SetBase(uintptr_t base)      { m_Base = base; }

    bool Player::TryGetHP(int& outHp)
    {
        outHp = 0;
        if (!m_Base) return false;
        if (!ReadInt(m_Base + kHpOffset, outHp)) { m_Base = 0; return false; }
        return true;
    }

    uintptr_t Player::GetManaBase()                    { return m_ManaBase; }
    void      Player::SetManaBase(uintptr_t base)      { m_ManaBase = base; }

    bool Player::TryGetMana(int& outMana)
    {
        outMana = 0;
        if (!m_ManaBase) return false;
        if (!ReadInt(m_ManaBase + kManaOffset, outMana)) { m_ManaBase = 0; return false; }
        return true;
    }

    uintptr_t Player::GetCoordBase()                   { return m_CoordBase; }
    void      Player::SetCoordBase(uintptr_t base)     { m_CoordBase = base; }

    bool Player::TryGetCoords(int& x, int& y, int& z)
    {
        x = y = z = 0;
        if (!m_CoordBase) return false;
        if (!ReadInt(m_CoordBase + kXOffset, x)) { m_CoordBase = 0; return false; }
        if (!ReadInt(m_CoordBase + kYOffset, y)) { m_CoordBase = 0; return false; }
        if (!ReadInt(m_CoordBase + kZOffset, z)) { m_CoordBase = 0; return false; }
        return true;
    }
}
