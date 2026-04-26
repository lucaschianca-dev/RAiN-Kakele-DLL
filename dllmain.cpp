#include <Windows.h>
#include "app/Application.h"

DWORD WINAPI MainThread(LPVOID parameter)
{
    const auto module = static_cast<HMODULE>(parameter);

    rain::Application app(module);
    app.Run();

    FreeLibraryAndExitThread(module, 0);
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(hModule);

        HANDLE thread = CreateThread(
            nullptr,
            0,
            MainThread,
            hModule,
            0,
            nullptr
        );

        if (thread)
            CloseHandle(thread);
    }

    return TRUE;
}