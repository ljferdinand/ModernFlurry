#pragma once

namespace FlurryModernShaders {

inline constexpr const char* kHLSLSource = R"FLURRY_HLSL(
// =============================================================================
// FlurryModernShaders.hlsl (Direct3D 11 Shader Model 5.0)
// Entry points: VSMain, PSSmoke, PSKawaseDown, PSKawaseUp, PSComposite
// =============================================================================

cbuffer ModernUniforms : register(b0) {
    float4x4 uProjectionMatrix;
    float    uTimeSec;
    int      uSymmetryAxes;
    int      uMirrorAlternateAxes;
    float    uBokehStrength;
    float    uFocalDepth;
    float    uCameraOrbitSpeed;
    float    uBloomThreshold;
    float    uBloomStrength;
    float2   uTexelSize;
    float    uKawaseOffset;
    int      uPassIdx;
    float    uOutputMode;    // shared layout with ModernGPUUniforms; D3D11 takes
    float    uEdrHeadroom;   // its display information from ModernDisplayCB instead
    float    uHdrBoost;
    float    uParticleSoftness;  // was uPad0
};

/* Which display each pixel is on, for PSComposite: the same table the classic
 * presentPS reads, filled by D3D11Renderer.cpp. A spanning swap chain can cover an
 * HDR and an SDR display at once, so the tone mapping is chosen per pixel. */
struct MonitorRect {
    float4 rect;     // left, top, right, bottom, in client pixels
    float4 params;   // isHDR, sdrScale, maxScale (scRGB units, 1.0 = 80 nits), unused
};
cbuffer ModernDisplayCB : register(b1) {
    float4      uDisplay;        // x = swap chain is scRGB, y = HDR boost (1.85 Vivid), z = monitor count
    MonitorRect uMonitors[16];
};

// The trail fade's opacity, for PSTrailFade.
cbuffer ModernTrailCB : register(b2) {
    float  uTrailFade;
    float3 _trailPad;
};

// Eclipse, for PSComposite (FlurryPresetConfig::eclipseLo and eclipseHi; both 0 = off).
cbuffer ModernEclipseCB : register(b3) {
    float  uEclipseLo;
    float  uEclipseHi;
    float2 _eclipsePad;
};

/* The roam, for PSComposite (FlurryModernSimulation.h, viewOffset): each roaming view's
 * rectangle in client pixels and how far its picture shifts, in pixels, y down. A roaming
 * preset is drawn unpanned, so its trails build up around it, and its view's picture is
 * shifted here instead; what the shift brings in from outside the view is black. */
struct RoamView {
    float4 rect;     // left, top, right, bottom, in client pixels
    float4 shift;    // x, y in pixels; unused, unused
};
cbuffer ModernRoamCB : register(b4) {
    float4   uRoam;             // x = how many entries of uRoamViews are in use; 0 = nothing roams
    RoamView uRoamViews[16];
};

struct VSIn {
    float3 centerPos   : POSITION;
    float2 cornerUV    : TEXCOORD0;
    float2 tangentDir  : TEXCOORD1;
    float4 colorHDR    : COLOR0;
    float  radius      : TEXCOORD2;
    float  aspect      : TEXCOORD3;
    uint   instanceID  : SV_InstanceID;
};

struct VSOut {
    float4 position    : SV_Position;
    float2 localUV     : TEXCOORD0;
    float4 colorHDR    : COLOR0;
    float  blurFactor  : TEXCOORD1;
    float  softness    : TEXCOORD2;
};

VSOut VSMain(VSIn input) {
    VSOut output;
    float3 pos = input.centerPos;
    float2 tanDir = input.tangentDir;

    if (uSymmetryAxes > 1) {
        if (uMirrorAlternateAxes != 0 && (input.instanceID & 1u) != 0u) {
            pos.x    = -pos.x;
            tanDir.x = -tanDir.x;
        }
        float angle = (6.28318530718f * float(input.instanceID)) / float(uSymmetryAxes);
        float c = cos(angle), s = sin(angle);
        pos.xy    = float2(pos.x * c - pos.y * s, pos.x * s + pos.y * c);
        tanDir.xy = float2(tanDir.x * c - tanDir.y * s, tanDir.x * s + tanDir.y * c);
    }

    if (uCameraOrbitSpeed > 0.0f) {
        float yaw = sin(uTimeSec * uCameraOrbitSpeed) * 0.25f;
        float cy = cos(yaw), sy = sin(yaw);
        pos.xz = float2(pos.x * cy - pos.z * sy, pos.x * sy + pos.z * cy);
    }

    float blur = abs(pos.z - uFocalDepth) * uBokehStrength;
    float expandedRadius = input.radius * (1.0f + blur);

    float2 perpDir = float2(-tanDir.y, tanDir.x);
    float2 offset  = (tanDir  * (input.cornerUV.x * expandedRadius * input.aspect)) +
                     (perpDir * (input.cornerUV.y * expandedRadius));

    output.position   = mul(uProjectionMatrix, float4(pos.xy + offset, pos.z, 1.0f));
    output.localUV    = input.cornerUV;
    output.colorHDR   = input.colorHDR;
    output.blurFactor = blur;
    output.softness   = max(uParticleSoftness, lerp(0.25f, 0.95f, saturate(blur)));
    return output;
}

float4 PSSmoke(VSOut input) : SV_Target {
    float r = length(input.localUV);
    if (r > 1.0f) discard;

    float softness = input.softness;
    float alpha = 1.0f - smoothstep(1.0f - softness, 1.0f, r);
    alpha *= alpha;

    float energyNorm = 1.0f / ((1.0f + input.blurFactor) * (1.0f + input.blurFactor));
    float3 rgb = input.colorHDR.rgb * (input.colorHDR.a * alpha * energyNorm);
    return float4(rgb, 1.0f);
}

Texture2D    tSrc0         : register(t0);
Texture2D    tSrc1         : register(t1);
SamplerState sLinearClamp  : register(s0);

float4 PSKawaseDown(float4 pos : SV_Position) : SV_Target {
    float2 uv = pos.xy * uTexelSize;
    float2 halfpixel = uTexelSize * 0.5f * uKawaseOffset;

    float3 sum = tSrc0.Sample(sLinearClamp, uv).rgb * 4.0f;
    sum += tSrc0.Sample(sLinearClamp, uv - halfpixel).rgb;
    sum += tSrc0.Sample(sLinearClamp, uv + halfpixel).rgb;
    sum += tSrc0.Sample(sLinearClamp, uv + float2(halfpixel.x, -halfpixel.y)).rgb;
    sum += tSrc0.Sample(sLinearClamp, uv - float2(halfpixel.x, -halfpixel.y)).rgb;
    float3 color = sum / 8.0f;

    if (uPassIdx == 0) {
        float luma = dot(color, float3(0.2126f, 0.7152f, 0.0722f));
        float contrib = max(luma - uBloomThreshold, 0.0f) / max(luma, 1e-4f);
        color *= contrib;
    }
    return float4(color, 1.0f);
}

float4 PSKawaseUp(float4 pos : SV_Position) : SV_Target {
    float2 uv = pos.xy * uTexelSize;
    float2 halfpixel = uTexelSize * 0.5f * uKawaseOffset;

    float3 sum = tSrc0.Sample(sLinearClamp, uv + float2(-halfpixel.x * 2.0f, 0.0f)).rgb;
    sum += tSrc0.Sample(sLinearClamp, uv + float2(-halfpixel.x,  halfpixel.y)).rgb * 2.0f;
    sum += tSrc0.Sample(sLinearClamp, uv + float2(0.0f,          halfpixel.y * 2.0f)).rgb;
    sum += tSrc0.Sample(sLinearClamp, uv + float2( halfpixel.x,  halfpixel.y)).rgb * 2.0f;
    sum += tSrc0.Sample(sLinearClamp, uv + float2( halfpixel.x * 2.0f, 0.0f)).rgb;
    sum += tSrc0.Sample(sLinearClamp, uv + float2( halfpixel.x, -halfpixel.y)).rgb * 2.0f;
    sum += tSrc0.Sample(sLinearClamp, uv + float2(0.0f,         -halfpixel.y * 2.0f)).rgb;
    sum += tSrc0.Sample(sLinearClamp, uv + float2(-halfpixel.x, -halfpixel.y)).rgb * 2.0f;

    return float4(sum / 12.0f, 1.0f);
}

// Highlight shoulder ported from the classic presentPS in macos/MetalRenderer.mm:
// compresses the brightest channel smoothly above 0.85 and scales all three channels
// by the same factor, so hue and saturation survive however bright the input gets.
// A per-channel filmic curve (ACES) here washed saturated stream cores out to white.
float3 ClassicHighlightShoulder(float3 c) {
    float m = max(c.r, max(c.g, c.b));
    if (m > 0.85f) {
        // tanh(10) is already 1.0f. Clamping stops a fast exp-based tanh from
        // overflowing to NaN, which rendered dense cores black above m of about 7.5.
        float compressed = 0.85f + 0.15f * tanh(min((m - 0.85f) / 0.15f, 10.0f));
        c *= compressed / m;
    }
    return saturate(c);
}

/* The composite, matching the Metal one (modernCompositeFragment) display for display.
 * The scene is linear light. Below 1.0 every path shows the same shouldered image;
 * only what lies above 1.0 differs:
 *   - scRGB swap chain, HDR display: highlights rise into the display's headroom
 *     through the Metal path's knee and Vivid boost, in scRGB units, so SDR white sits
 *     at the display's SDR white level (sdrScale) and the peak approaches maxScale;
 *   - scRGB swap chain, SDR display (one surface spanning both kinds): the shouldered
 *     image at that display's white level;
 *   - 8-bit swap chain: sRGB-encoded with a triangular dither, pure black kept at 0. */
float3 LinearToSrgb(float3 c) {
    c = saturate(c);
    float3 lo = c * 12.92f;
    float3 hi = 1.055f * pow(c, 1.0f / 2.4f) - 0.055f;
    return (c <= 0.0031308f) ? lo : hi;
}

float InterleavedGradientNoise(float2 p) {
    return frac(52.9829189f * frac(dot(p, float2(0.06711056f, 0.00583715f))));
}

float4 PSComposite(float4 pos : SV_Position) : SV_Target {
    // The roam (ModernRoamCB): this pixel's view, and where in the scene its picture comes from.
    float2 src    = pos.xy;
    float  inView = 1.0f;
    int roamCount = (int)(uRoam.x + 0.5f);
    [unroll]
    for (int ri = 0; ri < 16; ri++) {
        if (ri < roamCount) {
            float4 r = uRoamViews[ri].rect;
            if (pos.x >= r.x && pos.x < r.z && pos.y >= r.y && pos.y < r.w) {
                src    = pos.xy - uRoamViews[ri].shift.xy;
                inView = (src.x >= r.x && src.x < r.z && src.y >= r.y && src.y < r.w) ? 1.0f : 0.0f;
                break;
            }
        }
    }
    float2 uv = src * uTexelSize;
    float3 combined = max(tSrc0.Sample(sLinearClamp, uv).rgb +
                          tSrc1.Sample(sLinearClamp, uv).rgb * uBloomStrength, 0.0f) * inView;
    float3 sdr = ClassicHighlightShoulder(combined);
    float  m   = max(combined.r, max(combined.g, combined.b));
    /* Eclipse: light brighter than uEclipseLo turns toward shadow, black by uEclipseHi.
     * The bloom is already in `combined`, sampled from the scene before this, so it
     * glows on around the shadows: the corona. shade is exactly 1 when off. */
    float shade = (uEclipseHi > uEclipseLo) ? 1.0f - smoothstep(uEclipseLo, uEclipseHi, m) : 1.0f;
    sdr *= shade;

    if (uDisplay.x > 0.5f) {
        // The pixel's display; the defaults match presentPS's for a pixel on none.
        float isHdr = 1.0f, sdrScale = 2.5f, maxScale = 10.0f;
        int count = (int)(uDisplay.z + 0.5f);
        [unroll]
        for (int i = 0; i < 16; i++) {
            if (i < count) {
                float4 r = uMonitors[i].rect;
                if (pos.x >= r.x && pos.x < r.z && pos.y >= r.y && pos.y < r.w) {
                    isHdr    = uMonitors[i].params.x;
                    sdrScale = uMonitors[i].params.y;
                    maxScale = uMonitors[i].params.z;
                    break;
                }
            }
        }
        if (isHdr > 0.5f) {
            float sm = max(sdr.r, max(sdr.g, sdr.b));
            if (m <= 1.0f || sm <= 1e-5f) return float4(sdr * sdrScale, 1.0f);
            float headroom = max(maxScale - sdrScale, 0.0f);
            float knee     = 1.0f - exp(-0.65f * (m - 1.0f) * uDisplay.y);
            float3 tint    = lerp(sdr / sm, float3(1.0f, 1.0f, 1.0f), saturate(knee * 0.28f));
            return float4(tint * (sm * sdrScale + headroom * knee * shade), 1.0f);
        }
        return float4(sdr * sdrScale, 1.0f);
    }

    float3 enc = LinearToSrgb(sdr);
    float n1 = InterleavedGradientNoise(pos.xy);
    float n2 = InterleavedGradientNoise(pos.xy + float2(17.0f, 31.0f));
    float e8 = max(enc.r, max(enc.g, enc.b));
    return float4((e8 > 1e-4f) ? saturate(enc + (n1 - n2) / 255.0f) : float3(0.0f, 0.0f, 0.0f), 1.0f);
}

/* Trail buffer fade, drawn as a full-screen triangle over the persistent scene before
 * each frame's particles. With source-alpha blending the scene keeps (1 - fade) of its
 * contents: the Metal modernTrailFadeFragment, and the classic fadePS. */
float4 PSTrailFade(float4 pos : SV_Position) : SV_Target {
    return float4(0.0f, 0.0f, 0.0f, uTrailFade);
}

float4 VSFullscreen(uint vid : SV_VertexID) : SV_Position {
    float2 uv = float2((vid << 1) & 2, vid & 2);
    return float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, 0.0f, 1.0f);
}

)FLURRY_HLSL";

inline constexpr const char* kMetalSource = R"FLURRY_MSL(
#include <metal_stdlib>
using namespace metal;

struct ModernUniforms {
    float4x4 projectionMatrix;
    float    timeSec;
    int      symmetryAxes;
    int      mirrorAlternateAxes;
    float    bokehStrength;
    float    focalDepth;
    float    cameraOrbitSpeed;
    float    bloomThreshold;
    float    bloomStrength;
    float2   texelSize;
    float    kawaseOffset;
    int      passIdx;
    float    outputMode;     // 0 = 8-bit SDR, 1 = FP16 SDR, 2 = FP16 EDR
    float    edrHeadroom;    // NSScreen maximumExtendedDynamicRangeColorComponentValue
    float    hdrBoost;       // 1.0 Auto, 1.85 Vivid
    float    particleSoftness;  // was pad0
};

struct SmokeVertexIn {
    float3 centerPos   [[attribute(0)]];
    float2 cornerUV    [[attribute(1)]];
    float2 tangentDir  [[attribute(2)]];
    float4 colorHDR    [[attribute(3)]];
    float  radius      [[attribute(4)]];
    float  aspect      [[attribute(5)]];
};

struct SmokeVertexOut {
    float4 position    [[position]];
    float2 localUV;
    float4 colorHDR;
    float  blurFactor;
    float  softness;
};

vertex SmokeVertexOut modernSmokeVertex(
    SmokeVertexIn           in         [[stage_in]],
    constant ModernUniforms &u         [[buffer(1)]],
    uint                    instanceID [[instance_id]]
) {
    SmokeVertexOut out;
    float3 pos = in.centerPos;
    float2 tanDir = in.tangentDir;

    if (u.symmetryAxes > 1) {
        if (u.mirrorAlternateAxes != 0 && (instanceID & 1u) != 0u) {
            pos.x    = -pos.x;
            tanDir.x = -tanDir.x;
        }
        float angle = (6.28318530718f * float(instanceID)) / float(u.symmetryAxes);
        float c = cos(angle), s = sin(angle);
        pos.xy    = float2(pos.x * c - pos.y * s, pos.x * s + pos.y * c);
        tanDir.xy = float2(tanDir.x * c - tanDir.y * s, tanDir.x * s + tanDir.y * c);
    }

    if (u.cameraOrbitSpeed > 0.0f) {
        float yaw = sin(u.timeSec * u.cameraOrbitSpeed) * 0.25f;
        float cy = cos(yaw), sy = sin(yaw);
        pos.xz = float2(pos.x * cy - pos.z * sy, pos.x * sy + pos.z * cy);
    }

    float blur = abs(pos.z - u.focalDepth) * u.bokehStrength;
    float expandedRadius = in.radius * (1.0f + blur);

    float2 perpDir = float2(-tanDir.y, tanDir.x);
    float2 offset  = (tanDir  * (in.cornerUV.x * expandedRadius * in.aspect)) +
                     (perpDir * (in.cornerUV.y * expandedRadius));

    out.position   = u.projectionMatrix * float4(pos.xy + offset, pos.z, 1.0f);
    out.localUV    = in.cornerUV;
    out.colorHDR   = in.colorHDR;
    out.blurFactor = blur;
    out.softness   = max(u.particleSoftness, mix(0.25f, 0.95f, clamp(blur, 0.0f, 1.0f)));
    return out;
}

fragment float4 modernSmokeFragment(SmokeVertexOut in [[stage_in]]) {
    float r = length(in.localUV);
    if (r > 1.0f) discard_fragment();

    float softness = in.softness;
    float alpha = 1.0f - smoothstep(1.0f - softness, 1.0f, r);
    alpha *= alpha;

    float energyNorm = 1.0f / ((1.0f + in.blurFactor) * (1.0f + in.blurFactor));
    float3 rgb = in.colorHDR.rgb * (in.colorHDR.a * alpha * energyNorm);
    return float4(rgb, 1.0f);
}

fragment float4 kawaseDownsampleFragment(
    float4                  pos    [[position]],
    texture2d<float>        srcTex [[texture(0)]],
    constant ModernUniforms &u     [[buffer(0)]]
) {
    constexpr sampler s(filter::linear, address::clamp_to_edge);
    float2 uv = pos.xy * u.texelSize;
    float2 halfpixel = u.texelSize * 0.5f * u.kawaseOffset;

    float3 sum = srcTex.sample(s, uv).rgb * 4.0f;
    sum += srcTex.sample(s, uv - halfpixel).rgb;
    sum += srcTex.sample(s, uv + halfpixel).rgb;
    sum += srcTex.sample(s, uv + float2(halfpixel.x, -halfpixel.y)).rgb;
    sum += srcTex.sample(s, uv - float2(halfpixel.x, -halfpixel.y)).rgb;
    float3 color = sum / 8.0f;

    if (u.passIdx == 0) {
        float luma = dot(color, float3(0.2126f, 0.7152f, 0.0722f));
        float contrib = max(luma - u.bloomThreshold, 0.0f) / max(luma, 1e-4f);
        color *= contrib;
    }
    return float4(color, 1.0f);
}

fragment float4 kawaseUpsampleFragment(
    float4                  pos    [[position]],
    texture2d<float>        srcTex [[texture(0)]],
    constant ModernUniforms &u     [[buffer(0)]]
) {
    constexpr sampler s(filter::linear, address::clamp_to_edge);
    float2 uv = pos.xy * u.texelSize;
    float2 halfpixel = u.texelSize * 0.5f * u.kawaseOffset;

    float3 sum = srcTex.sample(s, uv + float2(-halfpixel.x * 2.0f, 0.0f)).rgb;
    sum += srcTex.sample(s, uv + float2(-halfpixel.x,  halfpixel.y)).rgb * 2.0f;
    sum += srcTex.sample(s, uv + float2(0.0f,          halfpixel.y * 2.0f)).rgb;
    sum += srcTex.sample(s, uv + float2( halfpixel.x,  halfpixel.y)).rgb * 2.0f;
    sum += srcTex.sample(s, uv + float2( halfpixel.x * 2.0f, 0.0f)).rgb;
    sum += srcTex.sample(s, uv + float2( halfpixel.x, -halfpixel.y)).rgb * 2.0f;
    sum += srcTex.sample(s, uv + float2(0.0f,         -halfpixel.y * 2.0f)).rgb;
    sum += srcTex.sample(s, uv + float2(-halfpixel.x, -halfpixel.y)).rgb * 2.0f;

    return float4(sum / 12.0f, 1.0f);
}

// Highlight shoulder ported from the classic presentPS in macos/MetalRenderer.mm:
// compresses the brightest channel smoothly above 0.85 and scales all three channels
// by the same factor, so hue and saturation survive however bright the input gets.
// A per-channel filmic curve (ACES) here washed saturated stream cores out to white.
inline float3 ClassicHighlightShoulder(float3 c) {
    float m = max(c.r, max(c.g, c.b));
    if (m > 0.85f) {
        // tanh(10) is already 1.0f. Clamping stops a fast exp-based tanh from
        // overflowing to NaN, which rendered dense cores black above m of about 7.5.
        float compressed = 0.85f + 0.15f * tanh(min((m - 0.85f) / 0.15f, 10.0f));
        c *= compressed / m;
    }
    return saturate(c);
}

inline float3 LinearToSrgb(float3 c) {
    c = saturate(c);
    float3 lo = c * 12.92f;
    float3 hi = 1.055f * pow(c, 1.0f / 2.4f) - 0.055f;
    return select(hi, lo, c <= 0.0031308f);
}

inline float InterleavedGradientNoise(float2 p) {
    return fract(52.9829189f * fract(dot(p, float2(0.06711056f, 0.00583715f))));
}

// Output modes use the classic present shader's codes, chosen per frame from the
// layer format, the HDR setting and the display's EDR headroom:
//   0 = 8-bit SDR layer: tone-mapped, then sRGB-encoded and dithered
//   1 = FP16 layer without EDR: tone-mapped, linear
//   2 = FP16 EDR layer: same tone map below 1.0, highlights rise into headroom
fragment float4 modernCompositeFragment(
    float4                  pos       [[position]],
    texture2d<float>        sceneHDR  [[texture(0)]],
    texture2d<float>        bloomTex  [[texture(1)]],
    constant ModernUniforms &u        [[buffer(0)]],
    constant float4         &extra    [[buffer(1)]]   // eclipseLo, eclipseHi (both 0 = off), the roam's shift in uv
) {
    constexpr sampler linearSampler(filter::linear, address::clamp_to_edge);
    /* The roam (FlurryModernSimulation.h, viewOffset): a roaming preset is drawn unpanned,
     * so its trails build up around it, and its picture is shifted here instead. What the
     * shift brings in from beyond the scene's edge is black. With no shift this is the
     * plain sample. */
    float2 uv = pos.xy * u.texelSize - extra.zw;
    float  inScene = (all(uv >= 0.0f) && all(uv <= 1.0f)) ? 1.0f : 0.0f;
    float3 combined = max(sceneHDR.sample(linearSampler, uv).rgb +
                          bloomTex.sample(linearSampler, uv).rgb * u.bloomStrength, 0.0f) * inScene;
    float3 sdr = ClassicHighlightShoulder(combined);
    float  m   = max(combined.r, max(combined.g, combined.b));
    /* Eclipse: light brighter than extra.x turns toward shadow, black by extra.y.
     * The bloom is already in `combined`, sampled from the scene before this, so it
     * glows on around the shadows: the corona. shade is exactly 1 when off. */
    float shade = (extra.y > extra.x) ? 1.0f - smoothstep(extra.x, extra.y, m) : 1.0f;
    sdr *= shade;
    int mode = int(u.outputMode + 0.5f);

    if (mode == 2) {
        // Midtones match the SDR result exactly; only input above 1.0 climbs into
        // the headroom, through the same knee and Vivid boost as the classic
        // presets, so both kinds brighten alike on an EDR display.
        float sm = max(sdr.r, max(sdr.g, sdr.b));
        if (m <= 1.0f || sm <= 1e-5f) return float4(sdr, 1.0f);
        float headroom   = max(u.edrHeadroom, 1.0f) - 1.0f;
        float knee       = 1.0f - exp(-0.65f * (m - 1.0f) * u.hdrBoost);
        float targetPeak = sm + headroom * knee * shade;
        float3 tint      = mix(sdr / sm, float3(1.0f), saturate(knee * 0.28f));
        return float4(tint * targetPeak, 1.0f);
    }
    if (mode == 1) {
        return float4(sdr, 1.0f);
    }

    // 8-bit: encode for the sRGB layer, with the classic path's triangular
    // dither; pure black stays exactly 0.
    float3 enc = LinearToSrgb(sdr);
    float n1 = InterleavedGradientNoise(pos.xy);
    float n2 = InterleavedGradientNoise(pos.xy + float2(17.0f, 31.0f));
    float e8 = max(enc.r, max(enc.g, enc.b));
    return float4((e8 > 1e-4f) ? saturate(enc + (n1 - n2) / 255.0f) : float3(0.0f), 1.0f);
}

/* Trail buffer fade, drawn as a full-screen triangle over the persistent scene
 * texture before each frame's particles. With source-alpha blending the scene
 * keeps (1 - fade) of its contents: the classic fadePS in MetalRenderer.mm. */
fragment float4 modernTrailFadeFragment(float4 pos [[position]],
                                        constant float &fade [[buffer(0)]]) {
    return float4(0.0f, 0.0f, 0.0f, fade);
}

vertex float4 fullscreenVertex(uint vid [[vertex_id]]) {
    float2 pos = float2((vid << 1) & 2, vid & 2);
    return float4(pos * 2.0f - 1.0f, 0.0f, 1.0f);
}

)FLURRY_MSL";

} // namespace FlurryModernShaders
