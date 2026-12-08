#pragma once

#include "playtime_state.hpp"
#include <cstdint>
#include <vector>

enum class HudVisualKind : int {
    None = 0,
    Dashboard = 1,
    Compact = 2,
    Toast = 3,
};

struct HudBitmap {
    uint32_t width = 0;
    uint32_t height = 0;
    // Premultiplied BGRA (DXGI_FORMAT_B8G8R8A8_UNORM), row-major top-to-bottom.
    std::vector<uint8_t> bgra;
};

bool HudPainterInit();
void HudPainterShutdown();

// Renders the requested HUD visual at the computed UI scale for swapchain height.
HudBitmap HudPainterRender(
    HudVisualKind kind,
    const PlaytimeSnapshot& snap,
    const PlaytimeConfig& cfg,
    uint32_t swapHeight
);
