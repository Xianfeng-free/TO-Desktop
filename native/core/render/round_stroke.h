// The round-capped, round-joined stroke every arc and capsule uses: made once
// per Direct2D factory in a caller-owned cache instead of on every draw.
#pragma once

#include <d2d1_1.h>
#include <winrt/base.h>

#include <utility>

namespace atrium {

struct RoundStrokeCache {
    winrt::com_ptr<ID2D1Factory> factory;
    winrt::com_ptr<ID2D1StrokeStyle> style;

    void Clear()
    {
        style = nullptr;
        factory = nullptr;
    }
};

inline ID2D1StrokeStyle* RoundStroke(ID2D1RenderTarget* target, RoundStrokeCache* cache = nullptr)
{
    if (!target || !cache)
        return nullptr;
    winrt::com_ptr<ID2D1Factory> factory;
    target->GetFactory(factory.put());
    if (!factory)
        return nullptr;
    if (cache->factory.get() != factory.get() || !cache->style) {
        cache->style = nullptr;
        cache->factory = nullptr;
        if (FAILED(
                factory->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND),
                                           nullptr, 0, cache->style.put())) ||
            !cache->style)
            return nullptr;
        cache->factory = std::move(factory);
    }
    return cache->style.get();
}

} // namespace atrium
