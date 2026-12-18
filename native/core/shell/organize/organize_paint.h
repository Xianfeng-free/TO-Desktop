// The self-drawn shell of the desktop organize windows: where every visual value lives.
//
// The fence boxes are glass the module paints itself (Canvas/DirectComposition), the one thing
// the hybrid architecture keeps fully owner-drawn. All five looks the boxes show — the window
// skin, the icon containers, the group chrome, the selection state and the interaction feedback —
// resolve their numbers here, and every number is either a design token (design_tokens.h, from
// docs/DESIGN.md §5–§10) or a derivation of one written as a formula. Widget painting code calls
// in; it never invents a radius, an alpha or a type size of its own.
//
// Boundary: this module draws and nothing else. It reads no message, touches no COM.
#pragma once

#include "design_tokens.h"
#include "ui/kit.h"

#include <d2d1.h>

namespace to {
namespace organize {

// The box's five looks, in one place. Static constants: painting uses them in constexpr
// derivations exactly as design tokens.
struct Skin {
    // — window skin (DESIGN §4 material over §6 shape): the glass card itself
    static constexpr float pad = design::kWidgetPad;    // 16, content padding (§16 grid)
    static constexpr float radius = design::kRadiusXl; // 24, the widget/fence radius (§6 table)
    static constexpr float stroke = 1.f;               // card stroke width
    static constexpr float shadowHeight = 14.f;        // widgets' lift h (§5 table) → shadow shape

    // — icon container (§7 icon frames, §16 desktop-files grid)
    static constexpr float nameH = 18.f;                    // the name line under an icon
    static constexpr float nameGap = 4.f;                   // icon block → name block (XS)
    static constexpr float nameLead = 3.f;                  // icon bottom → name top
    static constexpr float nameType = design::kTypeCaption; // Caption for cell names (§16)
    static constexpr float iconFrame = 32.f;                // the 32 icon frame (§7 table)

    // — group style (the header row and its filter chips)
    static constexpr float headerH = 24.f;                        // kShelfBarHeight(40) − pad(16)
    static constexpr float titleType = design::kTypeHeadline;     // Headline for a group title (§2)
    static constexpr float countType = design::kTypeCaption;      // Caption for the count badge
    static constexpr float chipH = design::kControlButtonHeightSmall; // 24, filter chips (§17)
    static constexpr float chipRadius = chipH / 2;                // capsule: h/2 (§6)

    // — selection state (§9: "选中、开启 → 使用强调色")
    static constexpr float selectionRadius = design::kRadiusM; // 12, the plate under a selected icon
    static constexpr float selectionAlpha = 0.28f;             // accent fill under the icon

    // — interaction feedback (§9 table, §8 approach rates; the ramp itself is kit::State)
    static constexpr float hoverAlpha = 0.20f;    // hover plate (white 20% / black 10%)
    static constexpr float pressAlpha = 0.28f;    // press plate (28% / 16%)
    static constexpr float dragScale = 1.08f;     // a lifted icon grows 8% (§9 拖动)
    static constexpr float dropGlowAlpha = 0.45f; // the "drop here" plate over an empty box
};

inline constexpr Skin kSkin;

// §9's hover/press plate over glass, through this boundary so organize painting never mixes its
// own alphas: Hover by the hover's eased progress (20/s in, 11/s out), Press by the press's (30/s).
D2D1_COLOR_F FeedbackFill(const Theme& t, const kit::State& s);

// The selected item's plate: the accent at selectionAlpha.
D2D1_COLOR_F SelectionFill(const Theme& t);

} // namespace organize
} // namespace to
