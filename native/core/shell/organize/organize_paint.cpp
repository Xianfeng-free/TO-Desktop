#include "shell/organize/organize_paint.h"

namespace to {
namespace organize {

D2D1_COLOR_F FeedbackFill(const Theme& t, const kit::State& s)
{
    return kit::Plate(t, s);
}

D2D1_COLOR_F SelectionFill(const Theme& t)
{
    return D2D1::ColorF(t.accent.r, t.accent.g, t.accent.b, kSkin.selectionAlpha);
}

} // namespace organize
} // namespace to
