// The music widget and the desktop organizers' faces (widget_faces.h): the now-playing card's look on
// a widget (the art with its corners, the track, the progress between its times, the transport), and
// the desktop's files and apps gathered into a box of glass, as the desktop organizers (Fences and
// their kind) gather them.
#include "ui/widget_faces_internal.h"
#include "design_tokens.h"
#include "shell/organize/organize_paint.h"

#include "localization.h"
#include "ui/now_playing_card.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace to {

namespace {

using Pal = WidgetPal;

constexpr float kPad = organize::Skin::pad; // the window skin's padding (organize_paint)
constexpr D2D1_COLOR_F kHeart = kit::Argb(design::kColorPink);

void PaintArt(Canvas& c, const WidgetWorld& world, const Theme& t, D2D1_RECT_F r)
{
    if (!world.mediaArt.Empty()) {
        c.Image(L"wm|art", world.mediaArt, r);
        return;
    }
    kit::IconPlaceholder(c, t, r, Icon::Music);
}

std::wstring MusicClock(int64_t us)
{
    const int64_t s = std::max<int64_t>(0, us / 1000000);
    wchar_t text[32];
    if (s >= 3600)
        swprintf_s(text, L"%lld:%02lld:%02lld", s / 3600, s / 60 % 60, s % 60);
    else
        swprintf_s(text, L"%lld:%02lld", s / 60, s % 60);
    return text;
}

// A transport control as the card has it: the mark alone in its circle, dimmed while the player
// cannot take it.
void PaintControl(Canvas& c, const Theme& t, D2D1_POINT_2F o, float r, int dir, bool playing, bool enabled, const wchar_t* id, std::vector<WidgetHit>& hits)
{
    kit::State s{};
    s.disabled = !enabled;
    c.Circle(o.x, o.y, r, kit::Plate(t, s));
    c.BeginGroup(1, kit::PressScale(s.press), o.x, o.y);
    c.BeginInkArea(D2D1::RectF(o.x - r, o.y - r, o.x + r, o.y + r));
    PaintMediaMark(c, o, dir == 0, playing, dir, enabled ? t.text : t.faint);
    c.EndInkArea();
    c.EndGroup();
    if (enabled)
        hits.push_back({D2D1::RectF(o.x - r - 4, o.y - r - 4, o.x + r + 4, o.y + r + 4), id});
}

// Desktop organizers: which items a files box shows under its filter.
bool InFilter(const ShelfItem& it, const std::wstring& filter)
{
    if (filter == L"doc")
        return it.kind == ShelfKind::Document;
    if (filter == L"pic")
        return it.kind == ShelfKind::Picture;
    if (filter == L"folder")
        return it.kind == ShelfKind::Folder;
    if (filter == L"other")
        return it.kind == ShelfKind::Archive || it.kind == ShelfKind::Other || it.kind == ShelfKind::App;
    return true;
}

// A box's items: the desktop's of its kind (minus removed ones), plus pinned items in custom order.
std::vector<size_t> ShelfShown(WidgetKind kind, const WidgetContent& content, const WidgetWorld& world)
{
    return world.shelf ? ShelfVisibleItems(kind, content, *world.shelf) : std::vector<size_t>{};
}

// The grid of a box: whole cells dividing what the header leaves inside the widgets' padding, so
// its icons sit on the same lines as every other widget's content. The last cell is the one that adds.
struct ShelfGrid {
    int cols = 4, rows = 2;
    float top = 0, cellW = 0, cellH = 0, icon = 40;
    bool names = true;
    float Bottom() const { return top + float(rows) * cellH; }
};

constexpr float kHeaderH = organize::Skin::headerH; // the title's line and the air under it (kShelfBarHeight − pad)
constexpr float kPillsH = 30;  // the files box's kinds
constexpr float kNameH = organize::Skin::nameH; // a name under its icon (the icon container's name line)

ShelfGrid GridOf(WidgetKind kind, WidgetSize size, bool hideNames, float fw, float fh)
{
    ShelfGrid g;
    const bool files = kind == WidgetKind::DeskFiles;
    const bool hasPills = files && size == WidgetSize::Large;
    g.top = kShelfBarHeight + (hasPills ? kPillsH : 0.f);
    const float room = fh - 10.f - g.top;
    if (!files && size == WidgetSize::Small) {
        g.cols = g.rows = 3, g.icon = 30, g.names = false; // nine, as a folder's icon shows its apps
    } else {
        g.cols = files ? 5 : 4;
        g.names = !hideNames;
        g.icon = files ? (size == WidgetSize::Large ? 40.f : 32.f) : (size == WidgetSize::Large ? 42.f : 32.f);
        g.rows = std::max(1, int(room / (g.icon + (g.names ? kNameH + 4 : 12))));
    }
    g.cellW = (fw - 2 * kPad) / float(g.cols);
    g.cellH = room / float(g.rows);
    return g;
}

void PaintShelfIcon(Canvas& c, const Theme& t, const ShelfItem& it, D2D1_RECT_F r)
{
    if (it.icon && !it.icon->Empty()) {
        c.Image(L"shelf|" + it.path + L"|" + std::to_wstring(it.modified) + L"|" + std::to_wstring(it.icon->width), *it.icon, r);
        return;
    }
    const Icon icon = it.kind == ShelfKind::Folder  ? Icon::Folder :
                      it.kind == ShelfKind::Picture ? Icon::Photo :
                      it.kind == ShelfKind::App     ? Icon::AppWindow :
                                                      Icon::File;
    kit::IconPlaceholder(c, t, r, icon);
}

} // namespace

// The small widget: the art in its corner with the bars opposite, the track and the artist under it,
// and the three controls along the bottom, a size down from the card's.
void PaintSmallMusic(Canvas& c, const WidgetWorld& world, const Theme& t, const NowPlayingLayout& card, float fw, float fh, const std::wstring& title,
                     const std::wstring& artist, std::vector<WidgetHit>& hits)
{
    const MediaSnapshot* m = world.media && world.media->active ? world.media : nullptr;
    const bool playing = m && m->state == MediaPlaybackState::Playing;
    constexpr float kArt = 48, kControlR = 14, kControlStep = 44;
    const D2D1_RECT_F a = D2D1::RectF(kPad, kPad, kPad + kArt, kPad + kArt);
    PaintArt(c, world, t, a);
    hits.push_back({a, L"music:app"});
    NowPlayingLayout bars = card;
    bars.barsRight = fw - kPad;
    PaintNowPlayingBars(c, bars, kPad + kArt / 2, world.mediaBars.data(), world.mediaTint ? *world.mediaTint : t.text);
    const float textTop = kPad + kArt + 8;
    c.Text(title, D2D1::RectF(kPad, textTop, fw - kPad, textTop + 19), card.body, t.text, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    c.Text(artist, D2D1::RectF(kPad, textTop + 19, fw - kPad, textTop + 38), card.body, t.subtext);
    const float cy = fh - kPad - kControlR;
    PaintControl(c, t, D2D1::Point2F(fw / 2 - kControlStep, cy), kControlR, -1, playing, m && m->canPrevious, L"music:prev", hits);
    PaintControl(c, t, D2D1::Point2F(fw / 2, cy), kControlR, 0, playing, m && m->canPlayPause, L"music:play", hits);
    PaintControl(c, t, D2D1::Point2F(fw / 2 + kControlStep, cy), kControlR, 1, playing, m && m->canNext, L"music:next", hits);
}

void PaintMusicFace(Canvas& c, WidgetSize size, const WidgetWorld& world, const Pal& p, float fw, float fh, std::vector<WidgetHit>& hits)
{
    const Theme t = WidgetTheme(p);
    const MediaSnapshot* m = world.media && world.media->active ? world.media : nullptr;
    const bool playing = m && m->state == MediaPlaybackState::Playing;
    const std::wstring title = m && !m->title.empty() ? m->title : std::wstring(Tr(L"Not playing"));
    const std::wstring artist = m ? (m->artist.empty() ? m->appName : m->artist) : L"";
    // The now-playing card's rows (now_playing_card.h) in this cell: the medium widget is the card.
    const NowPlayingLayout l = NowPlayingLayoutFor(WidgetWidth(WidgetSize::Medium), fh, kPad);
    const D2D1_COLOR_F beat = world.mediaTint ? *world.mediaTint : t.text;
    if (size == WidgetSize::Small) {
        PaintSmallMusic(c, world, t, l, fw, fh, title, artist, hits);
        return;
    }
    PaintArt(c, world, t, l.Art());
    hits.push_back({l.Art(), L"music:app"});
    const float right = l.barsRight - l.barsW - 10;
    PaintNowPlayingTitle(c, l, title, artist, right, right, t.text, t.subtext);
    PaintNowPlayingBars(c, l, l.barsY, world.mediaBars.data(), beat);
    if (m && m->timeline.Seekable()) {
        const MediaTimeline& tl = m->timeline;
        const int64_t pos = tl.PositionUs(c.now), length = tl.endUs - tl.startUs;
        const std::wstring done = MusicClock(pos - tl.startUs), left = L"-" + MusicClock(tl.endUs - pos);
        const float timeW = std::max({40.f, c.TextWidth(done, l.caption), c.TextWidth(left, l.caption)}) + 2;
        const float from = l.pad + timeW + 6, to = l.w - l.pad - timeW - 6;
        c.Text(done, D2D1::RectF(l.pad, l.trackY - 8, from - 6, l.trackY + 8), l.caption, t.subtext);
        c.Text(left, D2D1::RectF(to + 6, l.trackY - 8, l.w - l.pad, l.trackY + 8), l.caption, t.subtext, DWRITE_FONT_WEIGHT_NORMAL, 2);
        const float played = std::clamp(float(double(pos - tl.startUs) / double(std::max<int64_t>(1, length))), 0.f, 1.f);
        kit::Scrubber(c, t, from, to, l.trackY, played, true, t.text, {});
    } else {
        kit::Scrubber(c, t, l.pad, l.w - l.pad, l.trackY, 0.f, false, t.text, {});
    }
    PaintControl(c, t, l.Control(-1), l.playR, -1, playing, m && m->canPrevious, L"music:prev", hits);
    PaintControl(c, t, l.Control(0), l.playR, 0, playing, m && m->canPlayPause, L"music:play", hits);
    PaintControl(c, t, l.Control(1), l.playR, 1, playing, m && m->canNext, L"music:next", hits);
    // Either side, as on the card: the player's heart and its lyrics, where it takes them.
    if (m && m->canLike) {
        const D2D1_POINT_2F o = l.Control(-2);
        const D2D1_RECT_F box = D2D1::RectF(o.x - l.controlR, o.y - l.controlR, o.x + l.controlR, o.y + l.controlR);
        if (!m->liked.value_or(false))
            kit::IconButton(c, t, o, design::kControlIconButtonStandard, Icon::Heart, kit::Style::Plain, {});
        else
            c.Icon(Icon::HeartFilled, box, kIconSm, kHeart);
        hits.push_back({box, L"music:like"});
    }
    if (m && m->canLyrics) {
        const D2D1_POINT_2F o = l.Control(2);
        const D2D1_RECT_F box = D2D1::RectF(o.x - l.controlR, o.y - l.controlR, o.x + l.controlR, o.y + l.controlR);
        if (world.mediaLyricsOn)
            c.Circle(o.x, o.y, l.controlR, t.cardHot);
        const std::wstring lyrics = Tr(L"Lyrics", L"button");
        c.Text(lyrics, box, lyrics.size() > 2 ? design::kTypeCaption : design::kTypeHeadline, t.text, DWRITE_FONT_WEIGHT_SEMI_BOLD, 1);
        hits.push_back({box, L"music:lyrics"});
    }
}

// The name of the item under the pointer, when the box shows none: a tooltip capsule over its cell.
void PaintNameTip(Canvas& c, const Theme& t, const std::wstring& name, D2D1_RECT_F cell, float fw)
{
    const D2D1_SIZE_F sz = kit::TooltipSize(c, name, fw - 8);
    const float w = sz.width, h = sz.height, cx = (cell.left + cell.right) / 2;
    const float l = std::clamp(cx - w / 2, 4.f, fw - 4 - w), top = std::max(4.f, cell.bottom - h + 4);
    kit::Tooltip(c, t, D2D1::RectF(l, top, l + w, top + h), name);
}

// The cell that adds: a dashed add tile, as Launchpad's "add apps" tile.
void PaintAddCell(Canvas& c, const Theme& t, D2D1_RECT_F icon, const kit::State& s) { kit::AddTile(c, t, icon, (icon.right - icon.left) * 0.24f, s); }

// A files box's filter tag as the name its header goes by (the same words its chips use).
const wchar_t* FilterLabel(const std::wstring& filter)
{
    if (filter == L"doc")
        return L"Documents";
    if (filter == L"pic")
        return L"Pictures";
    if (filter == L"folder")
        return L"Folders";
    return L"Others";
}

void PaintShelfHeader(Canvas& c, WidgetKind kind, WidgetSize size, WidgetContent& content, const Theme& t, float fw, size_t count, std::vector<WidgetHit>& hits)
{
    const bool compact = size == WidgetSize::Small;
    const float mid = kShelfBarHeight / 2, left = compact ? 12.f : kPad, right = fw - left;
    const D2D1_RECT_F arrow = D2D1::RectF(left - 6, 6, left + 16, kShelfBarHeight - 6);
    c.Icon(content.rolledUp ? Icon::ChevronRight : Icon::ChevronDown, arrow, kIconSm, t.subtext);
    const std::wstring n = std::to_wstring(count);
    const float badgeWidth = std::max(22.f, c.TextWidth(n, organize::Skin::countType) + 12);
    const float end = right - (compact || content.rolledUp ? 0.f : 26.f);
    const auto badge = D2D1::RectF(end - badgeWidth, mid - 9, end, mid + 9);
    const auto title = D2D1::RectF(left + 20, 6, badge.left - 5, kShelfBarHeight - 6);
    if (!content.editing) {
        const std::wstring name = !content.shelfTitle.empty() ? content.shelfTitle
                                   : content.filterLocked ? Tr(FilterLabel(content.text))
                                                          : Tr(kind == WidgetKind::DeskApps ? L"Desktop Apps" : L"Desktop Files");
        c.Text(name, title, compact ? design::kTypeFootnote : organize::Skin::titleType, t.text, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        c.Fill(badge, organize::Skin::chipRadius, t.track);
        c.Text(n, badge, organize::Skin::countType, t.text, DWRITE_FONT_WEIGHT_NORMAL, 1);
        hits.push_back({D2D1::RectF(0, 0, end + 2, kShelfBarHeight), L"shelf-toggle"});
        if (!compact && !content.rolledUp) {
            const auto add = D2D1::RectF(right - 22, mid - 11, right, mid + 11);
            c.Icon(Icon::Plus, add, kIconSm, t.text);
            hits.push_back({D2D1::RectF(add.left - 2, 4, right + 6, kShelfBarHeight - 4), L"shelf-add"});
        }
    } else if (content.oleEdit) {
        // The input area (organize_input's OLE-backed rich edit) draws the text and the caret;
        // the self-drawn shell keeps only the plate behind it.
        c.Fill(D2D1::RectF(title.left - 4, 7, right + 3, kShelfBarHeight - 7), 7, t.track);
        hits.push_back({title, L"caret"});
    } else {
        const auto& text = content.titleDraft;
        constexpr float font = organize::Skin::titleType;
        const float x = c.TextWidth(text.substr(0, content.caret), font);
        const float start = title.left - std::max(0.f, x - (right - title.left - 3));
        c.Fill(D2D1::RectF(title.left - 4, 7, right + 3, kShelfBarHeight - 7), 7, t.track);
        c.Clip(D2D1::RectF(title.left, 6, right, kShelfBarHeight - 6));
        if (content.anchor != kNoSelection && content.anchor != content.caret) {
            const float a = c.TextWidth(text.substr(0, content.anchor), font);
            c.Fill(D2D1::RectF(start + std::min(a, x), mid - 9, start + std::max(a, x), mid + 9), 2, WidgetAlpha(t.accent, 0.33f));
        }
        c.Text(text, D2D1::RectF(start, title.top, start + 2048, title.bottom), font, t.text);
        const auto caret = D2D1::RectF(start + x, mid - 9, start + x + 1.5f, mid + 9);
        if (content.caretOn)
            c.Fill(caret, 0.75f, t.accent);
        hits.push_back({caret, L"caret"});
        c.Unclip();
    }
    if (content.rolledUp)
        return;
    c.Line(left, kShelfBarHeight - 4, right, kShelfBarHeight - 4, t.track);
    if (kind != WidgetKind::DeskFiles || size != WidgetSize::Large || content.filterLocked)
        return; // a locked box already is one kind: no chips to switch it
    static constexpr std::array<std::pair<const wchar_t*, const wchar_t*>, 5> kFilters{
        {{L"", L"All"}, {L"doc", L"Documents"}, {L"pic", L"Pictures"}, {L"folder", L"Folders"}, {L"other", L"Others"}}};
    float x = kPad;
    for (const auto& [tag, label] : kFilters) {
        const std::wstring text = Tr(label);
        const float w = kit::ChipWidth(c, text, std::nullopt, true);
        const D2D1_RECT_F pill = D2D1::RectF(x, kPad + kHeaderH, x + w, kPad + kHeaderH + design::kControlButtonHeightSmall);
        const auto& at = content.pointer;
        const bool on = at && at->x >= pill.left && at->x < pill.right && at->y >= pill.top && at->y < pill.bottom;
        kit::State s = content.states.Of(c, std::wstring(L"filter:") + tag, on);
        s.selected = content.text == tag;
        kit::Chip(c, t, pill, text, std::nullopt, s);
        hits.push_back({pill, std::wstring(L"filter:") + tag});
        x += w + design::kSpaceXs;
    }
}

namespace {

// Where an icon is drawn: its cell's place (unscrolled), followed frame by frame (about 60 ms to cover
// two thirds of the way) so neighbours slide aside for a dragged icon as Launchpad's tiles do.
D2D1_POINT_2F SlideTo(WidgetContent& content, const std::wstring& path, D2D1_POINT_2F goal, float k, bool& moving)
{
    auto [it, added] = content.slide.try_emplace(path, goal);
    D2D1_POINT_2F& at = it->second;
    if (added || (std::abs(at.x - goal.x) < 0.4f && std::abs(at.y - goal.y) < 0.4f)) {
        at = goal;
        return at;
    }
    at.x += (goal.x - at.x) * k;
    at.y += (goal.y - at.y) * k;
    moving = true;
    return at;
}

// Another frame while icons are still on their way.
void KeepSliding(Canvas& c, WidgetContent& content, bool moving)
{
    content.slideMs = moving ? c.now : 0;
    if (moving)
        c.Continue();
}

// Let go: the icon glides home from where it was dropped.
void TakeShelfDrop(WidgetContent& content, const ShelfGrid& g)
{
    if (!content.dropPath.empty() && content.dropFrom) {
        content.slide[content.dropPath] = D2D1::Point2F(content.dropFrom->x - g.cellW / 2, content.dropFrom->y + content.scroll - g.cellH / 2);
        content.slideMs = 0;
    }
    content.dropPath.clear();
    content.dropFrom.reset();
}

// Lifted as Launchpad lifts a tile: a little larger, a little clear, riding the pointer with its name.
void PaintLiftedShelfIcon(Canvas& c, const Theme& t, const ShelfGrid& g, const ShelfItem& it, D2D1_POINT_2F at)
{
    const float half = g.icon / 2;
    const D2D1_RECT_F iconRect = D2D1::RectF(at.x - half, at.y - half, at.x + half, at.y + half);
    c.BeginGroup(0.92f, 1.12f, at.x, at.y);
    PaintShelfIcon(c, t, it, iconRect);
    if (g.names)
        c.Text(it.name, D2D1::RectF(at.x - g.cellW / 2 + 2, iconRect.bottom + organize::Skin::nameLead, at.x + g.cellW / 2 - 2, iconRect.bottom + kNameH),
               organize::Skin::nameType, t.text, DWRITE_FONT_WEIGHT_NORMAL, 1);
    c.EndGroup();
}

// The cell an item shows in while one is dragged: the dragged one's left out, a gap at the target.
size_t ShelfDisplayIndex(size_t k, size_t fromIdx, int target)
{
    if (fromIdx == SIZE_MAX || target < 0)
        return k;
    const size_t rest = k < fromIdx ? k : k - 1;
    return rest >= size_t(target) ? rest + 1 : rest;
}

} // namespace

void PaintShelfFace(Canvas& c, WidgetKind kind, WidgetSize size, WidgetContent& content, const WidgetWorld& world, const Pal& p, float fw, float fh,
                    std::vector<WidgetHit>& hits)
{
    const Theme t = WidgetTheme(p);
    const std::vector<size_t> shown = ShelfShown(kind, content, world);
    PaintShelfHeader(c, kind, size, content, t, fw, shown.size(), hits);
    if (content.rolledUp) {
        if (content.dropHover)
            kit::DropTarget(c, t, D2D1::RectF(2, 2, fw - 2, kShelfBarHeight - 2), kShelfBarHeight / 2 - 2, 1);
        return;
    }
    if (!world.shelf)
        return; // the desktop not read yet
    const ShelfGrid g = GridOf(kind, size, content.hideNames, fw, fh);
    const float bottom = g.Bottom();
    if (shown.empty() && size != WidgetSize::Small) {
        const auto area = D2D1::RectF(kPad, g.top + 5, fw - kPad, bottom - 5);
        c.Fill(area, design::kRadiusM, WidgetAlpha(t.track, 0.45f));
        c.Text(Tr(L"Drop items here or click to add"), area, design::kTypeBody, t.subtext, DWRITE_FONT_WEIGHT_NORMAL, 1);
        hits.push_back({area, L"shelf-add"});
        if (content.dropHover)
            kit::DropTarget(c, t, D2D1::RectF(2, 2, fw - 2, fh - 2), kWidgetRadius - 2, 1);
        return;
    }
    const std::wstring* tip = nullptr;
    D2D1_RECT_F tipCell{};
    size_t fromIdx = SIZE_MAX;
    const ShelfItem* draggedItem = nullptr;
    if (!content.dragPath.empty()) {
        for (size_t k = 0; k < shown.size(); ++k) {
            if (ShelfPathEqual((*world.shelf)[shown[k]].path, content.dragPath)) {
                fromIdx = k;
                draggedItem = &(*world.shelf)[shown[k]];
                break;
            }
        }
    }
    const int gap = draggedItem ? (content.dragTarget >= 0 ? content.dragTarget : int(fromIdx)) : -1;
    TakeShelfDrop(content, g);
    const double dt = content.slideMs > 0 ? std::min(c.now - content.slideMs, 50.0) : 16.0;
    const float follow = 1.f - std::exp(-float(dt) / 60.f);
    bool moving = false;
    c.Clip(D2D1::RectF(0, g.top, fw, bottom));
    for (size_t k = 0; k <= shown.size(); ++k) { // the last: the cell that adds
        const size_t place = k == shown.size() ? k : ShelfDisplayIndex(k, fromIdx, gap);
        const int col = int(place % size_t(g.cols)), row = int(place / size_t(g.cols));
        float x = kPad + float(col) * g.cellW, y = g.top + float(row) * g.cellH - content.scroll;
        if (k < shown.size() && (!draggedItem || k != fromIdx)) {
            const D2D1_POINT_2F at = SlideTo(content, (*world.shelf)[shown[k]].path, D2D1::Point2F(x, y + content.scroll), follow, moving);
            x = at.x, y = at.y - content.scroll;
        }
        if (y + g.cellH <= g.top || y >= bottom)
            continue;
        // The icon and its name centred together in the cell; under the pointer, a soft plate (Finder's).
        const float cx = x + g.cellW / 2, iy = y + (g.cellH - g.icon - (g.names ? kNameH : 0.f)) / 2;
        const D2D1_RECT_F icon = D2D1::RectF(cx - g.icon / 2, iy, cx + g.icon / 2, iy + g.icon);
        const D2D1_RECT_F cell = D2D1::RectF(x + 2, y + 2, x + g.cellW - 2, y + g.cellH - 2);
        const auto& at = content.pointer;
        const bool lit = !draggedItem && at && at->x >= cell.left && at->x < cell.right && at->y >= cell.top && at->y < cell.bottom && at->y >= g.top;
        const D2D1_RECT_F hit = D2D1::RectF(x, std::max(y, g.top), x + g.cellW, std::min(y + g.cellH, bottom));
        if (k == shown.size()) {
            PaintAddCell(c, t, icon, content.states.Of(c, L"shelf-add", lit));
            hits.push_back({hit, L"shelf-add"});
            break;
        }
        const ShelfItem& it = (*world.shelf)[shown[k]];
        if (draggedItem && k == fromIdx) { // lifted: it rides the pointer, its cell left as the gap
            hits.push_back({hit, L"shelf:" + it.path});
            continue;
        }
        const kit::State cs = content.states.Of(c, L"cell:" + it.path, lit);
        if (ShelfPathEqual(content.selectedPath, it.path))
            c.Fill(cell, organize::Skin::selectionRadius, organize::SelectionFill(t));
        else if (cs.hover > 0.005f)
            c.Fill(cell, organize::Skin::selectionRadius, organize::FeedbackFill(t, cs));
        PaintShelfIcon(c, t, it, icon);
        if (g.names)
        c.Text(it.name, D2D1::RectF(x + 2, icon.bottom + organize::Skin::nameLead, x + g.cellW - 2, icon.bottom + kNameH), organize::Skin::nameType, t.text,
               DWRITE_FONT_WEIGHT_NORMAL, 1);
        else if (lit)
            tip = &it.name, tipCell = cell;
        hits.push_back({hit, L"shelf:" + it.path});
    }
    c.Unclip();
    const float total = std::ceil(float(shown.size() + 1) / float(g.cols)) * g.cellH;
    const float view = bottom - g.top;
    if (total > view + 0.5f) {
        const float h = std::max(14.f, view * view / total);
        const float top = g.top + (view - h) * std::clamp(content.scroll / (total - view), 0.f, 1.f);
        c.Fill(D2D1::RectF(fw - 8, top, fw - 5, top + h), 1.5f, WidgetAlpha(t.subtext, 0.66f));
    }
    KeepSliding(c, content, moving);
    if (draggedItem && content.dragAt)
        PaintLiftedShelfIcon(c, t, g, *draggedItem, *content.dragAt);
    if (const float dh = content.states.Hover(c, L"drop", content.dropHover); dh > 0.005f)
        kit::DropTarget(c, t, D2D1::RectF(2, 2, fw - 2, fh - 2), kWidgetRadius - 2, dh);
    if (tip)
        PaintNameTip(c, t, *tip, tipCell, fw);
}

bool ShelfDoubleClick(std::wstring_view previous, std::wstring_view current, DWORD first, DWORD now, POINT start, POINT end)
{
    return first && !current.empty() && now - first <= GetDoubleClickTime() && ShelfPathEqual(previous, current) &&
           std::abs(end.x - start.x) <= GetSystemMetrics(SM_CXDOUBLECLK) / 2 &&
           std::abs(end.y - start.y) <= GetSystemMetrics(SM_CYDOUBLECLK) / 2;
}

bool ShelfPathEqual(std::wstring_view a, std::wstring_view b)
{
    return !a.empty() && a.size() == b.size() && CompareStringOrdinal(a.data(), int(a.size()), b.data(), int(b.size()), TRUE) == CSTR_EQUAL;
}

namespace {

// Explicit drops outrank automatic collection. Filters and scrolling never affect ownership.
int ShelfClaim(WidgetKind kind, const WidgetContent& c, const ShelfItem& it)
{
    if (std::ranges::any_of(c.hidden, [&](const auto& h) { return ShelfPathEqual(h, it.path); }))
        return 0;
    if (std::ranges::any_of(c.pins, [&](const ShelfPin& pin) { return ShelfPathEqual(pin.path, it.path); }))
        return 3;
    // A locked box takes its own kind ahead of the general boxes, and nothing else ever.
    if (c.filterLocked)
        return kind == WidgetKind::DeskFiles && c.autoCollect && InFilter(it, c.text) ? 2 : 0;
    return c.autoCollect && !it.pinned && ((kind == WidgetKind::DeskApps) == (it.kind == ShelfKind::App)) ? 1 : 0;
}

} // namespace

void AssignShelfItems(const std::vector<ShelfGroup>& groups, const std::vector<ShelfItem>& items)
{
    for (const auto& group : groups)
        group.content->members.emplace();
    for (size_t i = 0; i < items.size(); ++i) {
        int best = 0;
        WidgetContent* owner = nullptr;
        for (const auto& g : groups) {
            const int rank = ShelfClaim(g.kind, *g.content, items[i]);
            if (rank > best) {
                owner = g.content;
                best = rank;
            }
        }
        if (owner)
            owner->members->push_back(i);
    }
}

void ReleaseFromShelves(const std::vector<ShelfGroup>& groups, std::wstring_view path, bool desktop)
{
    for (const auto& g : groups)
        ShelfRemoveItem(*g.content, path, desktop && g.content->autoCollect, 4096);
}

bool MoveToShelf(const std::vector<ShelfGroup>& groups, ShelfGroup target, const std::vector<ShelfPin>& pins, size_t limit)
{
    WidgetContent& dst = *target.content;
    std::vector<std::wstring> front;
    for (const auto& pin : pins) {
        const auto same = [&](const auto& p) { return ShelfPathEqual(p, pin.path); };
        if (pin.path.empty() || pin.path.size() >= 32768 || std::ranges::any_of(front, same))
            continue;
        const bool exists = std::ranges::any_of(dst.pins, [&](const ShelfPin& p) { return same(p.path); });
        if (!exists && dst.pins.size() >= limit)
            continue; // never remove from the source until the destination accepts it
        ShelfAddPaths(target.kind, dst, {pin.path}, limit);
        if (!pin.name.empty())
            for (auto& p : dst.pins)
                if (same(p.path))
                    p.name = pin.name;
        for (const auto& g : groups)
            if (g.content != &dst)
                ShelfRemoveItem(*g.content, pin.path, false, limit);
        std::erase_if(dst.order, same);
        front.push_back(pin.path);
    }
    if (front.empty())
        return false;
    dst.order.insert(dst.order.begin(), front.begin(), front.end());
    if (dst.order.size() > 2 * limit)
        dst.order.resize(2 * limit);
    dst.scroll = 0;
    return true;
}

std::vector<size_t> ShelfVisibleItems(WidgetKind kind, const WidgetContent& content, const std::vector<ShelfItem>& shelf)
{
    std::vector<size_t> out;
    if (content.members) {
        for (const size_t i : *content.members)
            if (i < shelf.size() && (kind == WidgetKind::DeskApps || InFilter(shelf[i], content.text)))
                out.push_back(i);
    } else {
        // A standalone face has no other groups competing for its desktop items.
        for (size_t i = 0; i < shelf.size(); ++i)
            if (ShelfClaim(kind, content, shelf[i]) && (kind == WidgetKind::DeskApps || InFilter(shelf[i], content.text)))
                out.push_back(i);
    }
    if (!content.order.empty()) {
        auto rankOf = [&](const std::wstring& path) -> size_t {
            for (size_t idx = 0; idx < content.order.size(); ++idx)
                if (ShelfPathEqual(content.order[idx], path))
                    return idx;
            return SIZE_MAX;
        };
        std::ranges::stable_sort(out, [&](size_t a, size_t b) { return rankOf(shelf[a].path) < rankOf(shelf[b].path); });
    }
    return out;
}

int ShelfSlotAt(WidgetKind kind, WidgetSize size, const WidgetContent& content, size_t shownCount, D2D1_POINT_2F pt)
{
    if (shownCount == 0)
        return -1;
    const ShelfGrid g = GridOf(kind, size, content.hideNames, WidgetWidth(size), WidgetHeight(size));
    const int col = std::clamp(int(std::floor((pt.x - kPad) / g.cellW)), 0, g.cols - 1);
    const int row = std::max(0, int(std::floor((pt.y + content.scroll - g.top) / g.cellH)));
    return std::clamp(row * g.cols + col, 0, int(shownCount) - 1);
}

int ShelfDragEdge(WidgetKind kind, WidgetSize size, const WidgetContent& content, D2D1_POINT_2F pt)
{
    const ShelfGrid g = GridOf(kind, size, content.hideNames, WidgetWidth(size), WidgetHeight(size));
    const float rim = std::min(18.f, g.cellH * 0.3f);
    return pt.y < g.top + rim ? -1 : pt.y > g.Bottom() - rim ? 1 : 0;
}

float ShelfPageHeight(WidgetKind kind, WidgetSize size, bool hideNames)
{
    const ShelfGrid g = GridOf(kind, size, hideNames, WidgetWidth(size), WidgetHeight(size));
    return float(g.rows) * g.cellH;
}

void ShelfReorder(std::vector<std::wstring>& order, const std::vector<std::wstring>& visiblePaths, size_t fromIdx, size_t toIdx, size_t maxEntries)
{
    if (fromIdx >= visiblePaths.size() || toIdx >= visiblePaths.size() || fromIdx == toIdx)
        return;
    std::vector<std::wstring> reordered = visiblePaths;
    std::wstring moved = std::move(reordered[fromIdx]);
    reordered.erase(reordered.begin() + ptrdiff_t(fromIdx));
    reordered.insert(reordered.begin() + ptrdiff_t(toIdx), std::move(moved));
    std::vector<std::wstring> merged;
    merged.reserve(std::min(maxEntries, reordered.size() + order.size()));
    auto appendUnique = [&](const std::wstring& p) {
        if (merged.size() < maxEntries && !p.empty() && std::ranges::none_of(merged, [&](const std::wstring& e) { return ShelfPathEqual(e, p); }))
            merged.push_back(p);
    };
    for (const std::wstring& p : reordered)
        appendUnique(p);
    for (const std::wstring& p : order)
        if (std::ranges::none_of(visiblePaths, [&](const std::wstring& v) { return ShelfPathEqual(v, p); }))
            appendUnique(p);
    order = std::move(merged);
}

void ShelfRemoveItem(WidgetContent& content, std::wstring_view path, bool isDesktopItem, size_t maxEntries)
{
    std::erase_if(content.pins, [&](const ShelfPin& pin) { return ShelfPathEqual(pin.path, path); });
    std::erase_if(content.order, [&](const std::wstring& o) { return ShelfPathEqual(o, path); });
    if (isDesktopItem && !path.empty() && content.hidden.size() < maxEntries &&
        std::ranges::none_of(content.hidden, [&](const std::wstring& h) { return ShelfPathEqual(h, path); }))
        content.hidden.emplace_back(path);
}

bool ShelfAddPaths(WidgetKind kind, WidgetContent& content, const std::vector<std::wstring>& paths, size_t maxEntries)
{
    bool changed = false;
    for (const std::wstring& path : paths) {
        if (path.empty() || path.size() >= 32768)
            continue;
        if (std::erase_if(content.hidden, [&](const std::wstring& h) { return ShelfPathEqual(h, path); }) > 0)
            changed = true;
        if (content.pins.size() < maxEntries && std::ranges::none_of(content.pins, [&](const ShelfPin& pin) { return ShelfPathEqual(pin.path, path); })) {
            content.pins.push_back({path, {}});
            changed = true;
        }
        if (kind == WidgetKind::DeskFiles && !content.text.empty()) {
            const DWORD attrs = GetFileAttributesW(path.c_str());
            const bool isDir = attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
            const size_t slash = path.find_last_of(L"\\/");
            const std::wstring file = slash == std::wstring::npos ? path : path.substr(slash + 1);
            const ShelfItem tmp{L"", path, true, ShelfKindOf(file, isDir)};
            if (!InFilter(tmp, content.text)) {
                content.text.clear();
                changed = true;
            }
        }
    }
    return changed;
}

float ShelfScrollMax(WidgetKind kind, WidgetSize size, const WidgetContent& content, const WidgetWorld& world)
{
    const ShelfGrid g = GridOf(kind, size, content.hideNames, WidgetWidth(size), WidgetHeight(size));
    const size_t n = ShelfShown(kind, content, world).size() + 1; // and the cell that adds
    const float rows = std::ceil(float(n) / float(g.cols));
    return std::max(0.f, (rows - float(g.rows)) * g.cellH);
}

float ShelfRowHeight(WidgetKind kind, WidgetSize size, bool hideNames) { return GridOf(kind, size, hideNames, WidgetWidth(size), WidgetHeight(size)).cellH; }

} // namespace to
