/* D3D11Renderer.h — Direct3D 11 rendering backend for the Windows screensaver.
 *
 * This file is the Windows half of the platform split; macos/MetalRenderer.h is
 * its counterpart, and Flurry.h includes exactly one of the two.  It defines:
 *   • SmokeVertex        — the vertex layout Smoke.cpp fills for every quad
 *   • HdrMode            — scRGB output mode, persisted to the registry
 *   • PresentMonitorInfo — per-display geometry and HDR capability, for present
 *   • D3D11Renderer      — every device, shader, buffer and state object
 *   • The per-frame entry points, called in order from Flurry.cpp
 *
 * Smoke is not drawn straight to the screen.  It accumulates into an offscreen
 * "trail" texture that is faded rather than cleared each frame, so earlier
 * particles linger and decay; the faded trail is then composited to the back
 * buffer.  That feedback loop is what turns a few thousand discrete puffs into
 * continuous streaks of light, and it accounts for the three shader pairs,
 * three blend states and two rasterizer states below.
 *
 * MAX_SMOKE_QUADS, SmokeVertex and HdrMode are duplicated verbatim in
 * MetalRenderer.h rather than shared from a common header.  Only one of the two
 * is ever included, so the compiler cannot catch a divergence between them — it
 * would surface as the two platforms quietly behaving differently.  SmokeVertex
 * matters most, since the shared draw path in Smoke.cpp writes that layout.
 * Edit both files or neither.
 */
#pragma once

#include "stdafx.h"
#include <d3d11.h>
/* dxgi1_6 specifically: the HDR path needs IDXGIOutput6, which is where the
 * per-display colour space and luminance values in PresentMonitorInfo come
 * from. */
#include <dxgi1_6.h>
/* The log (%LOCALAPPDATA%\ModernFlurry\ModernFlurry.log): the renderer writes its
 * failures there, and the host its run starts and device losses. */
#include "FlurryLogWin.h"

/* The modern presets' GPU pass (FlurryModernD3D11Pass.h) and the audio frame they
 * take (AudioAnalyzer.h). Declared only, so this header stays light. */
class FlurryModernD3D11Pass;
struct AudioReactiveFrame;

/* Hard ceiling on smoke particles, since one particle draws as one quad.
 * NUMSMOKEPARTICLES in Flurry.h is defined from MAX_SMOKE_QUADS, so this bounds
 * the simulation itself and not just the renderer.  Four vertices and six
 * indices per quad: two triangles sharing an edge, stitched 0-1-2 / 0-2-3. */
#define MAX_SMOKE_QUADS    3600
#define MAX_SMOKE_VERTICES (MAX_SMOKE_QUADS * 4)
#define MAX_SMOKE_INDICES  (MAX_SMOKE_QUADS * 6)

/* One corner of one smoke quad, in the exact byte layout smokeLayout describes
 * to the input assembler.  Eight floats, 32 bytes, no padding — this struct and
 * the input layout must agree or vertices are read garbled.
 *
 * Position is 2D only.  The simulation's third dimension is already folded into
 * projected size and brightness by DrawSmoke_Scalar before it gets here; u and v
 * index the sprite atlas built by MakeTexture in Texture.cpp. */
typedef struct SmokeVertex {
    float x, y;
    float u, v;
    float r, g, b, a;
} SmokeVertex;

/* High dynamic range output mode, as chosen by the user.
 *
 * scRGB permits values above 1.0, which map to brightness beyond nominal white;
 * that headroom is what lets the brightest cores of the smoke glow instead of
 * clipping flat.  Values are written to the registry by WriteHdrModeToRegistry,
 * so they are positional — append only, never renumber or reorder. */
typedef enum _HdrMode {
    HDR_MODE_AUTO  = 0,  // Enable scRGB HDR automatically when Windows HDR is active
    HDR_MODE_VIVID = 1,  // Enable scRGB HDR with stronger specular peak bloom
    HDR_MODE_OFF   = 2   // Force classic 8-bit SDR output
} HdrMode;

/* Per-display presentation data, gathered from DXGI and handed back to EndFrame
 * as an array.  This is the renderer's view of the displays, distinct from the
 * simulation's view in global_info_t::monitors, which is why global_info_t
 * carries both lists; note the geometry here is float edges rather than the int
 * x/y/width/height of MonitorViewport.
 *
 * The three HDR fields are per display because a mixed setup can pair an HDR
 * panel with an SDR one, at different SDR white points and peak luminance, so
 * the composite has to be tone-mapped differently per output.  sdrWhiteNits sets
 * where 1.0 lands; maxLuminanceNits bounds how far above white the bloom can
 * usefully reach. */
typedef struct PresentMonitorInfo {
    float left;
    float top;
    float right;
    float bottom;
    int   isHDR;
    float sdrWhiteNits;
    float maxLuminanceNits;
} PresentMonitorInfo;

/* All Direct3D 11 state for one window, created in Init and released in
 * Shutdown.  Held by value in global_info_t rather than allocated — unlike
 * MetalRenderer, which is opaque because it holds Objective-C objects.
 *
 * Every ID3D11* and IDXGI* member below is a reference-counted COM pointer.
 * Shutdown must Release each one, and assigning over a live pointer without
 * releasing it first leaks a GPU object.  None of them is valid before Init
 * succeeds or after Shutdown, so test `initialized` rather than null-checking
 * any individual field. */
typedef struct D3D11Renderer {
    HWND hWnd;

    /* Device creates resources, context issues commands, factory made the swap
     * chain.  IDXGISwapChain1 rather than the original interface because the
     * flip model requires it — see useFlipModel below. */
    ID3D11Device           *device;
    ID3D11DeviceContext    *context;
    IDXGIFactory2          *factory;
    IDXGISwapChain1        *swapChain;

    /* View onto the swap chain's back buffer.  Recreated on every resize,
     * because the back buffer itself is. */
    ID3D11RenderTargetView *backBufferRTV;

    /* The trail buffer: the offscreen target smoke accumulates into, faded
     * rather than cleared each frame.  Three objects for one texture because
     * D3D11 separates storage from use — the texture holds pixels, the RTV lets
     * it be drawn into, the SRV lets it be read back when it is faded and
     * composited.  All three are recreated on resize. */
    ID3D11Texture2D          *trailTex;
    ID3D11RenderTargetView   *trailRTV;
    ID3D11ShaderResourceView *trailSRV;

    /* The sprite atlas from MakeTexture.  Read-only once uploaded, so it needs
     * no RTV — only an SRV to sample it and a sampler defining how.  Linear
     * filtering because the puffs are magnified far beyond their texel size and
     * point sampling would look blocky. */
    ID3D11Texture2D          *smokeTex;
    ID3D11ShaderResourceView *smokeSRV;
    ID3D11SamplerState       *linearSampler;

    /* The three draw stages.  fullscreenVS is shared by the fade and present
     * passes since both just cover the screen, and typically generates its
     * triangle from the vertex ID with no vertex buffer bound at all.
     * smokeVS/smokePS are the particle pass; smokeLayout describes SmokeVertex
     * to the input assembler. */
    ID3D11VertexShader     *fullscreenVS;
    ID3D11PixelShader      *fadePS;
    ID3D11PixelShader      *presentPS;
    ID3D11VertexShader     *smokeVS;
    ID3D11PixelShader      *smokePS;
    ID3D11InputLayout      *smokeLayout;

    /* Geometry and shader parameters.  The vertex buffer is sized to
     * MAX_SMOKE_VERTICES and rewritten every frame from the SmokeVertex array;
     * the index buffer is written once at Init, since the per-quad pattern never
     * changes.  The three constant buffers carry each pass's parameters: fade
     * amount, smoke projection, and the HDR values from PresentMonitorInfo. */
    ID3D11Buffer           *smokeVbo;
    ID3D11Buffer           *smokeEbo;
    ID3D11Buffer           *fadeCB;
    ID3D11Buffer           *smokeCB;
    ID3D11Buffer           *presentCB;

    /* One blend state per stage, because each combines with the target
     * differently: fade multiplies down what is already there, smoke adds light
     * to it (additive blending is why overlapping particles brighten rather than
     * occlude), present overwrites.
     *
     * The two rasterizer states differ only in scissor enable.  Scissoring
     * confines drawing to one monitor's rectangle in a multi-display layout,
     * which the full-screen fade and present passes do not want.  Two prebuilt
     * states rather than one toggled, since D3D11 state objects are immutable
     * once created. */
    ID3D11BlendState       *fadeBlend;
    ID3D11BlendState       *smokeBlend;
    ID3D11BlendState       *opaqueBlend;
    ID3D11RasterizerState  *rasterNoScissor;
    ID3D11RasterizerState  *rasterScissor;

    /* The modern presets: their own targets, shaders and simulations, created in Init
     * and deleted in Shutdown. NULL if its shaders failed to build, in which case a
     * modern preset falls back to the classic Classic preset. */
    FlurryModernD3D11Pass  *modernPass;

    /* Plain state below this point; no COM references. */
    HdrMode      hdrMode;             /* what the user asked for */
    int          width;
    int          height;
    int          initialized;         /* validity flag for everything above */
    int          swapChainIsHDR;      /* whether the swap chain was ACTUALLY
                                       * created in an HDR format.  Distinct from
                                       * hdrMode, which is only the request:
                                       * HDR_MODE_AUTO on an SDR display leaves
                                       * this zero.  Test this when deciding how
                                       * to encode colour. */
    int          useFlipModel;        /* flip is required for HDR and for
                                       * tear-free windowed present but imposes
                                       * its own constraints, so the renderer
                                       * records which path it got */
    int          trailNeedsClear;     /* clear the trail fully instead of fading
                                       * it next frame.  Needed after a resize or
                                       * device reset, where the contents are
                                       * undefined and fading garbage forward
                                       * would smear it across many frames. */
    unsigned int swapChainFlags;      /* the DXGI flags the swap chain was created
                                       * with; ResizeBuffers must be passed the
                                       * same ones */
    HANDLE       frameLatencyWaitable;/* frame pacing, see WaitForNextFrame.  Only
                                       * exists on a flip-model swap chain made
                                       * with the waitable-object flag, so it may
                                       * legitimately be NULL. */
} D3D11Renderer;

/* Lifecycle.  Init and Resize return a status that must be checked — device
 * creation fails in the ordinary course of events, on missing hardware support,
 * a driver reset, or a remote session. */
int  D3D11Renderer_Init(D3D11Renderer *r, HWND hWnd, int width, int height, HdrMode hdrMode);
void D3D11Renderer_Shutdown(D3D11Renderer *r);
void D3D11Renderer_UploadSmokeTexture(D3D11Renderer *r, const uint8_t *rgbaData, int width, int height);
int  D3D11Renderer_Resize(D3D11Renderer *r, int width, int height);

/* Blocks until the GPU is ready for another frame, via frameLatencyWaitable.
 * Called at the TOP of the frame, before any simulation work: waiting here means
 * the frame is built against fresh timing, where blocking inside Present would
 * mean the simulation had already advanced on a delta measured before the wait.
 * A no-op when the waitable is unavailable. */
void D3D11Renderer_WaitForNextFrame(D3D11Renderer *r);

/* The per-frame sequence; see the header comment for how these compose.
 * fadeAlpha sets trail persistence.  SetViewport and DrawSmoke may each be
 * called several times per frame, once per monitor rectangle.  EndFrame takes
 * the whole monitor array because the composite is tone-mapped per display.
 *
 * syncInterval is the present interval, but note the implementation CLAMPS it
 * to 1-4: anything outside that range, 0 included, silently becomes 1. There is
 * no way to request an unsynchronised present through this parameter. */
void D3D11Renderer_BeginFrame(D3D11Renderer *r, float fadeAlpha);
void D3D11Renderer_SetViewport(D3D11Renderer *r, int x, int y, int width, int height);
void D3D11Renderer_DrawSmoke(D3D11Renderer *r, const SmokeVertex *verts, int numQuads);
int  D3D11Renderer_EndFrame(D3D11Renderer *r, const PresentMonitorInfo *mons, int monCount, int syncInterval);

/* Polled so the caller can re-enumerate displays when the configuration changes
 * underneath it: a monitor hot-plugged, HDR toggled in Windows settings, a
 * resolution change.  True means the cached PresentMonitorInfo array is stale
 * and should be rebuilt before the next EndFrame. */
int  D3D11Renderer_NeedsDisplayRefresh(D3D11Renderer *r);

/* One line about the GPU the renderer runs on, for the log and for diagnostics: the
 * adapter's name and vendor, its driver version, whether it is Windows' software
 * renderer (WARP, which a device can fall back to), the drawable's size, and whether the
 * swap chain is HDR. "no renderer" when there is none. */
void D3D11Renderer_DescribeAdapter(D3D11Renderer *r, char *out, size_t size);

/* The modern presets. SetModernPreset takes a preset's storage key; a classic key
 * switches the modern pass off. RenderModernFrame draws and presents a whole frame
 * when the preset is a modern one and returns 1. It returns 0 without drawing for a
 * classic preset, so the caller draws the classic frame, and -1 if the device was lost.
 * dt is the frame's real elapsed time, clamped; audio may be NULL, meaning silence.
 * viewLayout says how the monitor rectangles share the preset, from the multi-monitor
 * setting: one simulation per monitor, one mirrored on each, or one spanning them all. */
enum {
    MODERN_VIEWS_SEPARATE = 0,
    MODERN_VIEWS_MIRROR   = 1,
    MODERN_VIEWS_SPAN     = 2
};
void D3D11Renderer_SetModernPreset(D3D11Renderer *r, const char *presetKey, const float *tuning = NULL);   // tuning: the panel's four values, or NULL for the preset as designed
int  D3D11Renderer_RenderModernFrame(D3D11Renderer *r, float dt, const struct AudioReactiveFrame *audio,
                                     const PresentMonitorInfo *mons, int monCount, int viewLayout,
                                     int syncInterval);

/* The modern preset's stream colours from its last frame, for Dynamic Lighting: up to
 * maxCount entries of {r, g, b, weight}, brightest channel 1, weight how present the
 * stream is. Returns 0 for a classic preset. */
int  D3D11Renderer_ModernPalette(D3D11Renderer *r, float (*out)[4], int maxCount);