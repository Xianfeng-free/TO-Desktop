#include "ui/widget_internal.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>

namespace to {
namespace {
constexpr float kStep = kWidgetCell + kWidgetGap;

int RowsFor(float height) { return int(std::ceil((height + kWidgetGap) / kStep)); }

float Height(WidgetSize size, bool folded) { return folded ? kShelfBarHeight : WidgetHeight(size); }
} // namespace

// Each column participates in normal grid fitting exactly once. The gaps inside it
// are smaller than the grid gutter. The grid gutter is kept at the outside edge.
void RefitShelfGrid(std::vector<WidgetGridSlot>& items, int cols, int rows)
{
    std::map<std::tuple<int, int, int>, size_t> anchors;
    std::vector<std::vector<size_t>> groups;
    for (size_t i = 0; i < items.size(); ++i) {
        auto& item = items[i];
        item.offset = 0;
        item.spanRows = 0;
        size_t index = groups.size();
        if (item.stackOrder > 0) {
            const auto key = std::tuple{item.savedCol, item.savedRow, WidgetCols(item.size)};
            index = anchors.try_emplace(key, index).first->second;
        }
        if (index == groups.size())
            groups.emplace_back();
        groups[index].push_back(i);
    }

    std::vector<WidgetGridSlot> blocks;
    std::vector<size_t> blockOf(items.size());
    for (auto& group : groups) {
        std::ranges::stable_sort(group, {}, [&](size_t i) { return items[i].stackOrder; });
        float used = 0;
        for (size_t i : group) {
            auto& item = items[i];
            const float height = Height(item.size, item.folded);
            // A shorter monitor can require several blocks. Keep the original link
            // so they reunite when the monitor grows or a box is folded again.
            if (!used || RowsFor(used + kShelfStackGap + height) > rows) {
                blocks.push_back(item);
                used = 0;
            }
            item.offset = used ? used + kShelfStackGap : 0.f;
            used = item.offset + height;
            blockOf[i] = blocks.size() - 1;
            blocks.back().spanRows = RowsFor(used);
            if (group.size() > 1)
                blocks.back().savedRow = std::clamp(item.savedRow, 0, std::max(0, rows - blocks.back().spanRows));
        }
    }
    RefitWidgetGrid(blocks, cols, rows);
    for (size_t i = 0; i < items.size(); ++i) {
        auto& item = items[i];
        const auto& block = blocks[blockOf[i]];
        item.col = block.col;
        item.row = block.row;
        item.overflowHidden = block.overflowHidden;
        if (item.folded || item.stackOrder)
            item.spanRows = block.spanRows;
    }
}

std::vector<DesktopWidgets::Widget*> DesktopWidgets::ShelfColumn(Widget& w) const
{
    if (!w.content.stackOrder)
        return {&w};
    std::vector<Widget*> boxes;
    for (const auto& other : widgets_) {
        if (other->content.stackOrder && other->display == w.display && other->savedCol == w.savedCol && other->savedRow == w.savedRow &&
            WidgetCols(other->size) == WidgetCols(w.size))
            boxes.push_back(other.get());
    }
    std::ranges::stable_sort(boxes, {}, [](auto* box) { return box->content.stackOrder; });
    return boxes;
}

void DesktopWidgets::SetShelfColumn(const std::vector<Widget*>& boxes, const std::wstring& display, int col, int row)
{
    int order = 0;
    for (auto* box : boxes) {
        box->display = display;
        box->savedCol = col;
        box->savedRow = row;
        box->content.stackOrder = boxes.size() == 1 ? 0 : ++order;
    }
}

void DesktopWidgets::DetachShelf(Widget& w)
{
    if (!w.content.stackOrder)
        return;
    auto boxes = ShelfColumn(w);
    std::erase(boxes, &w);
    SetShelfColumn(boxes, w.display, w.savedCol, w.savedRow);
    w.content.stackOrder = 0;
    w.stackOffset = 0;
    w.stackRows = 0;
}

// Called only on a transition to folded, never by general grid fitting. Consider
// the original rows as well, so folding A, B, C in sequence still joins C to AB.
void DesktopWidgets::JoinFoldedNeighbors(Widget& w)
{
    if (!w.content.rolledUp || w.content.stackOrder)
        return;
    Widget* above = nullptr;
    Widget* below = nullptr;
    for (auto& other : widgets_) {
        if (other.get() == &w || other->display != w.display || other->overflowHidden || other->col >= w.col + WidgetCols(w.size) ||
            other->col + WidgetCols(other->size) <= w.col)
            continue;
        if (other->row < w.row && (!above || other->row > above->row))
            above = other.get();
        if (other->row > w.row && (!below || other->row < below->row))
            below = other.get();
    }
    auto aligned = [&](Widget* other) { return other && IsShelfBox(other->kind) && other->col == w.col && WidgetCols(other->size) == WidgetCols(w.size); };
    std::vector<Widget*> boxes;
    if (aligned(above)) {
        auto column = ShelfColumn(*above);
        int end = above->row;
        for (auto* box : column)
            end += WidgetRows(box->size);
        if (column.back()->content.rolledUp && (w.row == above->row + above->OccupiedRows() || w.row == end))
            boxes = std::move(column);
    }
    boxes.push_back(&w);
    if (aligned(below) && below->row == w.row + WidgetRows(w.size)) {
        const auto column = ShelfColumn(*below);
        if (column.front()->content.rolledUp)
            boxes.insert(boxes.end(), column.begin(), column.end());
    }
    if (boxes.size() > 1)
        SetShelfColumn(boxes, w.display, w.col, boxes.front()->row);
}

// Test the actual released title bar before snapping to the coarse desktop grid.
// Both edges must belong to folded boxes. No target overlay or drag-time changes.
bool DesktopWidgets::DockFoldedShelf(Widget& w, RECT dropped, POINT release)
{
    if (!IsShelfBox(w.kind) || !w.content.rolledUp)
        return false;
    Widget* target = nullptr;
    bool after = false;
    float best = 1e9f;
    for (auto& other : widgets_) {
        if (other.get() == &w || !IsShelfBox(other->kind) || !other->content.rolledUp || !other->displayActive || other->overflowHidden || !other->surface ||
            !other->surface->Visible() || WidgetCols(other->size) != WidgetCols(w.size))
            continue;
        const auto* display = FindActiveDisplay(other->display);
        if (!display || !PtInRect(&display->bounds, release))
            continue;
        const float scale = WidgetDisplayScale(*display);
        const RECT r = other->glideMs > 0 ? other->glideTo : other->surface->Rect();
        const float dx = float(dropped.left + dropped.right - r.left - r.right) / (2 * scale);
        const float dy = float(dropped.top + dropped.bottom - r.top - r.bottom) / (2 * scale);
        const float miss = std::abs(std::abs(dy) - kShelfBarHeight - kShelfStackGap);
        if (std::abs(dx) > 40 || miss > 32 || dx * dx + miss * miss >= best)
            continue;
        target = other.get();
        after = dy > 0;
        best = dx * dx + miss * miss;
    }
    if (!target)
        return false;
    DetachShelf(w);
    auto boxes = ShelfColumn(*target);
    boxes.insert(std::ranges::find(boxes, target) + (after ? 1 : 0), &w);
    SetShelfColumn(boxes, target->display, target->savedCol, target->savedRow);
    return true;
}

} // namespace to
