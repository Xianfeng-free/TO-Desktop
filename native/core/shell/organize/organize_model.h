// Desktop organize plan model: the boxes that gather the desktop's files and shortcuts.
//
// The physical store is still %LOCALAPPDATA%\TO\widgets.json (one entry per box, keyed by the
// widget id). This header is the module's own contract — a versioned plan independent of the
// widget plumbing — projected to and from WidgetContent at the seam. Schema changes land here
// first, with a version bump and a migration note; nothing else in the module parses JSON.
//
// Responsibility boundaries (the hybrid architecture, mirroring 360's feedback window):
//   organize_paint    — the self-drawn shell (skin, icon cells, group chrome, selection, feedback)
//   organize_dispatch — message routing (the WM_APP protocol, the SEH boundary)
//   organize_input    — text input areas (hosted by RichEdit; OLE-backed)
//   organize_ole      — every COM/OLE surface (drag data/source/target, the edit OLE callback)
//   this header       — the data they share
#pragma once

#include "ui/widget_faces.h"

#include <string>
#include <vector>

namespace to {
namespace organize {

// widgets.json "group" entries wrote straight into WidgetContent before this model existed.
// v2 keeps that layout byte-compatible and only adds the version marker when present.
inline constexpr int kPlanVersion = 2;

inline constexpr size_t kMaxTitle = 40; // kMaxShelfTitle, restated at the boundary

enum class BoxKind { Files, Apps };
enum class CollectMode { Auto, Pinned }; // Auto collects by kind; Pinned only shows what was added

struct Pin {
    std::wstring path;
    std::wstring name;
    bool operator==(const Pin&) const = default;
};

struct Box {
    std::wstring id;     // the widgets.json key (stable; never renumbered)
    std::wstring title;  // the committed name; empty shows the kind's default label
    BoxKind kind = BoxKind::Files;
    CollectMode mode = CollectMode::Auto;
    bool filterLocked = false; // a files box pinned to one kind: no filter chips, kind-named header
    std::wstring filter;       // "doc" | "pic" | "folder" | "other" when filterLocked
    std::vector<Pin> pins;     // what was added to the box
    std::vector<std::wstring> hidden; // desktop items removed from this box
    std::vector<std::wstring> order;  // custom item order by path
    bool hideNames = false;
    bool rolledUp = false;
};

struct Plan {
    int version = kPlanVersion;
    std::vector<Box> boxes;
};

// The seam: a box as the widget layer holds it (title/pins/hidden/order/flags live in
// WidgetContent), and back. `id` is carried alongside because WidgetContent does not store it.
inline Box BoxFromContent(const std::wstring& id, WidgetKind kind, const WidgetContent& c)
{
    Box b;
    b.id = id;
    b.title = c.shelfTitle;
    b.kind = kind == WidgetKind::DeskApps ? BoxKind::Apps : BoxKind::Files;
    b.mode = c.autoCollect ? CollectMode::Auto : CollectMode::Pinned;
    b.filterLocked = c.filterLocked;
    b.filter = c.filterLocked ? c.text : std::wstring();
    for (const auto& p : c.pins)
        b.pins.push_back({p.path, p.name});
    b.hidden = c.hidden;
    b.order = c.order;
    b.hideNames = c.hideNames;
    b.rolledUp = c.rolledUp;
    return b;
}

inline void ApplyToContent(const Box& b, WidgetContent& c)
{
    c.shelfTitle = b.title;
    c.autoCollect = b.mode == CollectMode::Auto;
    c.filterLocked = b.filterLocked;
    c.text = b.filterLocked ? b.filter : std::wstring();
    c.pins.clear();
    for (const auto& p : b.pins)
        c.pins.push_back({p.path, p.name});
    c.hidden = b.hidden;
    c.order = b.order;
    c.hideNames = b.hideNames;
    c.rolledUp = b.rolledUp;
}

// A title the box shows before any rename: the kind's default label (the localizer resolves it).
inline std::wstring DefaultTitle(BoxKind kind) { return kind == BoxKind::Apps ? L"Desktop Apps" : L"Desktop Files"; }

// The one trimming rule both the input area and the store agree on (EndEdit applies it too).
inline std::wstring CommitTitle(const std::wstring& draft)
{
    const auto first = draft.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos)
        return {};
    return draft.substr(first, draft.find_last_not_of(L" \t\r\n") - first + 1);
}

} // namespace organize
} // namespace to
