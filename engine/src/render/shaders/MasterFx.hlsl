// MasterFx.hlsl — the effects of the master video channel, over the whole frame.
//
// Each blends picture A into picture B at progress t. The channel binds the
// same frame as both and draws at t = Intensity / 2: every effect is at full
// strength halfway. The mode numbers are shaderModeFor()'s (MasterFxRenderer.cpp).
//
// Compile: fxc /T ps_5_0 /E PSMain /Fh MasterFxPS.h /Vn g_MasterFxPS MasterFx.hlsl

Texture2D pictureA : register(t0);
Texture2D pictureB : register(t1);
SamplerState linearSampler : register(s0);

cbuffer MasterFxConstants : register(b2)
{
    int mode;
    float t;
    float angleRad;
    float zoomAmount;
    float pixelateMaxBlockPx;
    float glitchIntensity;
    float glitchBlockPx;
    float blurRadiusPx;
    float displacementAmount;
    float displacementScale;
    int effectSeed;
    float pad0;
};

struct VSOutput
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

bool uvInBounds(float2 uv)
{
    return all(uv >= 0.0) && all(uv <= 1.0);
}

float stableNoise(float2 cell)
{
    float3 p3 = frac(float3(cell.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}

float stableNoiseSeeded(float2 cell, float seed)
{
    return stableNoise(cell + float2(seed * 0.06711056, seed * 0.00583715));
}

float valueNoise(float2 p, float seed)
{
    const float2 cell = floor(p);
    const float2 f = frac(p);
    const float2 blend = f * f * (3.0 - 2.0 * f);
    const float a = stableNoiseSeeded(cell, seed);
    const float b = stableNoiseSeeded(cell + float2(1.0, 0.0), seed);
    const float c = stableNoiseSeeded(cell + float2(0.0, 1.0), seed);
    const float d = stableNoiseSeeded(cell + float2(1.0, 1.0), seed);
    return lerp(lerp(a, b, blend.x), lerp(c, d, blend.x), blend.y);
}

float4 blendedPicture(float2 uv, float progress)
{
    if (!uvInBounds(uv)) return float4(0.0, 0.0, 0.0, 1.0);
    return lerp(pictureA.Sample(linearSampler, uv),
                pictureB.Sample(linearSampler, uv), progress);
}

float4 PSMain(VSOutput input) : SV_Target
{
    const float progress = saturate(t);
    const float4 colorA = pictureA.Sample(linearSampler, input.uv);
    const float4 colorB = pictureB.Sample(linearSampler, input.uv);

    // Exact shoulders: t = 0 is a plain copy of A.
    if (progress <= 0.0) return colorA;
    if (progress >= 1.0) return colorB;

    // Centered zoom-through. Both samples stay full-frame (scale >= 1), which
    // avoids exposed borders while A pushes in and B settles to its native size.
    if (mode == 4)
    {
        const float scaleA = 1.0 + zoomAmount * progress;
        const float scaleB = 1.0 + zoomAmount * (1.0 - progress);
        const float2 uvA = (input.uv - 0.5) / scaleA + 0.5;
        const float2 uvB = (input.uv - 0.5) / scaleB + 0.5;
        return lerp(pictureA.Sample(linearSampler, uvA),
                    pictureB.Sample(linearSampler, uvB), progress);
    }

    // Out-Then-In: each easing half owns one side of an exact opaque-black pin.
    if (mode == 6)
    {
        const float4 black = float4(0.0, 0.0, 0.0, 1.0);
        if (progress <= 0.5) return lerp(colorA, black, progress * 2.0);
        return lerp(black, colorB, (progress - 0.5) * 2.0);
    }

    // Pixelate peaks at t = 0.5 and resolves symmetrically. The pictures still
    // crossfade underneath, avoiding a discontinuous source switch at t=0.5.
    if (mode == 8)
    {
        uint width, height;
        pictureA.GetDimensions(width, height);
        const float2 dimensions = max(float2(width, height), 1.0);
        const float envelope = sin(progress * 3.14159265359);
        const float blockPx = max(round(lerp(1.0, pixelateMaxBlockPx, envelope)), 1.0);
        const float2 pixelCenter = (floor(input.pos.xy / blockPx) + 0.5) * blockPx;
        const float2 blockUv = saturate(pixelCenter / dimensions);
        return lerp(pictureA.Sample(linearSampler, blockUv),
                    pictureB.Sample(linearSampler, blockUv), progress);
    }

    // Deterministic VJ glitch: quantized progress drives stable horizontal slice
    // jumps while RGB channels separate around the displaced sample. No wall-clock
    // or mutable random state enters this calculation.
    if (mode == 9)
    {
        uint width, height;
        pictureA.GetDimensions(width, height);
        const float2 dimensions = max(float2(width, height), 1.0);
        const float envelope = sin(progress * 3.14159265359) * glitchIntensity;
        const float stripe = floor(input.pos.y / max(round(glitchBlockPx), 4.0));
        const float phase = floor(progress * 24.0);
        const float jumpNoise = stableNoiseSeeded(float2(stripe, phase), effectSeed);
        const float gate = step(0.42, stableNoiseSeeded(float2(stripe + 19.0, phase), effectSeed));
        const float jumpPx = (jumpNoise * 2.0 - 1.0) * dimensions.x * 0.075 * envelope * gate;
        const float2 jumpUv = float2(jumpPx / dimensions.x, 0.0);
        const float splitPx = (2.0 + 10.0 * jumpNoise) * envelope;
        const float2 splitUv = float2(splitPx / dimensions.x, 0.0);
        const float4 base = blendedPicture(input.uv + jumpUv, progress);
        const float red = blendedPicture(input.uv + jumpUv + splitUv, progress).r;
        const float blue = blendedPicture(input.uv + jumpUv - splitUv, progress).b;
        return float4(red, base.g, blue, base.a);
    }

    // Five-tap directional blur. Radius peaks at t = 0.5.
    if (mode == 10)
    {
        uint width, height;
        pictureA.GetDimensions(width, height);
        const float2 dimensions = max(float2(width, height), 1.0);
        const float radius = blurRadiusPx * sin(progress * 3.14159265359);
        const float2 axis = float2(cos(angleRad), sin(angleRad)) / dimensions;
        float4 result = blendedPicture(input.uv, progress) * 0.38774;
        result += blendedPicture(input.uv + axis * radius * 0.5, progress) * 0.24477;
        result += blendedPicture(input.uv - axis * radius * 0.5, progress) * 0.24477;
        result += blendedPicture(input.uv + axis * radius, progress) * 0.06136;
        result += blendedPicture(input.uv - axis * radius, progress) * 0.06136;
        return result;
    }

    // Procedural two-axis displacement. Two seeded value-noise fields form a
    // stable vector field, with opposing A/B motion that peaks at t = 0.5.
    if (mode == 11)
    {
        const float envelope = sin(progress * 3.14159265359) * displacementAmount;
        const float2 noisePoint = input.uv * displacementScale;
        const float2 field = float2(
            valueNoise(noisePoint, effectSeed),
            valueNoise(noisePoint + float2(17.37, 41.73), effectSeed + 101.0)
        ) * 2.0 - 1.0;
        const float2 offset = field * envelope;
        const float2 uvA = saturate(input.uv + offset * progress);
        const float2 uvB = saturate(input.uv - offset * (1.0 - progress));
        return lerp(pictureA.Sample(linearSampler, uvA),
                    pictureB.Sample(linearSampler, uvB), progress);
    }

    return lerp(colorA, colorB, progress);
}
