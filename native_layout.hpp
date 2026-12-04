#pragma once

namespace hud_layout {
struct Vec2 { float x; float y; };

constexpr float chatWidth(float width)
{
    return width * (width > 480 ? 934.0f : 904.0f) / 1024.0f;
}

// Same 4.03 default width calculations for the classic arrows and discs.
constexpr Vec2 controlWidths(float width, float backpackLeft, float backpackWidth)
{
    // The strip can be missing or temporarily unmeasured during a layout rebuild.
    if (backpackLeft < width * .25f || backpackLeft > width * .44f ||
        backpackWidth < width * .18f || backpackLeft + backpackWidth > width * .75f) {
        backpackLeft = width * .36f;
        backpackWidth = width * .28f;
    }
    const float inset = width * 30.0f / 1024.0f;
    const float rightSpace = (width - backpackLeft - backpackWidth) * (width > 1600 ? .7f : 1.f);
    return {(backpackLeft - inset) * .5f - inset, rightSpace * .4f};
}
}
