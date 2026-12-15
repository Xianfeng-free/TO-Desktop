#include "near_hover.h"
#include "render/bar_painter.h"
#include "render/hover_wave.h"

#include <gtest/gtest.h>

using namespace atrium;

namespace {

BarScene Scene(float scale = 1)
{
    BarScene scene;
    scene.scale = scale;
    scene.bar = {20 * scale, 200 * scale, 420 * scale, 264 * scale};
    scene.magnify = 1.7f;
    scene.magnifyRange = 80 * scale;
    scene.magnifyLift = 20 * scale;
    scene.pointerX = 120 * scale;
    scene.pointerY = 220 * scale;
    scene.earlyRise = scene.earlyMagnify = true;
    return scene;
}

void Settle(HoverWave& wave, const BarScene& scene)
{
    for (int i = 0; i < 80; ++i)
        wave.Update(scene, 16);
}

void Move(BarScene& scene, NearHover& control, float distance) { control.Sample(scene, {scene.pointerX, scene.bar.top - distance * scene.scale}, 40, 4, true); }

TEST(HoverWaveTest, SmallLeave)
{
    for (float scale : {1.f, 1.5f}) {
        BarScene scene = Scene(scale);
        HoverWave wave;
        NearHover control;
        Move(scene, control, -20);
        Settle(wave, scene);
        EXPECT_EQ(wave.Height(scene.magnifyLift), 20 * scale) << "ordinary hover establishes real glass rise before departure";
        EXPECT_GT(wave.Scale(scene.pointerX, 40 * scale), 1.6f) << "ordinary hover establishes icon magnification before departure";
        Move(scene, control, 4);
        Settle(wave, scene);
        EXPECT_EQ(wave.Height(scene.magnifyLift), 20 * scale) << "the geometry remains raised through the four-DIP leave boundary";
        Move(scene, control, 5);
        EXPECT_GE(scene.pointerX, 0) << "expanded input region still has the pointer";
        EXPECT_FALSE(scene.nearRise) << "departure clears nearRise while the expanded input region still has the pointer";
        EXPECT_FALSE(scene.nearMagnify) << "departure clears nearMagnify while the expanded input region still has the pointer";
        wave.Update(scene, 16);
        EXPECT_LT(wave.Height(scene.magnifyLift), 20 * scale) << "leave four must start collapsing rise at five DIP despite ordinary hover input";
        EXPECT_LT(wave.Scale(scene.pointerX, 40 * scale), 1.6f) << "leave four must start collapsing magnification at five DIP despite ordinary hover input";
        Settle(wave, scene);
        EXPECT_EQ(wave.Height(scene.magnifyLift), 0) << "released glass returns to baseline without waiting for expanded input region to end";
        EXPECT_EQ(wave.Scale(scene.pointerX, 40 * scale), 1) << "released icons return to baseline without waiting for expanded input region to end";
        EXPECT_EQ(wave.MapX(20 * scale), 20 * scale) << "released left glass edge returns to baseline";
        EXPECT_EQ(wave.MapX(420 * scale), 420 * scale) << "released right glass edge returns to baseline";
    }
}

TEST(HoverWaveTest, MoveBeforeTick)
{
    BarScene scene = Scene();
    HoverWave wave;
    NearHover control;
    Move(scene, control, -20); // the body tick leaves the early flags off
    Settle(wave, scene);
    control.Sample(scene, {120, 196}, 40, 4, true);
    wave.Update(scene, 16); // render the move before the next timer tick
    EXPECT_EQ(wave.Height(20), 20) << "a move still within leave four must publish near flags with its new Y before rendering";
    EXPECT_GT(wave.Scale(120, 40), 1.6f) << "a move still within leave four must keep icon magnification";
    control.Sample(scene, {120, 195}, 40, 4, true);
    wave.Update(scene, 16);
    EXPECT_LT(wave.Height(20), 20) << "the same coherent move sampling must release immediately beyond leave four";
}

TEST(HoverWaveTest, IndependentChannels)
{
    for (bool releaseRise : {false, true}) {
        BarScene scene = Scene();
        scene.earlyRise = releaseRise;
        scene.earlyMagnify = !releaseRise;
        HoverWave wave;
        NearHover control;
        Move(scene, control, -20);
        Settle(wave, scene);
        Move(scene, control, 5);
        Settle(wave, scene);
        EXPECT_EQ(wave.Height(20), releaseRise ? 0.f : 20.f) << "the rise channel uses its own early-response switch rather than the icon switch";
        if (releaseRise)
            EXPECT_GT(wave.Scale(120, 40), 1.6f) << "the magnification channel remains raised while rise releases";
        else
            EXPECT_EQ(wave.Scale(120, 40), 1) << "the magnification channel releases independently while ordinary hover still drives rise";
    }
}

TEST(HoverWaveTest, OrdinaryHover)
{
    BarScene scene = Scene();
    scene.earlyRise = scene.earlyMagnify = false;
    scene.pointerY = 195;
    HoverWave wave;
    Settle(wave, scene);
    EXPECT_EQ(wave.Height(20), 20) << "with early response disabled the expanded region keeps ordinary hover working";
    EXPECT_GT(wave.Scale(120, 40), 1.6f) << "with early response disabled the expanded region keeps icon magnification working";
    EXPECT_NEAR(wave.MapX(20), -8.f, 0.001f) << "the shared production wave still maps the left glass edge to the expected stretched position";
    EXPECT_NEAR(wave.MapX(420), 448.f, 0.001f) << "the shared production wave still maps the right glass edge to the expected stretched position";
    scene.pointerX = -1;
    Settle(wave, scene);
    EXPECT_EQ(wave.Height(20), 0) << "ordinary hover rise collapses when the input pointer leaves";
    EXPECT_EQ(wave.Scale(120, 40), 1) << "ordinary hover magnification collapses when the input pointer leaves";
}

TEST(HoverWaveTest, EarlyOnly)
{
    BarScene scene = Scene();
    scene.pointerX = -1;
    scene.nearX = 120;
    scene.nearRise = scene.nearMagnify = true;
    HoverWave wave;
    Settle(wave, scene);
    EXPECT_EQ(wave.Height(20), 20) << "early response still animates rise before the pointer belongs to the input window";
    EXPECT_GT(wave.Scale(120, 40), 1.6f) << "early response still animates magnification before the pointer belongs to the input window";
    scene.nearRise = scene.nearMagnify = false;
    scene.nearX = -1;
    Settle(wave, scene);
    EXPECT_EQ(wave.Height(20), 0) << "early-only rise geometry collapses after release too";
    EXPECT_EQ(wave.Scale(120, 40), 1) << "early-only magnification collapses after release too";
}

TEST(HoverWaveTest, Dragging)
{
    BarScene scene = Scene();
    HoverWave wave;
    Settle(wave, scene);
    scene.dragKey = L"app";
    Settle(wave, scene);
    EXPECT_EQ(wave.Height(20), 0) << "dragging does not become ordinary hover rise in the shared wave consumer";
    EXPECT_EQ(wave.Scale(120, 40), 1) << "dragging does not become ordinary hover magnification in the shared wave consumer";
}

} // namespace
