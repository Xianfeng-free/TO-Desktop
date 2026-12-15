// Converts a clipped scRGB FP16 (DXGI_FORMAT_R16G16B16A16_FLOAT) ROI copy into
// sRGB SDR (DXGI_FORMAT_B8G8R8A8_UNORM), normalizing by the display's SDR white
// level, rolling off HDR peaks above 1.0 without altering SDR [0, 1], and clamping
// off-monitor ROI borders in the same pass.
cbuffer HdrBackdropParams : register(b0)
{
    int2 DstOffset;      // clipped source origin inside ROI texture
    int2 SrcExtent;      // clipped source width, height in HdrSource
    float SdrWhiteScale; // SDR white level / 80 nits (>= 0.5)
    float3 Pad;
};
Texture2D HdrSource : register(t0);

float LinearToSrgbChannel(float x)
{
    x = saturate(x);
    return x <= 0.0031308 ? x * 12.92 : 1.055 * pow(max(x, 0.0031308), 1.0 / 2.4) - 0.055;
}

float4 PS(float4 position : SV_Position) : SV_Target
{
    int2 pixel = clamp(int2(position.xy) - DstOffset, int2(0, 0), SrcExtent - 1);
    float3 scrgb = HdrSource.Load(int3(pixel, 0)).rgb;
    float3 c = max(scrgb, 0.0) / max(SdrWhiteScale, 0.5);
    float peak = max(c.r, max(c.g, c.b));
    if (peak > 1.0) {
        float3 scaled = c / peak;
        float highlightDesat = 0.35 * saturate((peak - 1.0) / 4.0);
        c = lerp(scaled, float3(1.0, 1.0, 1.0), highlightDesat);
    }
    return float4(LinearToSrgbChannel(c.r), LinearToSrgbChannel(c.g), LinearToSrgbChannel(c.b), 1.0);
}
