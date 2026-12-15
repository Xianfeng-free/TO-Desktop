// The battery symbol, as macOS draws it in its menu bar: a plump rounded body (about 1.6 : 1) in a
// firm half-strong outline, a small round terminal, the charge filled in solid a little inside the outline,
// and while charging a bolt cut out of the charge. One
// colour throughout (no green or red): the bar's status icons, the menu bar and the start menu's
// capsule draw this same symbol.
#pragma once

#include <d2d1_1.h>

namespace atrium {

// Width : height of the whole symbol (body and terminal).
inline constexpr float kBatteryGlyphAspect = 1.8f;

// The symbol centred in `box` (px), as large as fits at kBatteryGlyphAspect. `percent` 0..100 (below 0:
// unknown, drawn empty). Sets `brush`'s colour.
void DrawBatteryGlyph(ID2D1DeviceContext* d2d, ID2D1SolidColorBrush* brush, D2D1_RECT_F box, D2D1_COLOR_F ink, int percent, bool charging);

} // namespace atrium
