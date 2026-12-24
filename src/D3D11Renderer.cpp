/* D3D11Renderer.cpp — Direct3D 11 backend implementation.
 *
 * Interface and the frame model are documented in D3D11Renderer.h; read that
 * first.  In short: smoke accumulates into an offscreen FP16 "trail" texture
 * that is faded rather than cleared each frame, and the trail is then
 * tone-mapped onto the back buffer.  This file holds the shaders that do it,
 * the device and swap chain setup, and the four per-frame entry points.
 *
 * STRUCTURE, TOP TO BOTTOM
 *   • constant-buffer structs   — must match the cbuffer layouts in the HLSL
 *   • kFlurryHLSL               — all five shaders, as an embedded string
 *   • QueryAnyDisplayHDR        — is any attached display in HDR mode
 *   • Release* / Create*        — swap chain and render target lifecycle
 *   • CompileShader / CreatePipelinesAndBuffers — one-time GPU object setup
 *   • public API                — Init, Shutdown, Resize, and the frame calls
 *
 * WHY THE SHADERS ARE A STRING.  They are compiled at startup with D3DCompile
 * rather than built offline into .cso files.  That costs a few milliseconds
 * once and removes the whole shader build step, which for five short shaders is
 * a fair trade.  It does mean a shader syntax error is a RUNTIME failure, not a
 * build failure: CreatePipelinesAndBuffers returns 0, Init tears down, and the
 * screensaver shows nothing.  CompileShader logs the compiler's message to the
 * debugger and to the log (FlurryLogWin.h); see the note there.
 *
 * HDR IS THE COMPLICATED PART.  Three things interact:
 *   - the trail texture is FP16 and unclamped, so additive blending can push
 *     values well above 1.0 and that overshoot is real signal, not an artefact;
 *   - the swap chain may or may not have been created in scRGB, depending on
 *     what the hardware allowed (see the three-attempt cascade);
 *   - a single spanning swap chain can cover BOTH an HDR and an SDR display at
 *     once, so the tone mapping has to be chosen per pixel from a table of
 *     monitor rectangles rather than once per frame.
 * presentPS is where all three meet.
 */
#include "D3D11Renderer.h"
#include "FlurryModernD3D11Pass.h"
#include "FlurryPresetRegistry.h"
#include "FlurryModernTuning.h"
#include <d3dcompiler.h>
#include <new>

/* Release a COM pointer and null it, so a double release is impossible and a
 * released member is safe to test. Wrapped in do/while(0) so it behaves as a
 * single statement inside an unbraced if — the standard macro hygiene.
 *
 * Used on every COM pointer in this file. Note it takes the pointer by name and
 * assigns to it, so it cannot be passed an rvalue or a const. */
#define SAFE_RELEASE(p) do { if (p) { (p)->Release(); (p) = NULL; } } while (0)
/* Must stay equal to MAX_MONITORS in Flurry.h and to the array size in the
 * PresentCB declaration inside the HLSL below. Three places, no cross-check —
 * the shader array is literally written as 16 because HLSL cannot see this
 * define. Changing one without the others silently truncates or overruns. */
#define MAX_PRESENT_MONITORS 16

/* ── Constant-buffer mirrors ─────────────────────────────────────────────────
 *
 * Each of these must match a cbuffer declaration in the HLSL below, field for
 * field. There is no automatic checking of that: a mismatch is not a compile
 * error on either side, it is a shader silently reading the wrong bytes.
 *
 * The pad members are not optional. D3D11 constant buffers are addressed in
 * 16-byte registers and a float4 may not straddle one, so a single float is
 * padded out to four. That is why each struct below rounds to a multiple of 16
 * and why the HLSL carries matching _fadePad / _smokePad members. Removing the
 * padding on either side shifts everything after it. */
typedef struct FadeCBData {
    float fadeAlpha;
    float pad[3];
} FadeCBData;

/* MISLEADING NAMES: invW and invH are not 1/width and 1/height. They hold
 * 2.0/width and 2.0/height — see where they are filled in SetViewport. The
 * factor of two is because the vertex shader maps pixels straight to normalised
 * device coordinates, which span -1 to +1 rather than 0 to 1. The HLSL side
 * names the same field invHalfSize, which is accurate; these two are not. */
typedef struct SmokeCBData {
    float invW;
    float invH;
    float pad[2];
} SmokeCBData;

typedef struct PresentMonitorCB {
    float rect[4];   // left, top, right, bottom (client pixels)
    float params[4]; // isHDR, sdrScale, maxScale, pad
} PresentMonitorCB;

/* The largest of the three by far: 4 floats plus 16 monitors of 8 floats each,
 * so about 528 bytes, rewritten every frame in EndFrame. Still trivial next to
 * the vertex buffer, and it is the mechanism that lets one shader tone-map a
 * spanning swap chain differently per display. */
typedef struct PresentCBData {
    float            globals[4]; // swapChainIsHDR, boost, monCount, pad
    PresentMonitorCB monitors[MAX_PRESENT_MONITORS];
} PresentCBData;

/* The modern composite reads the same table (ModernDisplayCB in its HLSL). */
static_assert(sizeof(ModernDisplayTable) == sizeof(PresentCBData),
              "ModernDisplayTable must match PresentCBData field for field");

/* Fill the per-display table both composites read: the classic presentPS and the
 * modern PSComposite. */
static void FillPresentTable(const D3D11Renderer *r, const PresentMonitorInfo *mons, int monCount,
                             PresentCBData *cb)
{
    memset(cb, 0, sizeof(*cb));

    int count = (mons && monCount > 0) ? monCount : 0;
    if (count > MAX_PRESENT_MONITORS) count = MAX_PRESENT_MONITORS;

    cb->globals[0] = r->swapChainIsHDR ? 1.0f : 0.0f;
    cb->globals[1] = (r->hdrMode == HDR_MODE_VIVID) ? 1.85f : 1.0f;
    cb->globals[2] = (float)count;
    cb->globals[3] = 0.0f;

    for (int i = 0; i < count; i++) {
        cb->monitors[i].rect[0] = mons[i].left;
        cb->monitors[i].rect[1] = mons[i].top;
        cb->monitors[i].rect[2] = mons[i].right;
        cb->monitors[i].rect[3] = mons[i].bottom;

        /* THE 80 IS THE scRGB DEFINITION: in scRGB, a value of 1.0 is 80
         * nits by specification. So dividing a measured nit figure by 80
         * converts it into the multiplier the shader needs — this is the
         * single most important magic number in the HDR path, and it is the
         * bridge between what Windows reports about a display and what
         * presentPS does with it.
         *
         * Both fallbacks guard against a display that reports nonsense.
         * 40 nits is implausibly dim for an SDR white point, so anything at
         * or below it is replaced with 200, a reasonable typical value. A
         * peak that does not exceed SDR white is likewise not credible, so
         * it becomes 2.5x SDR white — modest headroom rather than none,
         * which keeps the knee in presentPS doing something.
         *
         * sdrScale is forced to 1.0 on a non-HDR monitor: that pixel takes
         * the compression path, where scaling would be wrong. maxScale is
         * converted regardless, since it costs nothing and the shader only
         * reads it on the HDR branch. */
        float sdrNits = (mons[i].sdrWhiteNits > 40.0f) ? mons[i].sdrWhiteNits : 200.0f;
        float maxNits = (mons[i].maxLuminanceNits > sdrNits) ? mons[i].maxLuminanceNits : (sdrNits * 2.5f);

        cb->monitors[i].params[0] = mons[i].isHDR ? 1.0f : 0.0f;
        cb->monitors[i].params[1] = mons[i].isHDR ? (sdrNits / 80.0f) : 1.0f;
        cb->monitors[i].params[2] = maxNits / 80.0f;
        cb->monitors[i].params[3] = 0.0f;
    }
}

// ── Embedded HLSL shaders (compiled once at startup via D3DCompile) ──────────
static const char *kFlurryHLSL = R"HLSL(
/* All three cbuffers below are declared at register(b0). That looks like a
 * collision and is not: each shader uses exactly one of them, and each pass
 * binds its own buffer to slot 0 before drawing. The compiler only sees a
 * conflict if one shader referenced two, which none does. It is still worth
 * knowing before adding a shader that needs two constant buffers at once. */
cbuffer FadeCB : register(b0) {
    float fadeAlpha;
    float3 _fadePad;
};

cbuffer SmokeCB : register(b0) {
    float2 invHalfSize; // (2.0 / vpWidth, 2.0 / vpHeight)
    float2 _smokePad;
};

struct MonitorRect {
    float4 rect;   // left, top, right, bottom
    float4 params; // isHDR, sdrScale, maxScale, pad
};

cbuffer PresentCB : register(b0) {
    float4 globals; // x = swapChainIsHDR, y = boost, z = monCount, w = pad
    MonitorRect monitors[16];
};

struct FullscreenOut {
    float4 pos : SV_Position;
};

/* Covers the screen with ONE oversized triangle and no vertex buffer at all.
 *
 * The three vertices are (-1,-1), (3,-1) and (-1,3) — note 3.0 is far outside
 * normalised device coordinates, which is the trick. A triangle that large
 * encloses the whole -1..+1 viewport, and the hardware clips the excess for
 * free. Two triangles forming a quad would also work, but then pixels along the
 * shared diagonal get rasterized by both and some GPUs show a faint seam; one
 * triangle has no interior edge, so it cannot.
 *
 * Everything is derived from SV_VertexID, so the draw call is Draw(3, 0) with
 * no vertex or index buffer bound — which is why BeginFrame and EndFrame both
 * set the input layout to NULL before using this. */
FullscreenOut fullscreenVS(uint vid : SV_VertexID) {
    FullscreenOut o;
    float2 p = float2((vid == 1) ? 3.0 : -1.0, (vid == 2) ? 3.0 : -1.0);
    o.pos = float4(p, 0.0, 1.0);
    return o;
}

/* The fade pass. Outputs black at alpha = fadeAlpha, over the whole trail
 * texture.
 *
 * The darkening is done by the BLEND STATE, not here: fadeBlend is configured
 * src*srcAlpha + dst*(1-srcAlpha), so blending black at alpha a multiplies the
 * existing contents by (1-a). This shader exists only to supply that alpha.
 * A larger fadeAlpha means shorter trails. */
float4 fadePS(FullscreenOut input) : SV_Target {
    return float4(0.0, 0.0, 0.0, fadeAlpha);
}

struct SmokeIn {
    float2 pos   : POSITION;
    float2 uv    : TEXCOORD0;
    float4 color : COLOR0;
};

struct SmokeOut {
    float4 pos   : SV_Position;
    float2 uv    : TEXCOORD0;
    float4 color : COLOR0;
};

/* Pixels to clip space, and nothing else. The simulation has already done all
 * the projection work in DrawSmoke_Scalar, so vertices arrive as viewport
 * pixel coordinates and this is a units conversion rather than a transform —
 * no matrix, no perspective divide.
 *
 * Multiplying by invHalfSize (2/width, 2/height) and subtracting 1 maps
 * 0..width onto -1..+1. Note Y is NOT flipped here, so the simulation must
 * already be emitting Y in the direction clip space expects. */
SmokeOut smokeVS(SmokeIn input) {
    SmokeOut o;
    float2 ndc = input.pos * invHalfSize - float2(1.0, 1.0);
    o.pos = float4(ndc, 0.0, 1.0);
    o.uv = input.uv;
    o.color = input.color;
    return o;
}

Texture2D<float4> smokeTex : register(t0);
SamplerState      linSamp  : register(s0);

/* One smoke puff: the particle's colour times the atlas sample.
 *
 * saturate on the incoming colour clamps it to 0..1 per channel. The brightness
 * above 1.0 that the HDR path depends on therefore does NOT come from any one
 * particle — it comes from ACCUMULATION, many translucent puffs adding into an
 * unclamped FP16 target. That is worth being clear about, because it means a
 * single particle can never blow out; only a dense cluster can.
 *
 * The discard on zero alpha is a real saving. Most of a smoke sprite's area is
 * fully transparent, and discarding skips the blend and the render-target write
 * entirely rather than adding zero to it. */
float4 smokePS(SmokeOut input) : SV_Target {
    float4 c = saturate(input.color) * smokeTex.Sample(linSamp, input.uv);
    if (c.a <= 0.0) discard;
    return c;
}

Texture2D<float4> trailTex : register(t0);

/* sRGB transfer curve to linear light. The standard piecewise definition: a
 * small linear segment near black, a 2.4 power curve above it.
 *
 * Needed because scRGB expects LINEAR values, while the smoke colours the
 * simulation produces are sRGB-encoded — tuned by eye on an sRGB display. Sending
 * them to an HDR swap chain without this would make everything far too bright in
 * the midtones, because the display would read an encoded value as a linear one.
 *
 * Only used on the HDR paths. The classic SDR path leaves values encoded,
 * because that is what an 8-bit SDR back buffer wants. */
float3 SrgbToLinear(float3 s) {
    s = max(s, 0.0);
    float3 lo = s / 12.92;
    float3 hi = pow((s + 0.055) / 1.055, 2.4);
    return (s <= 0.04045) ? lo : hi;
}

/* Interleaved gradient noise: a cheap hash from screen position to a value in
 * 0..1, two multiply-adds and two fracs. Jorge Jimenez's function, originally
 * for temporal anti-aliasing offsets.
 *
 * Chosen over a random texture or a value hash because it has no memory cost
 * and its output is spatially well distributed rather than clumpy — which is
 * what makes it work as dither. The magic constants are the published ones and
 * are not tunable; changing them degrades the distribution. */
float InterleavedGradientNoise(float2 p) {
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

/* THE COMPOSITE PASS. Reads the accumulated trail and writes the back buffer,
 * tone-mapping on the way. This is the most involved shader in the project and
 * the only one that has to care what kind of display it is writing to.
 *
 * THE INPUT. trailTex is FP16 and unclamped, so channel values arrive anywhere
 * from 0 to well above 1.0 — the overshoot being dense clusters of additively
 * blended particles. Load rather than Sample because this is a 1:1 pixel copy
 * and there is nothing to filter; Load is a direct texel fetch and skips the
 * sampler entirely.
 *
 * `m` is the maximum channel, i.e. how far over full scale this pixel went. The
 * whole shader branches on it. Taking the max rather than a luminance keeps the
 * decision independent of hue, so a saturated blue and a white of the same peak
 * are treated alike.
 *
 * THREE OUTPUT PATHS, selected in this order:
 *
 *   1. HDR swap chain, pixel on an HDR display. Hue is preserved by normalising
 *      to peak 1.0, converted to linear, then scaled to the display's actual
 *      white level. Anything above 1.0 is pushed into the headroom above white
 *      through a soft knee — this is the path where the glow is real.
 *
 *   2. HDR swap chain, pixel on an SDR display. A spanning swap chain covers
 *      both kinds at once, so this case is unavoidable: the surface is scRGB but
 *      this particular monitor cannot show anything above white. Highlights are
 *      compressed instead of expanded.
 *
 *   3. No HDR at all. Classic 8-bit output with a highlight shoulder and dither.
 *
 * THE PER-PIXEL MONITOR LOOKUP. The loop walks the rectangle table to find
 * which display this pixel is on, and takes that display's HDR flag and white
 * levels. It is [unroll] over a fixed 16 with an `i < count` test inside rather
 * than looping to count, because a shader loop bound by a constant-buffer value
 * cannot be unrolled — so the fixed bound is deliberate. The cost is up to 16
 * rectangle tests per pixel, every frame, which is the price of supporting mixed
 * HDR and SDR displays in one surface. The `break` cuts it short in practice.
 *
 * The defaults above the loop (isHdr 1.0, sdrScale 2.5, maxScale 10.0) apply to
 * a pixel matching no rectangle — which happens when the monitor table is empty
 * or stale. They assume HDR, so a pixel outside every known rectangle errs
 * toward the brighter path.
 *
 * THE KNEE, which is the heart of path 1:
 *   excess     — how far past 1.0, times the VIVID boost from globals.y
 *   hdrKnee    — 1-exp(-0.65*excess), a saturating curve: rises quickly at
 *                first, then approaches 1 without ever reaching it, so there is
 *                no clipping point however bright the input
 *   targetPeak — interpolates from the display's white level up toward its
 *                measured peak as the knee closes
 *   peakColor  — lerps up to 28% toward white as the knee closes. This is
 *                deliberate highlight desaturation: real bright light sources
 *                read as white at their core, so letting a hot pixel keep full
 *                saturation looks wrong. Capped low so colour is not lost.
 *
 * THE SHOULDER, shared by paths 2 and 3: above 0.85 the value is bent through
 * tanh, which approaches 1.0 asymptotically. The argument is clamped at 10,
 * where tanh is already 1.0 in float, because an exp-based tanh overflows to
 * NaN for a dense enough pixel and saturate() would then render it black (the
 * fault fixed in the modern composite's ClassicHighlightShoulder first).
 * Applied as a ratio to the max
 * channel so hue is preserved rather than channels clipping independently —
 * independent clipping is what turns a hot orange into yellow and then white.
 *
 * THE DITHER, path 3 only. Two noise samples at offset positions, subtracted:
 * the difference of two uniform values has a TRIANGULAR distribution, which is
 * the correct shape for dither. Scaled to 1/255, one 8-bit step. Without it,
 * the smooth near-black falloff of the trails bands into visible steps, and that
 * banding is far more obvious on OLED than on LCD — hence the original comment's
 * "OLED-safe". The final conditional keeps true black at exactly black rather
 * than dithering it to a faint speckle, which on OLED would be individually lit
 * pixels in a dark room. */
float4 presentPS(FullscreenOut input) : SV_Target {
    int3 pix = int3(int2(input.pos.xy), 0);
    float3 c = max(trailTex.Load(pix).rgb, 0.0);
    float  m = max(c.r, max(c.g, c.b));

    if (globals.x > 0.5) {
        if (m <= 1e-6) return float4(0.0, 0.0, 0.0, 1.0);

        float isHdr    = 1.0;
        float sdrScale = 2.5;
        float maxScale = 10.0;

        int count = (int)(globals.z + 0.5);
        float2 p = input.pos.xy;
        [unroll]
        for (int i = 0; i < 16; i++) {
            if (i < count) {
                float4 r = monitors[i].rect;
                if (p.x >= r.x && p.x < r.z && p.y >= r.y && p.y < r.w) {
                    isHdr    = monitors[i].params.x;
                    sdrScale = monitors[i].params.y;
                    maxScale = monitors[i].params.z;
                    break;
                }
            }
        }

        if (isHdr > 0.5) {
            float3 normSrgb = (m > 1.0) ? (c / m) : c;
            float3 linColor = SrgbToLinear(normSrgb);

            if (m <= 1.0) {
                return float4(linColor * sdrScale, 1.0);
            }

            float headroom   = max(maxScale - sdrScale, sdrScale * 0.5);
            float excess     = (m - 1.0) * globals.y;
            float hdrKnee    = 1.0 - exp(-0.65 * excess);
            float targetPeak = sdrScale + headroom * hdrKnee;
            float3 peakColor = lerp(linColor, float3(1.0, 1.0, 1.0), saturate(hdrKnee * 0.28));
            return float4(peakColor * targetPeak, 1.0);
        }

        // SDR monitor inside a spanning FP16 scRGB swapchain
        float3 sdr = c;
        if (m > 0.85) {
            // Clamped: tanh(10) is already 1.0, and an exp-based tanh overflows to
            // NaN for large arguments, which saturate() then turns black.
            float compressed = 0.85 + 0.15 * tanh(min((m - 0.85) / 0.15, 10.0));
            sdr = c * (compressed / m);
        }
        return float4(SrgbToLinear(saturate(sdr)) * sdrScale, 1.0);
    }

    // Classic 8-bit SDR with highlight shoulder + OLED-safe triangular dither
    float3 sdr = c;
    if (m > 0.85) {
        // Clamped for the same reason as the scRGB branch above.
        float compressed = 0.85 + 0.15 * tanh(min((m - 0.85) / 0.15, 10.0));
        sdr = c * (compressed / m);
    }
    sdr = saturate(sdr);

    float n1 = InterleavedGradientNoise(input.pos.xy);
    float n2 = InterleavedGradientNoise(input.pos.xy + float2(17.0, 31.0));
    float dither = (n1 - n2) / 255.0;
    float3 finalSdr = (m > 1e-4) ? saturate(sdr + dither) : float3(0.0, 0.0, 0.0);
    return float4(finalSdr, 1.0);
}
)HLSL";

/* Is ANY attached display currently in HDR mode?
 *
 * Walks every adapter and every output, stopping at the first HDR one — note
 * the !foundHdr in both loop conditions, which is the early exit. Identified by
 * the output reporting the HDR10 colour space; QueryInterface to IDXGIOutput6
 * fails on older Windows, where there is no HDR to find anyway.
 *
 * ANY, not ALL, deliberately: one HDR display among several is enough to make
 * an scRGB swap chain worthwhile, since the present shader then tone-maps the
 * SDR displays per pixel. That is why the answer can be this coarse, and why
 * the fine-grained per-display data is gathered separately by the caller into
 * PresentMonitorInfo.
 *
 * Called from Init and again from Resize, so toggling HDR in Windows settings
 * while the screensaver runs is picked up at the next resize or display change
 * rather than needing a restart. */
static int QueryAnyDisplayHDR(IDXGIFactory2 *factory)
{
    if (!factory) return 0;

    int foundHdr = 0;
    IDXGIAdapter1 *adapter = NULL;
    for (UINT a = 0; !foundHdr && SUCCEEDED(factory->EnumAdapters1(a, &adapter)); a++) {
        IDXGIOutput *output = NULL;
        for (UINT o = 0; !foundHdr && SUCCEEDED(adapter->EnumOutputs(o, &output)); o++) {
            IDXGIOutput6 *output6 = NULL;
            if (SUCCEEDED(output->QueryInterface(__uuidof(IDXGIOutput6), (void **)&output6))) {
                DXGI_OUTPUT_DESC1 desc1;
                if (SUCCEEDED(output6->GetDesc1(&desc1))) {
                    if (desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
                        foundHdr = 1;
                    }
                }
                SAFE_RELEASE(output6);
            }
            SAFE_RELEASE(output);
        }
        SAFE_RELEASE(adapter);
    }
    return foundHdr;
}

/* Drop everything that depends on the back buffer's size.
 *
 * Unbinding the render target first is required, not tidiness: D3D11 keeps a
 * reference to whatever is bound, so releasing a view that is still set on the
 * output merger leaves it alive and the subsequent resize fails with the buffers
 * still referenced. Clearing the binding is what actually lets them go.
 *
 * Called before any resize and from Shutdown. */
static void ReleaseRenderTargets(D3D11Renderer *r)
{
    if (r->context) {
        ID3D11RenderTargetView *nullRtv = NULL;
        r->context->OMSetRenderTargets(1, &nullRtv, NULL);
    }
    SAFE_RELEASE(r->backBufferRTV);
    SAFE_RELEASE(r->trailSRV);
    SAFE_RELEASE(r->trailRTV);
    SAFE_RELEASE(r->trailTex);
}

/* MISNAMED: this does not release the swap chain. It closes the frame-latency
 * waitable HANDLE and clears the cached creation flags; the swap chain itself is
 * released separately by the caller. The distinction matters because the
 * waitable object is an OS handle rather than a COM pointer, so it needs
 * CloseHandle and would leak under SAFE_RELEASE.
 *
 * Clearing swapChainFlags is what stops ConfigureWaitableSwapChain re-arming a
 * waitable on a swap chain that was created without one. */
static void ReleaseSwapChainHandle(D3D11Renderer *r)
{
    if (r->frameLatencyWaitable) {
        CloseHandle(r->frameLatencyWaitable);
        r->frameLatencyWaitable = NULL;
    }
    r->swapChainFlags = 0;
}

/* Set up frame pacing, if this swap chain supports it.
 *
 * Only flip-model swap chains created with the waitable-object flag have one,
 * which is why the flags are tested first — attempt 3 of the cascade below
 * creates a legacy BitBlt chain with no flag, so this returns immediately and
 * frameLatencyWaitable stays NULL. WaitForNextFrame then becomes a no-op, which
 * is the documented behaviour rather than a failure.
 *
 * A maximum frame latency of 2 lets one frame be in flight while the next is
 * built. 1 would minimise latency at the cost of stalling whenever the GPU is
 * briefly slow; 3 is the default and queues more than a screensaver needs. */
static void ConfigureWaitableSwapChain(D3D11Renderer *r)
{
    if (!r->swapChain || !(r->swapChainFlags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)) {
        return;
    }
    IDXGISwapChain2 *sc2 = NULL;
    if (SUCCEEDED(r->swapChain->QueryInterface(__uuidof(IDXGISwapChain2), (void **)&sc2))) {
        sc2->SetMaximumFrameLatency(2);
        r->frameLatencyWaitable = sc2->GetFrameLatencyWaitableObject();
        SAFE_RELEASE(sc2);
    }
}

/* Create the back buffer view and the trail texture. Everything here depends on
 * the drawable size, so it is torn down and rebuilt on every resize.
 *
 * The trail texture is the interesting part, and the format choice is the whole
 * design: R16G16B16A16_FLOAT is 16-bit float per channel, which unlike a UNORM
 * format is NOT clamped at 1.0. That is what lets additive blending accumulate
 * past full scale and gives presentPS something above white to tone-map. An
 * 8-bit trail would clip every bright cluster to flat white and the HDR path
 * would have nothing to work with.
 *
 * It needs both bind flags because it is used both ways: RENDER_TARGET to
 * accumulate smoke into, SHADER_RESOURCE to read back during the fade and the
 * composite.
 *
 * trailNeedsClear is set because a freshly created texture has undefined
 * contents. Fading undefined data forward would smear whatever was in that
 * memory across many frames, so the first BeginFrame clears instead of fading. */
static int CreateRenderTargets(D3D11Renderer *r, int width, int height)
{
    if (width <= 0)  width  = 1;
    if (height <= 0) height = 1;

    ID3D11Texture2D *backBuffer = NULL;
    HRESULT hr = r->swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **)&backBuffer);
    if (FAILED(hr) || !backBuffer) return 0;

    hr = r->device->CreateRenderTargetView(backBuffer, NULL, &r->backBufferRTV);
    SAFE_RELEASE(backBuffer);
    if (FAILED(hr)) return 0;

    // Persistent unclamped FP16 trail accumulation texture
    D3D11_TEXTURE2D_DESC td;
    ZeroMemory(&td, sizeof(td));
    td.Width              = (UINT)width;
    td.Height             = (UINT)height;
    td.MipLevels          = 1;
    td.ArraySize          = 1;
    td.Format             = DXGI_FORMAT_R16G16B16A16_FLOAT;
    td.SampleDesc.Count   = 1;
    td.Usage              = D3D11_USAGE_DEFAULT;
    td.BindFlags          = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    hr = r->device->CreateTexture2D(&td, NULL, &r->trailTex);
    if (FAILED(hr)) return 0;

    hr = r->device->CreateRenderTargetView(r->trailTex, NULL, &r->trailRTV);
    if (FAILED(hr)) return 0;

    hr = r->device->CreateShaderResourceView(r->trailTex, NULL, &r->trailSRV);
    if (FAILED(hr)) return 0;

    r->width = width;
    r->height = height;
    r->trailNeedsClear = 1;
    return 1;
}

/* Create a swap chain, trying three configurations in descending order of
 * capability and taking the first that works. This is the function that decides
 * what swapChainIsHDR and useFlipModel end up as.
 *
 *   Attempt 1 — FP16 scRGB, flip model, triple buffered, waitable. True HDR.
 *               Only attempted when wantHDR, and it can still fail at the
 *               colour-space step on hardware that will make the surface but
 *               not present it as scRGB — hence the CheckColorSpaceSupport and
 *               SetColorSpace1 pair, both of which must succeed before the
 *               chain is accepted. Note the partial success is cleaned up: if
 *               hdrOk stays 0 the chain is released and attempt 2 runs.
 *   Attempt 2 — 8-bit SDR, flip model, triple buffered, waitable. The normal
 *               path on an ordinary display.
 *   Attempt 3 — 8-bit SDR, legacy BitBlt, double buffered, no waitable. For
 *               remote desktop sessions and virtual adapters that reject the
 *               flip model outright. Frame pacing is unavailable here, which is
 *               why WaitForNextFrame has to tolerate a NULL waitable.
 *
 * The stale-factory check at the top matters more than it looks. A DXGI factory
 * becomes non-current when the display configuration changes, and a stale one
 * can report the old monitor topology — so it is replaced before anything is
 * asked of it. MakeWindowAssociation with NO_ALT_ENTER is re-applied to the new
 * factory because the association belongs to the factory, not the window: it
 * stops DXGI hijacking Alt+Enter for fullscreen, which on a screensaver would
 * be actively wrong.
 *
 * Resets swapChainIsHDR and useFlipModel to 0 before trying anything, so a
 * failed upgrade cannot leave the previous session's flags claiming
 * capabilities the new chain does not have. */
static int CreateSwapChainInternal(D3D11Renderer *r, int width, int height, int wantHDR)
{
    ReleaseRenderTargets(r);
    ReleaseSwapChainHandle(r);
    SAFE_RELEASE(r->swapChain);

    if (width <= 0)  width  = 1;
    if (height <= 0) height = 1;

    if (r->factory && !r->factory->IsCurrent()) {
        IDXGIFactory2 *newFactory = NULL;
        if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory2), (void **)&newFactory))) {
            SAFE_RELEASE(r->factory);
            r->factory = newFactory;
            r->factory->MakeWindowAssociation(r->hWnd, DXGI_MWA_NO_ALT_ENTER);
        }
    }

    r->swapChainIsHDR = 0;
    r->useFlipModel   = 0;

    // Attempt 1: Triple-buffered True HDR scRGB FP16 Flip-Model + Waitable Object
    if (wantHDR) {
        DXGI_SWAP_CHAIN_DESC1 sd;
        ZeroMemory(&sd, sizeof(sd));
        sd.Width              = (UINT)width;
        sd.Height             = (UINT)height;
        sd.Format             = DXGI_FORMAT_R16G16B16A16_FLOAT;
        sd.SampleDesc.Count   = 1;
        sd.BufferUsage        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount        = 3;
        sd.Scaling            = DXGI_SCALING_STRETCH;
        sd.SwapEffect         = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        sd.AlphaMode          = DXGI_ALPHA_MODE_IGNORE;
        sd.Flags              = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

        IDXGISwapChain1 *sc = NULL;
        if (SUCCEEDED(r->factory->CreateSwapChainForHwnd(r->device, r->hWnd, &sd, NULL, NULL, &sc))) {
            IDXGISwapChain3 *sc3 = NULL;
            int hdrOk = 0;
            if (SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain3), (void **)&sc3))) {
                UINT support = 0;
                if (SUCCEEDED(sc3->CheckColorSpaceSupport(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, &support)) &&
                    (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT))
                {
                    if (SUCCEEDED(sc3->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709))) {
                        hdrOk = 1;
                    }
                }
                SAFE_RELEASE(sc3);
            }

            if (hdrOk) {
                r->swapChain      = sc;
                r->swapChainIsHDR = 1;
                r->useFlipModel   = 1;
                r->swapChainFlags = sd.Flags;
                ConfigureWaitableSwapChain(r);
                return CreateRenderTargets(r, width, height);
            }
            SAFE_RELEASE(sc);
        }
    }

    // Attempt 2: Triple-buffered SDR Flip-Model + Waitable Object
    {
        DXGI_SWAP_CHAIN_DESC1 sd;
        ZeroMemory(&sd, sizeof(sd));
        sd.Width              = (UINT)width;
        sd.Height             = (UINT)height;
        sd.Format             = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.SampleDesc.Count   = 1;
        sd.BufferUsage        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount        = 3;
        sd.Scaling            = DXGI_SCALING_STRETCH;
        sd.SwapEffect         = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        sd.AlphaMode          = DXGI_ALPHA_MODE_IGNORE;
        sd.Flags              = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

        if (SUCCEEDED(r->factory->CreateSwapChainForHwnd(r->device, r->hWnd, &sd, NULL, NULL, &r->swapChain))) {
            r->useFlipModel   = 1;
            r->swapChainFlags = sd.Flags;
            ConfigureWaitableSwapChain(r);
            return CreateRenderTargets(r, width, height);
        }
    }

    // Attempt 3: Legacy BitBlt discard fallback (older RDP / virtual adapters)
    {
        DXGI_SWAP_CHAIN_DESC1 sd;
        ZeroMemory(&sd, sizeof(sd));
        sd.Width              = (UINT)width;
        sd.Height             = (UINT)height;
        sd.Format             = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.SampleDesc.Count   = 1;
        sd.BufferUsage        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount        = 2;
        sd.Scaling            = DXGI_SCALING_STRETCH;
        sd.SwapEffect         = DXGI_SWAP_EFFECT_DISCARD;
        sd.AlphaMode          = DXGI_ALPHA_MODE_IGNORE;

        if (SUCCEEDED(r->factory->CreateSwapChainForHwnd(r->device, r->hWnd, &sd, NULL, NULL, &r->swapChain))) {
            return CreateRenderTargets(r, width, height);
        }
    }

    return 0;
}

/* Compile one entry point out of the embedded HLSL string.
 *
 * The shaders compile at runtime, so a mistake in them reaches a user rather
 * than a developer: this returns NULL, CreatePipelinesAndBuffers returns 0,
 * Init tears everything down, and the screensaver shows nothing. So the
 * compiler's diagnostic (the errs blob: line and what is wrong) is not thrown
 * away. Any warning or error goes to the debugger through OutputDebugStringA,
 * and a failure is also written to the log (FlurryLogWin.h), which can
 * be read without a debugger attached. The modern pass writes its failures to
 * the same file (FlurryModernD3D11Pass::Initialize), so there is one place to
 * look.
 *
 * The "FlurryShaders.hlsl" argument is only the file name the diagnostics
 * quote; no such file exists. OPTIMIZATION_LEVEL3 is worth having since this
 * runs once at startup and presentPS does real per-pixel work. */
static ID3DBlob *CompileShader(const char *entry, const char *target)
{
    ID3DBlob *code = NULL;
    ID3DBlob *errs = NULL;
    HRESULT hr = D3DCompile(
        kFlurryHLSL, strlen(kFlurryHLSL), "FlurryShaders.hlsl",
        NULL, NULL, entry, target,
        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
        &code, &errs
    );
    const char *msg = errs ? (const char *)errs->GetBufferPointer() : "";
    if (errs) {
        OutputDebugStringA("ModernFlurry: classic shader ");
        OutputDebugStringA(entry);
        OutputDebugStringA(": ");
        OutputDebugStringA(msg);
        OutputDebugStringA("\n");
    }
    if (FAILED(hr)) {
        FlurryLogWin("classic %s (%s) failed, 0x%08lx: %s", entry, target, (unsigned long)hr, msg);
    }
    SAFE_RELEASE(errs);
    if (FAILED(hr)) {
        SAFE_RELEASE(code);
        return NULL;
    }
    return code;
}

/* A renderer call that failed, by name and HRESULT: to the debugger, as CompileShader
 * reports, and written to the same log (FlurryLogWin.h), so one file holds
 * every renderer failure worth reading. */
static void LogRendererFailure(const char *what, HRESULT hr)
{
    FlurryLogWin("%s failed, 0x%08lx", what, (unsigned long)hr);
}

/* The code IDXGISwapChain::Present documents, beside DXGI_ERROR_DEVICE_REMOVED, for a
 * graphics card removed or a driver upgraded. It is defined in the driver kit's
 * headers rather than the SDK's, so it is spelled out here from its value. */
#ifndef D3DDDIERR_DEVICEREMOVED
#define D3DDDIERR_DEVICEREMOVED MAKE_HRESULT(SEVERITY_ERROR, 0x876, 2160)
#endif

/* What a Present result means to the caller: -1 when the device is gone, else 0. Any
 * other failure is logged, once per distinct code, and otherwise treated as a
 * presented frame, as it always was. The last code logged is one static, so at worst
 * a code is logged twice if two renderers fail at once. */
static int PresentOutcome(HRESULT hr)
{
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == D3DDDIERR_DEVICEREMOVED) {
        return -1;
    }
    if (FAILED(hr)) {
        static HRESULT sLogged = S_OK;
        if (hr != sLogged) {
            sLogged = hr;
            LogRendererFailure("Present", hr);
        }
    }
    return 0;
}

/* Build every GPU object whose lifetime is the whole session: shaders, input
 * layout, buffers, blend and rasterizer states, sampler. Called once from Init,
 * before the swap chain exists, since none of it depends on the drawable size.
 *
 * Each block below returns 0 on failure and leaves the partially built state in
 * place; Init responds by calling Shutdown, which releases whatever was created.
 * That is why no block cleans up after itself — except the shader blobs, which
 * are local and must be released on both paths.
 *
 * The five shaders and the input layout are created one at a time, and the first
 * failure is logged with its name and HRESULT (LogRendererFailure), beside the
 * compiler messages CompileShader logs. An earlier version ORed the HRESULTs
 * together, which kept the FAILED test working but left no way to tell which call
 * had failed. */
static int CreatePipelinesAndBuffers(D3D11Renderer *r)
{
    ID3DBlob *fsVSBlob    = CompileShader("fullscreenVS", "vs_5_0");
    ID3DBlob *fadePSBlob  = CompileShader("fadePS",       "ps_5_0");
    ID3DBlob *presPSBlob  = CompileShader("presentPS",    "ps_5_0");
    ID3DBlob *smokeVSBlob = CompileShader("smokeVS",      "vs_5_0");
    ID3DBlob *smokePSBlob = CompileShader("smokePS",      "ps_5_0");

    if (!fsVSBlob || !fadePSBlob || !presPSBlob || !smokeVSBlob || !smokePSBlob) {
        SAFE_RELEASE(fsVSBlob);
        SAFE_RELEASE(fadePSBlob);
        SAFE_RELEASE(presPSBlob);
        SAFE_RELEASE(smokeVSBlob);
        SAFE_RELEASE(smokePSBlob);
        return 0;
    }

    /* One creation at a time, stopping at the first failure, which is logged by name
     * and code. The blobs are released on both paths, as above. */
    const char *step = "CreateVertexShader fullscreenVS";
    HRESULT hr = r->device->CreateVertexShader(fsVSBlob->GetBufferPointer(), fsVSBlob->GetBufferSize(), NULL, &r->fullscreenVS);
    if (SUCCEEDED(hr)) {
        step = "CreatePixelShader fadePS";
        hr = r->device->CreatePixelShader(fadePSBlob->GetBufferPointer(), fadePSBlob->GetBufferSize(), NULL, &r->fadePS);
    }
    if (SUCCEEDED(hr)) {
        step = "CreatePixelShader presentPS";
        hr = r->device->CreatePixelShader(presPSBlob->GetBufferPointer(), presPSBlob->GetBufferSize(), NULL, &r->presentPS);
    }
    if (SUCCEEDED(hr)) {
        step = "CreateVertexShader smokeVS";
        hr = r->device->CreateVertexShader(smokeVSBlob->GetBufferPointer(), smokeVSBlob->GetBufferSize(), NULL, &r->smokeVS);
    }
    if (SUCCEEDED(hr)) {
        step = "CreatePixelShader smokePS";
        hr = r->device->CreatePixelShader(smokePSBlob->GetBufferPointer(), smokePSBlob->GetBufferSize(), NULL, &r->smokePS);
    }
    if (SUCCEEDED(hr)) {
        D3D11_INPUT_ELEMENT_DESC layoutDesc[3] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0,  8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 }
        };
        step = "CreateInputLayout smoke";
        hr = r->device->CreateInputLayout(layoutDesc, 3,
                                          smokeVSBlob->GetBufferPointer(), smokeVSBlob->GetBufferSize(),
                                          &r->smokeLayout);
    }

    SAFE_RELEASE(fsVSBlob);
    SAFE_RELEASE(fadePSBlob);
    SAFE_RELEASE(presPSBlob);
    SAFE_RELEASE(smokeVSBlob);
    SAFE_RELEASE(smokePSBlob);
    if (FAILED(hr)) {
        LogRendererFailure(step, hr);
        return 0;
    }

    // Dynamic smoke vertex buffer
    {
        D3D11_BUFFER_DESC bd;
        ZeroMemory(&bd, sizeof(bd));
        bd.ByteWidth      = MAX_SMOKE_VERTICES * sizeof(SmokeVertex);
        bd.Usage          = D3D11_USAGE_DYNAMIC;
        bd.BindFlags      = D3D11_BIND_VERTEX_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(r->device->CreateBuffer(&bd, NULL, &r->smokeVbo))) return 0;
    }

    /* Static quad index buffer. Written once at Init and never again, hence
     * USAGE_IMMUTABLE — the pattern is the same for every quad forever, so
     * there is nothing to update. Immutable also lets the driver place it in
     * the most favourable memory.
     *
     * Each quad's four corners become two triangles as 0-1-2 and 0-2-3, sharing
     * the 0-2 diagonal. Indices are 16-bit, which caps MAX_SMOKE_QUADS at
     * 16384 before `base` would overflow; at 3600 there is ample room.
     *
     * malloc rather than a stack array because MAX_SMOKE_INDICES is 21600
     * entries, too large to put on the stack comfortably. Freed immediately
     * after CreateBuffer copies it — note the free happens before the FAILED
     * check, so the failure path does not leak. */
    // Static quad index buffer
    {
        uint16_t *indices = (uint16_t *)malloc(MAX_SMOKE_INDICES * sizeof(uint16_t));
        if (!indices) return 0;
        for (int i = 0; i < MAX_SMOKE_QUADS; i++) {
            uint16_t base = (uint16_t)(i * 4);
            indices[i * 6 + 0] = (uint16_t)(base + 0);
            indices[i * 6 + 1] = (uint16_t)(base + 1);
            indices[i * 6 + 2] = (uint16_t)(base + 2);
            indices[i * 6 + 3] = (uint16_t)(base + 0);
            indices[i * 6 + 4] = (uint16_t)(base + 2);
            indices[i * 6 + 5] = (uint16_t)(base + 3);
        }

        D3D11_BUFFER_DESC bd;
        ZeroMemory(&bd, sizeof(bd));
        bd.ByteWidth = MAX_SMOKE_INDICES * sizeof(uint16_t);
        bd.Usage     = D3D11_USAGE_IMMUTABLE;
        bd.BindFlags = D3D11_BIND_INDEX_BUFFER;

        D3D11_SUBRESOURCE_DATA initData;
        ZeroMemory(&initData, sizeof(initData));
        initData.pSysMem = indices;

        HRESULT ibHr = r->device->CreateBuffer(&bd, &initData, &r->smokeEbo);
        free(indices);
        if (FAILED(ibHr)) return 0;
    }

    // Constant buffers
    {
        D3D11_BUFFER_DESC bd;
        ZeroMemory(&bd, sizeof(bd));
        bd.Usage          = D3D11_USAGE_DYNAMIC;
        bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

        bd.ByteWidth = sizeof(FadeCBData);
        if (FAILED(r->device->CreateBuffer(&bd, NULL, &r->fadeCB))) return 0;

        bd.ByteWidth = sizeof(SmokeCBData);
        if (FAILED(r->device->CreateBuffer(&bd, NULL, &r->smokeCB))) return 0;

        bd.ByteWidth = sizeof(PresentCBData);
        if (FAILED(r->device->CreateBuffer(&bd, NULL, &r->presentCB))) return 0;
    }

    // Blend states
    {
        D3D11_BLEND_DESC bd;
        ZeroMemory(&bd, sizeof(bd));
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;

        // Opaque (present pass)
        bd.RenderTarget[0].BlendEnable = FALSE;
        if (FAILED(r->device->CreateBlendState(&bd, &r->opaqueBlend))) return 0;

        // Fade pass: dst = dst * (1 - fadeAlpha)
        bd.RenderTarget[0].BlendEnable           = TRUE;
        bd.RenderTarget[0].SrcBlend              = D3D11_BLEND_SRC_ALPHA;
        bd.RenderTarget[0].DestBlend             = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_ZERO;
        bd.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
        if (FAILED(r->device->CreateBlendState(&bd, &r->fadeBlend))) return 0;

        // Additive smoke pass: dst += src.rgb * src.a
        bd.RenderTarget[0].SrcBlend              = D3D11_BLEND_SRC_ALPHA;
        bd.RenderTarget[0].DestBlend             = D3D11_BLEND_ONE;
        bd.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_ONE;
        bd.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
        if (FAILED(r->device->CreateBlendState(&bd, &r->smokeBlend))) return 0;
    }

    // Rasterizer states (no backface culling; scissor variant isolates adjacent monitor viewports)
    {
        D3D11_RASTERIZER_DESC rd;
        ZeroMemory(&rd, sizeof(rd));
        rd.FillMode        = D3D11_FILL_SOLID;
        rd.CullMode        = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;

        rd.ScissorEnable = FALSE;
        if (FAILED(r->device->CreateRasterizerState(&rd, &r->rasterNoScissor))) return 0;

        rd.ScissorEnable = TRUE;
        if (FAILED(r->device->CreateRasterizerState(&rd, &r->rasterScissor))) return 0;
    }

    // Trilinear sampler for smoke puff atlas
    {
        D3D11_SAMPLER_DESC sd;
        ZeroMemory(&sd, sizeof(sd));
        sd.Filter         = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU       = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.AddressV       = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.AddressW       = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.MaxLOD         = D3D11_FLOAT32_MAX;
        if (FAILED(r->device->CreateSamplerState(&sd, &r->linearSampler))) return 0;
    }

    return 1;
}

/* Bring up the device, the DXGI factory, the pipeline and the swap chain, in
 * that order. Returns 0 on any failure, having already called Shutdown — so a
 * caller that gets 0 must not call Shutdown again, though it is harmless if it
 * does since every release is guarded.
 *
 * The memset at the top is what makes all those guarded releases safe: it zeroes
 * every COM pointer, so an early failure finds NULLs rather than garbage.
 *
 * HARDWARE FIRST, THEN WARP. If no hardware device can be created the second
 * attempt asks for WARP, Microsoft's software rasterizer. Slow, but it runs —
 * which matters for remote desktop sessions and virtual machines where a
 * screensaver that simply fails to start looks like a crash. Feature level 11_1
 * is preferred with 11_0 accepted; nothing here needs 11_1 specifically.
 * BGRA_SUPPORT is requested for Direct2D/DirectWrite interop compatibility, a
 * conventional flag to set even where nothing currently uses it.
 *
 * The factory is obtained by walking device to IDXGIDevice to adapter to parent
 * factory, rather than by creating a fresh one. That matters: the factory must
 * be the one associated with the adapter the device actually runs on, or a swap
 * chain created from it can end up on the wrong adapter in a multi-GPU machine.
 * CreateDXGIFactory1 is only the fallback for when that walk fails.
 *
 * Order note: pipelines are built BEFORE the swap chain, so a shader compile
 * failure costs nothing more than the device. */
int D3D11Renderer_Init(D3D11Renderer *r, HWND hWnd, int width, int height, HdrMode hdrMode)
{
    if (!r || !hWnd) return 0;
    memset(r, 0, sizeof(*r));
    r->hWnd    = hWnd;
    r->hdrMode = hdrMode;

    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL achieved = D3D_FEATURE_LEVEL_11_0;
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;

    HRESULT hr = D3D11CreateDevice(
        NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags,
        levels, 2, D3D11_SDK_VERSION,
        &r->device, &achieved, &r->context
    );
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(
            NULL, D3D_DRIVER_TYPE_WARP, NULL, flags,
            levels, 2, D3D11_SDK_VERSION,
            &r->device, &achieved, &r->context
        );
    }
    if (FAILED(hr) || !r->device || !r->context) {
        D3D11Renderer_Shutdown(r);
        return 0;
    }

    IDXGIDevice *dxgiDev = NULL;
    IDXGIAdapter *adapter = NULL;
    if (SUCCEEDED(r->device->QueryInterface(__uuidof(IDXGIDevice), (void **)&dxgiDev))) {
        if (SUCCEEDED(dxgiDev->GetAdapter(&adapter))) {
            adapter->GetParent(__uuidof(IDXGIFactory2), (void **)&r->factory);
            SAFE_RELEASE(adapter);
        }
        SAFE_RELEASE(dxgiDev);
    }
    if (!r->factory) {
        CreateDXGIFactory1(__uuidof(IDXGIFactory2), (void **)&r->factory);
    }
    if (!r->factory) {
        D3D11Renderer_Shutdown(r);
        return 0;
    }

    r->factory->MakeWindowAssociation(hWnd, DXGI_MWA_NO_ALT_ENTER);

    if (!CreatePipelinesAndBuffers(r)) {
        D3D11Renderer_Shutdown(r);
        return 0;
    }

    /* The modern presets' pass. Optional: if its shaders fail to build, the classic
     * presets still run, and a modern preset falls back to Classic. */
    r->modernPass = new (std::nothrow) FlurryModernD3D11Pass();
    if (r->modernPass && !r->modernPass->Initialize(r->device)) {
        delete r->modernPass;
        r->modernPass = NULL;
    }

    int wantHDR = (r->hdrMode != HDR_MODE_OFF) ? QueryAnyDisplayHDR(r->factory) : 0;
    if (!CreateSwapChainInternal(r, width, height, wantHDR)) {
        D3D11Renderer_Shutdown(r);
        return 0;
    }

    r->initialized = 1;
    return 1;
}

/* Release everything, in an order that matters.
 *
 * Safe to call on a partially initialised renderer — that is its other job, as
 * Init's failure path — because every release is guarded and Init zeroed the
 * struct first. Also safe to call twice.
 *
 * The ClearState and Flush at the end are the part worth understanding. The
 * device context holds references to every resource currently bound to the
 * pipeline, so releasing those resources while they are still bound leaves them
 * alive. ClearState unbinds everything; Flush then pushes any queued commands to
 * the GPU so nothing is still referencing resources that are about to go. Doing
 * this after the individual releases rather than before is deliberate: the
 * releases drop the renderer's own references, and this drops the context's. */
void D3D11Renderer_Shutdown(D3D11Renderer *r)
{
    if (!r) return;

    // First, while the device and context it uses are still alive.
    delete r->modernPass;
    r->modernPass = NULL;

    ReleaseRenderTargets(r);
    ReleaseSwapChainHandle(r);
    SAFE_RELEASE(r->swapChain);
    SAFE_RELEASE(r->factory);

    SAFE_RELEASE(r->smokeSRV);
    SAFE_RELEASE(r->smokeTex);
    SAFE_RELEASE(r->linearSampler);

    SAFE_RELEASE(r->fullscreenVS);
    SAFE_RELEASE(r->fadePS);
    SAFE_RELEASE(r->presentPS);
    SAFE_RELEASE(r->smokeVS);
    SAFE_RELEASE(r->smokePS);
    SAFE_RELEASE(r->smokeLayout);

    SAFE_RELEASE(r->smokeVbo);
    SAFE_RELEASE(r->smokeEbo);
    SAFE_RELEASE(r->fadeCB);
    SAFE_RELEASE(r->smokeCB);
    SAFE_RELEASE(r->presentCB);

    SAFE_RELEASE(r->fadeBlend);
    SAFE_RELEASE(r->smokeBlend);
    SAFE_RELEASE(r->opaqueBlend);
    SAFE_RELEASE(r->rasterNoScissor);
    SAFE_RELEASE(r->rasterScissor);

    if (r->context) {
        r->context->ClearState();
        r->context->Flush();
    }
    SAFE_RELEASE(r->context);
    SAFE_RELEASE(r->device);

    r->initialized = 0;
}

/* Upload the smoke sprite atlas built by MakeTexture in Texture.cpp. Called once
 * after Init; replaces any previous texture, so it is safe to call again.
 *
 * TWO NON-OBVIOUS SETTINGS, both about mipmaps:
 *
 * MipLevels = 0 does not mean "no mipmaps". Zero asks D3D11 to allocate a full
 * mip chain down to 1x1 — one is the value that means a single level.
 *
 * BIND_RENDER_TARGET on a texture that is never rendered to looks wrong and is
 * required: GenerateMips works by rendering each level into the next, so the
 * resource must be bindable as a render target or the call silently does
 * nothing. Paired with MISC_GENERATE_MIPS, which is what permits it.
 *
 * The mips earn their keep because smoke puffs are drawn at wildly varying sizes
 * as particles move in depth; without them, small puffs alias badly. The sampler
 * created in CreatePipelinesAndBuffers is MIN_MAG_MIP_LINEAR, so it is set up to
 * use them.
 *
 * MipLevels = -1 on the shader resource view means "all levels from
 * MostDetailedMip down", the usual way to view a complete chain. */
void D3D11Renderer_UploadSmokeTexture(D3D11Renderer *r, const uint8_t *rgbaData, int width, int height)
{
    if (!r || !r->device || !r->context || !rgbaData || width <= 0 || height <= 0) return;

    SAFE_RELEASE(r->smokeSRV);
    SAFE_RELEASE(r->smokeTex);

    D3D11_TEXTURE2D_DESC td;
    ZeroMemory(&td, sizeof(td));
    td.Width              = (UINT)width;
    td.Height             = (UINT)height;
    td.MipLevels          = 0;
    td.ArraySize          = 1;
    td.Format             = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count   = 1;
    td.Usage              = D3D11_USAGE_DEFAULT;
    td.BindFlags          = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags          = D3D11_RESOURCE_MISC_GENERATE_MIPS;

    if (FAILED(r->device->CreateTexture2D(&td, NULL, &r->smokeTex))) return;

    r->context->UpdateSubresource(r->smokeTex, 0, NULL, rgbaData, (UINT)(width * 4), 0);

    D3D11_SHADER_RESOURCE_VIEW_DESC srvd;
    ZeroMemory(&srvd, sizeof(srvd));
    srvd.Format                    = td.Format;
    srvd.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvd.Texture2D.MostDetailedMip = 0;
    srvd.Texture2D.MipLevels       = (UINT)-1;

    if (SUCCEEDED(r->device->CreateShaderResourceView(r->smokeTex, &srvd, &r->smokeSRV))) {
        r->context->GenerateMips(r->smokeSRV);
    }
}

/* Has the display configuration changed since the factory was made?
 *
 * IsCurrent goes false when a monitor is added, removed, rearranged, or has its
 * HDR state toggled — which is precisely the set of events that invalidates the
 * cached PresentMonitorInfo table and may change whether an scRGB swap chain is
 * wanted. Polled by the caller rather than delivered as a notification, since
 * the render loop is already running every frame. */
int D3D11Renderer_NeedsDisplayRefresh(D3D11Renderer *r)
{
    if (!r || !r->initialized || !r->factory) return 0;
    return !r->factory->IsCurrent();
}

void D3D11Renderer_DescribeAdapter(D3D11Renderer *r, char *out, size_t size)
{
    if (!out || size == 0) return;
    snprintf(out, size, "no renderer");
    if (!r || !r->initialized || !r->device) return;

    IDXGIDevice  *dxgiDevice = NULL;
    IDXGIAdapter *adapter    = NULL;
    if (SUCCEEDED(r->device->QueryInterface(__uuidof(IDXGIDevice), (void **)&dxgiDevice)) &&
        SUCCEEDED(dxgiDevice->GetAdapter(&adapter))) {
        DXGI_ADAPTER_DESC desc = {};
        adapter->GetDesc(&desc);
        char name[128] = "unnamed adapter";
        WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, (int)sizeof(name), NULL, NULL);

        // WARP, Windows' software renderer, is the Microsoft Basic Render Driver, flagged as software.
        int software = 0;
        IDXGIAdapter1 *adapter1 = NULL;
        if (SUCCEEDED(adapter->QueryInterface(__uuidof(IDXGIAdapter1), (void **)&adapter1))) {
            DXGI_ADAPTER_DESC1 desc1 = {};
            if (SUCCEEDED(adapter1->GetDesc1(&desc1))) software = (desc1.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
            adapter1->Release();
        }

        // The user-mode driver's version, as Device Manager shows it.
        char driver[48] = "driver version not read";
        LARGE_INTEGER umd = {};
        if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd))) {
            snprintf(driver, sizeof(driver), "driver %u.%u.%u.%u",
                     (unsigned)HIWORD(umd.HighPart), (unsigned)LOWORD(umd.HighPart),
                     (unsigned)HIWORD(umd.LowPart), (unsigned)LOWORD(umd.LowPart));
        }
        snprintf(out, size, "%s (vendor 0x%04x, %s)%s; %dx%d, %s swap chain",
                 name, (unsigned)desc.VendorId, driver, software ? ", software rendering (WARP)" : "",
                 r->width, r->height, r->swapChainIsHDR ? "HDR" : "SDR");
    }
    if (adapter)    adapter->Release();
    if (dxgiDevice) dxgiDevice->Release();
}

/* Resize, with four outcomes in a deliberate order of preference.
 *
 *   1. HDR availability changed since the chain was made — recreate the swap
 *      chain from scratch, because the format itself has to change. This is
 *      checked FIRST and before the no-op test, so toggling HDR in Windows
 *      settings is honoured even at an unchanged size.
 *   2. Nothing changed and the targets are intact — return success without
 *      touching the GPU. Resize is called liberally by the caller, so a cheap
 *      no-op path is worth having.
 *   3. The normal case — release the size-dependent targets, ResizeBuffers in
 *      place, rebuild them. Keeps the swap chain, which is much cheaper than
 *      recreating it.
 *   4. ResizeBuffers failed — fall back to a full recreate rather than giving
 *      up, since a device reset or a stale chain is recoverable this way.
 *
 * Passing 0 as the buffer count to ResizeBuffers means "keep the existing
 * count", and swapChainFlags has to be passed back exactly as the chain was
 * created with — which is the reason that field is cached on the struct at all.
 * The format is recomputed from swapChainIsHDR rather than remembered, so it
 * stays consistent with whichever attempt in the cascade succeeded. */
int D3D11Renderer_Resize(D3D11Renderer *r, int width, int height)
{
    if (!r || !r->initialized || !r->swapChain) return 0;
    if (width <= 0)  width  = 1;
    if (height <= 0) height = 1;

    if (r->factory && !r->factory->IsCurrent()) {
        IDXGIFactory2 *newFactory = NULL;
        if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory2), (void **)&newFactory))) {
            SAFE_RELEASE(r->factory);
            r->factory = newFactory;
            r->factory->MakeWindowAssociation(r->hWnd, DXGI_MWA_NO_ALT_ENTER);
        }
    }

    int wantHDR = (r->hdrMode != HDR_MODE_OFF) ? QueryAnyDisplayHDR(r->factory) : 0;
    if (wantHDR != r->swapChainIsHDR) {
        return CreateSwapChainInternal(r, width, height, wantHDR);
    }

    if (width == r->width && height == r->height && r->backBufferRTV && r->trailTex) {
        return 1;
    }

    ReleaseRenderTargets(r);

    DXGI_FORMAT fmt = r->swapChainIsHDR ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
    HRESULT hr = r->swapChain->ResizeBuffers(0, (UINT)width, (UINT)height, fmt, r->swapChainFlags);
    if (FAILED(hr)) {
        return CreateSwapChainInternal(r, width, height, wantHDR);
    }

    return CreateRenderTargets(r, width, height);
}

/* Block until the GPU is ready for another frame.
 *
 * A no-op without a waitable object, which is the legitimate state after
 * attempt 3 of the swap chain cascade — so frame pacing degrades to whatever
 * Present's sync interval provides rather than failing.
 *
 * The 100 ms timeout means a wedged or removed GPU stalls the render thread for
 * a tenth of a second rather than forever; the return value is deliberately
 * ignored, since the next frame's Present will surface a real device loss as
 * DXGI_ERROR_DEVICE_REMOVED. The TRUE for alertable lets the wait be interrupted
 * by an APC, which keeps the thread responsive to shutdown.
 *
 * Called at the top of the frame on purpose — see the reasoning in
 * D3D11Renderer.h: waiting here means the frame is built against fresh timing. */
void D3D11Renderer_WaitForNextFrame(D3D11Renderer *r)
{
    if (!r || !r->initialized || !r->frameLatencyWaitable) return;
    WaitForSingleObjectEx(r->frameLatencyWaitable, 100, TRUE);
}

/* Start the frame: bind the trail texture as the target and either clear it or
 * fade it.
 *
 * THE UNBIND ON THE FIRST LINE IS NOT OPTIONAL. The trail SRV was bound as a
 * shader input by last frame's EndFrame, and it is about to be bound as a render
 * target. D3D11 forbids a resource being both at once; without clearing the
 * shader slot first the driver unbinds it anyway and emits a warning, and the
 * read-modify-write the fade depends on would be undefined. Binding a NULL SRV
 * is how that slot is released.
 *
 * The viewport is set to the FULL drawable here, not to a monitor rectangle, and
 * the no-scissor rasterizer state goes with it — the fade has to cover every
 * pixel of the trail including any region no monitor currently occupies, or
 * stale content would linger there indefinitely. SetViewport then narrows things
 * down for the smoke passes that follow.
 *
 * THE CLEAR PATH RETURNS EARLY. On the first frame after creation or resize the
 * trail contains undefined memory, so it is cleared outright and the fade is
 * skipped — fading garbage would smear it forward for many frames. The flag is
 * consumed here, so this costs one frame rather than every frame. */
void D3D11Renderer_BeginFrame(D3D11Renderer *r, float fadeAlpha)
{
    if (!r || !r->initialized || !r->trailRTV) return;

    ID3D11ShaderResourceView *nullSrv = NULL;
    r->context->PSSetShaderResources(0, 1, &nullSrv);
    r->context->OMSetRenderTargets(1, &r->trailRTV, NULL);

    D3D11_VIEWPORT vp;
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width    = (float)r->width;
    vp.Height   = (float)r->height;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    r->context->RSSetViewports(1, &vp);
    r->context->RSSetState(r->rasterNoScissor);

    if (r->trailNeedsClear) {
        const float clearColor[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        r->context->ClearRenderTargetView(r->trailRTV, clearColor);
        r->trailNeedsClear = 0;
        return;
    }

    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(r->context->Map(r->fadeCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        FadeCBData *cb = (FadeCBData *)mapped.pData;
        cb->fadeAlpha = fadeAlpha;
        cb->pad[0] = cb->pad[1] = cb->pad[2] = 0.0f;
        r->context->Unmap(r->fadeCB, 0);
    }

    const float blendFactor[4] = { 0, 0, 0, 0 };
    r->context->OMSetBlendState(r->fadeBlend, blendFactor, 0xFFFFFFFF);
    r->context->IASetInputLayout(NULL);
    r->context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    r->context->VSSetShader(r->fullscreenVS, NULL, 0);
    r->context->PSSetShader(r->fadePS, NULL, 0);
    r->context->PSSetConstantBuffers(0, 1, &r->fadeCB);
    r->context->Draw(3, 0);
}

/* Restrict drawing to one monitor's rectangle. Called once per display per
 * frame, each time followed by DrawSmoke.
 *
 * Viewport and scissor are both set, and they do different jobs. The viewport
 * defines the coordinate mapping — which is what makes the vertex shader's
 * pixel coordinates land in the right place on this monitor. The scissor hard
 * clips, so a particle whose quad extends past the edge cannot bleed into the
 * neighbouring display. Switching to rasterScissor is what enables the latter;
 * BeginFrame and EndFrame switch back to rasterNoScissor for their full-screen
 * passes.
 *
 * The constant buffer is rewritten per viewport because invHalfSize is derived
 * from the viewport's own width and height — see the naming note on SmokeCBData.
 * This is why two monitors of different sizes can show the same simulation at
 * the correct scale. MAP_WRITE_DISCARD rather than a partial update, which lets
 * the driver hand back fresh memory instead of stalling until the previous
 * contents are no longer in use by the GPU. */
void D3D11Renderer_SetViewport(D3D11Renderer *r, int x, int y, int width, int height)
{
    if (!r || !r->initialized || width <= 0 || height <= 0) return;

    D3D11_VIEWPORT vp;
    vp.TopLeftX = (float)x;
    vp.TopLeftY = (float)y;
    vp.Width    = (float)width;
    vp.Height   = (float)height;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    r->context->RSSetViewports(1, &vp);

    D3D11_RECT scissor;
    scissor.left   = x;
    scissor.top    = y;
    scissor.right  = x + width;
    scissor.bottom = y + height;
    r->context->RSSetScissorRects(1, &scissor);
    r->context->RSSetState(r->rasterScissor);

    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(r->context->Map(r->smokeCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        SmokeCBData *cb = (SmokeCBData *)mapped.pData;
        cb->invW   = 2.0f / (float)width;
        cb->invH   = 2.0f / (float)height;
        cb->pad[0] = 0.0f;
        cb->pad[1] = 0.0f;
        r->context->Unmap(r->smokeCB, 0);
    }
}

/* Upload this batch of quads and draw them additively into the trail.
 *
 * numQuads is clamped rather than rejected, so a caller asking for more than the
 * buffer holds silently draws the first MAX_SMOKE_QUADS instead of drawing
 * nothing. Given the simulation is bounded by the same constant it should not
 * arise.
 *
 * THE MAP IS WHERE A FRAME CAN STALL, and MAP_WRITE_DISCARD is what prevents it.
 * Discard tells the driver the previous contents are irrelevant, so it can
 * return a fresh region rather than waiting for the GPU to finish reading the
 * one from last frame. Mapping without it would serialise the CPU against the
 * GPU every frame. A failed Map returns early rather than drawing stale
 * geometry.
 *
 * The memcpy length is numQuads * 4 vertices, not * 6 — four corners per quad,
 * with the index buffer doing the work of turning them into six vertices' worth
 * of triangles. The DrawIndexed count at the end is * 6 for the same reason.
 * Those two factors are easy to transpose and the symptom would be either a
 * third of the smoke missing or a read past the end of the vertex data.
 *
 * All the pipeline state is set per call rather than once per frame because
 * BeginFrame and EndFrame each clobber it with their own full-screen passes. */
void D3D11Renderer_DrawSmoke(D3D11Renderer *r, const SmokeVertex *verts, int numQuads)
{
    if (!r || !r->initialized || !r->smokeSRV || !verts || numQuads <= 0) return;
    if (numQuads > MAX_SMOKE_QUADS) numQuads = MAX_SMOKE_QUADS;

    D3D11_MAPPED_SUBRESOURCE mapped;
    if (FAILED(r->context->Map(r->smokeVbo, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        return;
    }
    memcpy(mapped.pData, verts, (size_t)numQuads * 4 * sizeof(SmokeVertex));
    r->context->Unmap(r->smokeVbo, 0);

    UINT stride = sizeof(SmokeVertex);
    UINT offset = 0;
    const float blendFactor[4] = { 0, 0, 0, 0 };

    r->context->OMSetBlendState(r->smokeBlend, blendFactor, 0xFFFFFFFF);
    r->context->IASetInputLayout(r->smokeLayout);
    r->context->IASetVertexBuffers(0, 1, &r->smokeVbo, &stride, &offset);
    r->context->IASetIndexBuffer(r->smokeEbo, DXGI_FORMAT_R16_UINT, 0);
    r->context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    r->context->VSSetShader(r->smokeVS, NULL, 0);
    r->context->VSSetConstantBuffers(0, 1, &r->smokeCB);
    r->context->PSSetShader(r->smokePS, NULL, 0);
    r->context->PSSetShaderResources(0, 1, &r->smokeSRV);
    r->context->PSSetSamplers(0, 1, &r->linearSampler);

    r->context->DrawIndexed((UINT)(numQuads * 6), 0, 0);
}

/* Composite the trail onto the back buffer and present.
 *
 * Back to the full drawable and the no-scissor state: the composite covers
 * everything in one pass, with presentPS choosing per pixel which monitor's tone
 * mapping applies. That is the inverse of the smoke passes, which narrowed the
 * viewport per monitor and let the rasterizer do the selecting.
 *
 * THE SECOND UNBIND, after the draw, is the counterpart to the one at the top of
 * BeginFrame. The trail SRV is left bound as a shader input by this pass, and
 * next frame it has to become a render target again. Releasing the slot here as
 * well as there is belt and braces, and cheap.
 *
 * THE RETURN VALUE IS A SIGNAL THIS FILE DOES NOT ACT ON. DEVICE_REMOVED and
 * DEVICE_RESET mean the GPU went away — a driver update, a TDR recovery, an
 * external adapter unplugged — and every object held by this renderer is now
 * invalid. Returning -1 tells the caller to tear down and reinitialise; nothing
 * here attempts that, and nothing here distinguishes the two cases.
 * PresentOutcome also counts D3DDDIERR_DEVICEREMOVED, which the Present
 * documentation gives for the same events, as device loss; any other failure is
 * logged once per code and, as before, reported as a presented frame. */
int D3D11Renderer_EndFrame(D3D11Renderer *r, const PresentMonitorInfo *mons, int monCount, int syncInterval)
{
    if (!r || !r->initialized || !r->backBufferRTV || !r->trailSRV || !r->swapChain) return 0;

    r->context->OMSetRenderTargets(1, &r->backBufferRTV, NULL);

    D3D11_VIEWPORT vp;
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width    = (float)r->width;
    vp.Height   = (float)r->height;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    r->context->RSSetViewports(1, &vp);
    r->context->RSSetState(r->rasterNoScissor);

    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(r->context->Map(r->presentCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        FillPresentTable(r, mons, monCount, (PresentCBData *)mapped.pData);
        r->context->Unmap(r->presentCB, 0);
    }

    const float blendFactor[4] = { 0, 0, 0, 0 };
    r->context->OMSetBlendState(r->opaqueBlend, blendFactor, 0xFFFFFFFF);
    r->context->IASetInputLayout(NULL);
    r->context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    r->context->VSSetShader(r->fullscreenVS, NULL, 0);
    r->context->PSSetShader(r->presentPS, NULL, 0);
    r->context->PSSetConstantBuffers(0, 1, &r->presentCB);
    r->context->PSSetShaderResources(0, 1, &r->trailSRV);
    r->context->Draw(3, 0);

    ID3D11ShaderResourceView *nullSrv = NULL;
    r->context->PSSetShaderResources(0, 1, &nullSrv);

    UINT interval = (syncInterval >= 1 && syncInterval <= 4) ? (UINT)syncInterval : 1;
    return PresentOutcome(r->swapChain->Present(interval, 0));
}

/* ── Modern presets ──
 * The modern pass draws into its own scene and bloom textures and composites straight
 * onto the back buffer; it never touches the classic trail. The preset key resolves
 * the way it does on the Mac (MetalRenderer_SetModernPreset): a classic key gives a
 * configuration whose useModernPipeline is false, which turns the pass off. */
void D3D11Renderer_SetModernPreset(D3D11Renderer *r, const char *presetKey, const float *tuning)
{
    if (!r || !r->modernPass) return;
    FlurryPresetConfig cfg;
    FlurryModern::TryResolveTunedModernPresetByKey(presetKey, tuning, cfg);
    r->modernPass->SetPreset(cfg);
}

int D3D11Renderer_RenderModernFrame(D3D11Renderer *r, float dt, const struct AudioReactiveFrame *audio,
                                    const PresentMonitorInfo *mons, int monCount, int viewLayout,
                                    int syncInterval)
{
    if (!r || !r->initialized || !r->modernPass || !r->modernPass->IsModern() ||
        !r->backBufferRTV || !r->swapChain) {
        return 0;
    }

    PresentCBData table;
    FillPresentTable(r, mons, monCount, &table);
    ModernDisplayTable display;
    memcpy(&display, &table, sizeof(display));

    // Each monitor's rectangle is one simulation's viewport.
    ModernViewport views[MAX_PRESENT_MONITORS];
    int viewCount = 0;
    for (int i = 0; mons && i < monCount && viewCount < MAX_PRESENT_MONITORS; i++) {
        const int x = (int)mons[i].left, y = (int)mons[i].top;
        const int w = (int)mons[i].right - x, h = (int)mons[i].bottom - y;
        if (w <= 0 || h <= 0) continue;
        views[viewCount].x = x;
        views[viewCount].y = y;
        views[viewCount].width  = w;
        views[viewCount].height = h;
        viewCount++;
    }

    const AudioReactiveFrame silence{};   // active == false
    const ModernViewLayout layout = (viewLayout == MODERN_VIEWS_MIRROR) ? ModernViewLayout::Mirror
                                  : (viewLayout == MODERN_VIEWS_SPAN)   ? ModernViewLayout::Span
                                                                        : ModernViewLayout::Separate;
    if (!r->modernPass->Render(r->context, r->backBufferRTV, (UINT)r->width, (UINT)r->height, dt,
                               audio ? *audio : silence, views, viewCount, layout, display)) {
        return 0;
    }

    UINT interval = (syncInterval >= 1 && syncInterval <= 4) ? (UINT)syncInterval : 1;
    return (PresentOutcome(r->swapChain->Present(interval, 0)) < 0) ? -1 : 1;
}

int D3D11Renderer_ModernPalette(D3D11Renderer *r, float (*out)[4], int maxCount)
{
    if (!r || !r->modernPass || !r->modernPass->IsModern() || !out || maxCount <= 0) return 0;
    return r->modernPass->Palette(out, maxCount);
}