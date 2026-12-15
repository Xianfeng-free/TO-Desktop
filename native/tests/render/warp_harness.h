// Shared headless D3D11 WARP fixtures, synthetic textures, and staging readback helpers for render tests.
#pragma once

#include "render/continuous_corners.h"
#include "render/glass_renderer.h"
#include "render/gpu.h"

#include <d2d1_3.h>
#include <d3d11.h>
#include <dwrite_3.h>
#include <dxgi1_2.h>
#include <gtest/gtest.h>
#include <objbase.h>
#include <winrt/base.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

namespace atrium::render_test {

struct BgraPixel {
    uint8_t b = 0;
    uint8_t g = 0;
    uint8_t r = 0;
    uint8_t a = 0;
};

struct BgraImage {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> pixels; // tightly packed width * height * 4 BGRA bytes

    BgraPixel At(int x, int y) const
    {
        if (x < 0 || x >= width || y < 0 || y >= height)
            return {};
        const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4;
        return {pixels[idx], pixels[idx + 1], pixels[idx + 2], pixels[idx + 3]};
    }

    double RegionMeanLuma(int x0, int y0, int x1, int y1) const
    {
        x0 = std::max(0, x0);
        y0 = std::max(0, y0);
        x1 = std::min(width, x1);
        y1 = std::min(height, y1);
        double sum = 0.0;
        int count = 0;
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                const BgraPixel p = At(x, y);
                sum += (0.2126 * p.r + 0.7152 * p.g + 0.0722 * p.b) / 255.0;
                ++count;
            }
        }
        return count > 0 ? sum / count : 0.0;
    }

    bool AllPremultipliedValid() const
    {
        for (size_t i = 0; i + 3 < pixels.size(); i += 4) {
            if (pixels[i] > pixels[i + 3] || pixels[i + 1] > pixels[i + 3] || pixels[i + 2] > pixels[i + 3])
                return false;
        }
        return true;
    }
};

struct WarpD2dSurface {
    winrt::com_ptr<ID3D11Texture2D> texture;
    winrt::com_ptr<ID2D1Factory3> factory;
    winrt::com_ptr<ID2D1Device2> d2dDevice;
    winrt::com_ptr<ID2D1DeviceContext2> d2d;
    winrt::com_ptr<ID2D1Bitmap1> target;
    winrt::com_ptr<IDWriteFactory3> dwrite;
};

inline winrt::com_ptr<ID3D11Texture2D> MakeBgraTexture(const Gpu& gpu, int width, int height, const std::vector<uint8_t>& bgra)
{
    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(width);
    td.Height = static_cast<UINT>(height);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = bgra.data();
    init.SysMemPitch = static_cast<UINT>(width * 4);
    winrt::com_ptr<ID3D11Texture2D> tex;
    winrt::check_hresult(gpu.device->CreateTexture2D(&td, &init, tex.put()));
    return tex;
}

inline winrt::com_ptr<ID3D11Texture2D> MakeSolidBgraTexture(const Gpu& gpu, int width, int height, BgraPixel p)
{
    std::vector<uint8_t> bgra(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
    for (size_t i = 0; i < bgra.size(); i += 4) {
        bgra[i] = p.b;
        bgra[i + 1] = p.g;
        bgra[i + 2] = p.r;
        bgra[i + 3] = p.a;
    }
    return MakeBgraTexture(gpu, width, height, bgra);
}

inline winrt::com_ptr<ID3D11Texture2D> MakeCheckerBgraTexture(const Gpu& gpu, int width, int height, int cellPx, BgraPixel a, BgraPixel b)
{
    std::vector<uint8_t> bgra(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const bool odd = (((x / cellPx) + (y / cellPx)) & 1) != 0;
            const BgraPixel p = odd ? b : a;
            const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4;
            bgra[i] = p.b;
            bgra[i + 1] = p.g;
            bgra[i + 2] = p.r;
            bgra[i + 3] = p.a;
        }
    }
    return MakeBgraTexture(gpu, width, height, bgra);
}

inline winrt::com_ptr<ID3D11Texture2D> MakeStepEdgeBgraTexture(const Gpu& gpu, int width, int height, int splitX, BgraPixel left, BgraPixel right)
{
    std::vector<uint8_t> bgra(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const BgraPixel p = x < splitX ? left : right;
            const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4;
            bgra[i] = p.b;
            bgra[i + 1] = p.g;
            bgra[i + 2] = p.r;
            bgra[i + 3] = p.a;
        }
    }
    return MakeBgraTexture(gpu, width, height, bgra);
}

inline void WaitForGpuIdle(const Gpu& gpu)
{
    D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0};
    winrt::com_ptr<ID3D11Query> query;
    winrt::check_hresult(gpu.device->CreateQuery(&qd, query.put()));
    gpu.context->End(query.get());
    gpu.context->Flush();
    const ULONGLONG deadline = GetTickCount64() + 5000;
    while (gpu.context->GetData(query.get(), nullptr, 0, 0) == S_FALSE && GetTickCount64() < deadline)
        SwitchToThread();
}

inline std::optional<Readback> PollGlassReadback(const Gpu& gpu, GlassRenderer& glass)
{
    WaitForGpuIdle(gpu);
    return glass.Poll();
}

inline BgraImage ReadbackBgra(const Gpu& gpu, ID3D11Texture2D* tex)
{
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.MiscFlags = 0;
    td.MipLevels = 1;
    winrt::com_ptr<ID3D11Texture2D> staging;
    winrt::check_hresult(gpu.device->CreateTexture2D(&td, nullptr, staging.put()));
    gpu.context->CopySubresourceRegion(staging.get(), 0, 0, 0, 0, tex, 0, nullptr);
    WaitForGpuIdle(gpu);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    winrt::check_hresult(gpu.context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped));
    BgraImage out;
    out.width = static_cast<int>(td.Width);
    out.height = static_cast<int>(td.Height);
    out.pixels.resize(static_cast<size_t>(out.width) * static_cast<size_t>(out.height) * 4);
    const auto* src = static_cast<const uint8_t*>(mapped.pData);
    const size_t rowBytes = static_cast<size_t>(out.width) * 4;
    for (int y = 0; y < out.height; ++y)
        std::memcpy(out.pixels.data() + static_cast<size_t>(y) * rowBytes, src + static_cast<size_t>(y) * mapped.RowPitch, rowBytes);
    gpu.context->Unmap(staging.get(), 0);
    return out;
}

inline WarpD2dSurface CreateWarpD2dTarget(const Gpu& gpu, int width, int height)
{
    WarpD2dSurface s;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(width);
    td.Height = static_cast<UINT>(height);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    winrt::check_hresult(gpu.device->CreateTexture2D(&td, nullptr, s.texture.put()));

    winrt::check_hresult(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(s.factory.put())));
    auto dxgi = gpu.device.as<IDXGIDevice>();
    winrt::check_hresult(s.factory->CreateDevice(dxgi.get(), s.d2dDevice.put()));
    winrt::check_hresult(s.d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, s.d2d.put()));
    s.d2d->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    auto dxgiSurface = s.texture.as<IDXGISurface>();
    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                                         D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    winrt::check_hresult(s.d2d->CreateBitmapFromDxgiSurface(dxgiSurface.get(), &bp, s.target.put()));
    winrt::check_hresult(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory3), reinterpret_cast<IUnknown**>(s.dwrite.put())));
    return s;
}

} // namespace atrium::render_test
