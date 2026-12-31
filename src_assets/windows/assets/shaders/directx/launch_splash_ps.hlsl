Texture2D captured : register(t0);
Texture2D picture : register(t1);
Texture2D message : register(t2);  // The text, its glow and the spinner's glow.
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
    int turns;              // Quarter turns from the captured picture to the upright splash.
    int3 padding;
};

#include "include/base_vs_types.hlsl"

float3 RemoveSRGBCurve(float3 x)
{
    return x < 0.04045 ? x / 12.92 : pow((abs(x) + 0.055) / 1.055, 2.4);
}

// Looks like the spinner of the web interface's stream page.
float spinner(float2 position)
{
    float2 offset = position - spinner_center;
    float half_width = max(spinner_radius * 0.0625, 1.0);
    float ring = saturate(half_width + 0.5 - abs(length(offset) - spinner_radius));
    // One bright quarter, with its ends smoothed over a pixel.
    float angle = atan2(offset.x, -offset.y) / 6.2831853;
    float from_middle = abs(frac(angle - spinner_turn + 0.5) - 0.5);
    float bright = saturate((0.125 - from_middle) * 6.2831853 * spinner_radius + 0.5);
    return ring * lerp(0.28, 0.9, bright) * spinner_opacity;
}

// Undoes rotate_texture_steps in base_vs.hlsl, which has the opposite sign.
float2 upright(float2 uv)
{
    switch (turns) {
        case 1:
            return float2(1 - uv.y, uv.x);
        case 2:
            return 1 - uv;
        case 3:
            return float2(uv.y, 1 - uv.x);
        default:
            return uv;
    }
}

float4 main_ps(vertex_t input) : SV_Target
{
    float2 uv = upright(input.tex_coord);
    float3 splash = picture.SampleLevel(def_sampler, uv, 0).rgb;
    float row = (uv.y - message_top) / (message_bottom - message_top);
    float3 text = row > 0 && row < 1 ? message.SampleLevel(def_sampler, float2(uv.x, row), 0).rgb : 0;
    splash *= (1 - text.g) * (1 - text.b * spinner_opacity);
    splash = lerp(splash, text_color.rgb, max(text.r, spinner(uv * size)));
    splash *= brightness;
    if (white > 0) {
        splash = RemoveSRGBCurve(splash) * white;
    }
    return float4(lerp(captured.SampleLevel(def_sampler, input.tex_coord, 0).rgb, splash, opacity), 1);
}
