#include <windows.h>

#include "d3d12_overlay.hpp"
#include "playtime_state.hpp"

namespace {

HANDLE g_stopEvent = nullptr;

DWORD WINAPI CheckpointThread(LPVOID) {
    if (!g_stopEvent) return 1;

    // Create/refresh summary immediately so files exist as soon as the mod loads.
    PlaytimeSaveProgress(false);

    while (WaitForSingleObject(g_stopEvent, 30000) == WAIT_TIMEOUT) {
        PlaytimeSaveProgress(false);
    }
    return 0;
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpvReserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);

        PlaytimeInit(hModule);
        g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

        HANDLE hSaveThread = CreateThread(nullptr, 0, CheckpointThread, nullptr, 0, nullptr);
        if (hSaveThread) {
            CloseHandle(hSaveThread);
        } else {
            PlaytimeSaveProgress(false);
        }

        OverlayStart(g_stopEvent);
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_stopEvent) {
            SetEvent(g_stopEvent);
        }
        PlaytimeSaveProgress(true);
        OverlayStop(lpvReserved == nullptr);
    }
    return TRUE;
}
