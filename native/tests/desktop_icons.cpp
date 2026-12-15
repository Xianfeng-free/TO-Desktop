#include "shell/desktop_icons.h"

#include <gtest/gtest.h>

#include <algorithm>

using namespace atrium;

namespace {

// A 1920 x 1080 display, cells of 100 x 100 from (10, 10): 19 columns of 10 rows.
IconGrid Grid() { return IconGrid{POINT{10, 10}, SIZE{100, 100}, RECT{0, 0, 1920, 1080}}; }

POINT Cell(int col, int row) { return POINT{10 + col * 100, 10 + row * 100}; }

// The first `n` icons, as the desktop fills them: column by column, top to bottom.
std::vector<POINT> Filled(int n)
{
    std::vector<POINT> icons;
    icons.reserve(size_t(n));
    for (int i = 0; i < n; ++i)
        icons.push_back(Cell(i / 10, i % 10));
    return icons;
}

POINT MovedTo(const std::vector<std::pair<size_t, POINT>>& moves, size_t index)
{
    const auto it = std::ranges::find(moves, index, &std::pair<size_t, POINT>::first);
    return it == moves.end() ? POINT{-1, -1} : it->second;
}

bool Same(POINT a, POINT b) { return a.x == b.x && a.y == b.y; }

} // namespace

TEST(DesktopIconsTest, FootprintIsTheBarsLargestExtent)
{
    const RECT monitor{0, 0, 1920, 1080};
    const RECT whole = BarFootprint(BarEdge::Bottom, monitor, 1.f, 60, 10, true, 1200);
    EXPECT_EQ(whole.left, 0);
    EXPECT_EQ(whole.right, 1920) << "a bar whose width follows its content may reach the whole edge";
    EXPECT_EQ(whole.top, 1080 - 80) << "margin, height and one more margin of air";
    EXPECT_EQ(whole.bottom, 1080);
    const RECT fixed = BarFootprint(BarEdge::Bottom, monitor, 1.5f, 60, 10, false, 800);
    EXPECT_EQ(fixed.left, 360);
    EXPECT_EQ(fixed.right, 1560) << "a fixed width, centred, in px";
    EXPECT_EQ(fixed.top, 1080 - 120);
    const RECT left = BarFootprint(BarEdge::Left, RECT{-1920, 0, 0, 1080}, 1.f, 60, 10, true, 1200);
    EXPECT_EQ(left.left, -1920);
    EXPECT_EQ(left.right, -1920 + 80) << "on the left edge, a column";
    EXPECT_EQ(left.top, 0);
    EXPECT_EQ(left.bottom, 1080);
}

TEST(DesktopIconsTest, GridComesFromTheIconsOnTheDisplay)
{
    IconGrid grid;
    EXPECT_FALSE(InferIconGrid({POINT{2500, 10}}, SIZE{100, 100}, RECT{0, 0, 1920, 1080}, grid)) << "no icon on this display";
    ASSERT_TRUE(InferIconGrid({Cell(3, 4), Cell(5, 2), POINT{2500, 10}}, SIZE{100, 100}, RECT{0, 0, 1920, 1080}, grid));
    EXPECT_EQ(grid.origin.x, 10);
    EXPECT_EQ(grid.origin.y, 10) << "stepped back by whole cells to the display's corner";
}

TEST(DesktopIconsTest, NothingMovesWithoutAnIconUnderTheBar)
{
    const RECT strip{0, 1000, 1920, 1080};
    EXPECT_TRUE(AvoidingPlaces(Filled(9), Grid(), strip).empty()) << "the first column's last cell is still free";
    EXPECT_TRUE(AvoidingPlaces({Cell(3, 0), Cell(18, 5)}, Grid(), strip).empty());
}

TEST(DesktopIconsTest, IconsUnderTheWholeStripMoveOnInOrder)
{
    // The bottom row is covered; 25 icons filled 2.5 columns of 10.
    const RECT strip{0, 1000, 1920, 1080};
    const auto icons = Filled(25);
    const auto moves = AvoidingPlaces(icons, Grid(), strip);
    ASSERT_FALSE(moves.empty());
    EXPECT_TRUE(Same(MovedTo(moves, 8), POINT{-1, -1})) << "icons before the first one under the bar stay";
    EXPECT_TRUE(Same(MovedTo(moves, 9), Cell(1, 0))) << "the first column's last icon opens the second";
    EXPECT_TRUE(Same(MovedTo(moves, 10), Cell(1, 1)));
    EXPECT_TRUE(Same(MovedTo(moves, 18), Cell(2, 0))) << "nine to a column now, the bottom cells left free";
    EXPECT_TRUE(Same(MovedTo(moves, 24), Cell(2, 6)));
    for (const auto& [i, p] : moves)
        EXPECT_LT(p.y, 1000) << "none left under the bar";
}

TEST(DesktopIconsTest, OnlyTheCoveredColumnsGiveWay)
{
    // A fixed-width bar over columns 9 and 10 only (x 900..1100).
    const RECT strip{900, 1000, 1100, 1080};
    auto icons = Filled(10);                // the first column, full
    icons.push_back(Cell(9, 9));            // the user's own: under the bar
    icons.push_back(Cell(11, 9));           // beside it, free
    icons.push_back(Cell(15, 3));           // far on
    const auto moves = AvoidingPlaces(icons, Grid(), strip);
    ASSERT_EQ(moves.size(), 1u) << "the first column's bottom cell is not covered: it stays";
    EXPECT_TRUE(Same(MovedTo(moves, 10), Cell(10, 0))) << "the covered icon takes the next free cell after its own";
}

TEST(DesktopIconsTest, PackedAroundTheBarAsAutoArrangeWould)
{
    // The desktop's sort order is not where they are: the third icon sorts first.
    const RECT strip{0, 1000, 1920, 1080};
    auto icons = Filled(12);
    std::vector<size_t> order{2, 0, 1};
    for (size_t i = 3; i < icons.size(); ++i)
        order.push_back(i);
    const auto moves = PackedPlaces(icons, order, Grid(), strip);
    EXPECT_TRUE(Same(MovedTo(moves, 2), Cell(0, 0))) << "in the sort order";
    EXPECT_TRUE(Same(MovedTo(moves, 0), Cell(0, 1)));
    EXPECT_TRUE(Same(MovedTo(moves, 1), Cell(0, 2)));
    EXPECT_TRUE(Same(MovedTo(moves, 3), POINT{-1, -1})) << "already where it belongs";
    EXPECT_TRUE(Same(MovedTo(moves, 9), Cell(1, 0))) << "nine to a column, the bottom row free";
    EXPECT_TRUE(Same(MovedTo(moves, 11), Cell(1, 2)));
    const auto gaps = PackedPlaces({Cell(0, 0), Cell(0, 5)}, {0, 1}, Grid(), strip);
    ASSERT_EQ(gaps.size(), 1u);
    EXPECT_TRUE(Same(gaps[0].second, Cell(0, 1))) << "gaps close, as auto arrange closes them";
}

TEST(DesktopIconsTest, NothingMovesWhenTheDesktopIsFull)
{
    const IconGrid grid{POINT{0, 0}, SIZE{100, 100}, RECT{0, 0, 200, 200}}; // 2 x 2 cells
    const RECT strip{0, 100, 200, 200};                                     // the lower row
    EXPECT_TRUE(AvoidingPlaces({{0, 0}, {0, 100}, {100, 0}, {100, 100}}, grid, strip).empty())
        << "two free cells for four icons: moving one would put two in a cell";
    const auto moves = AvoidingPlaces({{0, 0}, {0, 100}}, grid, strip);
    ASSERT_EQ(moves.size(), 1u);
    EXPECT_TRUE(Same(MovedTo(moves, 1), POINT{100, 0})) << "with room, it moves";
}
