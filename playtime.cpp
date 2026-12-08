#include <windows.h>
#include <cstdio>
#include <cstring>

static ULONGLONG g_startTick = 0;
static ULONGLONG g_baseSeconds = 0;
static HANDLE g_stopEvent = NULL;
static wchar_t g_totalFile[MAX_PATH] = {0};
static wchar_t g_summaryFile[MAX_PATH] = {0};
static wchar_t g_historyFile[MAX_PATH] = {0};
static bool g_sessionLogged = false;

static ULONGLONG ReadBaseSeconds() {
    HANDLE hFile = CreateFileW(
        g_totalFile, GENERIC_READ, FILE_SHARE_READ,
        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL
    );
    if (hFile == INVALID_HANDLE_VALUE) return 0;

    char buf[64] = {0};
    DWORD bytesRead = 0;
    ULONGLONG result = 0;
    if (ReadFile(hFile, buf, sizeof(buf) - 1, &bytesRead, NULL) && bytesRead > 0) {
        result = _strtoui64(buf, NULL, 10);
    }
    CloseHandle(hFile);
    return result;
}

static void SaveProgress(bool finalExit) {
    if (g_startTick == 0 || !g_totalFile[0]) return;

    ULONGLONG sessionSec = (GetTickCount64() - g_startTick) / 1000ULL;
    ULONGLONG totalSec = g_baseSeconds + sessionSec;

    // Keep the raw total so time survives updates and can be read by tools.
    char rawBuf[64];
    int rawLen = snprintf(rawBuf, sizeof(rawBuf), "%llu", totalSec);
    HANDLE hTotal = CreateFileW(
        g_totalFile, GENERIC_WRITE, 0,
        NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL
    );
    if (hTotal != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(hTotal, rawBuf, (DWORD)rawLen, &written, NULL);
        CloseHandle(hTotal);
    }

    SYSTEMTIME st;
    GetLocalTime(&st);
    char dateStr[32];
    snprintf(
        dateStr, sizeof(dateStr), "%04d-%02d-%02d %02d:%02d:%02d",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond
    );

    ULONGLONG tH = totalSec / 3600, tM = (totalSec % 3600) / 60, tS = totalSec % 60;
    ULONGLONG sH = sessionSec / 3600, sM = (sessionSec % 3600) / 60, sS = sessionSec % 60;

    char summary[512];
    int sLen = snprintf(
        summary, sizeof(summary),
        "Total Playtime: %lluh %02llum %02llus (%.2f hours)\r\n"
        "Last Session:   %lluh %02llum %02llus\r\n"
        "Last Updated:   %s\r\n",
        tH, tM, tS, totalSec / 3600.0,
        sH, sM, sS,
        dateStr
    );
    HANDLE hSum = CreateFileW(
        g_summaryFile, GENERIC_WRITE, 0,
        NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL
    );
    if (hSum != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(hSum, summary, (DWORD)sLen, &written, NULL);
        CloseHandle(hSum);
    }

    if (finalExit && !g_sessionLogged && sessionSec > 5) {
        g_sessionLogged = true;
        HANDLE hHist = CreateFileW(
            g_historyFile, FILE_APPEND_DATA, FILE_SHARE_READ,
            NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL
        );
        if (hHist != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            if (GetFileSize(hHist, NULL) == 0) {
                const char* header = "Date,Session_Seconds,Session_Minutes,Total_Hours\r\n";
                WriteFile(hHist, header, (DWORD)strlen(header), &written, NULL);
            }
            char row[256];
            int rLen = snprintf(
                row, sizeof(row), "%s,%llu,%.1f,%.2f\r\n",
                dateStr, sessionSec, sessionSec / 60.0, totalSec / 3600.0
            );
            WriteFile(hHist, row, (DWORD)rLen, &written, NULL);
            CloseHandle(hHist);
        }
    }
}

static DWORD WINAPI CheckpointThread(LPVOID) {
    if (!g_stopEvent) return 1;

    // Create the summary as soon as the mod loads, instead of waiting a minute.
    SaveProgress(false);

    while (WaitForSingleObject(g_stopEvent, 60000) == WAIT_TIMEOUT) {
        SaveProgress(false);
    }
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);

        wchar_t dllPath[MAX_PATH] = {0};
        DWORD pathLength = GetModuleFileNameW(hModule, dllPath, MAX_PATH);
        if (pathLength == 0 || pathLength >= MAX_PATH) return TRUE;

        wchar_t* lastSlash = wcsrchr(dllPath, L'\\');
        if (!lastSlash) lastSlash = wcsrchr(dllPath, L'/');
        if (!lastSlash) return TRUE;

        *lastSlash = L'\0';
        swprintf_s(g_totalFile, MAX_PATH, L"%s\\playtime_total.dat", dllPath);
        swprintf_s(g_summaryFile, MAX_PATH, L"%s\\playtime_summary.txt", dllPath);
        swprintf_s(g_historyFile, MAX_PATH, L"%s\\playtime_history.csv", dllPath);

        g_baseSeconds = ReadBaseSeconds();
        g_startTick = GetTickCount64();
        g_stopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);

        HANDLE hThread = CreateThread(NULL, 0, CheckpointThread, NULL, 0, NULL);
        if (hThread) CloseHandle(hThread);
        else SaveProgress(false);
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_stopEvent) SetEvent(g_stopEvent);
        SaveProgress(true);
    }
    return TRUE;
}
