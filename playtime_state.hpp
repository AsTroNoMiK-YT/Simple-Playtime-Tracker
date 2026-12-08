#pragma once

#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

enum class OverlayMode : int {
    Hidden = 0,
    Dashboard = 1,
    Compact = 2,
};

enum class OverlayCorner : int {
    TopRight = 0,
    BottomRight = 1,
    BottomLeft = 2,
    TopLeft = 3,
};

enum class OverlayTheme : int {
    Cyan = 0,
    Emerald = 1,
    Violet = 2,
    Amber = 3,
    Crimson = 4,
};

struct PlaytimeConfig {
    UINT toggleVk = VK_F8;
    UINT cornerVk = VK_F6;
    std::wstring toggleKeyLabel = L"F8";
    std::wstring cornerKeyLabel = L"F6";
    OverlayMode startMode = OverlayMode::Hidden;
    OverlayCorner corner = OverlayCorner::TopRight;
    OverlayTheme theme = OverlayTheme::Cyan;
    int opacity = 88;       // 20..100
    int scale = 100;        // 60..200
    bool startupToast = true;
};

struct SessionRecord {
    std::wstring dateLabel; // e.g. "12-08"
    uint64_t seconds = 0;
};

struct PlaytimeSnapshot {
    uint64_t sessionSeconds = 0;
    uint64_t totalSeconds = 0;
    uint64_t completedSessionsCount = 0;
    uint64_t longestPastSessionSeconds = 0;
    uint64_t pastSessionsTotalSeconds = 0;
    std::vector<SessionRecord> recentSessions; // up to last 6 past sessions
    std::wstring lastUpdated;
};

// Initializes file paths, config, base seconds, and session history.
void PlaytimeInit(HMODULE hModule);

// Writes current progress to playtime_total.dat, playtime_summary.txt, and
// (when finalExit is true) appends to playtime_history.csv.
void PlaytimeSaveProgress(bool finalExit);

// Reloads playtime.ini if modified on disk (throttled internally).
void PlaytimeCheckConfigReload();

// Returns the active configuration (thread-safe copy).
PlaytimeConfig PlaytimeGetConfig();

// Returns a live snapshot of session/total playtime and stats.
PlaytimeSnapshot PlaytimeGetSnapshot();

// Returns milliseconds elapsed since the mod started.
uint64_t PlaytimeGetUptimeMs();
