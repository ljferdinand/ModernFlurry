#pragma once
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>   // CAMetalLayer, CAMetalDrawable
#include "FlurryModernSimulation.h"
#include "FlurryModernShaderSource.h"
#include <vector>
#include <cstring>

/* The Metal half of a modern preset. Everything that decides how a preset behaves
 * lives in FlurryModern::ModernSimulation, shared with Windows. This class owns the
 * GPU side only: pipelines, render targets and the vertex ring. Each frame it
 * uploads what the simulation returns and encodes the scene, bloom and composite
 * passes, with the display's output encoding supplied through SetOutput. */
class FlurryModernMetalPass {
public:
    bool Initialize(id<MTLDevice> device, MTLPixelFormat outputFormat) {
        device_ = device;
        outputFormat_ = outputFormat;

        NSError* error = nil;
        NSString* src = [NSString stringWithUTF8String:FlurryModernShaders::kMetalSource];
        id<MTLLibrary> lib = [device_ newLibraryWithSource:src options:nil error:&error];
        if (!lib) {
            NSLog(@"[ModernFlurry] Metal shader compile error: %@", error);
            return false;
        }

        MTLVertexDescriptor* vdesc = [MTLVertexDescriptor vertexDescriptor];
        vdesc.attributes[0].format = MTLVertexFormatFloat3; vdesc.attributes[0].offset = offsetof(ModernSmokeGPUVertex, centerPos);  vdesc.attributes[0].bufferIndex = 0;
        vdesc.attributes[1].format = MTLVertexFormatFloat2; vdesc.attributes[1].offset = offsetof(ModernSmokeGPUVertex, cornerUV);   vdesc.attributes[1].bufferIndex = 0;
        vdesc.attributes[2].format = MTLVertexFormatFloat2; vdesc.attributes[2].offset = offsetof(ModernSmokeGPUVertex, tangentDir); vdesc.attributes[2].bufferIndex = 0;
        vdesc.attributes[3].format = MTLVertexFormatFloat4; vdesc.attributes[3].offset = offsetof(ModernSmokeGPUVertex, colorHDR);   vdesc.attributes[3].bufferIndex = 0;
        vdesc.attributes[4].format = MTLVertexFormatFloat;  vdesc.attributes[4].offset = offsetof(ModernSmokeGPUVertex, radius);     vdesc.attributes[4].bufferIndex = 0;
        vdesc.attributes[5].format = MTLVertexFormatFloat;  vdesc.attributes[5].offset = offsetof(ModernSmokeGPUVertex, aspect);     vdesc.attributes[5].bufferIndex = 0;
        vdesc.layouts[0].stride = sizeof(ModernSmokeGPUVertex);

        MTLRenderPipelineDescriptor* smokeDesc = [MTLRenderPipelineDescriptor new];
        smokeDesc.vertexFunction   = [lib newFunctionWithName:@"modernSmokeVertex"];
        smokeDesc.fragmentFunction = [lib newFunctionWithName:@"modernSmokeFragment"];
        smokeDesc.vertexDescriptor = vdesc;
        smokeDesc.colorAttachments[0].pixelFormat                 = MTLPixelFormatRGBA16Float;
        smokeDesc.colorAttachments[0].blendingEnabled             = YES;
        smokeDesc.colorAttachments[0].rgbBlendOperation           = MTLBlendOperationAdd;
        smokeDesc.colorAttachments[0].alphaBlendOperation         = MTLBlendOperationAdd;
        smokeDesc.colorAttachments[0].sourceRGBBlendFactor        = MTLBlendFactorOne;
        smokeDesc.colorAttachments[0].destinationRGBBlendFactor   = MTLBlendFactorOne;
        smokeDesc.colorAttachments[0].sourceAlphaBlendFactor      = MTLBlendFactorOne;
        smokeDesc.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOne;

        smokePSO_ = [device_ newRenderPipelineStateWithDescriptor:smokeDesc error:&error];
        if (!smokePSO_) return false;

        lib_ = lib;
        id<MTLFunction> fsVert = [lib newFunctionWithName:@"fullscreenVertex"];
        fsVert_ = fsVert;

        /* Trail fade: black at alpha = fade, source-alpha blended over the
         * persistent scene, which therefore keeps (1 - fade) of itself. */
        MTLRenderPipelineDescriptor* fadeDesc = [MTLRenderPipelineDescriptor new];
        fadeDesc.vertexFunction   = fsVert;
        fadeDesc.fragmentFunction = [lib newFunctionWithName:@"modernTrailFadeFragment"];
        fadeDesc.colorAttachments[0].pixelFormat                 = MTLPixelFormatRGBA16Float;
        fadeDesc.colorAttachments[0].blendingEnabled             = YES;
        fadeDesc.colorAttachments[0].rgbBlendOperation           = MTLBlendOperationAdd;
        fadeDesc.colorAttachments[0].alphaBlendOperation         = MTLBlendOperationAdd;
        fadeDesc.colorAttachments[0].sourceRGBBlendFactor        = MTLBlendFactorSourceAlpha;
        fadeDesc.colorAttachments[0].destinationRGBBlendFactor   = MTLBlendFactorOneMinusSourceAlpha;
        fadeDesc.colorAttachments[0].sourceAlphaBlendFactor      = MTLBlendFactorSourceAlpha;
        fadeDesc.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        trailFadePSO_ = [device_ newRenderPipelineStateWithDescriptor:fadeDesc error:&error];
        if (!trailFadePSO_) NSLog(@"[ModernFlurry] trail fade pipeline failed: %@", error);
        MTLRenderPipelineDescriptor* bloomDesc = [MTLRenderPipelineDescriptor new];
        bloomDesc.vertexFunction = fsVert;
        bloomDesc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;

        bloomDesc.fragmentFunction = [lib newFunctionWithName:@"kawaseDownsampleFragment"];
        kawaseDownPSO_ = [device_ newRenderPipelineStateWithDescriptor:bloomDesc error:&error];

        bloomDesc.fragmentFunction = [lib newFunctionWithName:@"kawaseUpsampleFragment"];
        kawaseUpPSO_ = [device_ newRenderPipelineStateWithDescriptor:bloomDesc error:&error];

        if (!BuildCompositePipeline(outputFormat_)) return false;

        return kawaseDownPSO_ && kawaseUpPSO_ && compositePSO_ && trailFadePSO_;
    }

    void SetPreset(const FlurryPresetConfig& cfg) {
        sim_.SetPreset(cfg);   // restarts the preset; no trail carried over from the previous one
        extValid_ = false;
        extSceneNeedsClear_ = true;
    }

    /* Puts the colour wheel on a fixed seed, for renders that must come out the same on
     * every run (macos/tools/ModernFlurryRender.mm). Call after SetPreset, which draws a
     * new, random one. The screen saver never calls it: each run starts at a random point
     * on the wheel, as the classic does. */
    void SetHueSeed(float seed) { sim_.SetHueSeed(seed); }

    bool IsModern() const { return sim_.IsModern(); }

    /* Span and Mirror: instead of stepping its own simulation, the pass draws frames
     * from the one the displays share, handed over by CaptureExternal (FlurryMac.mm
     * steps it). The preset still comes from SetPreset. */
    void SetExternal(bool external) {
        external_ = external;
        extValid_ = false;
        extSceneNeedsClear_ = true;
    }

    /* Copies the shared simulation's latest frame, to be drawn through this display's
     * projection. Called under the shared simulation's lock, since the vertices belong
     * to it; the copy lets the lock go before this display encodes anything. uvShift is
     * the roam's shift for this display, in texture coordinates, or nullptr for none.
     * sceneW and sceneH, when not 0, size this display's scene apart from its drawable:
     * Span with a roaming preset draws a window around the figure of that size and shows
     * its part of it (FlurryMac.mm, C12.19.2026b, 2026-12-19). The composite then reads
     * the scene at the drawable's pixel positions over the scene's size, less uvShift. */
    void CaptureExternal(const FlurryModern::ModernFrame& frame, const float projection[16],
                         const float uvShift[2] = nullptr, uint32_t sceneW = 0, uint32_t sceneH = 0) {
        extVerts_.assign(frame.vertices, frame.vertices + frame.vertexCount);
        extUniforms_ = frame.uniforms;
        std::memcpy(extUniforms_.projectionMatrix, projection, sizeof(float) * 16);
        extEclipse_[0] = frame.eclipseLo;
        extEclipse_[1] = frame.eclipseHi;
        extShift_[0] = uvShift ? uvShift[0] : 0.0f;
        extShift_[1] = uvShift ? uvShift[1] : 0.0f;
        extSceneW_ = sceneW;
        extSceneH_ = sceneH;
        extValid_ = true;
    }

    /* How the composite should encode this frame's output; see the mode codes
     * in modernCompositeFragment. Set by MetalRenderer_RenderModernFrame. */
    void SetOutput(float mode, float edrHeadroom, float boost) {
        outputMode_  = mode;
        edrHeadroom_ = edrHeadroom;
        hdrBoost_    = boost;
    }

    /* Encodes one frame and returns the drawable to present, or nil when nothing was
     * drawn (not a modern preset, no drawable size yet, or no drawable available).
     *
     * The drawable is acquired as late as possible: the frame's size and pixel format
     * come from the layer (drawableSize, pixelFormat), so the simulation steps and the
     * scene and bloom passes are encoded before nextDrawable is called, just ahead of
     * the composite. Holding a drawable through the CPU simulation would keep one of
     * the layer's few drawables out of circulation for that long.
     *
     * The vertex ring has one buffer per frame in flight, so this must only be
     * called under the renderer's frame semaphore, which caps frames in flight
     * at kFramesInFlight. MetalRenderer_RenderModernFrame does that. */
    id<CAMetalDrawable> UpdateAndRender(
        id<MTLCommandBuffer> cmdBuf,
        CAMetalLayer* layer,
        float dt,
        const AudioReactiveFrame& audio
    ) {
        if (!sim_.IsModern() || !layer) return nil;

        const CGSize size = layer.drawableSize;
        const NSUInteger w = static_cast<NSUInteger>(size.width);
        const NSUInteger h = static_cast<NSUInteger>(size.height);
        if (w == 0 || h == 0) return nil;

        /* The classic renderer switches the layer between 8-bit and FP16 when
         * EDR availability or the HDR setting changes, so the drawable's format
         * can differ from the one the composite pipeline was built for. */
        const MTLPixelFormat outFormat = layer.pixelFormat;
        if (outFormat != outputFormat_ && !BuildCompositePipeline(outFormat)) {
            return nil;
        }

        /* Only once the simulation is stepped and everything but the composite is
         * encoded, take a drawable. A layer resized since drawableSize was read would
         * hand back a texture of another size; skip that frame rather than composite
         * at the wrong size. */
        id<CAMetalDrawable> drawable = nil;
        const bool drawn = EncodeFrame(cmdBuf, w, h, dt, audio, [&]() -> id<MTLTexture> {
            drawable = [layer nextDrawable];
            if (!drawable) return nil;
            id<MTLTexture> drawableTex = drawable.texture;
            if (drawableTex.width != w || drawableTex.height != h || drawableTex.pixelFormat != outputFormat_) {
                return nil;
            }
            return drawableTex;
        });
        return drawn ? drawable : nil;
    }

    /* One frame composited into `target` instead of a drawable, at the target's size
     * and pixel format: the same simulation step, scene, bloom and composite passes as
     * UpdateAndRender. For tools that render a preset to an image (macos/tools); the
     * caller keeps no more than kFramesInFlight frames in flight, as the renderer does. */
    bool RenderToTexture(id<MTLCommandBuffer> cmdBuf, id<MTLTexture> target, float dt,
                         const AudioReactiveFrame& audio) {
        if (!sim_.IsModern() || !target) return false;
        if (target.pixelFormat != outputFormat_ && !BuildCompositePipeline(target.pixelFormat)) return false;
        return EncodeFrame(cmdBuf, target.width, target.height, dt, audio, [&]() -> id<MTLTexture> { return target; });
    }

private:
    /* The body of a frame: steps the simulation (or takes the shared one's frame),
     * encodes the scene and bloom passes, then asks takeTarget for the texture to
     * composite into and encodes the composite. False, with nothing composited, when
     * there is nothing to draw or takeTarget gives no texture. */
    template <typename TakeTarget>
    bool EncodeFrame(id<MTLCommandBuffer> cmdBuf, NSUInteger w, NSUInteger h, float dt,
                     const AudioReactiveFrame& audio, TakeTarget takeTarget) {
        // The scene is the drawable's size, unless Span gave this display a window of its own.
        const bool window = external_ && extSceneW_ > 0 && extSceneH_ > 0;
        const NSUInteger sceneW = window ? static_cast<NSUInteger>(extSceneW_) : w;
        const NSUInteger sceneH = window ? static_cast<NSUInteger>(extSceneH_) : h;
        if (!EnsureTargets(sceneW, sceneH)) return false;

        const ModernSmokeGPUVertex* verts = nullptr;
        size_t vertCount = 0;
        ModernGPUUniforms u{};
        bool  keepTrail    = false;
        float trailFade    = 0.0f;
        float depositScale = 1.0f;   // multiplies each vertex's alpha as it is uploaded
        float extra[4]     = { 0.0f, 0.0f, 0.0f, 0.0f };   // the composite's eclipseLo and eclipseHi, then the roam's shift in uv
        if (external_) {
            /* Span and Mirror: the frame is the shared simulation's (CaptureExternal),
             * with alpha unscaled. The trail is this display's own, so it fades and
             * deposits by this display's frame time, the same rule Step applies: a
             * 120 Hz and a 60 Hz display then show the same brightness. */
            if (!extValid_) return false;
            const FlurryPresetConfig& cfg = sim_.Preset();
            const bool trails = cfg.trailDecayRate > 0.0f;
            trailFade    = trails ? 1.0f - std::exp(-cfg.trailDecayRate * (std::max)(dt, 0.0f)) : 0.0f;
            keepTrail    = trails && !extSceneNeedsClear_;
            depositScale = trails ? trailFade : 1.0f;
            extSceneNeedsClear_ = false;
            verts     = extVerts_.empty() ? nullptr : extVerts_.data();
            vertCount = extVerts_.size();
            u         = extUniforms_;
            extra[0]  = extEclipse_[0];
            extra[1]  = extEclipse_[1];
            /* The roam's shift, worked out by FlurryMac.mm through this display's own projection
             * (CaptureExternal): Mirror's displays roam each by its own shape, and Span's through
             * a window around the figure (C12.19.2026b, 2026-12-19). */
            extra[2]  = extShift_[0];
            extra[3]  = extShift_[1];
        } else {
            /* Everything the preset decides for this frame: the vertices, with the
             * trail fade already in their alpha, the preset's shader settings, and
             * whether to keep or clear the trail. Shared with Windows; see
             * FlurryModernSimulation.h. */
            FlurryModern::ModernFrame frame;
            if (!sim_.Step(dt, audio, static_cast<uint32_t>(w), static_cast<uint32_t>(h), frame)) return false;
            verts     = frame.vertices;
            vertCount = frame.vertexCount;
            u         = frame.uniforms;
            keepTrail = frame.keepTrail;
            trailFade = frame.trailFade;
            extra[0]  = frame.eclipseLo;
            extra[1]  = frame.eclipseHi;
            // The roam's shift (frame.viewOffset), from world units to uv by this projection; v runs down.
            extra[2]  =  frame.viewOffset[0] * u.projectionMatrix[0] * 0.5f;
            extra[3]  = -frame.viewOffset[1] * u.projectionMatrix[5] * 0.5f;
        }

        id<MTLBuffer> vbuf = nil;
        if (vertCount > 0 && verts) {
            /* A fresh ring slot each frame, so the GPU can still be reading
             * earlier frames' vertices while this one is written. */
            ringSlot_ = (ringSlot_ + 1) % kFramesInFlight;
            const size_t bytes = vertCount * sizeof(ModernSmokeGPUVertex);
            vbuf = EnsureVertexBuffer(ringSlot_, bytes);
            if (vbuf && depositScale == 1.0f) {
                std::memcpy(vbuf.contents, verts, bytes);
            } else if (vbuf) {
                ModernSmokeGPUVertex* dst = static_cast<ModernSmokeGPUVertex*>(vbuf.contents);
                for (size_t i = 0; i < vertCount; ++i) {
                    dst[i] = verts[i];
                    dst[i].colorHDR[3] *= depositScale;
                }
            }
        }

        // The display's part of the uniforms; the preset's part came with the frame.
        u.outputMode  = outputMode_;
        u.edrHeadroom = edrHeadroom_;
        u.hdrBoost    = hdrBoost_;

        {
            MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
            rp.colorAttachments[0].texture     = sceneTex_;
            rp.colorAttachments[0].loadAction  = keepTrail ? MTLLoadActionLoad : MTLLoadActionClear;
            rp.colorAttachments[0].storeAction = MTLStoreActionStore;
            rp.colorAttachments[0].clearColor  = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);

            id<MTLRenderCommandEncoder> enc = [cmdBuf renderCommandEncoderWithDescriptor:rp];
            if (keepTrail) {
                [enc setRenderPipelineState:trailFadePSO_];
                [enc setFragmentBytes:&trailFade length:sizeof(trailFade) atIndex:0];
                [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            }
            if (vertCount > 0 && vbuf) {
                [enc setRenderPipelineState:smokePSO_];
                [enc setVertexBuffer:vbuf offset:0 atIndex:0];
                [enc setVertexBytes:&u length:sizeof(u) atIndex:1];
                [enc drawPrimitives:MTLPrimitiveTypeTriangle
                        vertexStart:0
                        vertexCount:vertCount
                      instanceCount:static_cast<NSUInteger>(u.symmetryAxes)];
            }
            [enc endEncoding];
        }

        id<MTLTexture> srcTex = sceneTex_;
        for (int i = 0; i < kBloomMips; ++i) {
            u.passIdx      = i;
            u.texelSize[0] = 1.0f / static_cast<float>(bloomMips_[i].width);
            u.texelSize[1] = 1.0f / static_cast<float>(bloomMips_[i].height);
            EncodeFullscreenPass(cmdBuf, kawaseDownPSO_, srcTex, nil, bloomMips_[i], u);
            srcTex = bloomMips_[i];
        }

        for (int i = kBloomMips - 2; i >= 0; --i) {
            u.texelSize[0] = 1.0f / static_cast<float>(bloomMips_[i].width);
            u.texelSize[1] = 1.0f / static_cast<float>(bloomMips_[i].height);
            EncodeFullscreenPass(cmdBuf, kawaseUpPSO_, bloomMips_[i + 1], nil, bloomMips_[i], u);
        }

        id<MTLTexture> target = takeTarget();
        if (!target) return false;

        // The composite reads the scene at the drawable's pixel positions, over the scene's size.
        u.texelSize[0] = 1.0f / static_cast<float>(sceneW);
        u.texelSize[1] = 1.0f / static_cast<float>(sceneH);
        EncodeFullscreenPass(cmdBuf, compositePSO_, sceneTex_, bloomMips_[0], target, u, extra);
        return true;
    }

    static constexpr int kBloomMips = 4;
    /* Must match kMaxFramesInFlight in MetalRenderer.mm, whose semaphore is
     * what keeps no more than this many frames in flight. */
    static constexpr int kFramesInFlight = 3;
    static constexpr size_t kMinVertexBytes = 64 * 1024;   // the smallest vertex buffer worth allocating
    static constexpr int kCompositeCacheSize = 2;          // the layer's two formats: 8-bit and FP16

    struct CompositeCacheEntry {
        MTLPixelFormat format = MTLPixelFormatInvalid;
        id<MTLRenderPipelineState> pso = nil;
    };

    bool BuildCompositePipeline(MTLPixelFormat fmt) {
        if (!lib_ || !fsVert_) return false;
        /* The layer switches between 8-bit and FP16 as EDR comes and goes, so each
         * format's pipeline is kept once built, and a switch back costs nothing on
         * the display-link thread. */
        for (const CompositeCacheEntry& c : compositeCache_) {
            if (c.pso && c.format == fmt) {
                compositePSO_ = c.pso;
                outputFormat_ = fmt;
                return true;
            }
        }
        MTLRenderPipelineDescriptor* compDesc = [MTLRenderPipelineDescriptor new];
        compDesc.vertexFunction   = fsVert_;
        compDesc.fragmentFunction = [lib_ newFunctionWithName:@"modernCompositeFragment"];
        compDesc.colorAttachments[0].pixelFormat = fmt;
        NSError* error = nil;
        id<MTLRenderPipelineState> pso = [device_ newRenderPipelineStateWithDescriptor:compDesc error:&error];
        if (!pso) {
            NSLog(@"[ModernFlurry] composite pipeline for pixel format %lu failed: %@",
                  (unsigned long)fmt, error);
            return false;
        }
        compositeCache_[compositeCacheNext_] = CompositeCacheEntry{ fmt, pso };
        compositeCacheNext_ = (compositeCacheNext_ + 1) % kCompositeCacheSize;
        compositePSO_ = pso;
        outputFormat_ = fmt;
        return true;
    }

    /* fragmentBuffer1, if given, is four floats at fragment buffer 1: the composite's
     * eclipseLo and eclipseHi, then the roam's shift in uv. */
    void EncodeFullscreenPass(id<MTLCommandBuffer> cmdBuf,
                              id<MTLRenderPipelineState> pso,
                              id<MTLTexture> tex0,
                              id<MTLTexture> tex1,
                              id<MTLTexture> dstTex,
                              const ModernGPUUniforms& u,
                              const float* fragmentBuffer1 = nullptr) {
        MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].texture     = dstTex;
        rp.colorAttachments[0].loadAction  = MTLLoadActionDontCare;
        rp.colorAttachments[0].storeAction = MTLStoreActionStore;

        id<MTLRenderCommandEncoder> enc = [cmdBuf renderCommandEncoderWithDescriptor:rp];
        [enc setRenderPipelineState:pso];
        [enc setFragmentTexture:tex0 atIndex:0];
        if (tex1) [enc setFragmentTexture:tex1 atIndex:1];
        [enc setFragmentBytes:&u length:sizeof(u) atIndex:0];
        if (fragmentBuffer1) [enc setFragmentBytes:fragmentBuffer1 length:sizeof(float) * 4 atIndex:1];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
    }

    /* False when a texture could not be made (memory pressure, a very large Span window):
     * EncodeFrame then draws nothing this frame rather than encoding with nil attachments,
     * and the next frame tries again, since a nil sceneTex_ never passes the size check
     * (from Gemini's review, 2026-12-20). A half-made bloom chain is dropped whole. */
    bool EnsureTargets(NSUInteger w, NSUInteger h) {
        if (sceneTex_ && sceneTex_.width == w && sceneTex_.height == h) return true;

        auto makeTex = [&](NSUInteger tw, NSUInteger th) {
            MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                                                          width:(std::max<NSUInteger>)(tw, 1)
                                                                                         height:(std::max<NSUInteger>)(th, 1)
                                                                                      mipmapped:NO];
            td.usage       = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
            td.storageMode = MTLStorageModePrivate;
            return [device_ newTextureWithDescriptor:td];
        };

        sceneTex_ = makeTex(w, h);
        if (!sceneTex_) {
            for (int i = 0; i < kBloomMips; ++i) bloomMips_[i] = nil;
            return false;
        }
        sim_.InvalidateScene();     // a new texture's contents are undefined
        extSceneNeedsClear_ = true;
        NSUInteger mw = w / 2, mh = h / 2;
        for (int i = 0; i < kBloomMips; ++i) {
            bloomMips_[i] = makeTex(mw, mh);
            if (!bloomMips_[i]) {
                sceneTex_ = nil;
                for (int j = 0; j < kBloomMips; ++j) bloomMips_[j] = nil;
                return false;
            }
            mw = (std::max<NSUInteger>)(mw / 2, 1);
            mh = (std::max<NSUInteger>)(mh / 2, 1);
        }
        return true;
    }

    id<MTLBuffer> EnsureVertexBuffer(int slot, size_t byteSize) {
        if (!vertexRing_[slot] || vertexRing_[slot].length < byteSize) {
            /* Grown geometrically, so a particle count that rises frame by frame (a
             * preset starting, an audio burst) reallocates a few times rather than
             * on every frame. */
            const size_t current = vertexRing_[slot] ? static_cast<size_t>(vertexRing_[slot].length) : 0;
            const size_t grown   = (std::max)(byteSize, (std::max)(current * 2, kMinVertexBytes));
            vertexRing_[slot] = [device_ newBufferWithLength:grown
                                                     options:MTLResourceStorageModeShared];
        }
        return vertexRing_[slot];
    }

    // The projection is the simulation's (BuildModernOrthoProjection), shared with Windows.

    id<MTLDevice> device_ = nil;
    MTLPixelFormat outputFormat_ = MTLPixelFormatBGRA8Unorm_sRGB;
    id<MTLRenderPipelineState> smokePSO_ = nil;
    id<MTLRenderPipelineState> kawaseDownPSO_ = nil;
    id<MTLRenderPipelineState> kawaseUpPSO_ = nil;
    id<MTLRenderPipelineState> compositePSO_ = nil;
    CompositeCacheEntry compositeCache_[kCompositeCacheSize] = {};
    int compositeCacheNext_ = 0;
    id<MTLRenderPipelineState> trailFadePSO_ = nil;
    id<MTLTexture> sceneTex_ = nil;
    id<MTLTexture> bloomMips_[kBloomMips] = {};
    id<MTLBuffer>  vertexRing_[kFramesInFlight] = {};
    int            ringSlot_ = 0;
    id<MTLLibrary> lib_ = nil;
    id<MTLFunction> fsVert_ = nil;

    FlurryModern::ModernSimulation sim_;
    float outputMode_  = 0.0f;
    float edrHeadroom_ = 1.0f;
    float hdrBoost_    = 1.0f;

    // Span and Mirror (SetExternal): the shared simulation's latest frame, and this display's trail.
    bool external_ = false;
    bool extValid_ = false;
    bool extSceneNeedsClear_ = true;
    std::vector<ModernSmokeGPUVertex> extVerts_;
    ModernGPUUniforms extUniforms_{};
    float extEclipse_[2] = { 0.0f, 0.0f };
    float extShift_[2]   = { 0.0f, 0.0f };   // the roam's shift in uv, from CaptureExternal
    uint32_t extSceneW_  = 0;                 // a scene of its own size (Span's window), or 0
    uint32_t extSceneH_  = 0;
};
