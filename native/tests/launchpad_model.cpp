#include "shell/launchpad_order.h"
#include "ui/launchpad_model.h"
#include "ui/launchpad_page_ids.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace atrium;

namespace {

TEST(LaunchpadModelTest, GridLayout)
{
    const auto large = ComputeLaunchpadGrid(1920.0f, 1080.0f);
    EXPECT_TRUE(large.cols == 7 && large.rows == 5 && large.perPage == 35) << "1920x1080 uses 7x5 grid";
    EXPECT_NEAR(large.iconDip, 64.0f, 0.01f) << "large grid uses 64 DIP icons";
    EXPECT_NEAR(large.gridLeft * 2.0f + large.cellW * 7.0f, 1920.0f, 0.01f) << "large grid is horizontally centered";
    EXPECT_NEAR((large.gridTop - 126.0f) * 2.0f + large.cellH * 5.0f, 1080.0f - 126.0f - 64.0f, 0.01f)
        << "large grid is vertically centered between top and bottom reserves";

    const auto full = ComputeLaunchpadGrid(1920.0f, 1080.0f, true);
    EXPECT_TRUE(full.cols == 7 && full.rows == 5 && full.gridTop >= 154.0f) << "fullscreen grid respects 154 DIP top reserve";

    const auto boundary = ComputeLaunchpadGrid(1200.0f, 720.0f);
    EXPECT_TRUE(boundary.cols == 7 && boundary.rows == 5) << "1200x720 boundary uses 7x5 grid";
    EXPECT_NEAR(boundary.iconDip, 64.0f, 0.01f) << "1200x720 boundary uses 7x5 grid";

    const auto medium = ComputeLaunchpadGrid(1024.0f, 600.0f);
    EXPECT_TRUE(medium.cols == 6 && medium.rows == 4 && medium.perPage == 24) << "1024x600 uses 6x4 grid";
    EXPECT_NEAR(medium.iconDip, 56.0f, 0.01f) << "medium grid uses 56 DIP icons";
    EXPECT_NEAR(medium.gridLeft * 2.0f + medium.cellW * 6.0f, 1024.0f, 0.01f) << "medium grid is horizontally centered";

    const auto compact = ComputeLaunchpadGrid(800.0f, 480.0f);
    EXPECT_TRUE(compact.cols == 5 && compact.rows == 4 && compact.perPage == 20) << "800x480 uses 5x4 grid";
    EXPECT_NEAR(compact.iconDip, 52.0f, 0.01f) << "compact grid uses 52 DIP icons";
    EXPECT_GE(compact.gridTop, 126.0f) << "compact grid respects top search and category bar reserve";
}

TEST(LaunchpadModelTest, DragEdgeHint)
{
    const auto idle = ComputeDragEdgeHint(false, true, 1, 3, 1, 225.0, 450);
    EXPECT_TRUE(!idle.showLeft && !idle.showRight && idle.activeEdge == 0) << "non-lifting hides edge hints";
    EXPECT_NEAR(idle.progress, 0.0f, 0.01f) << "non-lifting hides edge hints";

    const auto search = ComputeDragEdgeHint(true, false, 1, 3, -1, 225.0, 450);
    EXPECT_TRUE(!search.showLeft && !search.showRight && search.activeEdge == 0) << "non-arranging hides edge hints";
    EXPECT_NEAR(search.progress, 0.0f, 0.01f) << "non-arranging hides edge hints";

    const auto single = ComputeDragEdgeHint(true, true, 0, 1, 1, 225.0, 450);
    EXPECT_TRUE(!single.showLeft && !single.showRight && single.activeEdge == 0) << "single page shows no edge hints";
    EXPECT_NEAR(single.progress, 0.0f, 0.01f) << "single page shows no edge hints";

    const auto first = ComputeDragEdgeHint(true, true, 0, 3, -1, 225.0, 450);
    EXPECT_TRUE(!first.showLeft && first.showRight && first.activeEdge == 0) << "first page hides left arrow and ignores left edge dwell";
    EXPECT_NEAR(first.progress, 0.0f, 0.01f) << "first page hides left arrow and ignores left edge dwell";

    const auto firstRight = ComputeDragEdgeHint(true, true, 0, 3, 1, 225.0, 450);
    EXPECT_TRUE(!firstRight.showLeft && firstRight.showRight && firstRight.activeEdge == 1) << "first page right dwell computes 0.5 progress at half edgeMs";
    EXPECT_NEAR(firstRight.progress, 0.5f, 0.01f) << "first page right dwell computes 0.5 progress at half edgeMs";

    const auto middleNeg = ComputeDragEdgeHint(true, true, 1, 3, -1, -20.0, 450);
    EXPECT_TRUE(middleNeg.showLeft && middleNeg.showRight && middleNeg.activeEdge == -1) << "middle page shows both arrows and clamps negative elapsedMs to 0";
    EXPECT_NEAR(middleNeg.progress, 0.0f, 0.01f) << "middle page shows both arrows and clamps negative elapsedMs to 0";

    const auto middleOver = ComputeDragEdgeHint(true, true, 1, 3, 1, 900.0, 450);
    EXPECT_EQ(middleOver.activeEdge, 1) << "dwell progress clamps to 1.0";
    EXPECT_NEAR(middleOver.progress, 1.0f, 0.01f) << "dwell progress clamps to 1.0";

    const auto last = ComputeDragEdgeHint(true, true, 2, 3, 1, 225.0, 450);
    EXPECT_TRUE(last.showLeft && !last.showRight && last.activeEdge == 0) << "last page hides right arrow and ignores right edge dwell";
    EXPECT_NEAR(last.progress, 0.0f, 0.01f) << "last page hides right arrow and ignores right edge dwell";
}

TEST(LaunchpadModelTest, Paging)
{
    EXPECT_EQ(PageCount(0, 35), 0) << "0 items yields 0 pages";
    EXPECT_EQ(PageCount(10, 0), 0) << "non-positive perPage yields 0 pages";
    EXPECT_EQ(PageCount(35, 35), 1) << "exact page size yields 1 page";
    EXPECT_EQ(PageCount(36, 35), 2) << "overflow by 1 yields 2 pages";

    const auto s0 = PageSlice(40, 0, 35);
    EXPECT_TRUE(s0.begin == 0 && s0.end == 35) << "first slice covers [0, 35)";
    const auto s1 = PageSlice(40, 1, 35);
    EXPECT_TRUE(s1.begin == 35 && s1.end == 40) << "second slice covers [35, 40)";
    const auto sBad = PageSlice(40, 2, 35);
    EXPECT_TRUE(sBad.begin == 0 && sBad.end == 0) << "out-of-range page yields empty slice";
    const auto sNeg = PageSlice(40, -1, 35);
    EXPECT_TRUE(sNeg.begin == 0 && sNeg.end == 0) << "negative page yields empty slice";
}

TEST(LaunchpadModelTest, MoveSelection)
{
    int page = 0;
    EXPECT_TRUE(MoveSelection(-1, 1, 0, 0, 7, 5, page) == -1 && page == 0) << "empty list has no selection";

    page = 1;
    EXPECT_EQ(MoveSelection(-1, 1, 0, 50, 7, 5, page), 35) << "forward arrow from none selects first item of page";
    EXPECT_EQ(MoveSelection(-1, -1, 0, 50, 7, 5, page), 49) << "backward arrow from none selects last item of page";

    page = 0;
    EXPECT_TRUE(MoveSelection(0, 1, 0, 50, 7, 5, page) == 1 && page == 0) << "move right within row";
    EXPECT_TRUE(MoveSelection(1, 0, 1, 50, 7, 5, page) == 8 && page == 0) << "move down within page";
    EXPECT_TRUE(MoveSelection(0, -1, 0, 50, 7, 5, page) == 0 && page == 0) << "left edge on first page clamps";

    // Cross page boundary: col 6 row 1 (index 13) -> next page col 0 row 1 (35 + 7 = 42)
    EXPECT_TRUE(MoveSelection(13, 1, 0, 50, 7, 5, page) == 42 && page == 1) << "right past last col advances to next page";
    // Cross back: col 0 row 1 on page 1 (index 42) -> prev page col 6 row 1 (index 13)
    EXPECT_TRUE(MoveSelection(42, -1, 0, 50, 7, 5, page) == 13 && page == 0) << "left past first col returns to previous page";
    // Clamp on partial last page
    page = 1;
    EXPECT_TRUE(MoveSelection(48, 0, 1, 50, 7, 5, page) == 49 && page == 1) << "moving down on partial last page clamps to last item";
}

TEST(LaunchpadModelTest, SelectionOnPage)
{
    EXPECT_EQ(SelectionOnPage(3, 50, 1, 35), -1) << "paging forward clears selection on the old page";
    EXPECT_EQ(SelectionOnPage(42, 50, 0, 35), -1) << "paging backward clears selection on the old page";
    EXPECT_EQ(SelectionOnPage(-1, 50, 1, 35), -1) << "paging without a selection keeps it empty";
    EXPECT_EQ(SelectionOnPage(49, 50, 1, 35), 49) << "last tile on a partial page stays selected";

    int page = 0;
    const int sel = MoveSelection(13, 1, 0, 50, 7, 5, page);
    EXPECT_TRUE(page == 1 && SelectionOnPage(sel, 50, page, 35) == 42) << "arrow navigation preserves selection on the destination page";
    const int back = MoveSelection(sel, -1, 0, 50, 7, 5, page);
    EXPECT_TRUE(page == 0 && SelectionOnPage(back, 50, page, 35) == 13) << "backward arrow navigation preserves selection on the destination page";

    page = 1;
    const int cleared = SelectionOnPage(3, 50, page, 35);
    EXPECT_EQ(MoveSelection(cleared, 1, 0, 50, 7, 5, page), 35) << "arrow after paging selects a tile on the visible page";
}

TEST(LaunchpadModelTest, SettlePageDrag)
{
    EXPECT_EQ(SettlePageDrag(0, 0, -0.5f, -2.0f), 0) << "empty page count settles to 0";
    EXPECT_EQ(SettlePageDrag(1, 3, -0.20f, 0.0f), 1) << "small left drag snaps back";
    EXPECT_EQ(SettlePageDrag(1, 3, 0.25f, 0.0f), 1) << "exactly 25% drag snaps back";
    EXPECT_EQ(SettlePageDrag(1, 3, -0.26f, 0.0f), 2) << "left drag over 25% advances page";
    EXPECT_EQ(SettlePageDrag(1, 3, 0.30f, 0.0f), 0) << "right drag over 25% goes to previous page";
    EXPECT_EQ(SettlePageDrag(1, 3, -0.05f, -1.5f), 2) << "fast left fling advances page";
    EXPECT_EQ(SettlePageDrag(1, 3, 0.05f, 1.5f), 0) << "fast right fling goes to previous page";
    EXPECT_EQ(SettlePageDrag(0, 3, 0.8f, 2.0f), 0) << "clamps at first page";
    EXPECT_EQ(SettlePageDrag(2, 3, -0.8f, -2.0f), 2) << "clamps at last page";
}

TEST(LaunchpadModelTest, TileMutations)
{
    std::vector<LaunchpadTile> tiles = {
        {L"app.a", L"A", false, {}},
        {L"app.b", L"B", false, {}},
        {L"app.c", L"C", false, {}},
        {L"app.d", L"D", false, {}},
    };

    EXPECT_FALSE(ReorderTiles(tiles, 1, 1)) << "no-op reorder returns false";
    EXPECT_FALSE(ReorderTiles(tiles, 0, 4)) << "out-of-range reorder returns false";
    EXPECT_TRUE(ReorderTiles(tiles, 0, 2)) << "forward reorder succeeds";
    ASSERT_EQ(tiles.size(), 4u);
    EXPECT_TRUE(tiles[0].id == L"app.b" && tiles[1].id == L"app.c" && tiles[2].id == L"app.a" && tiles[3].id == L"app.d")
        << "forward reorder places item at target index";
    EXPECT_TRUE(ReorderTiles(tiles, 3, 1)) << "backward reorder succeeds";
    EXPECT_TRUE(tiles[1].id == L"app.d" && tiles[2].id == L"app.c") << "backward reorder shifts intermediate items";

    // Merge app.b (0) onto app.d (1) -> creates folder at index 0 after erasing 0
    EXPECT_TRUE(MergeIntoFolder(tiles, 0, 1, L"folder.1", L"New folder")) << "merging two apps creates a folder";
    ASSERT_EQ(tiles.size(), 3u) << "tile count decreases by 1 after merge";
    EXPECT_TRUE(tiles[0].folder && tiles[0].id == L"folder.1" && tiles[0].name == L"New folder") << "created folder has expected id and name";
    ASSERT_EQ(tiles[0].appIds.size(), 2u) << "created folder contains target then dragged app";
    EXPECT_TRUE(tiles[0].appIds[0] == L"app.d" && tiles[0].appIds[1] == L"app.b") << "created folder contains target then dragged app";

    // Merge app.a (2) into existing folder (0)
    EXPECT_TRUE(MergeIntoFolder(tiles, 2, 0, L"ignored", L"ignored")) << "merging app into existing folder succeeds";
    ASSERT_TRUE(tiles.size() == 2 && tiles[0].appIds.size() == 3) << "app is appended to existing folder";
    EXPECT_EQ(tiles[0].appIds[2], L"app.a") << "app is appended to existing folder";

    // Cannot merge a folder into another tile
    EXPECT_FALSE(MergeIntoFolder(tiles, 0, 1, L"f2", L"F2")) << "merging a folder is rejected";

    // Remove middle app from folder (still 2 apps -> remains folder)
    EXPECT_TRUE(RemoveFromFolder(tiles, 0, 1)) << "removing one of three apps succeeds";
    EXPECT_TRUE(tiles[0].folder && tiles[0].appIds.size() == 2) << "folder with 2 apps remains a folder";

    // Remove another app -> dissolves back into single app tile
    EXPECT_TRUE(RemoveFromFolder(tiles, 0, 0)) << "removing down to 1 app succeeds";
    EXPECT_TRUE(!tiles[0].folder && tiles[0].id == L"app.a" && tiles[0].appIds.empty()) << "folder with 1 remaining app dissolves into single app tile";
    EXPECT_FALSE(RemoveFromFolder(tiles, 0, 0)) << "cannot remove from non-folder tile";
}

TEST(LaunchpadModelTest, ExpandLaunchpadPageIds)
{
    const std::vector<CatalogApp> shown{
        {.name = L"Chrome", .id = L"Chrome"},
        {.name = L"Microsoft apps", .id = L"#microsoft"},
        {.name = L"System apps", .id = L"#system"},
    };
    const std::vector<CatalogApp> microsoft{
        {.name = L"Edge", .id = L"MSEdge"},
        {.name = L"Notepad", .id = L"Notepad"},
    };
    const std::vector<CatalogApp> system{
        {.name = L"Taskmgr", .id = L"Taskmgr"},
    };
    const auto ids = ExpandLaunchpadPageIds(shown, system, 0, 10, L"#system", microsoft, L"#microsoft");
    ASSERT_EQ(ids.size(), 4u) << "ExpandLaunchpadPageIds expands both #microsoft and #system folders";
    EXPECT_TRUE(ids[0] == L"Chrome" && ids[1] == L"MSEdge" && ids[2] == L"Notepad" && ids[3] == L"Taskmgr")
        << "ExpandLaunchpadPageIds expands both #microsoft and #system folders";

    const std::vector<CatalogApp> custom{
        {.name = L"A1", .id = L"App1"},
        {.name = L"A2", .id = L"App2"},
    };
    const std::vector<CatalogApp> shownWithCustom{
        {.name = L"Tools", .id = L"folder:1"},
        {.name = L"Microsoft apps", .id = L"#microsoft"},
    };
    const auto expanded = ExpandLaunchpadPageIds(shownWithCustom, 0, 10, [&](std::wstring_view id) -> const std::vector<CatalogApp>* {
        if (id == L"folder:1")
            return &custom;
        if (id == L"#microsoft")
            return &microsoft;
        return nullptr;
    });
    ASSERT_EQ(expanded.size(), 4u) << "ExpandLaunchpadPageIds expands custom folder:<n> entries";
    EXPECT_TRUE(expanded[0] == L"App1" && expanded[1] == L"App2" && expanded[2] == L"MSEdge") << "ExpandLaunchpadPageIds expands custom folder:<n> entries";
}

TEST(LaunchpadModelTest, LaunchpadLayoutJson)
{
    LaunchpadLayout legacy;
    EXPECT_TRUE(ParseLaunchpadLayoutJson(LR"({"order":["A","B","#system"]})", legacy)) << "parses legacy order-only launchpad.json";
    EXPECT_TRUE(legacy.order.size() == 3 && legacy.folders.empty() && legacy.hidden.empty()) << "legacy json leaves folders and hidden empty";

    LaunchpadLayout l;
    l.order = {L"folder:1", L"App3", L"AppHidden", L"App3"};
    l.folders = {
        {L"folder:1", L"Work", {L"App1", L"App2", L"AppHidden", L"folder:2", L"App1"}},
        {L"folder:2", L"DupOnly", {L"App2"}},
    };
    l.hidden = {L"AppHidden", L"", L"AppHidden"};
    l.Clamp();
    ASSERT_EQ(l.hidden.size(), 1u) << "Clamp deduplicates and strips empty hidden entries";
    EXPECT_EQ(l.hidden[0], L"AppHidden") << "Clamp deduplicates and strips empty hidden entries";
    ASSERT_TRUE(l.folders.size() == 1 && l.folders[0].apps.size() == 2)
        << "Clamp strips hidden/invalid/duplicate apps across folders and drops emptied folders";
    EXPECT_TRUE(l.folders[0].apps[0] == L"App1" && l.folders[0].apps[1] == L"App2")
        << "Clamp strips hidden/invalid/duplicate apps across folders and drops emptied folders";
    ASSERT_EQ(l.order.size(), 2u) << "Clamp strips hidden and duplicate root order entries";
    EXPECT_TRUE(l.order[0] == L"folder:1" && l.order[1] == L"App3") << "Clamp strips hidden and duplicate root order entries";
    EXPECT_EQ(l.NewFolderId(), L"folder:2") << "NewFolderId increments beyond highest existing folder id";

    const std::wstring json = SerializeLaunchpadLayoutJson(l);
    LaunchpadLayout parsed;
    EXPECT_TRUE(ParseLaunchpadLayoutJson(json, parsed)) << "serialized LaunchpadLayout parses cleanly";
    ASSERT_TRUE(parsed.order == l.order && parsed.hidden == l.hidden && parsed.folders.size() == 1) << "LaunchpadLayout survives JSON round trip";
    EXPECT_TRUE(parsed.folders[0].id == L"folder:1" && parsed.folders[0].name == L"Work" && parsed.folders[0].apps == l.folders[0].apps)
        << "LaunchpadLayout survives JSON round trip";

    LaunchpadLayout builtIn;
    builtIn.folders = {
        {L"#system", L"", {L"Cmd", L"Regedit"}},
        {L"#microsoft", L"", {L"Edge"}},
        {L"#other", L"", {L"App1"}},
    };
    builtIn.Clamp();
    ASSERT_EQ(builtIn.folders.size(), 2u) << "Clamp keeps the arranged built-in folders and drops unknown # ids";
    EXPECT_TRUE(builtIn.folders[0].id == L"#system" && builtIn.folders[0].apps.size() == 2 && builtIn.folders[1].id == L"#microsoft")
        << "Clamp keeps the arranged built-in folders and drops unknown # ids";
    EXPECT_EQ(builtIn.NewFolderId(), L"folder:1") << "built-in folders do not take custom folder numbers";
}

} // namespace
