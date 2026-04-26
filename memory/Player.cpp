#include "Player.h"

#include <Windows.h>

namespace rain
{
    uintptr_t Player::m_Base = 0;

    uintptr_t Player::GetBase()
    {
        return m_Base;
    }

    void Player::SetBase(uintptr_t base)
    {
        m_Base = base;
    }

    int Player::GetHP()
    {
        int hp = 0;
        if (!TryGetHP(hp))
        {
            return 0;
        }
        return hp;
    }

    bool Player::TryGetHP(int& outHp)
    {
        outHp = 0;
        if (!m_Base)
        {
            return false;
        }

        MEMORY_BASIC_INFORMATION mbi{};
        const auto hpAddress = m_Base + 0x0C;
        if (VirtualQuery(reinterpret_cast<LPCVOID>(hpAddress), &mbi, sizeof(mbi)) != sizeof(mbi))
        {
            m_Base = 0;
            return false;
        }

        if (mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_GUARD))
        {
            m_Base = 0;
            return false;
        }

        const DWORD normalizedProtect = mbi.Protect & 0xFF;
        const bool readable = normalizedProtect == PAGE_READONLY
            || normalizedProtect == PAGE_READWRITE
            || normalizedProtect == PAGE_WRITECOPY
            || normalizedProtect == PAGE_EXECUTE_READ
            || normalizedProtect == PAGE_EXECUTE_READWRITE
            || normalizedProtect == PAGE_EXECUTE_WRITECOPY;
        if (!readable)
        {
            m_Base = 0;
            return false;
        }

        outHp = *reinterpret_cast<int*>(hpAddress);
        return true;
    }
}