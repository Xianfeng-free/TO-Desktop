#include "ui/quad_sampling.h"

#include <gtest/gtest.h>

#include <limits>

namespace {

TEST(GenieQuadTest, NeedsMultiSampleQuad)
{
    // 1:1 quad -> false
    {
        const D2D1_POINT_2F quad[4] = {{0.0f, 0.0f}, {100.0f, 0.0f}, {100.0f, 100.0f}, {0.0f, 100.0f}};
        EXPECT_FALSE(atrium::NeedsMultiSampleQuad(100.0f, 100.0f, quad)) << "1:1 quad must not require multi-sample";
    }

    // Bottom Dock vertical funnel neck -> true
    {
        const D2D1_POINT_2F quad[4] = {{0.0f, 0.0f}, {100.0f, 0.0f}, {60.0f, 10.0f}, {40.0f, 10.0f}};
        EXPECT_TRUE(atrium::NeedsMultiSampleQuad(100.0f, 100.0f, quad)) << "bottom dock vertical funnel neck must require multi-sample";
    }

    // Top Dock vertical funnel neck -> true
    {
        const D2D1_POINT_2F quad[4] = {{40.0f, 0.0f}, {60.0f, 0.0f}, {100.0f, 12.0f}, {0.0f, 12.0f}};
        EXPECT_TRUE(atrium::NeedsMultiSampleQuad(100.0f, 100.0f, quad)) << "top dock vertical funnel neck must require multi-sample";
    }

    // Left Dock horizontal funnel neck -> true
    {
        const D2D1_POINT_2F quad[4] = {{0.0f, 40.0f}, {12.0f, 0.0f}, {12.0f, 100.0f}, {0.0f, 60.0f}};
        EXPECT_TRUE(atrium::NeedsMultiSampleQuad(100.0f, 100.0f, quad)) << "left dock horizontal funnel neck must require multi-sample";
    }

    // Right Dock horizontal funnel neck -> true
    {
        const D2D1_POINT_2F quad[4] = {{0.0f, 0.0f}, {12.0f, 40.0f}, {12.0f, 60.0f}, {0.0f, 100.0f}};
        EXPECT_TRUE(atrium::NeedsMultiSampleQuad(100.0f, 100.0f, quad)) << "right dock horizontal funnel neck must require multi-sample";
    }

    // Trapezoidal quad with only ONE edge compressed >4:1 -> true
    {
        const D2D1_POINT_2F botEdgeCompressed[4] = {{0.0f, 0.0f}, {100.0f, 0.0f}, {60.0f, 100.0f}, {40.0f, 100.0f}};
        EXPECT_TRUE(atrium::NeedsMultiSampleQuad(100.0f, 100.0f, botEdgeCompressed)) << "single compressed horizontal edge >4:1 must require multi-sample";

        const D2D1_POINT_2F rightEdgeCompressed[4] = {{0.0f, 0.0f}, {100.0f, 40.0f}, {100.0f, 60.0f}, {0.0f, 100.0f}};
        EXPECT_TRUE(atrium::NeedsMultiSampleQuad(100.0f, 100.0f, rightEdgeCompressed)) << "single compressed vertical edge >4:1 must require multi-sample";
    }

    // Exact 4:1 boundary -> false; slightly above -> true
    {
        const D2D1_POINT_2F exact4[4] = {{0.0f, 0.0f}, {25.0f, 0.0f}, {25.0f, 25.0f}, {0.0f, 25.0f}};
        EXPECT_FALSE(atrium::NeedsMultiSampleQuad(100.0f, 100.0f, exact4)) << "exact 4:1 compression must not require multi-sample";
        EXPECT_TRUE(atrium::NeedsMultiSampleQuad(100.1f, 100.0f, exact4)) << "just over 4:1 compression must require multi-sample";
    }

    // Rotated 1:1 quad (100x100 rotated 45 deg: side length 100) -> false
    {
        constexpr float kDiag = 70.710678f;
        const D2D1_POINT_2F rotated[4] = {{kDiag, 0.0f}, {2.0f * kDiag, kDiag}, {kDiag, 2.0f * kDiag}, {0.0f, kDiag}};
        EXPECT_FALSE(atrium::NeedsMultiSampleQuad(100.0f, 100.0f, rotated)) << "rotated 1:1 quad must use Euclidean edge length";
    }

    // Degenerate pinched quad (< 0.5f / 0.0f edge) with valid source -> true without NaN/div-by-zero
    {
        const D2D1_POINT_2F zeroEdge[4] = {{10.0f, 10.0f}, {10.0f, 10.0f}, {50.0f, 80.0f}, {0.0f, 80.0f}};
        EXPECT_TRUE(atrium::NeedsMultiSampleQuad(100.0f, 100.0f, zeroEdge)) << "pinched zero-width edge with valid source must require multi-sample";

        const D2D1_POINT_2F tinyEdge[4] = {{10.0f, 10.0f}, {10.2f, 10.0f}, {50.0f, 80.0f}, {0.0f, 80.0f}};
        EXPECT_TRUE(atrium::NeedsMultiSampleQuad(4.0f, 100.0f, tinyEdge)) << "sub-half-pixel edge with >2px source must require multi-sample";
    }

    // Non-finite and zero/negative source edge cases -> false safely
    {
        const D2D1_POINT_2F unit[4] = {{0.0f, 0.0f}, {10.0f, 0.0f}, {10.0f, 10.0f}, {0.0f, 10.0f}};
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        EXPECT_FALSE(atrium::NeedsMultiSampleQuad(100.0f, 100.0f, nullptr)) << "nullptr quad must return false";
        EXPECT_FALSE(atrium::NeedsMultiSampleQuad(0.0f, 100.0f, unit)) << "zero srcW must return false";
        EXPECT_FALSE(atrium::NeedsMultiSampleQuad(100.0f, -1.0f, unit)) << "negative srcH must return false";
        EXPECT_FALSE(atrium::NeedsMultiSampleQuad(nan, 100.0f, unit)) << "NaN srcW must return false";
        EXPECT_FALSE(atrium::NeedsMultiSampleQuad(100.0f, inf, unit)) << "Inf srcH must return false";

        const D2D1_POINT_2F nanQuad[4] = {{0.0f, 0.0f}, {nan, 0.0f}, {10.0f, 10.0f}, {0.0f, 10.0f}};
        const D2D1_POINT_2F infQuad[4] = {{0.0f, 0.0f}, {10.0f, 0.0f}, {10.0f, inf}, {0.0f, 10.0f}};
        EXPECT_FALSE(atrium::NeedsMultiSampleQuad(100.0f, 100.0f, nanQuad)) << "NaN quad coordinate must return false";
        EXPECT_FALSE(atrium::NeedsMultiSampleQuad(100.0f, 100.0f, infQuad)) << "Inf quad coordinate must return false";
    }
}

} // namespace
