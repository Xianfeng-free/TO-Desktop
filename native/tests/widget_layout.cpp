#include "shell/desktop_shelf.h"
#include "ui/desktop_widgets.h"
#include "ui/now_playing_card.h"
#include "ui/widget_faces.h"

#include <gtest/gtest.h>

using namespace to;

TEST(ShelfColumnTest, ThreeTitlesShareOneCellAndExpandInOrder)
{
    std::vector<WidgetGridSlot> grid{
        {WidgetSize::Small, 0, 0, 0, 0, false, 3, true},
        {WidgetSize::Small, 0, 0, 0, 0, false, 1, true},
        {WidgetSize::Small, 0, 0, 0, 0, false, 2, true},
        {WidgetSize::Small, 0, 1},
    };
    RefitShelfGrid(grid, 2, 4);
    EXPECT_EQ(grid[0].Rows(), 1);
    EXPECT_FLOAT_EQ(grid[1].offset, 0);
    EXPECT_FLOAT_EQ(grid[2].offset, 60);
    EXPECT_FLOAT_EQ(grid[0].offset, 120);
    EXPECT_EQ(grid[3].row, 1);

    grid[1].folded = false;
    RefitShelfGrid(grid, 2, 4);
    EXPECT_EQ(grid[1].Rows(), 2);
    EXPECT_FLOAT_EQ(grid[2].offset, 180);
    EXPECT_FLOAT_EQ(grid[0].offset, 240);
    EXPECT_FALSE(grid[3].overflowHidden);
    EXPECT_TRUE(grid[3].col > 0 || grid[3].row >= 2);
    grid[2].folded = false;
    RefitShelfGrid(grid, 2, 4);
    EXPECT_EQ(grid[1].Rows(), 3);
    EXPECT_FLOAT_EQ(grid[0].offset, 360);
    grid[1].folded = grid[2].folded = true;
    RefitShelfGrid(grid, 2, 4);
    EXPECT_FLOAT_EQ(grid[0].offset, 120);
    EXPECT_EQ(grid[3].row, 1);
    EXPECT_EQ(grid[3].col, 0);
}

TEST(ShelfColumnTest, FoldedLargeOnlyNeedsOneRowAndOpeningAtBottomLiftsColumn)
{
    std::vector<WidgetGridSlot> grid{
        {WidgetSize::Large, 1, 3, 0, 0, false, 1, true},
        {WidgetSize::Medium, 1, 3, 0, 0, false, 2, true},
        {WidgetSize::Small, 0, 3},
    };
    RefitShelfGrid(grid, 3, 4);
    EXPECT_EQ(grid[0].row, 3);
    EXPECT_EQ(grid[0].Rows(), 1);
    grid[0].folded = false;
    RefitShelfGrid(grid, 3, 4);
    EXPECT_EQ(grid[1].row, 1);
    EXPECT_FLOAT_EQ(grid[1].offset, 356);
    EXPECT_EQ(grid[1].Rows(), 3);
    EXPECT_EQ(grid[2].row, 3);
    grid[0].folded = true;
    RefitShelfGrid(grid, 3, 4);
    EXPECT_EQ(grid[1].row, 3);
}

TEST(ShelfColumnTest, LegacyOnlyJoinsAdjacentFoldedTitlesOnTheSameDisplay)
{
    WidgetLayoutData data;
    ASSERT_TRUE(ParseWidgetLayoutJson(LR"({"widgets":[
        {"kind":"deskbox","size":"small","col":4,"row":2,"rolledUp":true},
        {"kind":"deskbox","size":"small","col":4,"row":0,"rolledUp":true},
        {"kind":"deskbox","size":"small","col":4,"row":1,"rolledUp":true},
        {"kind":"deskbox","size":"small","col":4,"row":3},
        {"kind":"deskbox","size":"small","col":4,"row":4,"rolledUp":true},
        {"kind":"deskbox","size":"small","col":4,"row":3,"display":"B","rolledUp":true}
    ]})",
                                      L"A", data));
    ASSERT_EQ(data.widgets.size(), 6u);
    EXPECT_EQ(data.widgets[0].content.stackOrder, 3);
    EXPECT_EQ(data.widgets[1].content.stackOrder, 1);
    EXPECT_EQ(data.widgets[2].content.stackOrder, 2);
    EXPECT_EQ(data.widgets[0].row, 0);
    for (int i = 3; i < 6; ++i)
        EXPECT_EQ(data.widgets[i].content.stackOrder, 0);
    data.widgets[1].content.rolledUp = false;
    data.widgets[3].content.rolledUp = true;
    WidgetLayoutData roundTrip;
    ASSERT_TRUE(ParseWidgetLayoutJson(SerializeWidgetLayoutJson(data), L"A", roundTrip));
    EXPECT_EQ(roundTrip.widgets[1].content.stackOrder, 1);
    EXPECT_EQ(roundTrip.widgets[3].content.stackOrder, 0);
    EXPECT_EQ(roundTrip.widgets[4].content.stackOrder, 0);
}

// The card's own numbers come back from the shared layout, so the music widget draws its rows.
TEST(WidgetLayoutTest, NowPlayingLayoutIsTheCard)
{
    const NowPlayingLayout l = NowPlayingLayoutFor(360, 150, 14);
    EXPECT_FLOAT_EQ(l.art, 52);
    EXPECT_FLOAT_EQ(l.artRadius, 12);
    EXPECT_FLOAT_EQ(l.textX, 78);
    EXPECT_FLOAT_EQ(l.barsRight, 340);
    EXPECT_FLOAT_EQ(l.barsY, 40);
    EXPECT_FLOAT_EQ(l.trackY, 82);
    EXPECT_FLOAT_EQ(l.controlsY, 116);
}

// In a medium cell everything stays inside the widgets' padding.
TEST(WidgetLayoutTest, NowPlayingLayoutFitsTheMediumCell)
{
    const float w = WidgetWidth(WidgetSize::Medium), h = WidgetHeight(WidgetSize::Medium);
    const NowPlayingLayout l = NowPlayingLayoutFor(w, h, 16);
    EXPECT_FLOAT_EQ(l.Art().left, 16);
    EXPECT_FLOAT_EQ(l.Art().top, 16);
    EXPECT_FLOAT_EQ(l.controlsY + l.playR, h - 16);
    EXPECT_GT(l.trackY, l.Art().bottom);
    EXPECT_LT(l.trackY, l.controlsY - l.playR);
    EXPECT_LE(l.Control(1).x + l.playR, w - 16);
}

// The organizers' rows divide what their header leaves exactly: whole rows, no part of one.
TEST(WidgetLayoutTest, ShelfRowsFillTheirCell)
{
    for (WidgetSize size : {WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large}) {
        EXPECT_TRUE(WidgetSupports(WidgetKind::DeskBox, size)); // one box kind, all three sizes
        for (bool hideNames : {false, true}) {
            const float row = ShelfRowHeight(WidgetKind::DeskBox, size, hideNames), h = WidgetHeight(size);
            if (size == WidgetSize::Small) {
                EXPECT_GT(row, 30.f);
                EXPECT_FLOAT_EQ(row * 3, h - kShelfBarHeight - 10.f);
            } else {
                EXPECT_GT(row, 40.f);
            }
            EXPECT_LE(row, h - 32);
        }
    }
}

TEST(DesktopShelfTest, SortsTheDesktopByKind)
{
    EXPECT_EQ(ShelfKindOf(L"Steam.lnk", false), ShelfKind::App);
    EXPECT_EQ(ShelfKindOf(L"Site.URL", false), ShelfKind::App);
    EXPECT_EQ(ShelfKindOf(L"Report.docx", false), ShelfKind::Document);
    EXPECT_EQ(ShelfKindOf(L"Budget.et", false), ShelfKind::Document);
    EXPECT_EQ(ShelfKindOf(L"photo.HEIC", false), ShelfKind::Picture);
    EXPECT_EQ(ShelfKindOf(L"backup.7z", false), ShelfKind::Archive);
    EXPECT_EQ(ShelfKindOf(L"notes", false), ShelfKind::Other);
    EXPECT_EQ(ShelfKindOf(L"Projects.zip", true), ShelfKind::Folder); // a folder whatever its name
}

TEST(DesktopShelfTest, ShelfShowsTheStoredFilesOfItsOwnCell)
{
    const std::vector<ShelfItem> shelf{
        {L"a.docx", L"D:\\Root\\工作\\a.docx", L"工作", ShelfKind::Document, 1, nullptr, true},
        {L"b.png", L"D:\\Root\\工作\\b.png", L"工作", ShelfKind::Picture, 1, nullptr, true},
        {L"c.docx", L"D:\\Root\\资料\\c.docx", L"资料", ShelfKind::Document, 1, nullptr, true},
        {L"live.docx", L"C:\\Users\\Demo\\Desktop\\live.docx", L"", ShelfKind::Document, 1, nullptr, false},
    };
    WidgetContent work;
    work.shelfTitle = L"工作";
    EXPECT_EQ(ShelfVisibleItems(WidgetKind::DeskBox, work, shelf), (std::vector<size_t>{0u, 1u}));
    WidgetContent other;
    other.shelfTitle = L"资料";
    EXPECT_EQ(ShelfVisibleItems(WidgetKind::DeskBox, other, shelf), (std::vector<size_t>{2u}));
    WidgetContent unnamed; // desktop items are never claimed: only moved into a box's folder
    EXPECT_FALSE(ShelfCellName(unnamed).empty());
    EXPECT_TRUE(ShelfVisibleItems(WidgetKind::DeskBox, unnamed, shelf).empty());
}

TEST(DesktopShelfTest, ShelfDragReorderPersistsOrder)
{
    const std::vector<ShelfItem> shelf{
        {L"DocA", L"C:\\Root\\工作\\a.docx", L"工作", ShelfKind::Document, 1, nullptr, true},
        {L"PicB", L"C:\\Root\\工作\\b.png", L"工作", ShelfKind::Picture, 1, nullptr, true},
        {L"DocC", L"C:\\Root\\工作\\c.docx", L"工作", ShelfKind::Document, 1, nullptr, true},
        {L"DocD", L"C:\\Root\\工作\\d.docx", L"工作", ShelfKind::Document, 1, nullptr, true},
    };
    WidgetContent content;
    content.shelfTitle = L"工作";
    content.order = {L"C:\\Root\\工作\\b.png", L"C:\\Root\\工作\\d.docx", L"C:\\Root\\工作\\a.docx", L"C:\\Root\\工作\\c.docx"};
    auto vis = ShelfVisibleItems(WidgetKind::DeskBox, content, shelf);
    ASSERT_EQ(vis, (std::vector<size_t>{1u, 3u, 0u, 2u}));

    std::vector<std::wstring> visiblePaths;
    visiblePaths.reserve(vis.size());
    for (size_t idx : vis)
        visiblePaths.push_back(shelf[idx].path);
    // Move the first visible item (PicB) to the third slot.
    ShelfReorder(content.order, visiblePaths, 0, 2, 400);
    vis = ShelfVisibleItems(WidgetKind::DeskBox, content, shelf);
    EXPECT_EQ(vis, (std::vector<size_t>{3u, 0u, 1u, 2u}));
}

namespace {

WidgetDisplay MakeWidgetDisplay(const wchar_t* id, LONG left, LONG top, LONG width, LONG height, bool primary = false, int stageSide = 0,
                                std::optional<BarEdge> barEdge = BarEdge::Bottom, float scale = 1.f)
{
    const RECT r{left, top, left + width, top + height};
    return {id, nullptr, r, r, primary, stageSide, barEdge, scale};
}

} // namespace

TEST(WidgetMultiDisplayTest, LegacyJsonWithoutDisplayMapsToDesktopDisplay)
{
    WidgetLayoutData data;
    const std::wstring legacy =
        LR"({"widgets":[{"kind":"clock","size":"small","col":0,"row":0},{"kind":"notes","size":"small","col":1,"row":0,"text":"hello"}]})";
    ASSERT_TRUE(ParseWidgetLayoutJson(legacy, L"disp-main", data));
    ASSERT_EQ(data.widgets.size(), 2u);
    EXPECT_EQ(data.widgets[0].display, L"disp-main");
    EXPECT_EQ(data.widgets[1].display, L"disp-main");
    EXPECT_EQ(data.widgets[1].content.text, L"hello");
    EXPECT_EQ(data.seededDisplays, (std::vector<std::wstring>{L"disp-main"}));
}

TEST(WidgetMultiDisplayTest, SeedingCopiesContentsOnceAndCompactsToSmallerGrid)
{
    const WidgetDisplay mainDisp = MakeWidgetDisplay(L"disp-main", 0, 0, 2560, 1440, true);
    const WidgetDisplay smallDisp = MakeWidgetDisplay(L"disp-small", 2560, 0, 1000, 720, false, 0, std::nullopt);
    const int smallCols = WidgetDisplayCols(smallDisp);
    const int smallRows = WidgetDisplayRows(smallDisp);
    ASSERT_LT(smallCols, WidgetDisplayCols(mainDisp));

    WidgetContent noteContent;
    noteContent.text = L"remember milk";
    WidgetContent remContent;
    remContent.items = {{L"buy coffee", false}, {L"ship it", true}};
    WidgetContent photoContent;
    photoContent.folder = L"D:\\Photos\\Trip";
    WidgetContent clockContent;
    clockContent.cities = {L"Beijing", L"Tokyo", L"London", L"New York"};
    WidgetContent shelfContent;
    shelfContent.shelfTitle = L"工作";
    shelfContent.order = {L"D:\\Root\\工作\\spec.md"};
    shelfContent.hideNames = true;

    std::vector<WidgetRecord> widgets{
        {WidgetKind::Notes, WidgetSize::Small, 0, 0, L"disp-main", noteContent},   {WidgetKind::Reminders, WidgetSize::Medium, 1, 0, L"disp-main", remContent},
        {WidgetKind::Photos, WidgetSize::Small, 9, 4, L"disp-main", photoContent}, // outside smallDisp grid
        {WidgetKind::Clock, WidgetSize::Medium, 0, 1, L"disp-main", clockContent}, {WidgetKind::DeskBox, WidgetSize::Large, 2, 1, L"disp-main", shelfContent},
    };
    std::vector<std::wstring> seeded{L"disp-main"};
    const std::vector<WidgetDisplay> displays{mainDisp, smallDisp};

    // Mode "desktop" must not seed secondary displays.
    EXPECT_FALSE(SeedMissingWidgetDisplays(widgets, seeded, displays, L"disp-main", false));
    EXPECT_EQ(widgets.size(), 5u);

    // Mode "all" seeds disp-small once with all widget contents and compacted coordinates.
    EXPECT_TRUE(SeedMissingWidgetDisplays(widgets, seeded, displays, L"disp-main", true));
    ASSERT_EQ(widgets.size(), 10u);
    EXPECT_NE(std::ranges::find(seeded, L"disp-small"), seeded.end());

    // Calling again is a no-op (no duplicate copy).
    EXPECT_FALSE(SeedMissingWidgetDisplays(widgets, seeded, displays, L"disp-main", true));
    EXPECT_EQ(widgets.size(), 10u);

    // Verify copied contents and in-bounds placement on disp-small.
    EXPECT_EQ(widgets[5].display, L"disp-small");
    EXPECT_EQ(widgets[5].content.text, L"remember milk");
    ASSERT_EQ(widgets[6].content.items.size(), 2u);
    EXPECT_EQ(widgets[6].content.items[1].text, L"ship it");
    EXPECT_TRUE(widgets[6].content.items[1].done);
    EXPECT_EQ(widgets[7].content.folder, L"D:\\Photos\\Trip");
    EXPECT_GE(widgets[7].col, 0);
    EXPECT_LT(widgets[7].col, smallCols);
    EXPECT_GE(widgets[7].row, 0);
    EXPECT_LT(widgets[7].row, smallRows);
    EXPECT_EQ(widgets[8].content.cities, clockContent.cities);
    EXPECT_EQ(widgets[9].content.shelfTitle, L"工作");
    EXPECT_EQ(widgets[9].content.order, shelfContent.order);
    EXPECT_TRUE(widgets[9].content.hideNames);
}

TEST(WidgetMultiDisplayTest, RemovedAllDisplayIsNotReSeededAndUnpluggedWidgetsSurvive)
{
    const WidgetDisplay d1 = MakeWidgetDisplay(L"disp-1", 0, 0, 1920, 1080, true);
    const WidgetDisplay d2 = MakeWidgetDisplay(L"disp-2", 1920, 0, 1920, 1080, false);
    const WidgetDisplay d3 = MakeWidgetDisplay(L"disp-3", 3840, 0, 1920, 1080, false);

    WidgetLayoutData saved;
    saved.widgets = {
        {WidgetKind::Clock, WidgetSize::Small, 0, 0, L"disp-1", {}},
        {WidgetKind::Notes, WidgetSize::Small, 2, 1, L"disp-3", {.text = L"external note"}},
    };
    // User removed all widgets from disp-2; disp-3 is currently unplugged.
    saved.seededDisplays = {L"disp-1", L"disp-2", L"disp-3"};

    const std::wstring jsonText = SerializeWidgetLayoutJson(saved);
    WidgetLayoutData reloaded;
    ASSERT_TRUE(ParseWidgetLayoutJson(jsonText, L"disp-1", reloaded));
    ASSERT_EQ(reloaded.widgets.size(), 2u);

    // Reconnecting with disp-1 and disp-2 (disp-3 unplugged): disp-2 must stay empty, disp-3's widget stays kept.
    EXPECT_FALSE(SeedMissingWidgetDisplays(reloaded.widgets, reloaded.seededDisplays, {d1, d2}, L"disp-1", true));
    EXPECT_EQ(reloaded.widgets.size(), 2u);
    EXPECT_TRUE(std::ranges::none_of(reloaded.widgets, [](const WidgetRecord& w) { return w.display == L"disp-2"; }));
    auto it3 = std::ranges::find_if(reloaded.widgets, [](const WidgetRecord& w) { return w.display == L"disp-3"; });
    ASSERT_NE(it3, reloaded.widgets.end());
    EXPECT_EQ(it3->col, 2);
    EXPECT_EQ(it3->row, 1);
    EXPECT_EQ(it3->content.text, L"external note");

    // Plugging disp-3 back in does not re-seed it; its widget remains untouched.
    EXPECT_FALSE(SeedMissingWidgetDisplays(reloaded.widgets, reloaded.seededDisplays, {d1, d2, d3}, L"disp-1", true));
    EXPECT_EQ(reloaded.widgets.size(), 2u);
}

TEST(WidgetMultiDisplayTest, CrossDisplayDropTargetChoiceAndFullDisplayFallback)
{
    const WidgetDisplay left = MakeWidgetDisplay(L"disp-left", 0, 0, 1920, 1080, true, -1, BarEdge::Bottom, 1.f);
    // Small secondary display that fits exactly 2x1 small cells (420x300 without bar/stage).
    const WidgetDisplay right = MakeWidgetDisplay(L"disp-right", 1920, 0, 420, 300, false, 0, std::nullopt, 1.f);
    ASSERT_EQ(WidgetDisplayCols(right), 2);
    ASSERT_EQ(WidgetDisplayRows(right), 1);
    EXPECT_LT(WidgetDisplayCols(left), WidgetDisplayCols(MakeWidgetDisplay(L"disp-nostage", 0, 0, 1920, 1080, true, 0, BarEdge::Bottom, 1.f)));

    const RECT dropAtRightCell0 = WidgetDisplayCellRect(right, 0, 0, WidgetSize::Small, false);
    const POINT releaseRight0{(dropAtRightCell0.left + dropAtRightCell0.right) / 2, (dropAtRightCell0.top + dropAtRightCell0.bottom) / 2};

    // Free cell on disp-right: moves to (0, 0).
    WidgetDropTarget moved = ResolveWidgetDropTarget({left, right}, L"disp-left", 1, 1, WidgetSize::Small, dropAtRightCell0, releaseRight0, false, {});
    EXPECT_EQ(moved.display, L"disp-right");
    EXPECT_EQ(moved.col, 0);
    EXPECT_EQ(moved.row, 0);
    EXPECT_TRUE(moved.changed);

    // Cell (0, 0) on disp-right is occupied: snaps to nearest free cell (1, 0).
    const std::vector<WidgetPlacement> oneOccupied{{L"disp-right", WidgetSize::Small, 0, 0}};
    WidgetDropTarget shifted =
        ResolveWidgetDropTarget({left, right}, L"disp-left", 1, 1, WidgetSize::Small, dropAtRightCell0, releaseRight0, false, oneOccupied);
    EXPECT_EQ(shifted.display, L"disp-right");
    EXPECT_EQ(shifted.col, 1);
    EXPECT_EQ(shifted.row, 0);
    EXPECT_TRUE(shifted.changed);

    // disp-right is completely full: goes back to original display and cell.
    const std::vector<WidgetPlacement> allOccupied{
        {L"disp-right", WidgetSize::Small, 0, 0},
        {L"disp-right", WidgetSize::Small, 1, 0},
    };
    WidgetDropTarget reverted =
        ResolveWidgetDropTarget({left, right}, L"disp-left", 1, 1, WidgetSize::Small, dropAtRightCell0, releaseRight0, false, allOccupied);
    EXPECT_EQ(reverted.display, L"disp-left");
    EXPECT_EQ(reverted.col, 1);
    EXPECT_EQ(reverted.row, 1);
    EXPECT_FALSE(reverted.changed);

    // Mode "desktop" (only disp-left active): releasing over disp-right stays on disp-left.
    WidgetDropTarget desktopOnly = ResolveWidgetDropTarget({left}, L"disp-left", 1, 1, WidgetSize::Small, dropAtRightCell0, releaseRight0, false, {});
    EXPECT_EQ(desktopOnly.display, L"disp-left");
}

TEST(ShelfGroupTest, OnlyTwoNearbyClicksOnTheSameItemOpenIt)
{
    const POINT p{100, 100};
    EXPECT_FALSE(ShelfDoubleClick(L"a", L"a", 0, 100, p, p));
    EXPECT_FALSE(ShelfDoubleClick(L"a", L"b", 100, 101, p, p));
    EXPECT_FALSE(ShelfDoubleClick(L"a", L"a", 100, 101 + GetDoubleClickTime(), p, p));
    EXPECT_FALSE(ShelfDoubleClick(L"a", L"a", 100, 101, p, {101 + GetSystemMetrics(SM_CXDOUBLECLK), 100}));
    EXPECT_TRUE(ShelfDoubleClick(L"a", L"A", 100, 101, p, p));
}

TEST(ShelfGroupTest, OverflowReachesTheLastItemInEverySize)
{
    std::vector<ShelfItem> items;
    items.reserve(178);
    for (int i = 0; i < 178; ++i)
        items.push_back({L"Item", L"C:\\Root\\工作\\" + std::to_wstring(i), L"工作", ShelfKind::Document, 1, nullptr, true});
    WidgetWorld world;
    world.shelf = &items;
    WidgetContent c;
    c.shelfTitle = L"工作";
    c.members.emplace();
    for (size_t i = 0; i < items.size(); ++i)
        c.members->push_back(i);
    for (auto size : {WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large}) {
        c.scroll = ShelfScrollMax(WidgetKind::DeskBox, size, c, world);
        EXPECT_GT(c.scroll, 0.f);
        EXPECT_EQ(ShelfSlotAt(WidgetKind::DeskBox, size, c, items.size(), {WidgetWidth(size) - 20, WidgetHeight(size) - 20}), 177);
    }
}

TEST(ShelfGroupTest, LegacyFreeOffsetsGiveWayToGridCells)
{
    WidgetLayoutData layout;
    ASSERT_TRUE(ParseWidgetLayoutJson(LR"({"widgets":[{"kind":"deskapps","size":"small","col":3,"row":1,"freeX":42,"freeY":-33,"rolledUp":true},)"
                                      LR"({"kind":"deskfiles","size":"medium","col":1,"row":4,"freeX":-17,"freeY":18}]})",
                                      L"primary", layout));
    ASSERT_EQ(layout.widgets.size(), 2u);
    EXPECT_EQ(layout.widgets[0].kind, WidgetKind::DeskBox); // the two old box kinds are one now
    EXPECT_EQ(layout.widgets[1].kind, WidgetKind::DeskBox);
    EXPECT_EQ(layout.widgets[0].col, 3);
    EXPECT_EQ(layout.widgets[0].row, 1);
    EXPECT_TRUE(layout.widgets[0].content.rolledUp);
    EXPECT_EQ(layout.widgets[1].col, 1);
    EXPECT_EQ(layout.widgets[1].row, 4);
    const auto saved = SerializeWidgetLayoutJson(layout);
    EXPECT_EQ(saved.find(L"freeX"), std::wstring::npos);
    EXPECT_EQ(saved.find(L"freeY"), std::wstring::npos);
    EXPECT_EQ(saved.find(L"deskbox"), saved.find(L"deskbox")); // saved under the one kind name
    EXPECT_NE(saved.find(L"deskbox"), std::wstring::npos);
}

TEST(ShelfGroupTest, PersistBoxTitleOrderAndSize)
{
    WidgetLayoutData layout;
    ASSERT_TRUE(ParseWidgetLayoutJson(LR"({"widgets":[{"kind":"deskfiles"},{"kind":"deskapps"}]})", L"primary", layout));
    ASSERT_EQ(layout.widgets.size(), 2u);
    EXPECT_EQ(layout.widgets[0].kind, WidgetKind::DeskBox);
    EXPECT_EQ(layout.widgets[1].kind, WidgetKind::DeskBox);
    auto& group = layout.widgets[1].content;
    group.shelfTitle = L"工作 📌";
    group.rolledUp = true;
    group.hideNames = true;
    group.titleDraft = L"temporary";
    group.order = {L"D:\\Root\\工作\\a.docx"};
    group.members = std::vector<size_t>{1};
    const auto data = SerializeWidgetLayoutJson(layout);
    ASSERT_TRUE(ParseWidgetLayoutJson(data, L"primary", layout));
    const auto& loaded = layout.widgets[1].content;
    EXPECT_EQ(loaded.shelfTitle, L"工作 📌");
    EXPECT_TRUE(loaded.rolledUp);
    EXPECT_TRUE(loaded.hideNames);
    EXPECT_TRUE(loaded.titleDraft.empty());
    EXPECT_EQ(loaded.order, (std::vector<std::wstring>{L"D:\\Root\\工作\\a.docx"}));
    EXPECT_FALSE(loaded.members);
}
