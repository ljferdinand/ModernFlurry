#pragma once

/* MetalRenderer.h — C/Objective-C API for the macOS Metal GPU rendering backend.
 *
 * The Metal renderer is an opaque struct (MetalRenderer) created once per
 * FlurryScreenSaverView and driven each frame with:
 *
 *   MetalRenderer_BeginFrame  — takes a frame slot, opens the trail pass and runs the
 *                               fade pass (a semi-transparent black quad over the
 *                               persistent trail texture, to slowly fade old smoke).
 *   MetalRenderer_DrawSmoke   — uploads vertex data and renders additive smoke quads
 *                               onto the trail texture.
 *   MetalRenderer_EndFrame    — takes the next drawable, presents the trail to it
 *                               (trail → screen), and commits the frame.
 *
 * EDR / HDR support:
 *   Unless the mode is HDR_MODE_OFF, when the display's EDR headroom
 *   (NSScreen.maximumExtendedDynamicRangeColorComponentValue) is above 1.05 the
 *   CAMetalLayer switches to RGBA16Float in extended linear sRGB; otherwise, and always
 *   with HDR_MODE_OFF, it is BGRA8Unorm in sRGB.  HDR_MODE_VIVID boosts the EDR peak bloom.
 *
 * Triple buffering (kMaxFramesInFlight = 3) is used in MetalRenderer.mm to keep the
 * CPU and GPU pipelined: each frame uses a distinct slice of the vertex ring buffer
 * selected via a semaphore-guarded index.
 */

#include "stdafx.h"

#define MAX_SMOKE_QUADS    3600                     // maximum particles drawn per frame
#define MAX_SMOKE_VERTICES (MAX_SMOKE_QUADS * 4)   // 4 corners per quad
#define MAX_SMOKE_INDICES  (MAX_SMOKE_QUADS * 6)   // 2 triangles × 3 indices per quad

/* SmokeVertex — per-vertex data uploaded to the GPU each frame.
 * Position (x, y) is in screen-pixel coordinates [0, viewW] × [0, viewH].
 * UV (u, v) indexes into the 8×8 tile atlas.
 * RGBA colour is pre-multiplied by the per-frame brightness factor in DrawSmoke_Scalar. */
typedef struct SmokeVertex {
    float x, y;
    float u, v;
    float r, g, b, a;
} SmokeVertex;

/* HdrMode — controls whether and how the CAMetalLayer uses Extended Dynamic Range. */
typedef enum _HdrMode {
    HDR_MODE_AUTO  = 0,  // Enable EDR automatically on XDR / HDR macOS displays
    HDR_MODE_VIVID = 1,  // Enable EDR with stronger specular peak bloom
    HDR_MODE_OFF   = 2   // Force classic SDR output
} HdrMode;

typedef struct MetalRenderer MetalRenderer;

#ifdef __OBJC__
@class CAMetalLayer;
/* MetalRenderer_Create — allocates and configures the Metal device, command queue,
 * pipeline states, and triple-buffered vertex ring.  Must be called on the main thread. */
MetalRenderer *MetalRenderer_Create(CAMetalLayer *layer, HdrMode hdrMode);
#endif

void MetalRenderer_Destroy(MetalRenderer *r);
/* MetalRenderer_SetHdrMode — switches pixel format and colour space at runtime
 * when the user changes the HDR setting in the configure sheet. */
void MetalRenderer_SetHdrMode(MetalRenderer *r, HdrMode hdrMode);
/* MetalRenderer_UploadSmokeTexture — uploads the 256×256 RGBA atlas built by MakeTexture.
 * Called once at startup; the texture is immutable thereafter. */
void MetalRenderer_UploadSmokeTexture(MetalRenderer *r, const uint8_t *rgbaData, int width, int height);
/* MetalRenderer_Resize — recreates the persistent trail texture at the new pixel size
 * and updates the orthographic projection matrix. */
void MetalRenderer_Resize(MetalRenderer *r, int pixelW, int pixelH, float edrHeadroom);
/* MetalRenderer_BeginFrame — takes a frame slot, opens the trail pass, runs the fade pass.
 * Returns 0 if the renderer is not ready, no slot came free within 50 ms, or Metal gave
 * no command buffer; nothing is encoded then, and DrawSmoke and EndFrame do nothing. */
int  MetalRenderer_BeginFrame(MetalRenderer *r, float fadeAlpha, float projOffsetX, float projOffsetY, float projW, float projH);
/* MetalRenderer_DrawSmoke — uploads verts (numQuads × 4 SmokeVertex) and renders them
 * additively into the persistent trail texture. */
void MetalRenderer_DrawSmoke(MetalRenderer *r, const SmokeVertex *verts, int numQuads);
/* MetalRenderer_EndFrame — closes the trail pass, takes the next drawable and presents the
 * trail to it (with EDR headroom scaling when the layer is FP16), then commits. */
void MetalRenderer_EndFrame(MetalRenderer *r, float edrHeadroom);
/* Modern pipeline hooks (returns 1 if a modern preset handled the frame, 0 for classic).
 * RenderModernFrame takes the whole audio frame (AudioAnalyzer.h): what each preset does
 * with it is decided in the shared FlurryModernSimulation, which treats an inactive
 * frame as silence. NULL is passed on as an inactive frame. */
struct AudioReactiveFrame;
/* tuning: the options panel's four values for this preset (FlurryModernTuning.h), or
 * NULL for the preset as designed. */
void MetalRenderer_SetModernPreset(MetalRenderer *r, const char *presetKey, const float *tuning = NULL);
int  MetalRenderer_RenderModernFrame(MetalRenderer *r, float dt, const struct AudioReactiveFrame *audio, float edrHeadroom);

/* Span and Mirror with a modern preset: the displays share one simulation, which
 * FlurryMac.mm steps. With shared on, RenderModernFrame draws the frame last handed
 * over by CaptureSharedModernFrame, through the projection given with it, and fades
 * this display's own trail by its own dt, instead of stepping its own simulation.
 * Capture copies, so it can be called under the shared simulation's lock.
 * uvShift is how far the composite shifts this display's finished picture for the roam,
 * in texture coordinates (v down), which FlurryMac.mm works out by the display's own
 * shape; NULL for none. sceneW and sceneH, when not 0, give this display a scene of that
 * size in pixels instead of its drawable's: Span's window around a roaming figure.
 * IsModernPreset says whether the current preset is a modern one. */
namespace FlurryModern { struct ModernFrame; }
void MetalRenderer_SetModernShared(MetalRenderer *r, int shared);
int  MetalRenderer_IsModernPreset(MetalRenderer *r);
void MetalRenderer_CaptureSharedModernFrame(MetalRenderer *r, const FlurryModern::ModernFrame *frame,
                                            const float projection[16], const float uvShift[2] = NULL,
                                            uint32_t sceneW = 0, uint32_t sceneH = 0);
