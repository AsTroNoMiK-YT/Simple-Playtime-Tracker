#pragma once

#include <windows.h>

// Starts the background hook initialization thread. Safe to call after DllMain returns.
void OverlayStart(HANDLE stopEvent);

// Stops hooks and releases resources (only pass graceful=true when unloading via FreeLibrary,
// NOT during process termination in DLL_PROCESS_DETACH).
void OverlayStop(bool graceful);
