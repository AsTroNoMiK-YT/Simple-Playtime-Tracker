#include "playtime_state.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <sstream>

namespace {

CRITICAL_SECTION g_lock;
bool g_lockInit = false;

ULONGLONG g_startTick = 0;
ULONGLONG g_baseSeconds = 0;
bool g_sessionLogged = false;

wchar_t g_totalFile[MAX_PATH] = {0};
wchar_t g_summaryFile[MAX_PATH] = {0};
wchar_t g_historyFile[MAX_PATH] = {0};
wchar_t g_iniFile[MAX_PATH] = {0};

FILETIME g_iniLastWrite = {};
ULONGLONG g_lastIniCheckTick = 0;

PlaytimeConfig g_config;
uint64_t g_completedCount = 0;
uint64_t g_longestPastSec = 0;
uint64_t g_pastTotalSec = 0;
std::vector<SessionRecord> g_recentSessions;

void EnsureLock() {
    if (!g_lockInit) {
        InitializeCriticalSection(&g_lock);
        g_lockInit = true;
    }
}

std::string Trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string ToLower(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

std::wstring ToWideUpper(const std::string& s) {
    std::wstring w;
    w.reserve(s.size());
    for (char ch : s) {
        w.push_back(static_cast<wchar_t>(std::toupper(static_cast<unsigned char>(ch))));
    }
    return w;
}

bool ParseKeyName(const std::string& raw, UINT& outVk, std::wstring& outLabel) {
    std::string k = ToLower(Trim(raw));
    if (k.empty()) return false;

    if (k.size() >= 2 && k[0] == 'f' && std::isdigit(static_cast<unsigned char>(k[1]))) {
        int fnum = std::atoi(k.c_str() + 1);
        if (fnum >= 1 && fnum <= 12) {
            outVk = static_cast<UINT>(VK_F1 + (fnum - 1));
            outLabel = L"F" + std::to_wstring(fnum);
            return true;
        }
    }

    if (k == "insert" || k == "ins") {
        outVk = VK_INSERT;
        outLabel = L"INS";
        return true;
    }
    if (k == "home") {
        outVk = VK_HOME;
        outLabel = L"HOME";
        return true;
    }
    if (k == "end") {
        outVk = VK_END;
        outLabel = L"END";
        return true;
    }
    if (k == "pageup" || k == "pgup") {
        outVk = VK_PRIOR;
        outLabel = L"PGUP";
        return true;
    }
    if (k == "pagedown" || k == "pgdn") {
        outVk = VK_NEXT;
        outLabel = L"PGDN";
        return true;
    }
    if (k == "pause") {
        outVk = VK_PAUSE;
        outLabel = L"PAUSE";
        return true;
    }
    if (k == "scrolllock" || k == "scroll") {
        outVk = VK_SCROLL;
        outLabel = L"SCRLK";
        return true;
    }
    if (k == "numpad0" || k == "num0") {
        outVk = VK_NUMPAD0;
        outLabel = L"NUM0";
        return true;
    }
    if (k == "tilde" || k == "grave" || k == "`") {
        outVk = VK_OEM_3;
        outLabel = L"`";
        return true;
    }

    if (k.rfind("0x", 0) == 0 && k.size() > 2) {
        unsigned long vk = std::strtoul(k.c_str(), nullptr, 16);
        if (vk >= 1 && vk <= 254) {
            outVk = static_cast<UINT>(vk);
            outLabel = ToWideUpper(k);
            return true;
        }
    }

    if (k.size() == 1 && std::isalnum(static_cast<unsigned char>(k[0]))) {
        char upper = static_cast<char>(std::toupper(static_cast<unsigned char>(k[0])));
        outVk = static_cast<UINT>(upper);
        outLabel = std::wstring(1, static_cast<wchar_t>(upper));
        return true;
    }

    return false;
}

std::string ReadWholeFileA(const wchar_t* path) {
    HANDLE hFile = CreateFileW(
        path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr
    );
    if (hFile == INVALID_HANDLE_VALUE) return {};

    LARGE_INTEGER sz = {};
    if (!GetFileSizeEx(hFile, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 4 * 1024 * 1024) {
        CloseHandle(hFile);
        return {};
    }

    std::string data(static_cast<size_t>(sz.QuadPart), '\0');
    DWORD totalRead = 0;
    DWORD chunk = 0;
    while (totalRead < static_cast<DWORD>(sz.QuadPart)) {
        if (!ReadFile(hFile, &data[totalRead], static_cast<DWORD>(sz.QuadPart) - totalRead, &chunk, nullptr) || chunk == 0) {
            break;
        }
        totalRead += chunk;
    }
    data.resize(totalRead);
    CloseHandle(hFile);
    return data;
}

void WriteDefaultIniIfMissing() {
    if (!g_iniFile[0]) return;
    DWORD attrs = GetFileAttributesW(g_iniFile);
    if (attrs != INVALID_FILE_ATTRIBUTES) return;

    const char* defaultIni =
        "[Playtime]\r\n"
        "; Hotkey to cycle HUD modes: Dashboard -> Compact Pill -> Hidden\r\n"
        "; Supported: F1-F12, INSERT, HOME, END, PAGEUP, PAGEDOWN, PAUSE, SCROLLLOCK, or hex VK (e.g. 0x77)\r\n"
        "toggle_key = F8\r\n"
        "\r\n"
        "; Hotkey to move the overlay between screen corners\r\n"
        "corner_key = F6\r\n"
        "\r\n"
        "; Initial mode on game launch: 0 = Hidden, 1 = Dashboard, 2 = Compact Pill\r\n"
        "start_mode = 0\r\n"
        "\r\n"
        "; Screen corner: top-right, bottom-right, bottom-left, top-left\r\n"
        "corner = top-right\r\n"
        "\r\n"
        "; Accent color theme: cyan, emerald, violet, amber, crimson\r\n"
        "theme = cyan\r\n"
        "\r\n"
        "; Card opacity in percent (20 - 100)\r\n"
        "opacity = 88\r\n"
        "\r\n"
        "; UI scale in percent (60 - 200)\r\n"
        "scale = 100\r\n"
        "\r\n"
        "; Show a brief 4.5-second notification banner when the game starts (1 = yes, 0 = no)\r\n"
        "startup_toast = 1\r\n";

    HANDLE hFile = CreateFileW(
        g_iniFile, GENERIC_WRITE, 0, nullptr,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr
    );
    if (hFile != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(hFile, defaultIni, static_cast<DWORD>(std::strlen(defaultIni)), &written, nullptr);
        CloseHandle(hFile);
    }
}

void LoadIniConfig() {
    if (!g_iniFile[0]) return;

    WIN32_FILE_ATTRIBUTE_DATA fad = {};
    if (GetFileAttributesExW(g_iniFile, GetFileExInfoStandard, &fad)) {
        g_iniLastWrite = fad.ftLastWriteTime;
    }

    std::string content = ReadWholeFileA(g_iniFile);
    if (content.empty()) return;

    PlaytimeConfig cfg;
    std::istringstream iss(content);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string trimmed = Trim(line);
        if (trimmed.empty() || trimmed[0] == ';' || trimmed[0] == '#' || trimmed[0] == '[') {
            continue;
        }
        size_t eq = trimmed.find('=');
        if (eq == std::string::npos) continue;

        std::string key = ToLower(Trim(trimmed.substr(0, eq)));
        std::string val = Trim(trimmed.substr(eq + 1));
        std::string valLower = ToLower(val);

        if (key == "toggle_key") {
            UINT vk = 0;
            std::wstring label;
            if (ParseKeyName(val, vk, label)) {
                cfg.toggleVk = vk;
                cfg.toggleKeyLabel = label;
            }
        } else if (key == "corner_key") {
            UINT vk = 0;
            std::wstring label;
            if (ParseKeyName(val, vk, label)) {
                cfg.cornerVk = vk;
                cfg.cornerKeyLabel = label;
            }
        } else if (key == "start_mode") {
            if (valLower == "1" || valLower == "dashboard" || valLower == "full") {
                cfg.startMode = OverlayMode::Dashboard;
            } else if (valLower == "2" || valLower == "compact" || valLower == "pill") {
                cfg.startMode = OverlayMode::Compact;
            } else {
                cfg.startMode = OverlayMode::Hidden;
            }
        } else if (key == "corner") {
            if (valLower == "bottom-right" || valLower == "br") {
                cfg.corner = OverlayCorner::BottomRight;
            } else if (valLower == "bottom-left" || valLower == "bl") {
                cfg.corner = OverlayCorner::BottomLeft;
            } else if (valLower == "top-left" || valLower == "tl") {
                cfg.corner = OverlayCorner::TopLeft;
            } else {
                cfg.corner = OverlayCorner::TopRight;
            }
        } else if (key == "theme") {
            if (valLower == "emerald" || valLower == "green") {
                cfg.theme = OverlayTheme::Emerald;
            } else if (valLower == "violet" || valLower == "purple") {
                cfg.theme = OverlayTheme::Violet;
            } else if (valLower == "amber" || valLower == "gold" || valLower == "orange") {
                cfg.theme = OverlayTheme::Amber;
            } else if (valLower == "crimson" || valLower == "red") {
                cfg.theme = OverlayTheme::Crimson;
            } else {
                cfg.theme = OverlayTheme::Cyan;
            }
        } else if (key == "opacity") {
            int v = std::atoi(val.c_str());
            cfg.opacity = std::clamp(v, 20, 100);
        } else if (key == "scale") {
            int v = std::atoi(val.c_str());
            cfg.scale = std::clamp(v, 60, 200);
        } else if (key == "startup_toast") {
            cfg.startupToast = !(valLower == "0" || valLower == "false" || valLower == "off" || valLower == "no");
        }
    }

    EnterCriticalSection(&g_lock);
    g_config = cfg;
    LeaveCriticalSection(&g_lock);
}

ULONGLONG ReadBaseSeconds() {
    std::string buf = ReadWholeFileA(g_totalFile);
    if (buf.empty()) return 0;
    return _strtoui64(buf.c_str(), nullptr, 10);
}

void LoadHistoryStats() {
    std::string content = ReadWholeFileA(g_historyFile);
    if (content.empty()) return;

    uint64_t count = 0;
    uint64_t longest = 0;
    uint64_t sum = 0;
    std::vector<SessionRecord> records;

    std::istringstream iss(content);
    std::string line;
    bool firstLine = true;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        if (firstLine) {
            firstLine = false;
            if (line.rfind("Date,", 0) == 0) continue;
        }

        // Format: YYYY-MM-DD HH:MM:SS,Session_Seconds,Session_Minutes,Total_Hours
        size_t c1 = line.find(',');
        if (c1 == std::string::npos) continue;
        size_t c2 = line.find(',', c1 + 1);
        std::string datePart = line.substr(0, c1);
        std::string secPart = (c2 == std::string::npos)
            ? line.substr(c1 + 1)
            : line.substr(c1 + 1, c2 - (c1 + 1));

        uint64_t sec = _strtoui64(secPart.c_str(), nullptr, 10);
        if (sec == 0) continue;

        ++count;
        sum += sec;
        if (sec > longest) longest = sec;

        std::wstring shortDate = L"";
        if (datePart.size() >= 10) {
            // MM-DD from YYYY-MM-DD
            for (size_t i = 5; i < 10; ++i) {
                shortDate.push_back(static_cast<wchar_t>(datePart[i]));
            }
        } else {
            shortDate = L"Prev";
        }
        records.push_back({shortDate, sec});
    }

    if (records.size() > 6) {
        records.erase(records.begin(), records.end() - 6);
    }

    EnterCriticalSection(&g_lock);
    g_completedCount = count;
    g_longestPastSec = longest;
    g_pastTotalSec = sum;
    g_recentSessions = std::move(records);
    LeaveCriticalSection(&g_lock);
}

} // namespace

void PlaytimeInit(HMODULE hModule) {
    EnsureLock();

    wchar_t dllPath[MAX_PATH] = {0};
    DWORD pathLength = GetModuleFileNameW(hModule, dllPath, MAX_PATH);
    if (pathLength == 0 || pathLength >= MAX_PATH) return;

    wchar_t* lastSlash = wcsrchr(dllPath, L'\\');
    if (!lastSlash) lastSlash = wcsrchr(dllPath, L'/');
    if (!lastSlash) return;

    *lastSlash = L'\0';
    swprintf_s(g_totalFile, MAX_PATH, L"%s\\playtime_total.dat", dllPath);
    swprintf_s(g_summaryFile, MAX_PATH, L"%s\\playtime_summary.txt", dllPath);
    swprintf_s(g_historyFile, MAX_PATH, L"%s\\playtime_history.csv", dllPath);
    swprintf_s(g_iniFile, MAX_PATH, L"%s\\playtime.ini", dllPath);

    WriteDefaultIniIfMissing();
    LoadIniConfig();
    g_baseSeconds = ReadBaseSeconds();
    LoadHistoryStats();
    g_startTick = GetTickCount64();
}

void PlaytimeSaveProgress(bool finalExit) {
    if (g_startTick == 0 || !g_totalFile[0]) return;

    ULONGLONG sessionSec = (GetTickCount64() - g_startTick) / 1000ULL;
    ULONGLONG totalSec = g_baseSeconds + sessionSec;

    char rawBuf[64];
    int rawLen = snprintf(rawBuf, sizeof(rawBuf), "%llu", totalSec);
    HANDLE hTotal = CreateFileW(
        g_totalFile, GENERIC_WRITE, 0,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr
    );
    if (hTotal != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(hTotal, rawBuf, static_cast<DWORD>(rawLen), &written, nullptr);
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
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr
    );
    if (hSum != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(hSum, summary, static_cast<DWORD>(sLen), &written, nullptr);
        CloseHandle(hSum);
    }

    if (finalExit && !g_sessionLogged && sessionSec > 5) {
        g_sessionLogged = true;
        HANDLE hHist = CreateFileW(
            g_historyFile, FILE_APPEND_DATA, FILE_SHARE_READ,
            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr
        );
        if (hHist != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            if (GetFileSize(hHist, nullptr) == 0) {
                const char* header = "Date,Session_Seconds,Session_Minutes,Total_Hours\r\n";
                WriteFile(hHist, header, static_cast<DWORD>(std::strlen(header)), &written, nullptr);
            }
            char row[256];
            int rLen = snprintf(
                row, sizeof(row), "%s,%llu,%.1f,%.2f\r\n",
                dateStr, sessionSec, sessionSec / 60.0, totalSec / 3600.0
            );
            WriteFile(hHist, row, static_cast<DWORD>(rLen), &written, nullptr);
            CloseHandle(hHist);
        }
    }
}

void PlaytimeCheckConfigReload() {
    if (!g_iniFile[0]) return;
    ULONGLONG now = GetTickCount64();
    if (now - g_lastIniCheckTick < 1000) return;
    g_lastIniCheckTick = now;

    WIN32_FILE_ATTRIBUTE_DATA fad = {};
    if (GetFileAttributesExW(g_iniFile, GetFileExInfoStandard, &fad)) {
        if (CompareFileTime(&fad.ftLastWriteTime, &g_iniLastWrite) != 0) {
            LoadIniConfig();
        }
    }
}

PlaytimeConfig PlaytimeGetConfig() {
    EnsureLock();
    EnterCriticalSection(&g_lock);
    PlaytimeConfig copy = g_config;
    LeaveCriticalSection(&g_lock);
    return copy;
}

PlaytimeSnapshot PlaytimeGetSnapshot() {
    PlaytimeSnapshot snap;
    ULONGLONG now = GetTickCount64();
    snap.sessionSeconds = (g_startTick > 0) ? ((now - g_startTick) / 1000ULL) : 0;
    snap.totalSeconds = g_baseSeconds + snap.sessionSeconds;

    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t timeBuf[32];
    swprintf_s(timeBuf, 32, L"%02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
    snap.lastUpdated = timeBuf;

    EnsureLock();
    EnterCriticalSection(&g_lock);
    snap.completedSessionsCount = g_completedCount;
    snap.longestPastSessionSeconds = g_longestPastSec;
    snap.pastSessionsTotalSeconds = g_pastTotalSec;
    snap.recentSessions = g_recentSessions;
    LeaveCriticalSection(&g_lock);

    return snap;
}

uint64_t PlaytimeGetUptimeMs() {
    if (g_startTick == 0) return 0;
    return GetTickCount64() - g_startTick;
}
