#include "probe/pvp_probe.hpp"
#include <windows.h>

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        PvpBots::Init(hModule);
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        if (lpReserved == nullptr) {
            PvpBots::Shutdown();
        }
    }
    return TRUE;
}
