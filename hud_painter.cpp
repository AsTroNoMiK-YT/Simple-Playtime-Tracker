#include "hud_painter.hpp"

#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

ULONG_PTR g_gdiplusToken = 0;
bool g_gdiplusReady = false;

struct Palette {
    Gdiplus::Color accent;
    Gdiplus::Color accentEnd;
    Gdiplus::Color accentSoft;
    Gdiplus::Color liveDot;
};

Palette GetPalette(OverlayTheme theme) {
    switch (theme) {
        case OverlayTheme::Emerald:
            return {
                Gdiplus::Color(255, 34, 211, 153),
                Gdiplus::Color(255, 16, 185, 129),
                Gdiplus::Color(48, 34, 211, 153),
                Gdiplus::Color(255, 74, 222, 128),
            };
        case OverlayTheme::Violet:
            return {
                Gdiplus::Color(255, 167, 139, 250),
                Gdiplus::Color(255, 139, 92, 246),
                Gdiplus::Color(52, 167, 139, 250),
                Gdiplus::Color(255, 74, 222, 128),
            };
        case OverlayTheme::Amber:
            return {
                Gdiplus::Color(255, 251, 191, 36),
                Gdiplus::Color(255, 245, 158, 11),
                Gdiplus::Color(48, 251, 191, 36),
                Gdiplus::Color(255, 74, 222, 128),
            };
        case OverlayTheme::Crimson:
            return {
                Gdiplus::Color(255, 248, 113, 113),
                Gdiplus::Color(255, 239, 68, 68),
                Gdiplus::Color(48, 248, 113, 113),
                Gdiplus::Color(255, 74, 222, 128),
            };
        case OverlayTheme::Cyan:
        default:
            return {
                Gdiplus::Color(255, 56, 189, 248),
                Gdiplus::Color(255, 14, 165, 233),
                Gdiplus::Color(48, 56, 189, 248),
                Gdiplus::Color(255, 74, 222, 128),
            };
    }
}

void AddRoundedRect(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float r) {
    float d = (std::min)(r * 2.0f, (std::min)(w, h));
    if (d <= 0.5f) {
        path.AddRectangle(Gdiplus::RectF(x, y, w, h));
        return;
    }
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

void DrawSoftShadow(Gdiplus::Graphics& g, float x, float y, float w, float h, float r, float s) {
    for (int i = 4; i >= 1; --i) {
        float expand = static_cast<float>(i) * 2.0f * s;
        BYTE alpha = static_cast<BYTE>(18 - i * 3);
        Gdiplus::GraphicsPath p;
        AddRoundedRect(p, x - expand * 0.5f, y - expand * 0.25f + 2.0f * s, w + expand, h + expand, r + expand * 0.4f);
        Gdiplus::SolidBrush b(Gdiplus::Color(alpha, 0, 0, 0));
        g.FillPath(&b, &p);
    }
}

std::wstring FormatHMS(uint64_t sec) {
    uint64_t h = sec / 3600ULL;
    uint64_t m = (sec % 3600ULL) / 60ULL;
    uint64_t s = sec % 60ULL;
    wchar_t buf[32];
    swprintf_s(buf, 32, L"%02llu:%02llu:%02llu", h, m, s);
    return buf;
}

std::wstring FormatHoursMinutes(uint64_t sec) {
    uint64_t h = sec / 3600ULL;
    uint64_t m = (sec % 3600ULL) / 60ULL;
    uint64_t s = sec % 60ULL;
    wchar_t buf[32];
    if (h > 0) {
        swprintf_s(buf, 32, L"%lluh %02llum", h, m);
    } else if (m > 0) {
        swprintf_s(buf, 32, L"%llum %02llus", m, s);
    } else {
        swprintf_s(buf, 32, L"%llus", s);
    }
    return buf;
}

uint64_t NextMilestoneHours(uint64_t totalSeconds) {
    static constexpr uint64_t kMilestones[] = {1, 2, 5, 10, 20, 25, 50, 75, 100};
    double totalHours = static_cast<double>(totalSeconds) / 3600.0;
    for (uint64_t m : kMilestones) {
        if (totalHours < static_cast<double>(m)) {
            return m;
        }
    }
    uint64_t h = static_cast<uint64_t>(totalHours);
    return ((h / 50ULL) + 1ULL) * 50ULL;
}

std::wstring CornerDisplayName(OverlayCorner c) {
    switch (c) {
        case OverlayCorner::TopRight: return L"Top-R";
        case OverlayCorner::BottomRight: return L"Bot-R";
        case OverlayCorner::BottomLeft: return L"Bot-L";
        case OverlayCorner::TopLeft: return L"Top-L";
        default: return L"Top-R";
    }
}

void DrawDashboard(
    Gdiplus::Graphics& g,
    const PlaytimeSnapshot& snap,
    const PlaytimeConfig& cfg,
    float pad,
    float cardW,
    float cardH,
    float s
) {
    const Palette pal = GetPalette(cfg.theme);
    const BYTE cardAlphaTop = static_cast<BYTE>(std::clamp(cfg.opacity * 255 / 100, 50, 250));
    const BYTE cardAlphaBot = static_cast<BYTE>(std::clamp((cfg.opacity + 4) * 255 / 100, 60, 252));

    const float x = pad;
    const float y = pad;
    const float radius = 14.0f * s;

    DrawSoftShadow(g, x, y, cardW, cardH, radius, s);

    // Card background gradient
    Gdiplus::GraphicsPath cardPath;
    AddRoundedRect(cardPath, x, y, cardW, cardH, radius);
    Gdiplus::LinearGradientBrush bgBrush(
        Gdiplus::PointF(x, y),
        Gdiplus::PointF(x, y + cardH),
        Gdiplus::Color(cardAlphaTop, 13, 18, 28),
        Gdiplus::Color(cardAlphaBot, 19, 27, 41)
    );
    g.FillPath(&bgBrush, &cardPath);

    // Subtle radial-like accent glow at top-left clipped inside card
    g.SetClip(&cardPath);
    {
        Gdiplus::LinearGradientBrush topBar(
            Gdiplus::PointF(x, y),
            Gdiplus::PointF(x + cardW, y),
            pal.accent,
            pal.accentEnd
        );
        g.FillRectangle(&topBar, x, y, cardW, 3.0f * s);

        Gdiplus::LinearGradientBrush wash(
            Gdiplus::PointF(x, y),
            Gdiplus::PointF(x, y + 64.0f * s),
            Gdiplus::Color(26, pal.accent.GetR(), pal.accent.GetG(), pal.accent.GetB()),
            Gdiplus::Color(0, pal.accent.GetR(), pal.accent.GetG(), pal.accent.GetB())
        );
        g.FillRectangle(&wash, x, y + 3.0f * s, cardW, 64.0f * s);
    }
    g.ResetClip();

    // Outer subtle border
    Gdiplus::Pen borderPen(Gdiplus::Color(95, pal.accent.GetR(), pal.accent.GetG(), pal.accent.GetB()), 1.2f * s);
    g.DrawPath(&borderPen, &cardPath);

    // Fonts
    Gdiplus::FontFamily uiFam(L"Segoe UI");
    Gdiplus::FontFamily monoFam(L"Consolas");
    Gdiplus::Font titleFont(&uiFam, 11.5f * s, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::Font badgeFont(&uiFam, 9.5f * s, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::Font labelFont(&uiFam, 9.5f * s, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::Font clockFont(&monoFam, 23.0f * s, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::Font totalFont(&uiFam, 22.0f * s, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::Font subFont(&uiFam, 11.0f * s, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::Font statValFont(&uiFam, 13.0f * s, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::Font tinyFont(&uiFam, 10.0f * s, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);

    Gdiplus::SolidBrush whiteBrush(Gdiplus::Color(248, 244, 248, 255));
    Gdiplus::SolidBrush mutedBrush(Gdiplus::Color(215, 165, 180, 200));
    Gdiplus::SolidBrush dimBrush(Gdiplus::Color(200, 140, 155, 175));
    Gdiplus::SolidBrush accentBrush(pal.accent);

    const float mx = x + 16.0f * s;
    const float innerW = cardW - 32.0f * s;

    // Header row
    float curY = y + 14.0f * s;
    {
        // Glowing live dot
        float dotSz = 8.0f * s;
        Gdiplus::SolidBrush dotGlow(Gdiplus::Color(80, pal.liveDot.GetR(), pal.liveDot.GetG(), pal.liveDot.GetB()));
        g.FillEllipse(&dotGlow, mx - 2.0f * s, curY + 2.0f * s, dotSz + 4.0f * s, dotSz + 4.0f * s);
        Gdiplus::SolidBrush dotSolid(pal.liveDot);
        g.FillEllipse(&dotSolid, mx, curY + 4.0f * s, dotSz, dotSz);

        g.DrawString(L"LARP PLAYTIME", -1, &titleFont, Gdiplus::PointF(mx + 14.0f * s, curY + 1.0f * s), &whiteBrush);

        // Version pill
        Gdiplus::GraphicsPath verPill;
        float vx = mx + 120.0f * s;
        AddRoundedRect(verPill, vx, curY + 1.0f * s, 32.0f * s, 15.0f * s, 5.0f * s);
        Gdiplus::SolidBrush pillBg(pal.accentSoft);
        g.FillPath(&pillBg, &verPill);
        Gdiplus::StringFormat centerFmt;
        centerFmt.SetAlignment(Gdiplus::StringAlignmentCenter);
        centerFmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        g.DrawString(L"v2.0", -1, &badgeFont, Gdiplus::RectF(vx, curY + 1.0f * s, 32.0f * s, 15.0f * s), &centerFmt, &accentBrush);

        // Right-aligned live clock
        Gdiplus::StringFormat rightFmt;
        rightFmt.SetAlignment(Gdiplus::StringAlignmentFar);
        std::wstring liveStr = L"LIVE \u2022 " + snap.lastUpdated;
        g.DrawString(liveStr.c_str(), -1, &tinyFont, Gdiplus::RectF(mx, curY + 2.0f * s, innerW, 16.0f * s), &rightFmt, &mutedBrush);
    }

    // Two Hero Cards
    curY += 27.0f * s;
    const float boxGap = 10.0f * s;
    const float boxW = (innerW - boxGap) * 0.5f;
    const float boxH = 68.0f * s;
    {
        auto drawHeroBox = [&](float bx, const wchar_t* label, const std::wstring& bigVal, const std::wstring& subVal, bool accentText, Gdiplus::Font& valFont) {
            Gdiplus::GraphicsPath bp;
            AddRoundedRect(bp, bx, curY, boxW, boxH, 9.0f * s);
            Gdiplus::SolidBrush boxFill(Gdiplus::Color(150, 22, 31, 46));
            Gdiplus::Pen boxBorder(Gdiplus::Color(48, 255, 255, 255), 1.0f * s);
            g.FillPath(&boxFill, &bp);
            g.DrawPath(&boxBorder, &bp);

            g.DrawString(label, -1, &labelFont, Gdiplus::PointF(bx + 11.0f * s, curY + 8.0f * s), &mutedBrush);
            g.DrawString(bigVal.c_str(), -1, &valFont, Gdiplus::PointF(bx + 10.0f * s, curY + 22.0f * s), accentText ? &accentBrush : &whiteBrush);
            g.DrawString(subVal.c_str(), -1, &subFont, Gdiplus::PointF(bx + 11.0f * s, curY + 48.0f * s), accentText ? &mutedBrush : &accentBrush);
        };

        std::wstring sessHMS = FormatHMS(snap.sessionSeconds);
        wchar_t sessSub[48];
        swprintf_s(sessSub, 48, L"%.1f min this run", static_cast<double>(snap.sessionSeconds) / 60.0);
        drawHeroBox(mx, L"CURRENT SESSION", sessHMS, sessSub, false, clockFont);

        std::wstring totalHM = FormatHoursMinutes(snap.totalSeconds);
        wchar_t totalSub[48];
        swprintf_s(totalSub, 48, L"%.2f hours total", static_cast<double>(snap.totalSeconds) / 3600.0);
        drawHeroBox(mx + boxW + boxGap, L"TOTAL PLAYTIME", totalHM, totalSub, true, totalFont);
    }

    // Milestone Progress Bar
    curY += boxH + 12.0f * s;
    {
        uint64_t nextH = NextMilestoneHours(snap.totalSeconds);
        double pct = (static_cast<double>(snap.totalSeconds) / (static_cast<double>(nextH) * 3600.0)) * 100.0;
        pct = std::clamp(pct, 0.0, 100.0);

        wchar_t leftLbl[48];
        swprintf_s(leftLbl, 48, L"Next Milestone: %lluh", nextH);
        wchar_t rightLbl[24];
        swprintf_s(rightLbl, 24, L"%.1f%%", pct);

        g.DrawString(leftLbl, -1, &tinyFont, Gdiplus::PointF(mx, curY), &mutedBrush);
        Gdiplus::StringFormat rightFmt;
        rightFmt.SetAlignment(Gdiplus::StringAlignmentFar);
        g.DrawString(rightLbl, -1, &badgeFont, Gdiplus::RectF(mx, curY, innerW, 14.0f * s), &rightFmt, &accentBrush);

        float barY = curY + 15.0f * s;
        float barH = 7.0f * s;
        Gdiplus::GraphicsPath track;
        AddRoundedRect(track, mx, barY, innerW, barH, barH * 0.5f);
        Gdiplus::SolidBrush trackFill(Gdiplus::Color(150, 30, 41, 59));
        g.FillPath(&trackFill, &track);

        float fillW = (std::max)(barH, static_cast<float>(innerW * (pct / 100.0)));
        if (pct > 0.2) {
            Gdiplus::GraphicsPath fill;
            AddRoundedRect(fill, mx, barY, fillW, barH, barH * 0.5f);
            Gdiplus::LinearGradientBrush fillBrush(
                Gdiplus::PointF(mx, barY),
                Gdiplus::PointF(mx + fillW, barY),
                pal.accent,
                pal.accentEnd
            );
            g.FillPath(&fillBrush, &fill);
        }
    }

    // 3-Column Session Metrics
    curY += 30.0f * s;
    {
        uint64_t totalSessions = snap.completedSessionsCount + 1ULL;
        uint64_t bestSec = (std::max)(snap.longestPastSessionSeconds, snap.sessionSeconds);
        uint64_t avgSec = (snap.pastSessionsTotalSeconds + snap.sessionSeconds) / (std::max<uint64_t>)(1ULL, totalSessions);

        float colW = innerW / 3.0f;
        Gdiplus::GraphicsPath strip;
        AddRoundedRect(strip, mx, curY, innerW, 38.0f * s, 8.0f * s);
        Gdiplus::SolidBrush stripFill(Gdiplus::Color(120, 22, 31, 46));
        g.FillPath(&stripFill, &strip);

        auto drawMetric = [&](int idx, const wchar_t* name, const std::wstring& val) {
            float cx = mx + idx * colW;
            Gdiplus::StringFormat centerFmt;
            centerFmt.SetAlignment(Gdiplus::StringAlignmentCenter);
            g.DrawString(name, -1, &tinyFont, Gdiplus::RectF(cx, curY + 4.0f * s, colW, 13.0f * s), &centerFmt, &dimBrush);
            g.DrawString(val.c_str(), -1, &statValFont, Gdiplus::RectF(cx, curY + 17.0f * s, colW, 18.0f * s), &centerFmt, &whiteBrush);
        };

        drawMetric(0, L"SESSIONS", std::to_wstring(totalSessions));
        drawMetric(1, L"LONGEST", FormatHoursMinutes(bestSec));
        drawMetric(2, L"AVERAGE", FormatHoursMinutes(avgSec));

        Gdiplus::Pen divPen(Gdiplus::Color(40, 255, 255, 255), 1.0f * s);
        g.DrawLine(&divPen, mx + colW, curY + 7.0f * s, mx + colW, curY + 31.0f * s);
        g.DrawLine(&divPen, mx + colW * 2.0f, curY + 7.0f * s, mx + colW * 2.0f, curY + 31.0f * s);
    }

    // Recent Sessions Mini Chart
    curY += 48.0f * s;
    {
        g.DrawString(L"RECENT SESSIONS", -1, &labelFont, Gdiplus::PointF(mx, curY), &mutedBrush);
        float chartY = curY + 16.0f * s;
        float chartH = 44.0f * s;

        struct BarItem {
            std::wstring lbl;
            uint64_t sec;
            bool isNow;
        };
        std::vector<BarItem> bars;
        for (const auto& r : snap.recentSessions) {
            bars.push_back({r.dateLabel, r.seconds, false});
        }
        bars.push_back({L"NOW", snap.sessionSeconds, true});

        uint64_t maxSec = 60;
        for (const auto& b : bars) {
            if (b.sec > maxSec) maxSec = b.sec;
        }

        const size_t slots = 7;
        float slotW = innerW / static_cast<float>(slots);
        float barW = (std::min)(28.0f * s, slotW * 0.56f);

        Gdiplus::Pen basePen(Gdiplus::Color(45, 255, 255, 255), 1.0f * s);
        g.DrawLine(&basePen, mx, chartY + chartH, mx + innerW, chartY + chartH);

        size_t offset = slots - bars.size();
        Gdiplus::StringFormat centerFmt;
        centerFmt.SetAlignment(Gdiplus::StringAlignmentCenter);

        for (size_t i = 0; i < bars.size(); ++i) {
            float bx = mx + static_cast<float>(offset + i) * slotW + (slotW - barW) * 0.5f;
            float frac = static_cast<float>(bars[i].sec) / static_cast<float>(maxSec);
            float bh = (std::max)(4.0f * s, frac * (chartH - 4.0f * s));
            float by = chartY + chartH - bh;

            Gdiplus::GraphicsPath bp;
            AddRoundedRect(bp, bx, by, barW, bh, 3.5f * s);
            if (bars[i].isNow) {
                Gdiplus::LinearGradientBrush nowBrush(
                    Gdiplus::PointF(bx, by),
                    Gdiplus::PointF(bx, by + bh),
                    pal.accent,
                    pal.accentEnd
                );
                g.FillPath(&nowBrush, &bp);
            } else {
                Gdiplus::SolidBrush pastBrush(Gdiplus::Color(150, 71, 85, 105));
                g.FillPath(&pastBrush, &bp);
            }

            float lx = mx + static_cast<float>(offset + i) * slotW;
            g.DrawString(
                bars[i].lbl.c_str(),
                -1,
                &tinyFont,
                Gdiplus::RectF(lx - 4.0f * s, chartY + chartH + 3.0f * s, slotW + 8.0f * s, 13.0f * s),
                &centerFmt,
                bars[i].isNow ? &accentBrush : &dimBrush
            );
        }
    }

    // Footer Hotkey Legend
    curY = y + cardH - 22.0f * s;
    {
        Gdiplus::Pen footSep(Gdiplus::Color(35, 255, 255, 255), 1.0f * s);
        g.DrawLine(&footSep, mx, curY - 5.0f * s, mx + innerW, curY - 5.0f * s);

        std::wstring leftHint = L"[" + cfg.toggleKeyLabel + L"] Compact / Hide";
        std::wstring rightHint = L"[" + cfg.cornerKeyLabel + L"] " + CornerDisplayName(cfg.corner);
        g.DrawString(leftHint.c_str(), -1, &tinyFont, Gdiplus::PointF(mx, curY), &dimBrush);

        Gdiplus::StringFormat rightFmt;
        rightFmt.SetAlignment(Gdiplus::StringAlignmentFar);
        g.DrawString(rightHint.c_str(), -1, &tinyFont, Gdiplus::RectF(mx, curY, innerW, 14.0f * s), &rightFmt, &dimBrush);
    }
}

void DrawPill(
    Gdiplus::Graphics& g,
    const std::wstring& primary,
    const std::wstring& secondary,
    const PlaytimeConfig& cfg,
    float pad,
    float pillW,
    float pillH,
    float s
) {
    const Palette pal = GetPalette(cfg.theme);
    const BYTE alpha = static_cast<BYTE>(std::clamp(cfg.opacity * 255 / 100, 60, 250));
    const float x = pad;
    const float y = pad;
    const float r = pillH * 0.5f;

    DrawSoftShadow(g, x, y, pillW, pillH, r, s);

    Gdiplus::GraphicsPath path;
    AddRoundedRect(path, x, y, pillW, pillH, r);
    Gdiplus::LinearGradientBrush bg(
        Gdiplus::PointF(x, y),
        Gdiplus::PointF(x, y + pillH),
        Gdiplus::Color(alpha, 13, 18, 28),
        Gdiplus::Color(alpha, 20, 29, 44)
    );
    g.FillPath(&bg, &path);

    Gdiplus::Pen border(Gdiplus::Color(115, pal.accent.GetR(), pal.accent.GetG(), pal.accent.GetB()), 1.2f * s);
    g.DrawPath(&border, &path);

    float dotSz = 8.0f * s;
    float dotX = x + 14.0f * s;
    float dotY = y + (pillH - dotSz) * 0.5f;
    Gdiplus::SolidBrush dotGlow(Gdiplus::Color(80, pal.liveDot.GetR(), pal.liveDot.GetG(), pal.liveDot.GetB()));
    g.FillEllipse(&dotGlow, dotX - 2.0f * s, dotY - 2.0f * s, dotSz + 4.0f * s, dotSz + 4.0f * s);
    Gdiplus::SolidBrush dotSolid(pal.liveDot);
    g.FillEllipse(&dotSolid, dotX, dotY, dotSz, dotSz);

    Gdiplus::FontFamily uiFam(L"Segoe UI");
    Gdiplus::FontFamily monoFam(L"Consolas");
    Gdiplus::Font mainFont(&monoFam, 13.0f * s, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::Font subFont(&uiFam, 12.0f * s, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);

    Gdiplus::SolidBrush whiteBrush(Gdiplus::Color(248, 244, 248, 255));
    Gdiplus::SolidBrush accentBrush(pal.accent);
    Gdiplus::SolidBrush dimBrush(Gdiplus::Color(130, 148, 163, 184));

    Gdiplus::StringFormat vcenter;
    vcenter.SetLineAlignment(Gdiplus::StringAlignmentCenter);

    float tx = dotX + dotSz + 10.0f * s;
    g.DrawString(primary.c_str(), -1, &mainFont, Gdiplus::RectF(tx, y, 130.0f * s, pillH), &vcenter, &whiteBrush);

    float divX = x + 150.0f * s;
    Gdiplus::Pen divPen(Gdiplus::Color(60, 255, 255, 255), 1.0f * s);
    g.DrawLine(&divPen, divX, y + 10.0f * s, divX, y + pillH - 10.0f * s);

    g.DrawString(secondary.c_str(), -1, &subFont, Gdiplus::RectF(divX + 12.0f * s, y, pillW - (divX - x) - 22.0f * s, pillH), &vcenter, &accentBrush);
}

void DrawToast(
    Gdiplus::Graphics& g,
    const PlaytimeConfig& cfg,
    float pad,
    float pillW,
    float pillH,
    float s
) {
    const Palette pal = GetPalette(cfg.theme);
    const BYTE alpha = static_cast<BYTE>(std::clamp(cfg.opacity * 255 / 100, 80, 250));
    const float x = pad;
    const float y = pad;
    const float r = pillH * 0.5f;

    DrawSoftShadow(g, x, y, pillW, pillH, r, s);

    Gdiplus::GraphicsPath path;
    AddRoundedRect(path, x, y, pillW, pillH, r);
    Gdiplus::LinearGradientBrush bg(
        Gdiplus::PointF(x, y),
        Gdiplus::PointF(x, y + pillH),
        Gdiplus::Color(alpha, 13, 18, 28),
        Gdiplus::Color(alpha, 20, 29, 44)
    );
    g.FillPath(&bg, &path);

    Gdiplus::Pen border(Gdiplus::Color(140, pal.accent.GetR(), pal.accent.GetG(), pal.accent.GetB()), 1.3f * s);
    g.DrawPath(&border, &path);

    float dotSz = 8.0f * s;
    float dotX = x + 15.0f * s;
    float dotY = y + (pillH - dotSz) * 0.5f;
    Gdiplus::SolidBrush dotSolid(pal.liveDot);
    g.FillEllipse(&dotSolid, dotX, dotY, dotSz, dotSz);

    Gdiplus::FontFamily uiFam(L"Segoe UI");
    Gdiplus::Font textFont(&uiFam, 12.0f * s, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::SolidBrush whiteBrush(Gdiplus::Color(248, 244, 248, 255));
    Gdiplus::StringFormat vcenter;
    vcenter.SetLineAlignment(Gdiplus::StringAlignmentCenter);

    std::wstring msg = L"Playtime Tracker Ready  \u2022  Press [" + cfg.toggleKeyLabel + L"] for HUD";
    g.DrawString(msg.c_str(), -1, &textFont, Gdiplus::RectF(dotX + dotSz + 10.0f * s, y, pillW - 36.0f * s, pillH), &vcenter, &whiteBrush);
}

} // namespace

bool HudPainterInit() {
    if (g_gdiplusReady) return true;
    Gdiplus::GdiplusStartupInput input;
    if (Gdiplus::GdiplusStartup(&g_gdiplusToken, &input, nullptr) == Gdiplus::Ok) {
        g_gdiplusReady = true;
        return true;
    }
    return false;
}

void HudPainterShutdown() {
    if (g_gdiplusReady) {
        Gdiplus::GdiplusShutdown(g_gdiplusToken);
        g_gdiplusToken = 0;
        g_gdiplusReady = false;
    }
}

HudBitmap HudPainterRender(
    HudVisualKind kind,
    const PlaytimeSnapshot& snap,
    const PlaytimeConfig& cfg,
    uint32_t swapHeight
) {
    HudBitmap result;
    if (!g_gdiplusReady || kind == HudVisualKind::None) return result;

    float resScale = static_cast<float>(swapHeight > 0 ? swapHeight : 1080) / 1080.0f;
    resScale = std::clamp(resScale, 0.70f, 2.25f);
    float s = resScale * (static_cast<float>(cfg.scale) / 100.0f);
    s = std::clamp(s, 0.55f, 3.0f);

    const float pad = 10.0f * s;
    float logicalW = 0.0f;
    float logicalH = 0.0f;
    if (kind == HudVisualKind::Dashboard) {
        logicalW = 388.0f * s;
        logicalH = 308.0f * s;
    } else if (kind == HudVisualKind::Compact) {
        logicalW = 270.0f * s;
        logicalH = 42.0f * s;
    } else {
        logicalW = 336.0f * s;
        logicalH = 40.0f * s;
    }

    uint32_t bmpW = static_cast<uint32_t>(std::ceil(logicalW + pad * 2.0f));
    uint32_t bmpH = static_cast<uint32_t>(std::ceil(logicalH + pad * 2.0f));
    if (bmpW < 4 || bmpH < 4) return result;

    Gdiplus::Bitmap bmp(static_cast<INT>(bmpW), static_cast<INT>(bmpH), PixelFormat32bppPARGB);
    if (bmp.GetLastStatus() != Gdiplus::Ok) return result;

    {
        Gdiplus::Graphics g(&bmp);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        g.Clear(Gdiplus::Color(0, 0, 0, 0));

        if (kind == HudVisualKind::Dashboard) {
            DrawDashboard(g, snap, cfg, pad, logicalW, logicalH, s);
        } else if (kind == HudVisualKind::Compact) {
            wchar_t prim[48];
            swprintf_s(prim, 48, L"RUN %s", FormatHMS(snap.sessionSeconds).c_str());
            wchar_t sec[48];
            swprintf_s(sec, 48, L"TOTAL %.2fh", static_cast<double>(snap.totalSeconds) / 3600.0);
            DrawPill(g, prim, sec, cfg, pad, logicalW, logicalH, s);
        } else {
            DrawToast(g, cfg, pad, logicalW, logicalH, s);
        }
    }

    Gdiplus::Rect rc(0, 0, static_cast<INT>(bmpW), static_cast<INT>(bmpH));
    Gdiplus::BitmapData bd = {};
    if (bmp.LockBits(&rc, Gdiplus::ImageLockModeRead, PixelFormat32bppPARGB, &bd) != Gdiplus::Ok) {
        return result;
    }

    result.width = bmpW;
    result.height = bmpH;
    result.bgra.resize(static_cast<size_t>(bmpW) * static_cast<size_t>(bmpH) * 4ULL);

    const uint8_t* src = static_cast<const uint8_t*>(bd.Scan0);
    const size_t rowBytes = static_cast<size_t>(bmpW) * 4ULL;
    for (uint32_t row = 0; row < bmpH; ++row) {
        std::memcpy(
            result.bgra.data() + static_cast<size_t>(row) * rowBytes,
            src + static_cast<size_t>(row) * static_cast<size_t>(bd.Stride),
            rowBytes
        );
    }

    bmp.UnlockBits(&bd);
    return result;
}
