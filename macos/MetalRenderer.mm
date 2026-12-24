/* MetalRenderer.mm — Metal GPU rendering backend for ModernFlurry (macOS).
 *
 * Architecture overview:
 *
 *   Trail texture (FP16 RGBA, screen resolution)
 *     — persistent across frames; smoke is drawn additively into it.
 *     — a fade pass (alpha-blend black onto it each frame) produces the motion trail.
 *     — FP16 allows HDR values > 1.0 to accumulate for EDR specular bloom.
 *
 *   Four render pipeline states:
 *     1. fadePipeline       — fullscreen quad, alpha-blends black onto trail (source-alpha)
 *                             to fade out old smoke.
 *     2. smokePipeline      — additive blend; each smoke quad is added to the trail.
 *                             Source alpha scales colour; destination keeps existing colour
 *                             (MTLBlendFactorOne) so particles overlay rather than replace.
 *     3. presentPipeline8   — reads trail, tone-maps to 8-bit sRGB, triangle-dithers to screen.
 *     4. presentPipeline16  — reads trail, applies EDR headroom scaling, writes FP16 for XDR.
 *
 *   Triple-buffered vertex ring (kMaxFramesInFlight = 3):
 *     Three VBOs are rotated via a dispatch semaphore so the CPU can build the next
 *     frame's vertices while the GPU renders the current frame.  vertexOffsetQuads
 *     allows multiple DrawSmoke calls per frame without waiting for the GPU.
 *
 *   HDR / EDR path:
 *     When the display reports edrHeadroom > 1.05 (XDR/Pro Display XDR), the layer
 *     switches to RGBA16Float + extendedLinearSRGB colour space.  The presentPS shader
 *     maps values > 1.0 through a soft-knee exponential curve that exploits the
 *     display's available headroom, giving bloom on the brightest stream cores.
 *
 *   MSL shaders are compiled at startup from the embedded kFlurryMSL string via
 *   newLibraryWithSource:.  No .metallib file is embedded in the bundle.
 */

#import "MetalRenderer.h"
#include "FlurryModernMetalPass.h"
#include "FlurryPresetRegistry.h"
#include "FlurryModernTuning.h"

#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <CoreGraphics/CoreGraphics.h>
#import <dispatch/dispatch.h>

static const NSUInteger kMaxFramesInFlight = 3;  // CPU + GPU triple buffering

/* SmokeUniforms — passed to smokeVS; converts screen-pixel positions to NDC [-1,1].
 * invW/invH = 2.0/pixelW, 2.0/pixelH; offset supports Span mode viewport translation. */
typedef struct {
    float invW, invH;
    float offsetX, offsetY;
} SmokeUniforms;

/* PresentUniforms — passed to presentPS to select the SDR/HDR tone-mapping path. */
typedef struct {
    float mode;        // 0 = 8-bit SDR, 1 = FP16 SDR, 2 = FP16 EDR
    float edrHeadroom; // NSScreen.maximumExtendedDynamicRangeColorComponentValue
    float boost;       // 1.0 (Auto) or 1.85 (Vivid) — controls EDR bloom intensity
    float pad;
} PresentUniforms;

/* kFlurryMSL — Metal Shading Language source compiled at startup via newLibraryWithSource.
 * Embedding it as a string avoids needing a .metallib in the bundle resources.  That
 * began as a workaround for the old legacyScreenSaver.appex-hosted .saver bundle, where
 * it was tricky to get right, and it keeps the extension's shaders self-contained. */
static const char * const kFlurryMSL = R"MSL(
#include <metal_stdlib>
using namespace metal;

struct SmokeVertex {
    packed_float2 pos;
    packed_float2 uv;
    packed_float4 color;
};

struct SmokeUniforms {
    float2 invSize;
    float2 offset;
};

struct PresentUniforms {
    float mode;
    float edrHeadroom;
    float boost;
    float pad;
};

struct FullscreenOut {
    float4 pos [[position]];
};

// fullscreenVS: a minimal three-vertex trick that covers the whole screen with one triangle
vertex FullscreenOut fullscreenVS(uint vid [[vertex_id]]) {
    FullscreenOut o;
    float2 p = float2((vid == 1) ? 3.0 : -1.0, (vid == 2) ? 3.0 : -1.0);
    o.pos = float4(p, 0.0, 1.0);
    return o;
}

fragment float4 fadePS(FullscreenOut in [[stage_in]],
                       constant float &fadeAlpha [[buffer(0)]]) {
    return float4(0.0, 0.0, 0.0, fadeAlpha);
}

struct SmokeOut {
    float4 pos [[position]];
    float2 uv;
    float4 color;
};

vertex SmokeOut smokeVS(uint vid [[vertex_id]],
                        const device SmokeVertex *verts [[buffer(0)]],
                        constant SmokeUniforms &u [[buffer(1)]]) {
    SmokeVertex v = verts[vid];
    SmokeOut o;
    float2 p = float2(v.pos) - u.offset;
    float2 ndc = p * u.invSize - float2(1.0, 1.0);
    o.pos = float4(ndc, 0.0, 1.0);
    o.uv = float2(v.uv);
    o.color = float4(v.color);
    return o;
}

fragment float4 smokePS(SmokeOut in [[stage_in]],
                        texture2d<float> tex [[texture(0)]],
                        sampler samp [[sampler(0)]]) {
    float4 c = saturate(in.color) * tex.sample(samp, in.uv);
    if (c.a <= 0.0) discard_fragment();
    return c;
}

static inline float3 SrgbToLinear(float3 s) {
    s = max(s, 0.0);
    float3 lo = s / 12.92;
    float3 hi = pow((s + 0.055) / 1.055, 2.4);
    return select(hi, lo, s <= 0.04045);
}

static inline float InterleavedGradientNoise(float2 p) {
    return fract(52.9829189 * fract(dot(p, float2(0.06711056, 0.00583715))));
}

fragment float4 presentPS(FullscreenOut in [[stage_in]],
                          texture2d<float, access::read> trailTex [[texture(0)]],
                          constant PresentUniforms &u [[buffer(0)]]) {
    uint2 pix = uint2(in.pos.xy);
    float3 c = max(trailTex.read(pix).rgb, 0.0);
    float  m = max(c.r, max(c.g, c.b));
    int mode = int(u.mode + 0.5);

    if (mode == 2) {
        // True EDR linear extended sRGB (1.0 = current display SDR white; >1.0 = XDR/HDR headroom)
        if (m <= 1e-6) return float4(0.0, 0.0, 0.0, 1.0);

        float maxHeadroom = max(u.edrHeadroom, 1.25);
        float3 normSrgb = (m > 1.0) ? (c / m) : c;
        float3 linColor = SrgbToLinear(normSrgb);

        if (m <= 1.0) {
            return float4(linColor, 1.0);
        }

        float headroom   = maxHeadroom - 1.0;
        float excess     = (m - 1.0) * u.boost;
        float hdrKnee    = 1.0 - exp(-0.65 * excess);
        float targetPeak = 1.0 + headroom * hdrKnee;
        float3 peakColor = mix(linColor, float3(1.0, 1.0, 1.0), saturate(hdrKnee * 0.28));
        return float4(peakColor * targetPeak, 1.0);
    }

    // Smooth highlight shoulder above 0.85 preserves saturated stream cores on SDR
    float3 sdr = c;
    if (m > 0.85) {
        // tanh(10) is already 1.0f. Clamping stops a fast exp-based tanh from
        // overflowing to NaN, which renders dense cores black above m of about 7.5
        // (the same fix as ClassicHighlightShoulder in FlurryModernShaderSource.h).
        float compressed = 0.85 + 0.15 * tanh(min((m - 0.85f) / 0.15f, 10.0f));
        sdr = c * (compressed / m);
    }
    sdr = saturate(sdr);

    if (mode == 1) {
        return float4(SrgbToLinear(sdr), 1.0);
    }

    // 8-bit SDR with triangular dither (pure black stays exact 0 for OLED/mini-LED dimming)
    float n1 = InterleavedGradientNoise(in.pos.xy);
    float n2 = InterleavedGradientNoise(in.pos.xy + float2(17.0, 31.0));
    float dither = (n1 - n2) / 255.0;
    float3 finalSdr = (m > 1e-4) ? saturate(sdr + dither) : float3(0.0, 0.0, 0.0);
    return float4(finalSdr, 1.0);
}
)MSL";

struct MetalRenderer {
    __weak CAMetalLayer *layer;
    id<MTLDevice> device;
    id<MTLCommandQueue> commandQueue;

    id<MTLRenderPipelineState> fadePipeline;
    id<MTLRenderPipelineState> smokePipeline;
    id<MTLRenderPipelineState> presentPipeline8;
    id<MTLRenderPipelineState> presentPipeline16;

    id<MTLTexture> trailTex;
    id<MTLTexture> smokeTex;
    id<MTLSamplerState> linearSampler;

    id<MTLBuffer> smokeEbo;
    id<MTLBuffer> smokeVboRing[kMaxFramesInFlight];
    dispatch_semaphore_t frameSemaphore;
    NSUInteger frameSlot;
    NSUInteger vertexOffsetQuads; // Allows multiple draw calls per frame (e.g. Water/RGB/Binary presets)

    // Per-frame transient state
    id<MTLCommandBuffer> activeCmdBuf;
    id<MTLRenderCommandEncoder> activeTrailEncoder;
    SmokeUniforms smokeUniforms;

    HdrMode hdrMode;
    FlurryModernMetalPass *modernPass;
    bool modernActive;
    int width;
    int height;
    int layerIsFP16;
    int trailNeedsClear;

    CGColorSpaceRef edrColorSpace;
    CGColorSpaceRef sdrColorSpace;
};

/* BuildPresentPipeline — creates a pipeline that reads the trail texture and
 * presents it to the screen drawable.  Built twice: once for BGRA8 (SDR) and
 * once for RGBA16Float (EDR); the same presentPS fragment shader handles both
 * via the PresentUniforms.mode flag. */
static id<MTLRenderPipelineState> BuildPresentPipeline(id<MTLDevice> dev, id<MTLFunction> vs, id<MTLFunction> fs, MTLPixelFormat fmt)
{
    MTLRenderPipelineDescriptor *desc = [MTLRenderPipelineDescriptor new];
    desc.vertexFunction = vs;
    desc.fragmentFunction = fs;
    desc.colorAttachments[0].pixelFormat = fmt;
    desc.colorAttachments[0].blendingEnabled = NO;

    NSError *err = nil;
    return [dev newRenderPipelineStateWithDescriptor:desc error:&err];
}

/* ConfigureLayerColorSpace — switches the CAMetalLayer between BGRA8 (SDR) and
 * RGBA16Float (EDR) based on the current hdrMode and the display's edrHeadroom.
 * Called from MetalRenderer_Resize and MetalRenderer_EndFrame so the layer always
 * matches the display's current capabilities (the user can connect/disconnect a
 * Pro Display XDR while the screensaver is running). */
static void ConfigureLayerColorSpace(MetalRenderer *r, float edrHeadroom)
{
    CAMetalLayer *layer = r->layer;
    if (!layer) return;

    int wantEDR = (r->hdrMode != HDR_MODE_OFF && edrHeadroom > 1.05f) ? 1 : 0;

    if (wantEDR) {
        if (!r->layerIsFP16 || !layer.wantsExtendedDynamicRangeContent) {
            layer.pixelFormat = MTLPixelFormatRGBA16Float;
            layer.wantsExtendedDynamicRangeContent = YES;
            layer.colorspace = r->edrColorSpace;
            r->layerIsFP16 = 1;
        }
    } else {
        if (r->layerIsFP16 || layer.pixelFormat != MTLPixelFormatBGRA8Unorm) {
            layer.wantsExtendedDynamicRangeContent = NO;
            layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
            layer.colorspace = r->sdrColorSpace;
            r->layerIsFP16 = 0;
        }
    }
}

MetalRenderer *MetalRenderer_Create(CAMetalLayer *layer, HdrMode hdrMode)
{
    if (!layer) return NULL;

    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) return NULL;

    MetalRenderer *r = new MetalRenderer();

    r->layer = layer;
    r->device = device;
    /* Each Metal object Create makes can come back nil under memory pressure, and a
     * renderer missing one would crash on its first frame (copying into a nil vertex
     * buffer, drawing with a nil index buffer), so Create fails instead (from Gemini's
     * review, 2026-12-20). */
    r->commandQueue = [device newCommandQueue];
    if (!r->commandQueue) {
        MetalRenderer_Destroy(r);
        return NULL;
    }
    r->hdrMode = hdrMode;
    r->frameSemaphore = dispatch_semaphore_create(kMaxFramesInFlight);
    r->edrColorSpace = CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearSRGB);
    r->sdrColorSpace = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);

    layer.device = device;
    layer.framebufferOnly = YES;
    layer.displaySyncEnabled = YES;
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    layer.colorspace = r->sdrColorSpace;
    r->layerIsFP16 = 0;

    NSError *err = nil;
    NSString *mslSource = [NSString stringWithUTF8String:kFlurryMSL];
    id<MTLLibrary> lib = [device newLibraryWithSource:mslSource options:nil error:&err];
    if (!lib) {
        MetalRenderer_Destroy(r);
        return NULL;
    }

    id<MTLFunction> fsVS    = [lib newFunctionWithName:@"fullscreenVS"];
    id<MTLFunction> fadePS  = [lib newFunctionWithName:@"fadePS"];
    id<MTLFunction> smokeVS = [lib newFunctionWithName:@"smokeVS"];
    id<MTLFunction> smokePS = [lib newFunctionWithName:@"smokePS"];
    id<MTLFunction> presPS  = [lib newFunctionWithName:@"presentPS"];

    // 1. Fade pipeline -> persistent FP16 trail texture
    {
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = fsVS;
        d.fragmentFunction = fadePS;
        d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
        d.colorAttachments[0].blendingEnabled = YES;
        d.colorAttachments[0].rgbBlendOperation = MTLBlendOperationAdd;
        d.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
        d.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        d.colorAttachments[0].alphaBlendOperation = MTLBlendOperationAdd;
        d.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
        d.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorZero;
        r->fadePipeline = [device newRenderPipelineStateWithDescriptor:d error:&err];
    }

    // 2. Additive smoke pipeline -> persistent FP16 trail texture
    {
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = smokeVS;
        d.fragmentFunction = smokePS;
        d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
        d.colorAttachments[0].blendingEnabled = YES;
        d.colorAttachments[0].rgbBlendOperation = MTLBlendOperationAdd;
        d.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
        d.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOne;
        d.colorAttachments[0].alphaBlendOperation = MTLBlendOperationAdd;
        d.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
        d.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOne;
        r->smokePipeline = [device newRenderPipelineStateWithDescriptor:d error:&err];
    }

    // 3. Present pipelines (8-bit SDR & 16-bit FP16 EDR)
    r->presentPipeline8  = BuildPresentPipeline(device, fsVS, presPS, MTLPixelFormatBGRA8Unorm);
    r->presentPipeline16 = BuildPresentPipeline(device, fsVS, presPS, MTLPixelFormatRGBA16Float);

    if (!r->fadePipeline || !r->smokePipeline || !r->presentPipeline8 || !r->presentPipeline16) {
        MetalRenderer_Destroy(r);
        return NULL;
    }

    // Static quad index buffer
    uint16_t *indices = (uint16_t *)malloc(MAX_SMOKE_INDICES * sizeof(uint16_t));
    if (indices) {
        for (int i = 0; i < MAX_SMOKE_QUADS; i++) {
            uint16_t base = (uint16_t)(i * 4);
            indices[i * 6 + 0] = (uint16_t)(base + 0);
            indices[i * 6 + 1] = (uint16_t)(base + 1);
            indices[i * 6 + 2] = (uint16_t)(base + 2);
            indices[i * 6 + 3] = (uint16_t)(base + 0);
            indices[i * 6 + 4] = (uint16_t)(base + 2);
            indices[i * 6 + 5] = (uint16_t)(base + 3);
        }
        r->smokeEbo = [device newBufferWithBytes:indices
                                          length:MAX_SMOKE_INDICES * sizeof(uint16_t)
                                         options:MTLResourceStorageModeShared];
        free(indices);
    }
    if (!r->smokeEbo) {
        MetalRenderer_Destroy(r);
        return NULL;
    }

    // Triple-buffered vertex ring (sized for multi-chain presets like Water: 9 flurries)
    const NSUInteger vboBytes = (NSUInteger)(MAX_SMOKE_VERTICES * 10 * sizeof(SmokeVertex));
    for (NSUInteger i = 0; i < kMaxFramesInFlight; i++) {
        r->smokeVboRing[i] = [device newBufferWithLength:vboBytes options:MTLResourceStorageModeShared];
        if (!r->smokeVboRing[i]) {
            MetalRenderer_Destroy(r);
            return NULL;
        }
    }

    // Trilinear sampler for smoke puff atlas
    MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
    sd.minFilter = MTLSamplerMinMagFilterLinear;
    sd.magFilter = MTLSamplerMinMagFilterLinear;
    sd.mipFilter = MTLSamplerMipFilterLinear;
    sd.sAddressMode = MTLSamplerAddressModeRepeat;
    sd.tAddressMode = MTLSamplerAddressModeRepeat;
    r->linearSampler = [device newSamplerStateWithDescriptor:sd];
    if (!r->linearSampler) {
        MetalRenderer_Destroy(r);
        return NULL;
    }

    r->trailNeedsClear = 1;
    return r;
}

/* MetalRenderer_Destroy — cleanly drains any in-flight GPU work before freeing the struct.
 * Acquires all semaphore slots to ensure the GPU has finished with the VBO ring, then
 * releases them so ARC can release the Metal objects. */
void MetalRenderer_Destroy(MetalRenderer *r)
{
    if (r && r->modernPass) { delete r->modernPass; r->modernPass = nullptr; }
    if (!r) return;

    if (r->activeTrailEncoder) {
        [r->activeTrailEncoder endEncoding];
        r->activeTrailEncoder = nil;
    }
    if (r->activeCmdBuf) {
        [r->activeCmdBuf commit];
        r->activeCmdBuf = nil;
    }

    if (r->frameSemaphore) {
        NSUInteger acquired = 0;
        for (NSUInteger i = 0; i < kMaxFramesInFlight; i++) {
            dispatch_time_t timeout = dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC);
            if (dispatch_semaphore_wait(r->frameSemaphore, timeout) == 0) {
                acquired++;
            }
        }
        for (NSUInteger i = 0; i < acquired; i++) {
            dispatch_semaphore_signal(r->frameSemaphore);
        }
    }

    if (r->edrColorSpace) {
        CGColorSpaceRelease(r->edrColorSpace);
        r->edrColorSpace = NULL;
    }
    if (r->sdrColorSpace) {
        CGColorSpaceRelease(r->sdrColorSpace);
        r->sdrColorSpace = NULL;
    }

    delete r;
}

void MetalRenderer_SetHdrMode(MetalRenderer *r, HdrMode hdrMode)
{
    if (!r) return;
    r->hdrMode = hdrMode;
}

/* MetalRenderer_UploadSmokeTexture — creates a mipmapped RGBA8 texture from the CPU-side
 * atlas built by MakeTexture and generates full mipmaps via a blit encoder.
 * Mipmap filtering means particles drawn very close or very far from the camera remain
 * smooth without aliasing or shimmer. */
void MetalRenderer_UploadSmokeTexture(MetalRenderer *r, const uint8_t *rgbaData, int width, int height)
{
    if (!r || !r->device || !r->commandQueue || !rgbaData || width <= 0 || height <= 0) return;

    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                  width:(NSUInteger)width
                                                                                 height:(NSUInteger)height
                                                                              mipmapped:YES];
    td.usage = MTLTextureUsageShaderRead;
    td.storageMode = MTLStorageModeShared;

    id<MTLTexture> tex = [r->device newTextureWithDescriptor:td];
    if (!tex) return;

    [tex replaceRegion:MTLRegionMake2D(0, 0, (NSUInteger)width, (NSUInteger)height)
           mipmapLevel:0
             withBytes:rgbaData
           bytesPerRow:(NSUInteger)(width * 4)];

    id<MTLCommandBuffer> cmd = [r->commandQueue commandBuffer];
    id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
    [blit generateMipmapsForTexture:tex];
    [blit endEncoding];
    [cmd commit];
    [cmd waitUntilCompleted];

    r->smokeTex = tex;
}

/* MetalRenderer_Resize — recreates the FP16 trail texture at the new pixel dimensions.
 * Uses MTLStorageModePrivate so the trail lives exclusively on GPU memory.
 * trailNeedsClear is set so BeginFrame clears it rather than loading stale pixels. */
void MetalRenderer_Resize(MetalRenderer *r, int pixelW, int pixelH, float edrHeadroom)
{
    if (!r || !r->device || pixelW <= 0 || pixelH <= 0) return;

    ConfigureLayerColorSpace(r, edrHeadroom);

    if (r->layer) {
        CGSize target = CGSizeMake((CGFloat)pixelW, (CGFloat)pixelH);
        if (!CGSizeEqualToSize(r->layer.drawableSize, target)) {
            r->layer.drawableSize = target;
        }
    }

    if (r->width == pixelW && r->height == pixelH && r->trailTex != nil) {
        return;
    }

    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                                                  width:(NSUInteger)pixelW
                                                                                 height:(NSUInteger)pixelH
                                                                              mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    td.storageMode = MTLStorageModePrivate;

    r->trailTex = [r->device newTextureWithDescriptor:td];
    r->width = pixelW;
    r->height = pixelH;
    r->trailNeedsClear = 1;
}

/* MetalRenderer_BeginFrame — starts a new frame:
 *   1. Acquires a VBO slot from the triple-buffer semaphore (50 ms timeout to avoid
 *      stalling the host's main thread indefinitely on display transitions).
 *   2. Opens a render-command encoder targeting the persistent trail texture.
 *   3. If the trail is not being cleared for the first time, renders the fade pass.
 * Returns 1 on success; 0 if the renderer is not ready, no slot came free within 50 ms,
 * or Metal gave no command buffer or encoder, and then nothing is encoded this frame.
 */
int MetalRenderer_BeginFrame(MetalRenderer *r, float fadeAlpha, float projOffsetX, float projOffsetY, float projW, float projH)
{
    if (!r || !r->trailTex || !r->commandQueue || projW <= 0.0f || projH <= 0.0f) return 0;

    // Non-blocking bounded wait prevents host main-thread stalls on display transitions
    dispatch_time_t timeout = dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC);
    if (dispatch_semaphore_wait(r->frameSemaphore, timeout) != 0) {
        return 0;
    }

    r->frameSlot = (r->frameSlot + 1) % kMaxFramesInFlight;
    r->vertexOffsetQuads = 0;

    r->smokeUniforms.invW    = 2.0f / projW;
    r->smokeUniforms.invH    = 2.0f / projH;
    r->smokeUniforms.offsetX = projOffsetX;
    r->smokeUniforms.offsetY = projOffsetY;

    /* The permit taken above comes back only through the command buffer's completion
     * handler, so when Metal gives no command buffer or no encoder (a GPU reset, memory
     * pressure) it is returned here. Otherwise three such frames would use up every
     * permit, every later frame would wait 50 ms and draw nothing, and the semaphore would
     * be destroyed below its starting count, which libdispatch treats as a crash (from
     * Gemini's review, C12.19.2026b, 2026-12-20). The modern path already does this
     * (MetalRenderer_RenderModernFrame). */
    id<MTLCommandBuffer> cmd = [r->commandQueue commandBuffer];
    if (!cmd) {
        dispatch_semaphore_signal(r->frameSemaphore);
        return 0;
    }

    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = r->trailTex;
    pass.colorAttachments[0].loadAction = r->trailNeedsClear ? MTLLoadActionClear : MTLLoadActionLoad;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;

    id<MTLRenderCommandEncoder> enc = [cmd renderCommandEncoderWithDescriptor:pass];
    if (!enc) {
        dispatch_semaphore_signal(r->frameSemaphore);
        return 0;
    }

    dispatch_semaphore_t sem = r->frameSemaphore;
    [cmd addCompletedHandler:^(id<MTLCommandBuffer> _Nonnull cb) {
        (void)cb;
        dispatch_semaphore_signal(sem);
    }];
    r->activeCmdBuf = cmd;
    r->activeTrailEncoder = enc;

    if (!r->trailNeedsClear) {
        [enc setRenderPipelineState:r->fadePipeline];
        [enc setFragmentBytes:&fadeAlpha length:sizeof(fadeAlpha) atIndex:0];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    }
    r->trailNeedsClear = 0;

    return 1;
}

/* MetalRenderer_DrawSmoke — appends numQuads of smoke vertices into the current frame's
 * VBO slot (vertexOffsetQuads tracks the write cursor across multiple calls per frame,
 * which happens for multi-layer presets like Water with 9 flurry chains), then encodes
 * an indexed draw call into the active trail encoder using the static index buffer. */
void MetalRenderer_DrawSmoke(MetalRenderer *r, const SmokeVertex *verts, int numQuads)
{
    if (!r || !r->activeTrailEncoder || !r->smokeTex || !verts || numQuads <= 0) return;
    if (numQuads > MAX_SMOKE_QUADS) numQuads = MAX_SMOKE_QUADS;

    const NSUInteger maxRingQuads = MAX_SMOKE_QUADS * 10;
    if (r->vertexOffsetQuads + (NSUInteger)numQuads > maxRingQuads) return;

    id<MTLBuffer> vbo = r->smokeVboRing[r->frameSlot];
    NSUInteger byteOffset = r->vertexOffsetQuads * 4 * sizeof(SmokeVertex);
    NSUInteger byteSize   = (NSUInteger)numQuads * 4 * sizeof(SmokeVertex);
    memcpy((uint8_t *)[vbo contents] + byteOffset, verts, byteSize);
    r->vertexOffsetQuads += (NSUInteger)numQuads;

    id<MTLRenderCommandEncoder> enc = r->activeTrailEncoder;
    [enc setRenderPipelineState:r->smokePipeline];
    [enc setVertexBuffer:vbo offset:byteOffset atIndex:0];
    [enc setVertexBytes:&r->smokeUniforms length:sizeof(r->smokeUniforms) atIndex:1];
    [enc setFragmentTexture:r->smokeTex atIndex:0];
    [enc setFragmentSamplerState:r->linearSampler atIndex:0];
    [enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                    indexCount:(NSUInteger)(numQuads * 6)
                     indexType:MTLIndexTypeUInt16
                   indexBuffer:r->smokeEbo
             indexBufferOffset:0];
}

/* MetalRenderer_EndFrame — closes the trail encoder, runs the present pass,
 * and commits the command buffer.
 * ConfigureLayerColorSpace is called here too so that an HDR display that became
 * available after the frame started gets the right pixel format before the next frame. */
void MetalRenderer_EndFrame(MetalRenderer *r, float edrHeadroom)
{
    if (!r || !r->activeCmdBuf) return;

    if (r->activeTrailEncoder) {
        [r->activeTrailEncoder endEncoding];
        r->activeTrailEncoder = nil;
    }

    CAMetalLayer *layer = r->layer;
    ConfigureLayerColorSpace(r, edrHeadroom);  // re-checks EDR each frame; display params can change

    /* Presented only when the drawable matches the present pipeline's format and the
     * trail's size, as the modern pass checks too: a drawable that lags a resize or an EDR
     * switch is skipped for one frame rather than encoded against the wrong format or read
     * out of the trail's bounds (from Gemini's review, 2026-12-20). The command buffer is
     * still committed below, so its completion handler returns the frame's permit. */
    id<CAMetalDrawable> drawable = layer ? [layer nextDrawable] : nil;
    id<MTLTexture> drawableTex = drawable ? drawable.texture : nil;
    const MTLPixelFormat expectedFormat = r->layerIsFP16 ? MTLPixelFormatRGBA16Float : MTLPixelFormatBGRA8Unorm;
    if (drawableTex && r->trailTex &&
        drawableTex.pixelFormat == expectedFormat &&
        drawableTex.width == r->trailTex.width && drawableTex.height == r->trailTex.height) {
        MTLRenderPassDescriptor *presPass = [MTLRenderPassDescriptor renderPassDescriptor];
        presPass.colorAttachments[0].texture = drawableTex;
        presPass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        presPass.colorAttachments[0].storeAction = MTLStoreActionStore;

        id<MTLRenderCommandEncoder> enc = [r->activeCmdBuf renderCommandEncoderWithDescriptor:presPass];
        [enc setRenderPipelineState:r->layerIsFP16 ? r->presentPipeline16 : r->presentPipeline8];
        [enc setFragmentTexture:r->trailTex atIndex:0];

        PresentUniforms pu;
        if (r->layerIsFP16 && r->hdrMode != HDR_MODE_OFF && edrHeadroom > 1.05f) {
            pu.mode = 2.0f;
        } else if (r->layerIsFP16) {
            pu.mode = 1.0f;
        } else {
            pu.mode = 0.0f;
        }
        pu.edrHeadroom = edrHeadroom;
        pu.boost = (r->hdrMode == HDR_MODE_VIVID) ? 1.85f : 1.0f;
        pu.pad = 0.0f;

        [enc setFragmentBytes:&pu length:sizeof(pu) atIndex:0];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];

        [r->activeCmdBuf presentDrawable:drawable];
    }

    [r->activeCmdBuf commit];
    r->activeCmdBuf = nil;
}
void MetalRenderer_SetModernPreset(MetalRenderer *r, const char *presetKey, const float *tuning)
{
    if (!r) return;
    FlurryPresetConfig cfg{};
    if (FlurryModern::TryResolveTunedModernPresetByKey(presetKey, tuning, cfg)) {
        if (!r->modernPass) {
            FlurryModernMetalPass *pass = new FlurryModernMetalPass();
            MTLPixelFormat fmt = r->layer ? r->layer.pixelFormat : MTLPixelFormatBGRA8Unorm;
            if (!pass->Initialize(r->device, fmt)) {
                /* Shader compile or pipeline creation failed. Stay on the
                 * classic renderer rather than activating a pass whose
                 * pipelines are nil, which would crash on the first encode. */
                delete pass;
                r->modernActive = false;
                return;
            }
            r->modernPass = pass;
        }
        r->modernPass->SetPreset(cfg);
        r->modernActive = true;
    } else {
        r->modernActive = false;
    }
}

int MetalRenderer_RenderModernFrame(MetalRenderer *r, float dt, const struct AudioReactiveFrame *audio, float edrHeadroom)
{
    if (!r || !r->modernActive || !r->modernPass || !r->layer || !r->commandQueue) {
        return 0;
    }
    /* Pace this path the way BeginFrame paces the classic one: at most
     * kMaxFramesInFlight frames queued, with a bounded wait so a display
     * transition cannot stall the main thread. The pass's vertex ring has one
     * buffer per in-flight frame, so this wait is what makes the ring safe. */
    dispatch_time_t timeout = dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC);
    if (dispatch_semaphore_wait(r->frameSemaphore, timeout) != 0) {
        return 1;   /* skip this frame; do not fall through to the classic path */
    }
    dispatch_semaphore_t sem = r->frameSemaphore;
    @autoreleasepool {
        id<MTLCommandBuffer> cmdBuf = [r->commandQueue commandBuffer];
        if (!cmdBuf) {
            dispatch_semaphore_signal(sem);
            return 1;
        }
        [cmdBuf addCompletedHandler:^(id<MTLCommandBuffer> _Nonnull cb) {
            (void)cb;
            dispatch_semaphore_signal(sem);
        }];
        /* Same per-frame EDR re-check and mode choice as EndFrame, so modern
         * presets get EDR when the display and the HDR setting allow it and
         * fall back to SDR otherwise. */
        ConfigureLayerColorSpace(r, edrHeadroom);
        float outMode = 0.0f;
        if (r->layerIsFP16 && r->hdrMode != HDR_MODE_OFF && edrHeadroom > 1.05f) {
            outMode = 2.0f;
        } else if (r->layerIsFP16) {
            outMode = 1.0f;
        }
        r->modernPass->SetOutput(outMode, edrHeadroom,
                                 (r->hdrMode == HDR_MODE_VIVID) ? 1.85f : 1.0f);
        /* The pass takes the drawable itself, after the simulation has stepped, and
         * returns it only if it encoded a frame into it. */
        const AudioReactiveFrame silence{};   // active == false
        id<CAMetalDrawable> drawable =
            r->modernPass->UpdateAndRender(cmdBuf, r->layer, dt, audio ? *audio : silence);
        if (drawable) {
            [cmdBuf presentDrawable:drawable];
        }
        /* Committed even when nothing was encoded, so the completion handler
         * always returns the semaphore slot. */
        [cmdBuf commit];
    }
    return 1;
}

void MetalRenderer_SetModernShared(MetalRenderer *r, int shared)
{
    if (r && r->modernPass) r->modernPass->SetExternal(shared != 0);
}

int MetalRenderer_IsModernPreset(MetalRenderer *r)
{
    return (r && r->modernActive && r->modernPass && r->modernPass->IsModern()) ? 1 : 0;
}

void MetalRenderer_CaptureSharedModernFrame(MetalRenderer *r, const FlurryModern::ModernFrame *frame,
                                            const float projection[16], const float uvShift[2],
                                            uint32_t sceneW, uint32_t sceneH)
{
    if (r && r->modernActive && r->modernPass && frame && projection) {
        r->modernPass->CaptureExternal(*frame, projection, uvShift, sceneW, sceneH);
    }
}
