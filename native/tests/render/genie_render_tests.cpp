#include "icon_image.h"
#include "render/genie_mesh.h"
#include "render/genie_renderer.h"
#include "render/glass_renderer.h"
#include "warp_harness.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace atrium::render_test {

namespace {

constexpr int kTargetSize = 256;
constexpr RECT kTargetBounds{0, 0, kTargetSize, kTargetSize};

struct RenderTarget {
    winrt::com_ptr<ID3D11Texture2D> texture;
    winrt::com_ptr<ID3D11RenderTargetView> rtv;
};

struct RenderedFrame {
    bool ok = false;
    bool deviceLost = false;
    BgraImage image;
};

struct AlphaStats {
    int opaqueCount = 0;
    int nonZeroCount = 0;
    double meanAlpha = 0.0;
    double centroidX = 0.0;
    double centroidY = 0.0;
    uint8_t minAlpha = 255;
    uint8_t maxAlpha = 0;
};

struct DirectionCase {
    const char* name = "";
    GenieDirection dir = GenieDirection::Down;
    RECT fromRect{};
    RECT toRect{};
    bool vertical = true;
    bool expectIncrease = true;
};

RenderTarget MakeTargetRtv(const Gpu& gpu, int width, int height)
{
    RenderTarget target;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(width);
    td.Height = static_cast<UINT>(height);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    winrt::check_hresult(gpu.device->CreateTexture2D(&td, nullptr, target.texture.put()));
    winrt::check_hresult(gpu.device->CreateRenderTargetView(target.texture.get(), nullptr, target.rtv.put()));
    return target;
}

std::shared_ptr<const IconImage> MakeQuadrantIconImage(int size = 64)
{
    std::vector<uint8_t> bgra(static_cast<size_t>(size) * static_cast<size_t>(size) * 4, 0);
    const int half = size / 2;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const bool right = x >= half;
            const bool bottom = y >= half;
            BgraPixel p{0, 0, 255, 255};
            if (right && !bottom)
                p = {0, 255, 0, 255};
            else if (!right && bottom)
                p = {255, 0, 0, 255};
            else if (right && bottom)
                p = {0, 255, 255, 255};
            const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(size) + static_cast<size_t>(x)) * 4;
            bgra[idx] = p.b;
            bgra[idx + 1] = p.g;
            bgra[idx + 2] = p.r;
            bgra[idx + 3] = p.a;
        }
    }
    return std::make_shared<IconImage>(IconImage::FromBgra(size, size, std::move(bgra)));
}

GenieSceneSnapshot MakeSingleFlightScene(const std::shared_ptr<const IconImage>& image, RECT fromRect, RECT toRect, GenieDirection dir, GenieFlightPhase phase,
                                         double flightMs = 100.0, double dissolveMs = 100.0)
{
    GenieSceneSnapshot scene;
    scene.seq = 1;
    scene.overlayBounds = kTargetBounds;
    GenieFlightDraw flight;
    flight.flightId = 1;
    flight.pictureId = 1;
    flight.image = image;
    flight.picWidth = image->width;
    flight.picHeight = image->height;
    flight.padPx = 0;
    flight.fromRect = fromRect;
    flight.toRect = toRect;
    flight.phase = phase;
    flight.phaseStartMs = 0.0;
    flight.flightMs = flightMs;
    flight.dissolveMs = dissolveMs;
    flight.direction = dir;
    flight.inferDirection = false;
    scene.flights.push_back(std::move(flight));
    return scene;
}

RenderedFrame RenderGenieFrame(const Gpu& gpu, GenieRenderer& genie, const RenderTarget& target, const GenieSceneSnapshot& scene, double nowMs,
                               std::span<const RECT> cutouts = {})
{
    const float clear[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    gpu.context->ClearRenderTargetView(target.rtv.get(), clear);
    RenderedFrame out;
    out.ok = genie.DrawIntoTarget(scene, nowMs, target.rtv.get(), kTargetBounds, out.deviceLost, cutouts);
    out.image = ReadbackBgra(gpu, target.texture.get());
    return out;
}

AlphaStats MeasureAlphaRegion(const BgraImage& img, RECT bounds, uint8_t opaqueThreshold = 200)
{
    AlphaStats stats;
    const int x0 = std::max(0, static_cast<int>(bounds.left));
    const int y0 = std::max(0, static_cast<int>(bounds.top));
    const int x1 = std::min(img.width, static_cast<int>(bounds.right));
    const int y1 = std::min(img.height, static_cast<int>(bounds.bottom));
    if (x1 <= x0 || y1 <= y0) {
        stats.minAlpha = 0;
        return stats;
    }

    double sumAlpha = 0.0;
    double weightedX = 0.0;
    double weightedY = 0.0;
    int pixelCount = 0;
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            const uint8_t a = img.At(x, y).a;
            stats.minAlpha = std::min(stats.minAlpha, a);
            stats.maxAlpha = std::max(stats.maxAlpha, a);
            sumAlpha += static_cast<double>(a);
            if (a > 0) {
                ++stats.nonZeroCount;
                weightedX += static_cast<double>(x) * static_cast<double>(a);
                weightedY += static_cast<double>(y) * static_cast<double>(a);
            }
            if (a >= opaqueThreshold)
                ++stats.opaqueCount;
            ++pixelCount;
        }
    }
    stats.meanAlpha = pixelCount > 0 ? sumAlpha / static_cast<double>(pixelCount) : 0.0;
    if (sumAlpha > 0.0) {
        stats.centroidX = weightedX / sumAlpha;
        stats.centroidY = weightedY / sumAlpha;
    }
    return stats;
}

int MaxChannelDiff(const BgraImage& a, const BgraImage& b, RECT bounds)
{
    const int x0 = std::max(0, static_cast<int>(bounds.left));
    const int y0 = std::max(0, static_cast<int>(bounds.top));
    const int x1 = std::min({a.width, b.width, static_cast<int>(bounds.right)});
    const int y1 = std::min({a.height, b.height, static_cast<int>(bounds.bottom)});
    int maxDiff = 0;
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            const BgraPixel pa = a.At(x, y);
            const BgraPixel pb = b.At(x, y);
            maxDiff = std::max({maxDiff, std::abs(static_cast<int>(pa.b) - static_cast<int>(pb.b)), std::abs(static_cast<int>(pa.g) - static_cast<int>(pb.g)),
                                std::abs(static_cast<int>(pa.r) - static_cast<int>(pb.r)), std::abs(static_cast<int>(pa.a) - static_cast<int>(pb.a))});
        }
    }
    return maxDiff;
}

void VerifyDirectionProgression(const Gpu& gpu, GenieRenderer& genie, const RenderTarget& target, const std::shared_ptr<const IconImage>& icon,
                                const DirectionCase& spec)
{
    SCOPED_TRACE(spec.name);
    const GenieSceneSnapshot scene = MakeSingleFlightScene(icon, spec.fromRect, spec.toRect, spec.dir, GenieFlightPhase::Flying);
    constexpr std::array<double, 3> kTimesMs{0.0, 35.0, 75.0};
    std::array<AlphaStats, 3> stats{};
    for (size_t i = 0; i < kTimesMs.size(); ++i) {
        const RenderedFrame frame = RenderGenieFrame(gpu, genie, target, scene, kTimesMs[i]);
        ASSERT_TRUE(frame.ok);
        ASSERT_FALSE(frame.deviceLost);
        EXPECT_TRUE(frame.image.AllPremultipliedValid());
        stats[i] = MeasureAlphaRegion(frame.image, kTargetBounds);
    }

    EXPECT_GT(stats[0].opaqueCount, stats[1].opaqueCount);
    EXPECT_GT(stats[1].opaqueCount, stats[2].opaqueCount);
    EXPECT_GT(stats[2].opaqueCount, 0);

    const double c0 = spec.vertical ? stats[0].centroidY : stats[0].centroidX;
    const double c1 = spec.vertical ? stats[1].centroidY : stats[1].centroidX;
    const double c2 = spec.vertical ? stats[2].centroidY : stats[2].centroidX;
    // During t <= 0.42 ComputeGenieRows pinches the icon-side half narrow before the far edge slides in,
    // so overall progression toward toRect is measured at c2 vs c0 and c2 vs c1.
    if (spec.expectIncrease) {
        EXPECT_LT(c0, c2);
        EXPECT_LT(c1, c2);
    } else {
        EXPECT_GT(c0, c2);
        EXPECT_GT(c1, c2);
    }
}

GlassParams MakeTestGlassParams()
{
    GlassParams gp{};
    gp.radius = 24.0f;
    gp.edge = 12.0f;
    gp.refract = 6.0f;
    gp.dispersion = 0.2f;
    gp.blurLod = 2.0f;
    gp.tintMix = 0.25f;
    gp.tintR = 0.1f;
    gp.tintG = 0.2f;
    gp.tintB = 0.3f;
    gp.tintA = 1.0f;
    gp.highlight = 0.35f;
    gp.shadow = 0.25f;
    gp.lightX = 0.0f;
    gp.lightY = -1.0f;
    gp.inset = 8.0f;
    gp.blurMix = 1.0f;
    gp.shapeL = 8.0f;
    gp.shapeT = 8.0f;
    gp.shapeR = 248.0f;
    gp.shapeB = 248.0f;
    return gp;
}

} // namespace

TEST(GenieRenderTest, FlightProgressionShrinksTowardTargetAllDirections)
{
    const Gpu gpu = Gpu::ForWarp();
    ASSERT_NE(gpu.device.get(), nullptr);
    GenieRenderer genie(gpu);
    const RenderTarget target = MakeTargetRtv(gpu, kTargetSize, kTargetSize);
    const std::shared_ptr<const IconImage> icon = MakeQuadrantIconImage();

    const std::array<DirectionCase, 4> cases{{
        {"Down", GenieDirection::Down, {48, 24, 208, 184}, {112, 216, 144, 248}, true, true},
        {"Up", GenieDirection::Up, {48, 72, 208, 232}, {112, 8, 144, 40}, true, false},
        {"Left", GenieDirection::Left, {72, 48, 232, 208}, {8, 112, 40, 144}, false, false},
        {"Right", GenieDirection::Right, {24, 48, 184, 208}, {216, 112, 248, 144}, false, true},
    }};
    for (const DirectionCase& spec : cases)
        VerifyDirectionProgression(gpu, genie, target, icon, spec);
}

TEST(GenieRenderTest, DissolvingFadeAndCompletedEmpty)
{
    const Gpu gpu = Gpu::ForWarp();
    ASSERT_NE(gpu.device.get(), nullptr);
    GenieRenderer genie(gpu);
    const RenderTarget target = MakeTargetRtv(gpu, kTargetSize, kTargetSize);
    const std::shared_ptr<const IconImage> icon = MakeQuadrantIconImage();
    constexpr RECT kFrom{48, 48, 208, 208};
    constexpr RECT kTo{112, 216, 144, 248};

    const GenieSceneSnapshot dissolving = MakeSingleFlightScene(icon, kFrom, kTo, GenieDirection::Down, GenieFlightPhase::Dissolving);
    const RenderedFrame early = RenderGenieFrame(gpu, genie, target, dissolving, 10.0);
    const RenderedFrame late = RenderGenieFrame(gpu, genie, target, dissolving, 70.0);
    ASSERT_TRUE(early.ok && !early.deviceLost && late.ok && !late.deviceLost);
    EXPECT_TRUE(early.image.AllPremultipliedValid());
    EXPECT_TRUE(late.image.AllPremultipliedValid());

    const AlphaStats earlyStats = MeasureAlphaRegion(early.image, kTargetBounds);
    const AlphaStats lateStats = MeasureAlphaRegion(late.image, kTargetBounds);
    EXPECT_GT(earlyStats.meanAlpha, lateStats.meanAlpha);
    EXPECT_GT(lateStats.meanAlpha, 0.0);

    const GenieSceneSnapshot flyingDone = MakeSingleFlightScene(icon, kFrom, kTo, GenieDirection::Down, GenieFlightPhase::Flying);
    const RenderedFrame endFrame = RenderGenieFrame(gpu, genie, target, flyingDone, 100.0);
    const GenieSceneSnapshot completed = MakeSingleFlightScene(icon, kFrom, kTo, GenieDirection::Down, GenieFlightPhase::Completed);
    const RenderedFrame completedFrame = RenderGenieFrame(gpu, genie, target, completed, 0.0);
    ASSERT_TRUE(endFrame.ok && !endFrame.deviceLost && completedFrame.ok && !completedFrame.deviceLost);
    EXPECT_EQ(MeasureAlphaRegion(endFrame.image, kTargetBounds).nonZeroCount, 0);
    EXPECT_EQ(MeasureAlphaRegion(completedFrame.image, kTargetBounds).nonZeroCount, 0);
}

TEST(GenieRenderTest, OverlappedWindowClipDistanceZeroesPastIconLine)
{
    const Gpu gpu = Gpu::ForWarp();
    ASSERT_NE(gpu.device.get(), nullptr);
    GenieRenderer genie(gpu);
    const RenderTarget target = MakeTargetRtv(gpu, kTargetSize, kTargetSize);
    const std::shared_ptr<const IconImage> icon = MakeQuadrantIconImage();

    // toRect vertical midpoint is y=180; fromRect extends down to y=220 so SV_ClipDistance0 clips y > 180.
    const GenieSceneSnapshot scene = MakeSingleFlightScene(icon, {48, 40, 208, 220}, {112, 170, 144, 190}, GenieDirection::Down, GenieFlightPhase::Flying);
    const RenderedFrame frame = RenderGenieFrame(gpu, genie, target, scene, 0.0);
    ASSERT_TRUE(frame.ok);
    ASSERT_FALSE(frame.deviceLost);
    EXPECT_TRUE(frame.image.AllPremultipliedValid());

    const AlphaStats clippedStats = MeasureAlphaRegion(frame.image, {0, 182, kTargetSize, kTargetSize});
    const AlphaStats unclippedStats = MeasureAlphaRegion(frame.image, {64, 56, 192, 168});
    EXPECT_EQ(clippedStats.maxAlpha, 0);
    EXPECT_GT(unclippedStats.minAlpha, 200);
}

TEST(GenieRenderTest, MultiCutoutDiscardsInsideRects)
{
    const Gpu gpu = Gpu::ForWarp();
    ASSERT_NE(gpu.device.get(), nullptr);
    GenieRenderer genie(gpu);
    const RenderTarget target = MakeTargetRtv(gpu, kTargetSize, kTargetSize);
    const std::shared_ptr<const IconImage> icon = MakeQuadrantIconImage();

    const GenieSceneSnapshot scene = MakeSingleFlightScene(icon, {48, 32, 208, 192}, {112, 210, 144, 242}, GenieDirection::Down, GenieFlightPhase::Flying);
    const std::array<RECT, 2> cutouts{{{80, 80, 120, 120}, {140, 100, 170, 150}}};
    const RenderedFrame frame = RenderGenieFrame(gpu, genie, target, scene, 0.0, cutouts);
    ASSERT_TRUE(frame.ok);
    ASSERT_FALSE(frame.deviceLost);
    EXPECT_TRUE(frame.image.AllPremultipliedValid());

    EXPECT_EQ(MeasureAlphaRegion(frame.image, cutouts[0]).maxAlpha, 0);
    EXPECT_EQ(MeasureAlphaRegion(frame.image, cutouts[1]).maxAlpha, 0);

    const BgraPixel topLeft = frame.image.At(68, 52);
    const BgraPixel topRight = frame.image.At(180, 52);
    const BgraPixel bottomLeft = frame.image.At(68, 160);
    const BgraPixel bottomRight = frame.image.At(188, 168);
    EXPECT_TRUE(topLeft.a > 200 && topLeft.r > 200 && topLeft.g < 30 && topLeft.b < 30);
    EXPECT_TRUE(topRight.a > 200 && topRight.g > 200 && topRight.r < 30 && topRight.b < 30);
    EXPECT_TRUE(bottomLeft.a > 200 && bottomLeft.b > 200 && bottomLeft.r < 30 && bottomLeft.g < 30);
    EXPECT_TRUE(bottomRight.a > 200 && bottomRight.r > 200 && bottomRight.g > 200 && bottomRight.b < 30);
}

TEST(GenieRenderTest, MidLayerIntegrationWithOffscreenGlass)
{
    const Gpu gpu = Gpu::ForWarp();
    ASSERT_NE(gpu.device.get(), nullptr);
    GlassRenderer glass(GlassRenderer::Offscreen{}, gpu, kTargetSize, kTargetSize);
    GenieRenderer genie(gpu);

    const winrt::com_ptr<ID3D11Texture2D> backdrop = MakeSolidBgraTexture(gpu, 384, 384, {40, 40, 50, 255});
    glass.UpdateBackdrop(backdrop.get(), 64, 64);
    const GlassParams glassParams = MakeTestGlassParams();

    const auto overlay = [](ID2D1DeviceContext2* d2d) {
        winrt::com_ptr<ID2D1SolidColorBrush> brush;
        winrt::check_hresult(d2d->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.9f, 0.9f, 1.0f), brush.put()));
        d2d->FillRectangle(D2D1::RectF(16.0f, 16.0f, 48.0f, 48.0f), brush.get());
    };

    ASSERT_TRUE(glass.Present(glassParams, overlay, true));
    const BgraImage baseImg = ReadbackBgra(gpu, glass.OffscreenTarget());

    const std::shared_ptr<const IconImage> icon = MakeQuadrantIconImage();
    const GenieSceneSnapshot scene = MakeSingleFlightScene(icon, {80, 64, 176, 160}, {112, 200, 144, 232}, GenieDirection::Down, GenieFlightPhase::Flying);
    bool deviceLost = false;
    const bool presentOk = glass.Present(glassParams, overlay, true, [&](ID3D11RenderTargetView* rtv, int w, int h) {
        return genie.DrawIntoTarget(scene, 0.0, rtv, RECT{0, 0, w, h}, deviceLost);
    });
    ASSERT_TRUE(presentOk);
    EXPECT_FALSE(deviceLost);

    const BgraImage withGenieImg = ReadbackBgra(gpu, glass.OffscreenTarget());
    EXPECT_TRUE(withGenieImg.AllPremultipliedValid());
    EXPECT_GT(MaxChannelDiff(withGenieImg, baseImg, {96, 80, 160, 144}), 120);
    EXPECT_LE(MaxChannelDiff(withGenieImg, baseImg, {200, 200, 232, 232}), 1);
    EXPECT_LE(MaxChannelDiff(withGenieImg, baseImg, {20, 20, 44, 44}), 1);
    const BgraPixel overlayPx = withGenieImg.At(32, 32);
    EXPECT_TRUE(overlayPx.a == 255 && overlayPx.b > 200 && overlayPx.g > 200 && overlayPx.r < 30);
}

} // namespace atrium::render_test
