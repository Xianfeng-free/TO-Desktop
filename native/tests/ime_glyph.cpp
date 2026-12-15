#include "render/ime_glyph.h"
#include "render/ime_glyph_data.h"
#include "ui/surface.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>

using namespace atrium;

namespace {

TEST(ImeGlyphTest, BuiltInGlyphOutlines)
{
    for (const wchar_t* letter : {L"中", L"あ", L"가", L"A", L"a"}) {
        const ime_glyph::Glyph* g = ime_glyph::Find(letter);
        EXPECT_NE(g, nullptr) << "each of the five letters has an outline";
        if (!g)
            continue;
        EXPECT_FALSE(g->cmds.empty()) << "an outline starts with a move";
        if (!g->cmds.empty())
            EXPECT_EQ(g->cmds.front().op, ime_glyph::Op::Move) << "an outline starts with a move";
        float left = 1;
        float right = -1;
        float top = 1;
        float bottom = -1;
        for (const auto& c : g->cmds) {
            if (c.op == ime_glyph::Op::Close)
                continue;
            const float x = c.op == ime_glyph::Op::Cubic ? c.x3 : c.x1;
            const float y = c.op == ime_glyph::Op::Cubic ? c.y3 : c.y1;
            left = std::min(left, x);
            right = std::max(right, x);
            top = std::min(top, y);
            bottom = std::max(bottom, y);
        }
        EXPECT_GE(left, -0.6f) << "an outline fits in an em";
        EXPECT_LE(right, 0.6f) << "an outline fits in an em";
        EXPECT_GE(top, -0.6f) << "an outline fits in an em";
        EXPECT_LE(bottom, 0.6f) << "an outline fits in an em";
        EXPECT_LT(std::abs(left + right), 0.02f) << "an outline is centred on its ink";
        EXPECT_LT(std::abs(top + bottom), 0.02f) << "an outline is centred on its ink";
    }

    const ime_glyph::Glyph* const zhong = ime_glyph::Find(L"中");
    const ime_glyph::Glyph* const capA = ime_glyph::Find(L"A");
    ASSERT_NE(zhong, nullptr);
    ASSERT_NE(capA, nullptr);
    EXPECT_GT(zhong->cmds.size(), capA->cmds.size()) << "each letter has its own outline";

    EXPECT_EQ(ime_glyph::Find(L"р"), nullptr) << "other letters have none (drawn as text)";
    EXPECT_EQ(ime_glyph::Find(L"中文"), nullptr) << "only a single letter has an outline";
    EXPECT_EQ(ime_glyph::Find(L""), nullptr) << "only a single letter has an outline";

    EXPECT_TRUE(HasImeOutline(L"中")) << "HasImeOutline matches built-in letters";
    EXPECT_TRUE(HasImeOutline(L"A")) << "HasImeOutline matches built-in letters";
    EXPECT_FALSE(HasImeOutline(L"р")) << "HasImeOutline rejects non-outline text";
    EXPECT_FALSE(HasImeOutline(L"")) << "HasImeOutline rejects non-outline text";
}

TEST(ImeGlyphTest, DrawAndCacheReleasesComRefs)
{
    // Verify DrawImeGlyph caches into caller-owned ImeGlyphCache and releases all COM refs on Clear().
    winrt::com_ptr<ID3D11Device> d3d;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION, d3d.put(), nullptr,
                                 nullptr)))
        GTEST_SKIP() << "WARP D3D11 device unavailable";

    winrt::com_ptr<IDXGIDevice> dxgi;
    winrt::com_ptr<ID2D1Factory1> factory;
    winrt::com_ptr<ID2D1Device> d2dDevice;
    winrt::com_ptr<ID2D1DeviceContext> d2d;
    winrt::com_ptr<IDWriteFactory> dwrite;
    if (!d3d.try_as(dxgi) || FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.put())) ||
        FAILED(factory->CreateDevice(dxgi.get(), d2dDevice.put())) || FAILED(d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, d2d.put())) ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dwrite.put()))))
        GTEST_SKIP() << "D2D/DWrite device creation unavailable";

    const D2D1_BITMAP_PROPERTIES1 bp =
        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    winrt::com_ptr<ID2D1Bitmap1> target;
    winrt::com_ptr<ID2D1SolidColorBrush> brush;
    winrt::com_ptr<IDWriteTextFormat> format;
    ASSERT_TRUE(SUCCEEDED(d2d->CreateBitmap(D2D1::SizeU(32, 32), nullptr, 0, &bp, target.put())));
    ASSERT_TRUE(SUCCEEDED(d2d->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), brush.put())));
    ASSERT_TRUE(SUCCEEDED(dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 16.f,
                                                   L"", format.put())));

    d2d->SetTarget(target.get());
    ImeGlyphCache cache;
    d2d->BeginDraw();
    const D2D1_RECT_F area = D2D1::RectF(0, 0, 32, 32);
    DrawImeGlyph(d2d.get(), dwrite.get(), format.get(), L"中", area, brush.get(), D2D1::ColorF(1, 1, 1, 1), 1.f, &cache);
    DrawImeGlyph(d2d.get(), dwrite.get(), format.get(), L"A", area, brush.get(), D2D1::ColorF(1, 1, 1, 1), 1.f, &cache);
    DrawImeGlyph(d2d.get(), dwrite.get(), format.get(), L"a", area, brush.get(), D2D1::ColorF(1, 1, 1, 1), 1.f, &cache);
    DrawImeGlyph(d2d.get(), dwrite.get(), format.get(), L"р", area, brush.get(), D2D1::ColorF(1, 1, 1, 1), 1.f, &cache);
    DrawImeGlyph(d2d.get(), dwrite.get(), format.get(), L"あ", area, brush.get(), D2D1::ColorF(1, 1, 1, 1), 1.f, nullptr);
    EXPECT_TRUE(SUCCEEDED(d2d->EndDraw())) << "DrawImeGlyph renders outlines and fallback text";
    EXPECT_EQ(cache.factory.get(), factory.get()) << "ImeGlyphCache binds to the device factory";
    EXPECT_TRUE(cache.byLetter.size() == 3 && cache.byLetter.contains(L'中') && cache.byLetter.contains(L'A') && cache.byLetter.contains(L'a'))
        << "ImeGlyphCache stores only outline glyphs drawn through it";
    d2d->SetTarget(nullptr);
    brush = nullptr;
    target = nullptr;
    d2d = nullptr;
    d2dDevice = nullptr;
    cache.Clear();
    EXPECT_TRUE(!cache.factory && cache.byLetter.empty()) << "ImeGlyphCache::Clear drops all cached COM objects";
    factory->AddRef();
    const ULONG refs = factory->Release();
    EXPECT_EQ(refs, 1ul) << "no thread_local COM reference keeps the D2D factory alive";
}

TEST(ImeGlyphTest, CanvasImeGlyphRendersLowercaseAAndReleasesComRefs)
{
    winrt::com_ptr<ID3D11Device> d3d;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION, d3d.put(), nullptr,
                                 nullptr)))
        GTEST_SKIP() << "WARP D3D11 device unavailable";

    winrt::com_ptr<IDXGIDevice> dxgi;
    winrt::com_ptr<ID2D1Factory1> factory;
    winrt::com_ptr<ID2D1Device> d2dDevice;
    winrt::com_ptr<ID2D1DeviceContext> d2d;
    if (!d3d.try_as(dxgi) || FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.put())) ||
        FAILED(factory->CreateDevice(dxgi.get(), d2dDevice.put())) || FAILED(d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, d2d.put())))
        GTEST_SKIP() << "D2D device creation unavailable";

    const D2D1_BITMAP_PROPERTIES1 bp =
        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    winrt::com_ptr<ID2D1Bitmap1> target;
    ASSERT_TRUE(SUCCEEDED(d2d->CreateBitmap(D2D1::SizeU(64, 24), nullptr, 0, &bp, target.put())));

    d2d->SetTarget(target.get());
    {
        Surface surface(GetModuleHandleW(nullptr), L"Atrium ImeGlyph Test", false, 0);
        Canvas c(surface, d2d.get(), 1.f);
        c.theme = Theme::For(true);
        c.halo = true;
        d2d->BeginDraw();
        c.ImeGlyph(L"a", D2D1::RectF(0, 0, 30, 24), 13.f, c.theme.text, DWRITE_FONT_WEIGHT_MEDIUM);
        c.BeginGroup(0.5f, 1.f, 15.f, 12.f);
        c.ImeGlyph(L"р", D2D1::RectF(30, 0, 60, 24), 13.f, c.theme.text, DWRITE_FONT_WEIGHT_MEDIUM);
        c.EndGroup();
        EXPECT_TRUE(SUCCEEDED(d2d->EndDraw())) << "#392: Canvas::ImeGlyph renders lowercase 'a' outline and fallback text";
    }
    d2d->SetTarget(nullptr);
    target = nullptr;
    d2d = nullptr;
    d2dDevice = nullptr;
    factory->AddRef();
    const ULONG refs = factory->Release();
    EXPECT_EQ(refs, 1ul) << "Surface destruction drops cached IME glyph COM objects";
}

} // namespace

int main(int argc, char** argv)
{
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    ::testing::InitGoogleTest(&argc, argv);
    const int rc = RUN_ALL_TESTS();
    winrt::uninit_apartment();
    return rc;
}
