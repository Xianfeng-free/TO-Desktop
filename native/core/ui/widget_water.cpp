#include "ui/widget_faces_internal.h"

#include "localization.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <numbers>
#include <numeric>

namespace to {
namespace {

using D2D1::Point2F;
using D2D1::RectF;
constexpr float kPi = std::numbers::pi_v<float>;

bool Hover(const WidgetContent& content, D2D1_RECT_F r)
{
    const auto& pt = content.pointer;
    return pt && pt->x >= r.left && pt->x < r.right && pt->y >= r.top && pt->y < r.bottom;
}

std::wstring Cups(int n) { return std::to_wstring(n) + L" " + Tr(L"Cups"); }

// Trace the meniscus across the sphere, then the lower circumference in reverse.
// Sampling by angle keeps the silhouette smooth near the two vertical tangents.
void Wave(Canvas& c, float cx, float cy, float radius, float level, float phase, float amplitude, D2D1_COLOR_F color)
{
    constexpr int segments = 64;
    std::array<D2D1_POINT_2F, 2 * (segments + 1)> path;
    for (int i = 0; i <= segments; ++i) {
        const float a = kPi * i / segments, x = -std::cos(a), edge = std::max(0.f, std::sin(a));
        const float y = 1 - 2 * level + amplitude * std::sin(4.3f * x + phase);
        path[i] = Point2F(cx + radius * x, cy + radius * std::clamp(y, -edge, edge));
        path[path.size() - 1 - i] = Point2F(cx + radius * x, cy + radius * edge);
    }
    c.Polygon(path, color);
}

void WaterOrb(Canvas& c, WaterMotion& motion, float x, float y, float r, int cups, int goal, bool large)
{
    const float target = std::min(1.f, float(cups) / goal);
    if (motion.count != cups || motion.goal != goal) {
        const bool first = motion.count < 0;
        motion.from = first ? target : motion.level;
        motion.start = first ? c.now - 1000 : c.now;
        motion.count = cups;
        motion.goal = goal;
    }
    // A single damped slosh per change. No idle animation or polling.
    const float t = std::clamp(float(c.now - motion.start) / 820.f, 0.f, 1.f);
    const float fade = (1 - t) * (1 - t);
    motion.level = std::clamp(target + (motion.from - target) * fade * fade * std::cos(6 * t), 0.f, 1.f);
    if (t < 1)
        c.Continue();

    const auto white = WidgetRgba(0xFFFFFF, 1);
    const bool full = cups >= goal;
    const auto aqua = WidgetRgba(full ? 0x39F0CC : 0x5DE6FF, 1);
    c.Circle(x, y, r + 4, WidgetRgba(0x036CF0, 0.16f));
    c.Circle(x, y, r, WidgetRgba(0x103D74, 0.94f));
    if (motion.level > 0) {
        const float level = motion.level * 0.91f;
        const float strength = std::min(1.f, level * 12);
        const float phase = 10 * t;
        Wave(c, x, y, r, level + 0.035f * strength, 2.f - phase, (0.074f + 0.13f * fade) * strength, aqua);
        Wave(c, x, y, r, level, 0.6f + phase, (0.078f + 0.19f * fade) * strength, WidgetRgba(full ? 0x03B9AA : 0x079BEE, 1));
        Wave(c, x, y, r, level * 0.80f, 3.4f - phase, 0.068f * strength, WidgetRgba(full ? 0x048894 : 0x0961E2, 0.83f));
    }
    // Reflections on the glass and a short trail of bubbles after each cup.
    c.Arc(x, y, r - 4, 207, 249, WidgetRgba(0xE3FBFF, 0.46f), 2.4f);
    c.Arc(x, y, r - 3, 24, 59, WidgetRgba(0xA9F6FF, 0.48f), 1.5f);
    for (int i = 0; i < 5; ++i) {
        const float dx = (i % 2 ? -1.f : 1.f) * (0.55f + 0.085f * (i % 3));
        const float dy = 0.40f - 0.20f * i - 0.20f * t;
        c.Circle(x + r * dx, y + r * dy, r * (i % 2 ? 0.028f : 0.041f), WidgetRgba(0xCEFBFF, 0.38f + fade * 0.5f));
    }
    c.Arc(x, y, r + 1, -90, 270, WidgetRgba(0xDAFAFF, 0.52f), 1.4f);
    c.Arc(x, y, r + 1, -90, -90 + 360 * motion.level, aqua, 2.8f);
    c.BeginGroup(1, 1 + 0.12f * fade * std::sin(11 * t), x, y);
    const float font = r * (cups >= 100 ? 0.69f : 0.85f);
    c.Text(std::to_wstring(cups), RectF(x - r, y - 0.75f * r, x + r, y + 0.39f * r), font, white, DWRITE_FONT_WEIGHT_BOLD, 1);
    const auto unit = large ? std::wstring(Tr(L"Cups")) : L"/ " + Cups(goal);
    c.Text(unit, RectF(x - r, y + 0.22f * r, x + r, y + 0.69f * r), large ? 15.f : 11.f, white, DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
    c.EndGroup();
}

void WaterButtons(Canvas& c, const WidgetContent& content, const WidgetPal& p, std::vector<WidgetHit>& hits, float x, float y, bool large)
{
    const float r = large ? 21.f : 18.f;
    for (bool add : {false, true}) {
        const float cx = x + (add ? (large ? 77.f : 61.f) : 0.f);
        const float half = add ? (large ? 45.f : 34.f) : r;
        const auto box = RectF(cx - half, y - r, cx + half, y + r);
        hits.push_back({box, add ? L"water:add" : L"water:undo"});
        const bool hot = Hover(content, box);
        const auto ink = add ? WidgetRgba(0xFFFFFF, 1) : p.text;
        if (add)
            c.Gradient(box, r, WidgetRgba(hot ? 0x02BCD6 : 0x049ADB, 1), WidgetRgba(0x0863EB, 1), false);
        else
            c.Fill(box, r, hot ? WidgetAlpha(p.text, 0.22f) : p.track);
        c.Stroke(box, r, add ? WidgetRgba(0xB5F9FF, 0.52f) : WidgetAlpha(p.text, 0.20f), 1);
        const float arm = hot ? 7.5f : 6.f;
        c.Capsule(cx - arm, y, cx + arm, y, ink, 2.4f);
        if (add)
            c.Capsule(cx, y - arm, cx, y + arm, ink, 2.4f);
    }
}

void WaterChart(Canvas& c, const WidgetContent& content, const WidgetPal& p, const WaterSummary& week, const SYSTEMTIME& now, bool large,
                std::vector<WidgetHit>& hits)
{
    const float left = large ? 21.f : 139.f, step = large ? 42.f : 26.f, right = left + 7 * step;
    const float top = large ? 167.f : 13.f, bottom = large ? 286.f : 117.f;
    const float height = bottom - top - 47;
    const auto& cups = week.cups;
    const int peak = std::max(week.goal, *std::max_element(cups.begin(), cups.end()));
    const int total = std::accumulate(cups.begin(), cups.end(), 0);
    int selected = -1;
    for (int i = 0; i < 7; ++i) {
        const auto box = RectF(left + i * step, top + 25, left + (i + 1) * step, bottom + 22);
        hits.push_back({box, L"water:day" + std::to_wstring(i)});
        if (Hover(content, box))
            selected = i;
    }
    std::wstring title = Tr(L"Last 7 days");
    if (selected >= 0) {
        const std::chrono::year_month_day date{std::chrono::sys_days{std::chrono::year{now.wYear} / now.wMonth / now.wDay} + std::chrono::days{selected - 6}};
        title = std::to_wstring(unsigned(date.month())) + L" / " + std::to_wstring(unsigned(date.day()));
    }
    c.Text(title, RectF(left, top, right - 82, top + 23), large ? 16.f : 13.f, p.text, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    c.Text(Cups(selected >= 0 ? cups[selected] : total), RectF(right - 82, top, right, top + 23), large ? 16.f : 13.f, p.text, DWRITE_FONT_WEIGHT_BOLD, 2);

    static const wchar_t* const weekdays[] = {L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat", L"Sun"};
    for (int i = 0; i < 7; ++i) {
        const float x = left + (i + 0.5f) * step, half = large ? 10.f : 6.f;
        const int n = cups[i];
        const float y = bottom - std::max(4.f, height * n / peak);
        const bool active = i == (selected < 0 ? 6 : selected);
        c.Fill(RectF(x - half, bottom - height, x + half, bottom), half, p.track);
        if (n || active) {
            const float opacity = n ? (active ? 1.f : 0.66f) : 0.8f;
            c.Gradient(RectF(x - half, y, x + half, bottom), std::min(half, (bottom - y) / 2), WidgetRgba(n >= week.goal ? 0x41E4C1 : 0x47DFFF, opacity),
                       WidgetRgba(n >= week.goal ? 0x00A090 : 0x0876F9, opacity));
        }
        c.Text(std::to_wstring(n), RectF(x - step / 2, bottom - height - 19, x + step / 2, bottom - height), large ? 13.f : 11.f, active ? p.text : p.sub,
               DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
        const auto day = Tr(weekdays[(now.wDayOfWeek + i) % 7]);
        c.Text(day, RectF(x - step / 2, bottom + 3, x + step / 2, bottom + 23), large ? 12.f : 10.f, active ? p.text : p.sub, DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
        if (active)
            c.Circle(x, bottom + 26, 2.2f, WidgetRgba(0x078CFF, 1));
    }
}
} // namespace

void PaintWaterFace(Canvas& c, WidgetSize size, WidgetContent& content, const SYSTEMTIME& now, const WidgetPal& p, std::vector<WidgetHit>& hits)
{
    const auto week = WaterWeek(now);
    const bool large = size == WidgetSize::Large;
    const float cx = size == WidgetSize::Small ? 80.f : large ? 87.f : 70.f;
    WaterOrb(c, content.water, cx, large ? 83.f : 55.f, large ? 63.f : 40.f, week.cups.back(), week.goal, large);
    if (large) {
        c.Text(Tr(L"Water today"), RectF(177, 23, 321, 55), 20, p.text, DWRITE_FONT_WEIGHT_BOLD);
        c.Text(std::wstring(Tr(L"Goal")) + L"  " + Cups(week.goal), RectF(177, 55, 321, 80), 14, p.sub, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        c.Line(23, 156, 313, 156, p.track);
    }
    if (size != WidgetSize::Small)
        WaterChart(c, content, p, week, now, large, hits);
    if (week.available && content.water.errorUntil <= c.now)
        WaterButtons(c, content, p, hits, large ? 197.f : cx - 38.f, large ? 113.f : 124.f, large);
    else {
        c.Text(Tr(L"Water log unavailable"), RectF(large ? 165.f : cx - 65, 96, large ? 326.f : cx + 65, 148), 12, p.text, DWRITE_FONT_WEIGHT_SEMI_BOLD, 1,
               true);
        if (week.available)
            c.Continue();
    }
}

} // namespace to
