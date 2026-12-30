Texture2D captured : register(t0);
Texture2D picture : register(t1);
Texture2D<float> message : register(t2);
SamplerState def_sampler : register(s0);

// Matches constants_t in launch_splash_renderer.cpp.
cbuffer launch_splash_cbuffer : register(b2) {
    float4 text_color;
    float2 size;            // Pixels.
    float2 spinner_center;  // Pixels.
    float spinner_radius;   // Pixels.
    float spinner_turn;     // 0 to 1.
    float spinner_opacity;
    float opacity;
    float message_top;      // Share of the height.
    float message_bottom;
    float white;            // scRGB value of white, or 0 for sRGB output.
    float brightness;       // 0 is black.
};

#include "include/base_vs_types.hlsl"

float3 RemoveSRGBCurve(float3 x)
{
    return x < 0.04045 ? x / 12.92 : pow((abs(x) + 0.055) / 1.055, 2.4);
}

float spinner(float2 position)
{
    float2 offset = position - spinner_center;
    float half_width = max(spinner_radius * 0.11, 1.0);
    float ring = saturate(half_width + 0.5 - abs(length(offset) - spinner_radius));
    // Brightest at the head, fading behind it.
    float angle = atan2(offset.x, -offset.y) / 6.2831853;
    float behind = frac(angle - spinner_turn);
    return ring * (0.2 + 0.8 * saturate((behind - 0.25) / 0.75)) * spinner_opacity;
}

float4 main_ps(vertex_t input) : SV_Target
{
    float2 uv = input.tex_coord;
    float3 splash = picture.SampleLevel(def_sampler, uv, 0).rgb;
    float row = (uv.y - message_top) / (message_bottom - message_top);
    float text = row > 0 && row < 1 ? message.SampleLevel(def_sampler, float2(uv.x, row), 0) : 0;
    splash = lerp(splash, text_color.rgb, max(text, spinner(uv * size)));
    splash *= brightness;
    if (white > 0) {
        splash = RemoveSRGBCurve(splash) * white;
    }
    return float4(lerp(captured.SampleLevel(def_sampler, uv, 0).rgb, splash, opacity), 1);
}
