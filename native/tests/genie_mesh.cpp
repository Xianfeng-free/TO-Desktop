#include "render/genie_mesh.h"
#include "render/genie_renderer.h"
#include "ui/window_snapshot.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <unordered_set>
#include <vector>

namespace {

HWND FakeHwnd(uintptr_t id) { return reinterpret_cast<HWND>(id); }

std::shared_ptr<atrium::WindowPicture> MakeTestPicture(int w, int h)
{
    const int outW = w + 2 * atrium::kPicturePad;
    const int outH = h + 2 * atrium::kPicturePad;
    std::vector<uint8_t> bgra(static_cast<size_t>(outW) * static_cast<size_t>(outH) * 4, 200);
    auto pic = std::make_shared<atrium::WindowPicture>();
    pic->width = w;
    pic->height = h;
    pic->image = atrium::IconImage::FromBgra(outW, outH, std::move(bgra));
    pic->ok = true;
    return pic;
}

void VerifyMeshInvariants(const atrium::GenieMeshInput& in, atrium::GenieDirection dir, const char* label)
{
    const atrium::GenieMeshOutput mesh = atrium::BuildGenieMesh(in);
    if (mesh.degenerate) {
        EXPECT_TRUE(mesh.vertices.empty() && mesh.indices.empty()) << "degenerate mesh must emit empty buffers";
        return;
    }

    const int cols = std::clamp(in.cols, 1, 128);
    const int rows = std::clamp(in.rows, 1, 256);
    const size_t stride = static_cast<size_t>(cols) + 1;
    ASSERT_EQ(mesh.vertices.size(), stride * (static_cast<size_t>(rows) + 1)) << label;
    ASSERT_EQ(mesh.indices.size(), static_cast<size_t>(rows) * static_cast<size_t>(cols) * 6) << label;
    for (const uint16_t idx : mesh.indices)
        EXPECT_LT(idx, mesh.vertices.size()) << label;

    const float uMin = static_cast<float>(in.padPx) / static_cast<float>(in.texWidth) - 1e-5f;
    const float uMax = static_cast<float>(in.padPx + in.picWidth) / static_cast<float>(in.texWidth) + 1e-5f;
    const float vMin = static_cast<float>(in.padPx) / static_cast<float>(in.texHeight) - 1e-5f;
    const float vMax = static_cast<float>(in.padPx + in.picHeight) / static_cast<float>(in.texHeight) + 1e-5f;

    const float surfL = static_cast<float>(in.surfaceBounds.left);
    const float surfT = static_cast<float>(in.surfaceBounds.top);
    const float surfW = static_cast<float>(in.surfaceBounds.right - in.surfaceBounds.left);
    const float surfH = static_cast<float>(in.surfaceBounds.bottom - in.surfaceBounds.top);
    const bool vertical = (dir == atrium::GenieDirection::Down || dir == atrium::GenieDirection::Up);
    const float sign = (dir == atrium::GenieDirection::Down || dir == atrium::GenieDirection::Right) ? 1.0f : -1.0f;

    auto toAxial = [&](const atrium::GenieVertex& vtx) {
        const float sx = surfL + 0.5f * (vtx.x + 1.0f) * surfW;
        const float sy = surfT + 0.5f * (1.0f - vtx.y) * surfH;
        return vertical ? sign * sy : sign * sx;
    };
    auto toCross = [&](const atrium::GenieVertex& vtx) {
        const float sx = surfL + 0.5f * (vtx.x + 1.0f) * surfW;
        const float sy = surfT + 0.5f * (1.0f - vtx.y) * surfH;
        return vertical ? sx : sy;
    };

    float prevRowA = -std::numeric_limits<float>::infinity();
    for (int r = 0; r <= rows; ++r) {
        const float rowA = toAxial(mesh.vertices[static_cast<size_t>(r) * stride]);
        if (r > 0)
            EXPECT_GE(rowA, prevRowA - 1e-3f) << label;
        prevRowA = rowA;

        float prevB = -std::numeric_limits<float>::infinity();
        for (int c = 0; c <= cols; ++c) {
            const atrium::GenieVertex& vtx = mesh.vertices[static_cast<size_t>(r) * stride + static_cast<size_t>(c)];
            EXPECT_TRUE(std::isfinite(vtx.x) && std::isfinite(vtx.y) && std::isfinite(vtx.u) && std::isfinite(vtx.v)) << label;
            EXPECT_TRUE(std::isfinite(vtx.edgeU) && std::isfinite(vtx.edgeV) && std::isfinite(vtx.clipSignedPx)) << label;
            EXPECT_TRUE(vtx.u >= 0.0f && vtx.u <= 1.0f && vtx.v >= 0.0f && vtx.v <= 1.0f) << label;
            EXPECT_TRUE(vtx.u >= uMin && vtx.u <= uMax && vtx.v >= vMin && vtx.v <= vMax) << label;
            EXPECT_TRUE(vtx.edgeU >= -1e-5f && vtx.edgeU <= 1.0f + 1e-5f) << label;
            EXPECT_TRUE(vtx.edgeV >= -1e-5f && vtx.edgeV <= 1.0f + 1e-5f) << label;
            const float b = toCross(vtx);
            if (c > 0)
                EXPECT_GE(b, prevB - 1e-3f) << label;
            prevB = b;
        }
    }
}

TEST(GenieMeshTest, GenieMeshInvariants)
{
    struct Case {
        atrium::GenieDirection dir;
        RECT from;
        RECT to;
        RECT surface;
    };
    const std::array<Case, 8> cases = {{
        {atrium::GenieDirection::Down, {200, 100, 1000, 700}, {560, 1010, 620, 1070}, {0, 0, 1920, 1080}},
        {atrium::GenieDirection::Up, {200, 300, 1000, 900}, {560, 10, 620, 60}, {0, 0, 1920, 1080}},
        {atrium::GenieDirection::Right, {200, 200, 900, 800}, {1850, 480, 1910, 540}, {0, 0, 1920, 1080}},
        {atrium::GenieDirection::Left, {500, 200, 1400, 800}, {10, 480, 60, 540}, {0, 0, 1920, 1080}},
        // Overlapping window/icon rect extending behind Bottom Dock
        {atrium::GenieDirection::Down, {300, 120, 900, 1060}, {560, 1010, 620, 1060}, {0, 0, 1920, 1080}},
        // Ultrawide on negative dual-monitor surface bounds
        {atrium::GenieDirection::Down, {-1800, 50, -200, 280}, {-1020, 1010, -960, 1070}, {-1920, 0, 1920, 1080}},
        // Tall narrow window into Left Dock
        {atrium::GenieDirection::Left, {20, 40, 180, 1040}, {8, 480, 56, 528}, {0, 0, 1920, 1080}},
        // Tiny valid window
        {atrium::GenieDirection::Up, {400, 400, 420, 420}, {404, 10, 424, 30}, {0, 0, 1920, 1080}},
    }};

    for (const Case& c : cases) {
        EXPECT_EQ(atrium::InferGenieDirection(c.from, c.to), c.dir) << "InferGenieDirection mismatch";
        for (int step = 0; step <= 40; ++step) {
            atrium::GenieMeshInput in;
            in.fromRect = c.from;
            in.toRect = c.to;
            in.surfaceBounds = c.surface;
            in.picWidth = 400;
            in.picHeight = 300;
            in.texWidth = in.picWidth + 2 * atrium::kGenieDefaultPicturePadPx;
            in.texHeight = in.picHeight + 2 * atrium::kGenieDefaultPicturePadPx;
            in.t = static_cast<float>(step) / 40.0f;
            VerifyMeshInvariants(in, c.dir, "mesh invariants across 4 directions and dense t");
        }
    }

    // Verify clipSignedPx sign flips cleanly across the Dock icon line on overlapped window.
    atrium::GenieMeshInput overlap;
    overlap.fromRect = {300, 120, 900, 1070};
    overlap.toRect = {560, 1010, 620, 1060}; // icy = 1035
    overlap.surfaceBounds = {0, 0, 1920, 1080};
    overlap.picWidth = 600;
    overlap.picHeight = 950;
    overlap.texWidth = 604;
    overlap.texHeight = 954;
    overlap.t = 0.0f;
    const atrium::GenieMeshOutput overlapMesh = atrium::BuildGenieMesh(overlap);
    ASSERT_FALSE(overlapMesh.degenerate) << "overlapped mesh at t=0 must not be degenerate";
    ASSERT_FALSE(overlapMesh.vertices.empty()) << "overlapped mesh must emit vertices";
    EXPECT_GT(overlapMesh.vertices.front().clipSignedPx, 0.0f) << "top row must be >= 0 before Dock icon line";
    EXPECT_LT(overlapMesh.vertices.back().clipSignedPx, 0.0f) << "bottom row past Dock icon line must be < 0 for SV_ClipDistance0";
}

TEST(GenieMeshTest, DegenerateTailGuard)
{
    atrium::GenieMeshInput base;
    base.fromRect = {200, 100, 800, 600};
    base.toRect = {470, 1010, 530, 1070};
    base.surfaceBounds = {0, 0, 1920, 1080};
    base.picWidth = 600;
    base.picHeight = 500;
    base.texWidth = 604;
    base.texHeight = 504;

    base.t = 1.0f;
    EXPECT_TRUE(atrium::BuildGenieMesh(base).degenerate) << "t=1.0 trailing tail must be degenerate";

    base.t = 0.999f;
    EXPECT_TRUE(atrium::BuildGenieMesh(base).degenerate) << "sub-2px trailing tail at t=0.999 must be degenerate";

    base.t = 0.0f;
    base.fromRect = {200, 100, 201, 200};
    EXPECT_TRUE(atrium::BuildGenieMesh(base).degenerate) << "<2px wide window must be degenerate";

    base.fromRect = {200, 100, 800, 600};
    base.t = std::numeric_limits<float>::quiet_NaN();
    EXPECT_TRUE(atrium::BuildGenieMesh(base).degenerate) << "NaN t must be degenerate";
}

TEST(GenieMeshTest, TightFlightBounds)
{
    const RECT virtualScreen{-3840, 0, 3840, 2160}; // Dual 4K monitors
    const std::array<RECT, 2> flightRects = {{{100, 120, 900, 720}, {460, 1010, 520, 1070}}};
    const RECT tight = atrium::ComputeTightFlightBounds(flightRects, virtualScreen, 8);
    EXPECT_TRUE(tight.left == 92 && tight.top == 112 && tight.right == 908 && tight.bottom == 1078) << "tight bounds must equal union + padPx";
    const int64_t tightArea = static_cast<int64_t>(tight.right - tight.left) * (tight.bottom - tight.top);
    const int64_t monitorArea = static_cast<int64_t>(virtualScreen.right - virtualScreen.left) * (virtualScreen.bottom - virtualScreen.top);
    EXPECT_LT(tightArea, monitorArea / 4) << "tight flight bounds must be much smaller than dual-4K monitor union";

    // Clamping at monitor edges
    const std::array<RECT, 2> edgeRects = {{{-3838, -10, -3500, 400}, {-3700, 2140, -3640, 2170}}};
    const RECT clamped = atrium::ComputeTightFlightBounds(edgeRects, virtualScreen, 12);
    EXPECT_TRUE(clamped.left == -3840 && clamped.top == 0 && clamped.right == -3488 && clamped.bottom == 2160) << "bounds must clamp cleanly to monitor union";

    // Empty / offscreen cases
    const RECT emptyBounds = atrium::ComputeTightFlightBounds({}, virtualScreen, 8);
    EXPECT_TRUE(IsRectEmpty(&emptyBounds)) << "empty rect span must return empty RECT";
    const std::array<RECT, 1> offscreen = {{{5000, 5000, 5200, 5200}}};
    const RECT offBounds = atrium::ComputeTightFlightBounds(offscreen, virtualScreen, 8);
    EXPECT_TRUE(IsRectEmpty(&offBounds)) << "completely offscreen flight must return empty RECT";
}

TEST(GenieMeshTest, WindowPictureCache)
{
    auto picA = MakeTestPicture(20, 20); // 24*24*4 = 2304 bytes
    auto picB = MakeTestPicture(20, 20);
    auto picC = MakeTestPicture(20, 20);
    const size_t entryBytes = picA->image.ByteSize();
    ASSERT_EQ(entryBytes, 2304u) << "unexpected test picture byte size";

    const HWND wA = FakeHwnd(0x101);
    const HWND wB = FakeHwnd(0x102);
    const HWND wC = FakeHwnd(0x103);

    atrium::WindowPictureCache cache(entryBytes * 2);
    EXPECT_EQ(atrium::WindowPictureCache::kDefaultMaxBytes, 64ULL * 1024ULL * 1024ULL) << "default cache budget must be 64 MiB";

    EXPECT_TRUE(cache.Put({wA, 10, 1}, {0, 0, 20, 20}, picA)) << "wA Put within budget must succeed";
    EXPECT_LE(cache.TotalBytes(), cache.MaxBytes()) << "TotalBytes must remain <= MaxBytes";
    EXPECT_TRUE(cache.Put({wB, 20, 1}, {0, 0, 20, 20}, picB)) << "wB Put within budget must succeed";
    EXPECT_TRUE(cache.Count() == 2 && cache.TotalBytes() == entryBytes * 2 && cache.TotalBytes() <= cache.MaxBytes()) << "cache holds 2 entries within budget";

    // Touch wA so wB becomes LRU, then insert wC -> wB must be evicted.
    EXPECT_NE(cache.Find(wA, 10, 1), nullptr) << "wA hit expected";
    EXPECT_TRUE(cache.Put({wC, 30, 1}, {0, 0, 20, 20}, picC)) << "wC Put within budget must succeed";
    EXPECT_TRUE(cache.Count() == 2 && cache.TotalBytes() == entryBytes * 2 && cache.TotalBytes() <= cache.MaxBytes())
        << "LRU eviction must keep total bytes within budget";
    EXPECT_EQ(cache.Find(wB, 20, 1), nullptr) << "wB (LRU) must be evicted";
    EXPECT_TRUE(cache.Find(wA, 10, 1) != nullptr && cache.Find(wC, 30, 1) != nullptr) << "wA and wC must remain cached";

    // Minimum generation check does not hit stale generation.
    EXPECT_EQ(cache.Find(wA, 10, 2), nullptr) << "older generation must not satisfy higher minGeneration";

    // Recycled HWND with different PID invalidates & erases stale entry.
    EXPECT_EQ(cache.Find(wA, 99, 1), nullptr) << "mismatched PID must invalidate recycled HWND";
    EXPECT_TRUE(cache.Count() == 1 && cache.TotalBytes() == entryBytes && cache.TotalBytes() <= cache.MaxBytes()) << "invalidated recycled HWND must be erased";
    EXPECT_TRUE(cache.Touch(wC, 30)) << "matching PID must touch cached entry";
    EXPECT_FALSE(cache.Touch(wC, 99)) << "mismatched PID must invalidate recycled HWND";
    EXPECT_TRUE(cache.Count() == 0 && cache.TotalBytes() == 0 && cache.TotalBytes() <= cache.MaxBytes()) << "invalidated PID entry must be erased";

    // Hard budget enforcement: single entry larger than MaxBytes is refused without dropping existing entries.
    auto huge = MakeTestPicture(60, 60);
    EXPECT_GT(huge->image.ByteSize(), cache.MaxBytes()) << "test oversized picture must exceed cache MaxBytes";
    EXPECT_TRUE(cache.Put({wA, 10, 1}, {}, picA)) << "wA Put within budget must succeed";
    EXPECT_FALSE(cache.Put({wB, 20, 1}, {}, huge)) << "oversized entry (> MaxBytes) must be refused";
    EXPECT_TRUE(cache.Count() == 1 && cache.TotalBytes() == entryBytes && cache.TotalBytes() <= cache.MaxBytes())
        << "refused oversized entry must preserve existing valid entries and hard budget";
    EXPECT_TRUE(cache.Find(wA, 10, 1) != nullptr && cache.Find(wB, 20, 1) == nullptr) << "existing valid entry remains cached and oversized entry is absent";
    EXPECT_FALSE(cache.Put({wA, 10, 2}, {}, huge)) << "oversized replacement for existing HWND must also be refused";
    EXPECT_TRUE(cache.Count() == 1 && cache.TotalBytes() == entryBytes && cache.TotalBytes() <= cache.MaxBytes())
        << "refused oversized replacement must preserve TotalBytes <= MaxBytes";

    cache.SetMaxBytes(entryBytes / 2);
    EXPECT_TRUE(cache.Count() == 0 && cache.TotalBytes() == 0 && cache.TotalBytes() <= cache.MaxBytes())
        << "SetMaxBytes below existing entry size must evict to satisfy TotalBytes <= MaxBytes";
    cache.SetMaxBytes(0);
    EXPECT_TRUE(cache.Count() == 0 && cache.TotalBytes() == 0 && !cache.Put({wA, 10, 1}, {}, picA)) << "SetMaxBytes(0) clears all and refuses Put";

    // QueryWindowSnapshotKey checks live valid vs invalid HWNDs.
    HWND msgWin = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    ASSERT_NE(msgWin, nullptr) << "CreateWindowExW failed";
    atrium::WindowSnapshotKey queried{};
    EXPECT_TRUE(atrium::QueryWindowSnapshotKey(msgWin, 7, queried)) << "QueryWindowSnapshotKey must succeed for live HWND";
    EXPECT_TRUE(queried.window == msgWin && queried.pid == GetCurrentProcessId() && queried.generation == 7) << "queried key metadata mismatch";
    DestroyWindow(msgWin);
    EXPECT_FALSE(atrium::QueryWindowSnapshotKey(nullptr, 1, queried)) << "null HWND must return false";
    EXPECT_FALSE(atrium::QueryWindowSnapshotKey(FakeHwnd(0xDEAD), 1, queried)) << "invalid HWND must return false";
}

TEST(GenieMeshTest, GenieFlightStateMachine)
{
    const HWND w1 = FakeHwnd(0x5001);
    const HWND w2 = FakeHwnd(0x5002);

    // 1. CoverReady active minimize: holds minimize until cover present, then runs strictly once.
    {
        atrium::GenieFlightStateMachine sm;
        int minCount = 0;
        const uint64_t id = sm.BeginMinimize(w1, 100.0, [&] { ++minCount; }, true);
        EXPECT_TRUE(sm.Tick(110.0).empty() && minCount == 0) << "CoverWait must hold minimize before cover frame or cover timeout";
        sm.NotifyCoverPresented(id, 116.0);
        auto due = sm.Tick(116.0);
        EXPECT_EQ(due.size(), 1u) << "CoverPresented must release minimize callback once";
        for (const auto& fn : due)
            fn();
        EXPECT_EQ(minCount, 1) << "minimize callback must run strictly once";
        EXPECT_TRUE(sm.Tick(200.0).empty() && minCount == 1) << "no duplicate minimize callback";
        EXPECT_TRUE(sm.Tick(116.0 + atrium::kGenieFlightMs).empty() && sm.Empty()) << "minimize flight completes at flightMs";
    }

    // 2. CoverTimeout fires minimize strictly once even if cover never presents.
    {
        atrium::GenieFlightStateMachine sm;
        int minCount = 0;
        sm.BeginMinimize(w1, 10.0, [&] { ++minCount; }, true);
        EXPECT_TRUE(sm.Tick(9.0 + atrium::kGenieCoverTimeoutMs).empty()) << "before cover timeout minimize stays held";
        auto due = sm.Tick(10.0 + atrium::kGenieCoverTimeoutMs);
        EXPECT_EQ(due.size(), 1u) << "cover timeout must emit minimize callback";
        for (const auto& fn : due)
            fn();
        EXPECT_EQ(minCount, 1) << "timeout minimize runs strictly once";
    }

    // 3. Restore flow: pours out, fires restore once, waits for restoreObserved or bounded max hold, dissolves.
    {
        atrium::GenieFlightStateMachine sm;
        int resCount = 0;
        const uint64_t id = sm.BeginRestore(w1, 0.0, [&] { ++resCount; });
        EXPECT_TRUE(sm.Tick(280.0).empty() && resCount == 0) << "restore callback stays pending while pouring out";
        auto due = sm.Tick(atrium::kGenieFlightMs);
        EXPECT_EQ(due.size(), 1u) << "restore callback due when pour finishes";
        for (const auto& fn : due)
            fn();
        EXPECT_EQ(resCount, 1) << "restore callback runs strictly once";
        ASSERT_FALSE(sm.ActiveFrames().empty()) << "enters RestoreHolding";
        EXPECT_EQ(sm.ActiveFrames()[0].phase, atrium::GenieFlightPhase::RestoreHolding) << "enters RestoreHolding";

        const double seen = atrium::kGenieFlightMs + 20.0, settled = seen + atrium::kGenieRestoreSettleMs;
        sm.NotifyRestoreContentObserved(id, seen);
        EXPECT_TRUE(sm.Tick(seen).empty()) << "content observed still holds the picture while the window draws its first frames";
        ASSERT_FALSE(sm.ActiveFrames().empty());
        EXPECT_EQ(sm.ActiveFrames()[0].phase, atrium::GenieFlightPhase::RestoreHolding)
            << "content observed still holds the picture while the window draws its first frames";
        EXPECT_TRUE(sm.Tick(settled - 1.0).empty() && sm.ActiveFrames()[0].phase == atrium::GenieFlightPhase::RestoreHolding) << "holds until settled";
        EXPECT_TRUE(sm.Tick(settled).empty()) << "transitions to Dissolving once settled";
        ASSERT_FALSE(sm.ActiveFrames().empty()) << "in Dissolving phase";
        EXPECT_EQ(sm.ActiveFrames()[0].phase, atrium::GenieFlightPhase::Dissolving) << "in Dissolving phase";
        EXPECT_TRUE(sm.Tick(settled + atrium::kGenieDissolveMs).empty() && sm.Empty()) << "completes after dissolveMs";
    }

    // 3b. A window seen late never holds past the max hold.
    {
        atrium::GenieFlightStateMachine sm;
        const uint64_t id = sm.BeginRestore(w1, 0.0, nullptr);
        sm.Tick(atrium::kGenieFlightMs);
        const double maxEnd = atrium::kGenieFlightMs + atrium::kGenieRestoreMaxHoldMs;
        sm.NotifyRestoreContentObserved(id, maxEnd - 10.0);
        EXPECT_TRUE(sm.Tick(maxEnd - 1.0).empty()) << "late content still holding";
        ASSERT_FALSE(sm.ActiveFrames().empty()) << "late content still holding";
        EXPECT_EQ(sm.ActiveFrames()[0].phase, atrium::GenieFlightPhase::RestoreHolding) << "late content still holding";
        EXPECT_TRUE(sm.Tick(maxEnd).empty()) << "settle is capped by the max hold";
        ASSERT_FALSE(sm.ActiveFrames().empty()) << "settle is capped by the max hold";
        EXPECT_EQ(sm.ActiveFrames()[0].phase, atrium::GenieFlightPhase::Dissolving) << "settle is capped by the max hold";
    }

    // 4. Bounded restore max-hold fallback when content-ready is never observed.
    {
        atrium::GenieFlightStateMachine sm;
        int resCount = 0;
        sm.BeginRestore(w1, 0.0, [&] { ++resCount; });
        for (const auto& fn : sm.Tick(atrium::kGenieFlightMs))
            fn();
        EXPECT_EQ(resCount, 1) << "restore called once";
        EXPECT_TRUE(sm.Tick(atrium::kGenieFlightMs + atrium::kGenieRestoreMaxHoldMs).empty()) << "max hold transitions to Dissolving";
        ASSERT_FALSE(sm.ActiveFrames().empty()) << "dissolving after bounded max hold";
        EXPECT_EQ(sm.ActiveFrames()[0].phase, atrium::GenieFlightPhase::Dissolving) << "dissolving after bounded max hold";
        EXPECT_TRUE(sm.Tick(atrium::kGenieFlightMs + atrium::kGenieRestoreMaxHoldMs + atrium::kGenieDissolveMs).empty() && sm.Empty()) << "completes cleanly";
    }

    // 5. CancelOnDeviceLost & DrainOnShutdown guarantee zero lost callbacks for valid windows and no double-calls.
    {
        atrium::GenieFlightStateMachine sm;
        int minCalls = 0;
        int resCalls = 0;
        int deadCalls = 0;
        sm.BeginMinimize(w1, 0.0, [&] { ++minCalls; }, true);
        sm.BeginRestore(w1, 0.0, [&] { ++resCalls; });
        sm.BeginRestore(w2, 0.0, [&] { ++deadCalls; });
        auto drained = sm.CancelOnDeviceLost([&](HWND h) { return h == w1; });
        EXPECT_TRUE(sm.Empty() && drained.size() == 2) << "CancelOnDeviceLost collects valid pending minimize and restore";
        for (const auto& fn : drained)
            fn();
        EXPECT_TRUE(minCalls == 1 && resCalls == 1 && deadCalls == 0) << "valid callbacks invoked once, invalid window skipped";
        EXPECT_TRUE(sm.DrainOnShutdown([&](HWND) { return true; }).empty()) << "subsequent DrainOnShutdown is idempotent";
    }

    // 6. Quick clicks (#300): a restore while the window's minimize flies turns it back from where it is; a
    // restore while one pours out starts no second flight.
    {
        atrium::GenieFlightStateMachine sm({.flightMs = 400.0});
        int resCalls = 0;
        const uint64_t id = sm.BeginMinimize(w1, 0.0, nullptr, false);
        sm.Tick(100.0);
        EXPECT_TRUE(sm.TurnsBack(w1) && !sm.TurnsBack(w2)) << "a flying minimize can turn back";
        EXPECT_TRUE(sm.BeginRestore(w1, 100.0, [&] { ++resCalls; }) == id && sm.Count() == 1) << "the restore turns the minimize back, no second flight";
        sm.Tick(100.0);
        const auto turned = sm.ActiveFrames();
        ASSERT_EQ(turned.size(), 1u) << "it pours out from where the minimize was";
        EXPECT_TRUE(turned[0].isRestore && turned[0].phase == atrium::GenieFlightPhase::PouringOut && std::abs(turned[0].meshT - 0.25f) < 0.01f)
            << "it pours out from where the minimize was";
        EXPECT_TRUE(sm.BeginRestore(w1, 150.0, [&] { ++resCalls; }) == id && sm.Count() == 1) << "a second restore while pouring out starts none";
        for (const auto& fn : sm.Tick(200.0))
            fn();
        EXPECT_EQ(resCalls, 1) << "the window comes up once, as the turned flight lands";
    }
}

TEST(GenieMeshTest, GenieSceneEvaluation)
{
    auto pic = MakeTestPicture(400, 300);
    atrium::GenieFlightDraw draw;
    draw.flightId = 42;
    draw.pictureId = 7;
    draw.image = std::shared_ptr<const atrium::IconImage>(pic, &pic->image);
    draw.picWidth = pic->width;
    draw.picHeight = pic->height;
    draw.fromRect = {100, 100, 500, 400};
    draw.toRect = {280, 1010, 330, 1060};

    // CoverWait: static cover frame at t=0, opacity=1.
    draw.phase = atrium::GenieFlightPhase::CoverWait;
    draw.phaseStartMs = 1000.0;
    {
        const auto ev = atrium::EvaluateGenieFlightAt(draw, 1020.0);
        EXPECT_TRUE(ev.meshT == 0.0f && ev.opacity == 1.0f && !ev.animating && !ev.pourFinished) << "CoverWait evaluation mismatch";
    }

    // Flying: animates t=0..1 over flightMs, fades tail after 0.86.
    draw.phase = atrium::GenieFlightPhase::Flying;
    draw.phaseStartMs = 1000.0;
    {
        const auto mid = atrium::EvaluateGenieFlightAt(draw, 1000.0 + 0.5 * atrium::kGenieFlightMs);
        EXPECT_TRUE(std::abs(mid.meshT - 0.5f) < 1e-4f && mid.opacity == 1.0f && mid.animating && !mid.pourFinished) << "Flying midpoint evaluation mismatch";
        const auto end = atrium::EvaluateGenieFlightAt(draw, 1000.0 + atrium::kGenieFlightMs);
        EXPECT_TRUE(end.meshT == 1.0f && end.opacity == 0.0f && !end.animating) << "Flying end evaluation mismatch";
    }

    // PouringOut: animates t=1..0 and signals pourFinished when elapsed >= flightMs.
    draw.phase = atrium::GenieFlightPhase::PouringOut;
    draw.phaseStartMs = 2000.0;
    {
        const auto mid = atrium::EvaluateGenieFlightAt(draw, 2000.0 + 0.5 * atrium::kGenieFlightMs);
        EXPECT_TRUE(std::abs(mid.meshT - 0.5f) < 1e-4f && mid.animating && !mid.pourFinished) << "PouringOut midpoint evaluation mismatch";
        const auto landed = atrium::EvaluateGenieFlightAt(draw, 2000.0 + atrium::kGenieFlightMs);
        EXPECT_TRUE(landed.meshT == 0.0f && landed.opacity == 1.0f && !landed.animating && landed.pourFinished)
            << "PouringOut landing must signal pourFinished";
    }

    // RestoreHolding: static opaque hold.
    draw.phase = atrium::GenieFlightPhase::RestoreHolding;
    {
        const auto hold = atrium::EvaluateGenieFlightAt(draw, 3000.0);
        EXPECT_TRUE(hold.meshT == 0.0f && hold.opacity == 1.0f && !hold.animating && !hold.pourFinished) << "RestoreHolding evaluation mismatch";
    }

    // Dissolving: fades opacity 1..0 over dissolveMs.
    draw.phase = atrium::GenieFlightPhase::Dissolving;
    draw.phaseStartMs = 3000.0;
    {
        const auto mid = atrium::EvaluateGenieFlightAt(draw, 3000.0 + 0.5 * atrium::kGenieDissolveMs);
        EXPECT_TRUE(mid.meshT == 0.0f && mid.opacity > 0.4f && mid.opacity < 0.6f && mid.animating) << "Dissolving midpoint evaluation mismatch";
        const auto done = atrium::EvaluateGenieFlightAt(draw, 3000.0 + atrium::kGenieDissolveMs);
        EXPECT_TRUE(done.meshT == 0.0f && done.opacity == 0.0f && !done.animating) << "Dissolving end evaluation mismatch";
    }

    // GenieSceneSnapshot builds tight overlay bounds across concurrent flights.
    atrium::GenieSceneSnapshot scene;
    scene.seq = 1;
    scene.epoch = 3;
    const std::array<RECT, 4> rects = {draw.fromRect, draw.toRect, {700, 120, 1200, 620}, {900, 1010, 950, 1060}};
    scene.overlayBounds = atrium::ComputeTightFlightBounds(rects, {0, 0, 1920, 1080}, 8);
    scene.flights.push_back(draw);
    EXPECT_TRUE(scene.overlayBounds.left == 92 && scene.overlayBounds.top == 92 && scene.overlayBounds.right == 1208 && scene.overlayBounds.bottom == 1068)
        << "GenieSceneSnapshot tight overlay bounds mismatch";
}

TEST(GenieMeshTest, SnapshotMatchesLiveIdentity)
{
    const HWND w1 = FakeHwnd(0x2001);
    const HWND w2 = FakeHwnd(0x2002);

    const atrium::WindowSnapshotKey captured{w1, 4242, 0};
    EXPECT_TRUE(atrium::SnapshotMatchesLiveIdentity(captured, {w1, 4242, 9})) << "matching HWND and PID must pass regardless of generation";
    EXPECT_FALSE(atrium::SnapshotMatchesLiveIdentity({w1, 0, 0}, {w1, 4242, 1})) << "uncaptured key (pid == 0) must be rejected";
    EXPECT_FALSE(atrium::SnapshotMatchesLiveIdentity(captured, {w1, 0, 1})) << "invalid live key (pid == 0) must be rejected";
    EXPECT_FALSE(atrium::SnapshotMatchesLiveIdentity(captured, {w1, 4243, 1})) << "recycled HWND with different PID must be rejected";
    EXPECT_FALSE(atrium::SnapshotMatchesLiveIdentity(captured, {w2, 4242, 1})) << "mismatched non-null HWND must be rejected";
}

TEST(GenieMeshTest, CoverReadyNotifyInvariants)
{
    const HWND w1 = FakeHwnd(0x7001);
    atrium::GenieFlightStateMachine sm;
    int minCalls = 0;
    const uint64_t id = sm.BeginMinimize(w1, 100.0, [&] { ++minCalls; }, true);

    std::unordered_set<uint64_t> reportedFirstFrames;
    std::unordered_set<uint64_t> reportedPourDone;

    // Texture upload / draw skipped: must NOT emit CoverReady so window is not minimized over a blank frame.
    const atrium::GeniePresentedFlags failedDraw = atrium::EvaluateGenieFlightNotify(id, false, false, reportedFirstFrames, reportedPourDone);
    EXPECT_TRUE(!failedDraw.notify && !failedDraw.firstFrame && !reportedFirstFrames.contains(id)) << "undrawn flight must not emit first-frame CoverReady";
    EXPECT_TRUE(sm.Tick(120.0).empty() && minCalls == 0) << "CoverWait holds until real draw or CoverTimeout";

    // CoverTimeout still releases minimize if draw never succeeds.
    for (const auto& fn : sm.Tick(100.0 + atrium::kGenieCoverTimeoutMs))
        fn();
    EXPECT_EQ(minCalls, 1) << "failed-draw flight falls back to CoverTimeout cleanly";

    // Subsequent successful draw emits first-frame notification once and deduplicates later frames.
    const atrium::GeniePresentedFlags firstDraw = atrium::EvaluateGenieFlightNotify(id, true, false, reportedFirstFrames, reportedPourDone);
    EXPECT_TRUE(firstDraw.notify && firstDraw.firstFrame && !firstDraw.pourDone) << "first actual draw emits CoverReady once";
    const atrium::GeniePresentedFlags secondDraw = atrium::EvaluateGenieFlightNotify(id, true, false, reportedFirstFrames, reportedPourDone);
    EXPECT_TRUE(!secondDraw.notify && !secondDraw.firstFrame) << "duplicate draw must not re-emit first-frame notification";

    // Pour-finished notification fires even if final frame skipped drawing, and deduplicates afterwards.
    const uint64_t restoreId = 99;
    const atrium::GeniePresentedFlags pourDone = atrium::EvaluateGenieFlightNotify(restoreId, false, true, reportedFirstFrames, reportedPourDone);
    EXPECT_TRUE(pourDone.notify && !pourDone.firstFrame && pourDone.pourDone) << "pourFinished notifies restore completion";
    const atrium::GeniePresentedFlags pourDoneDup = atrium::EvaluateGenieFlightNotify(restoreId, false, true, reportedFirstFrames, reportedPourDone);
    EXPECT_TRUE(!pourDoneDup.notify && !pourDoneDup.pourDone) << "duplicate pourFinished must not re-notify";
}

TEST(GenieMeshTest, GenieCutoutPack)
{
    const RECT surf{100, 100, 1900, 1080};

    // 1. Disjoint rect produces zero cutouts.
    const std::array<RECT, 1> disjoint{{{0, 0, 90, 90}}};
    const atrium::GenieCutoutPack emptyPack = atrium::BuildGenieCutoutPack(disjoint, surf);
    EXPECT_EQ(emptyPack.count, 0) << "disjoint rect must yield empty cutout pack";

    // 2. Partial bottom-bar overlap translates exact surface-local bounds.
    const std::array<RECT, 1> bottomBar{{{400, 1000, 1500, 1120}}};
    const atrium::GenieCutoutPack single = atrium::BuildGenieCutoutPack(bottomBar, surf);
    ASSERT_EQ(single.count, 1) << "overlapping bar rect must translate cleanly to surface-local pixel coordinates";
    EXPECT_EQ(single.rects[0], (std::array<float, 4>{300.0f, 900.0f, 1400.0f, 980.0f}))
        << "overlapping bar rect must translate cleanly to surface-local pixel coordinates";

    // 3. Multi-monitor: 1 overlapping + 1 disjoint + empty/inverted ignored -> 1 cutout.
    const std::array<RECT, 4> mixed{{
        {3000, 900, 3800, 1000},
        {500, 500, 500, 600},
        {800, 700, 700, 800},
        {50, 950, 300, 1020},
    }};
    const atrium::GenieCutoutPack filtered = atrium::BuildGenieCutoutPack(mixed, surf);
    ASSERT_EQ(filtered.count, 1) << "disjoint and empty/inverted rects must be skipped";
    EXPECT_EQ(filtered.rects[0], (std::array<float, 4>{0.0f, 850.0f, 200.0f, 920.0f})) << "disjoint and empty/inverted rects must be skipped";

    // 4. More than kMaxGenieCutouts intersecting rects cap at kMaxGenieCutouts.
    const std::array<RECT, 6> many{{
        {110, 110, 200, 200},
        {210, 110, 300, 200},
        {310, 110, 400, 200},
        {410, 110, 500, 200},
        {510, 110, 600, 200},
        {610, 110, 700, 200},
    }};
    const atrium::GenieCutoutPack capped = atrium::BuildGenieCutoutPack(many, surf);
    ASSERT_EQ(capped.count, static_cast<int>(atrium::kMaxGenieCutouts)) << "cutout pack must cap at kMaxGenieCutouts";
    EXPECT_EQ(capped.rects[3], (std::array<float, 4>{310.0f, 10.0f, 400.0f, 100.0f})) << "cutout pack must cap at kMaxGenieCutouts";
}

TEST(GenieMeshTest, GenieSpeedPresets)
{
    const atrium::GenieTiming fastest = atrium::GenieTimingForSpeed(L"fastest");
    const atrium::GenieTiming fast = atrium::GenieTimingForSpeed(L"fast");
    const atrium::GenieTiming normal = atrium::GenieTimingForSpeed(L"normal");
    const atrium::GenieTiming slow = atrium::GenieTimingForSpeed(L"slow");
    EXPECT_TRUE(fastest.flightMs == 280.0 && fastest.dissolveMs == 95.0) << "fastest speed timing mismatch";
    EXPECT_TRUE(fast.flightMs == 400.0 && fast.dissolveMs == 125.0) << "fast speed timing mismatch";
    EXPECT_TRUE(normal.flightMs == 560.0 && normal.dissolveMs == 160.0) << "normal speed timing mismatch";
    EXPECT_TRUE(slow.flightMs == 760.0 && slow.dissolveMs == 200.0) << "slow speed timing mismatch";

    for (const wchar_t* invalid : {L"", L"turbo", L"NORMAL"}) {
        const atrium::GenieTiming fallback = atrium::GenieTimingForSpeed(invalid);
        EXPECT_TRUE(fallback.flightMs == atrium::kGenieFlightMs && fallback.dissolveMs == atrium::kGenieDissolveMs)
            << "invalid genie speed must fall back to normal";
    }

    const HWND w1 = FakeHwnd(0x8001);
    atrium::GenieFlightStateMachine sm;
    atrium::GenieFlightConfig cfg = sm.Config();
    cfg.flightMs = fastest.flightMs;
    cfg.dissolveMs = fastest.dissolveMs;
    sm.SetConfig(cfg);
    EXPECT_TRUE(sm.Config().flightMs == 280.0 && sm.Config().dissolveMs == 95.0) << "SetConfig must update state machine config";

    int minCalls = 0;
    sm.BeginMinimize(w1, 100.0, [&] { ++minCalls; }, false);
    EXPECT_EQ(minCalls, 1) << "immediate minimize runs callback once";
    EXPECT_TRUE(sm.Tick(100.0 + 140.0).empty() && !sm.Empty()) << "custom fastest minimize stays active at midpoint";
    ASSERT_FALSE(sm.ActiveFrames().empty()) << "custom fastest minimize stays active at midpoint";
    EXPECT_LT(std::abs(sm.ActiveFrames()[0].meshT - 0.5f), 1e-4f) << "custom fastest minimize midpoint t mismatch";
    EXPECT_TRUE(sm.Tick(100.0 + 279.0).empty() && !sm.Empty()) << "custom fastest minimize stays active before flightMs";
    EXPECT_TRUE(sm.Tick(100.0 + 280.0).empty() && sm.Empty()) << "custom fastest minimize completes at flightMs";

    cfg.flightMs = slow.flightMs;
    cfg.dissolveMs = slow.dissolveMs;
    sm.SetConfig(cfg);
    int resCalls = 0;
    const uint64_t restoreId = sm.BeginRestore(w1, 0.0, [&] { ++resCalls; });
    EXPECT_TRUE(sm.Tick(560.0).empty() && resCalls == 0) << "custom slow restore must not finish at default flightMs";
    auto due = sm.Tick(760.0);
    EXPECT_EQ(due.size(), 1u) << "custom slow restore must emit callback at slow flightMs";
    for (const auto& fn : due)
        fn();
    EXPECT_EQ(resCalls, 1) << "custom slow restore callback runs once";
    sm.NotifyRestoreContentObserved(restoreId, 780.0);
    const double settled = 780.0 + atrium::kGenieRestoreSettleMs;
    EXPECT_TRUE(sm.Tick(settled).empty() && !sm.Empty()) << "restore enters Dissolving once content observed has settled";
    ASSERT_FALSE(sm.ActiveFrames().empty()) << "restore enters Dissolving once content observed has settled";
    EXPECT_EQ(sm.ActiveFrames()[0].phase, atrium::GenieFlightPhase::Dissolving) << "restore enters Dissolving once content observed has settled";
    EXPECT_TRUE(sm.Tick(settled + 199.0).empty() && !sm.Empty()) << "custom slow dissolve must stay active before dissolveMs";
    EXPECT_TRUE(sm.Tick(settled + 200.0).empty() && sm.Empty()) << "custom slow dissolve completes at dissolveMs";

    // Changing config mid-flight must snapshot per-flight timing so active animations stay monotonic.
    cfg.flightMs = slow.flightMs;
    cfg.dissolveMs = slow.dissolveMs;
    sm.SetConfig(cfg);
    sm.BeginMinimize(w1, 0.0, nullptr, false);
    cfg.flightMs = fastest.flightMs;
    cfg.dissolveMs = fastest.dissolveMs;
    sm.SetConfig(cfg);
    EXPECT_TRUE(sm.Tick(380.0).empty() && !sm.Empty()) << "mid-flight SetConfig must not prematurely end active slow minimize";
    ASSERT_FALSE(sm.ActiveFrames().empty()) << "mid-flight SetConfig must preserve initial flightMs";
    EXPECT_LT(std::abs(sm.ActiveFrames()[0].meshT - 0.5f), 1e-4f) << "mid-flight SetConfig must preserve initial flightMs";
    EXPECT_TRUE(sm.Tick(760.0).empty() && sm.Empty()) << "snapshotted active flight completes at its initial flightMs";
}

} // namespace
