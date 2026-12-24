/* modernflurry-render: renders a modern preset through the screen saver's own Metal pass
 * (FlurryModernMetalPass::RenderToTexture) into a PNG, with no window and no screen
 * capture. Made for thumbnails and icon art, since macOS will not let a screen capture
 * see a running screen saver.
 *
 *   modernflurry-render KEY OUT.png [WIDTH HEIGHT [SECONDS [SEED]]]
 *   modernflurry-render modern_event_horizon eh.png 3024 1964 12
 *
 * KEY is a modern preset's storage key, in any case; run with no arguments to list them.
 * The preset runs SECONDS of simulated time at 60 Hz (default 12), in silence, with its
 * default panel values, and the last frame is written. SEED is where the colour wheel
 * starts (default 0), so a render comes out the same on every run, and renders of one
 * preset at different sizes start from the same colours; the screen saver itself starts
 * each run at a random point on the wheel, as the classic does. The output is SDR, as
 * with HDR set to Off: the composite's mode 0, sRGB-encoded into an 8-bit target.
 * Sizes are pixels.
 * The presets scale with the surface, so 3024 x 1964 (the MacBook Pro panel they were
 * tuned on, and the default) looks as the screen saver does there.
 *
 * Build: cmake --build ~/Builds/ModernFlurry --target modernflurry-render
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <CoreGraphics/CoreGraphics.h>
#import <ImageIO/ImageIO.h>
#include "FlurryPresetRegistry.h"
#import "FlurryModernMetalPass.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>

static int Usage(void)
{
    std::fprintf(stderr, "usage: modernflurry-render KEY OUT.png [WIDTH HEIGHT [SECONDS [SEED]]]\nkeys:");
    for (int i = 0; i < FlurryModern::kModernPresetCount; ++i) {
        std::fprintf(stderr, " %s", FlurryModern::kModernPresets[i].storageKey);
    }
    std::fprintf(stderr, "\n");
    return 2;
}

int main(int argc, const char* argv[])
{
    @autoreleasepool {
        if (argc < 3) return Usage();
        const char* key    = argv[1];
        NSString* outPath  = [NSString stringWithUTF8String:argv[2]];
        const int width    = (argc > 3) ? std::atoi(argv[3]) : 3024;
        const int height   = (argc > 4) ? std::atoi(argv[4]) : 1964;
        const double secs  = (argc > 5) ? std::atof(argv[5]) : 12.0;
        const float  seed  = (argc > 6) ? static_cast<float>(std::atof(argv[6])) : 0.0f;
        if (width < 16 || height < 16 || width > 16384 || height > 16384 || !(secs > 0.0) || secs > 600.0) {
            return Usage();
        }

        FlurryPresetConfig cfg;
        if (!FlurryModern::TryResolveModernPresetByKey(key, cfg)) {
            std::fprintf(stderr, "modernflurry-render: \"%s\" is not a modern preset\n", key);
            return Usage();
        }

        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (!device) {
            std::fprintf(stderr, "modernflurry-render: no Metal device\n");
            return 1;
        }
        id<MTLCommandQueue> queue = [device newCommandQueue];

        FlurryModernMetalPass pass;
        if (!pass.Initialize(device, MTLPixelFormatBGRA8Unorm)) {
            std::fprintf(stderr, "modernflurry-render: the modern pass did not initialise; a shader error is logged above\n");
            return 1;
        }
        pass.SetPreset(cfg);
        pass.SetHueSeed(seed);   // after SetPreset, which draws a random one
        pass.SetOutput(0.0f, 1.0f, 1.0f);   // SDR: mode 0, no EDR headroom, no boost

        MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                      width:(NSUInteger)width
                                                                                     height:(NSUInteger)height
                                                                                  mipmapped:NO];
        td.usage       = MTLTextureUsageRenderTarget;
        td.storageMode = MTLStorageModePrivate;
        id<MTLTexture> target = [device newTextureWithDescriptor:td];
        const NSUInteger rowBytes = (NSUInteger)width * 4;
        id<MTLBuffer> readback = [device newBufferWithLength:rowBytes * (NSUInteger)height
                                                     options:MTLResourceStorageModeShared];
        if (!target || !readback) {
            std::fprintf(stderr, "modernflurry-render: could not allocate a %d x %d target\n", width, height);
            return 1;
        }

        const AudioReactiveFrame silence{};
        const int frames = (int)std::lround(secs * 60.0);
        bool drawn = false;
        for (int n = 0; n < frames; ++n) {
            @autoreleasepool {
                id<MTLCommandBuffer> cmd = [queue commandBuffer];
                // One frame at a time, each waited for, so the pass's vertex ring is never overrun.
                drawn = pass.RenderToTexture(cmd, target, (n == 0) ? 0.0f : 1.0f / 60.0f, silence);
                if (n == frames - 1 && drawn) {
                    id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
                    [blit copyFromTexture:target
                              sourceSlice:0
                              sourceLevel:0
                             sourceOrigin:MTLOriginMake(0, 0, 0)
                               sourceSize:MTLSizeMake((NSUInteger)width, (NSUInteger)height, 1)
                                 toBuffer:readback
                        destinationOffset:0
                   destinationBytesPerRow:rowBytes
                 destinationBytesPerImage:rowBytes * (NSUInteger)height];
                    [blit endEncoding];
                }
                [cmd commit];
                [cmd waitUntilCompleted];
            }
        }
        if (!drawn) {
            std::fprintf(stderr, "modernflurry-render: the last frame was not drawn\n");
            return 1;
        }

        // BGRA bytes, alpha ignored, already sRGB-encoded by the composite.
        CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef ctx = CGBitmapContextCreate(readback.contents, (size_t)width, (size_t)height, 8, rowBytes, srgb,
                                                 kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
        CGImageRef image = ctx ? CGBitmapContextCreateImage(ctx) : NULL;
        bool written = false;
        if (image) {
            CGImageDestinationRef dest = CGImageDestinationCreateWithURL(
                (__bridge CFURLRef)[NSURL fileURLWithPath:outPath], CFSTR("public.png"), 1, NULL);
            if (dest) {
                CGImageDestinationAddImage(dest, image, NULL);
                written = CGImageDestinationFinalize(dest);
                CFRelease(dest);
            }
            CGImageRelease(image);
        }
        if (ctx) CGContextRelease(ctx);
        CGColorSpaceRelease(srgb);
        if (!written) {
            std::fprintf(stderr, "modernflurry-render: could not write %s\n", argv[2]);
            return 1;
        }
        std::printf("%s: %s, %d x %d, %.1f s, seed %g\n", argv[2], cfg.name, width, height, secs,
                    static_cast<double>(seed));
        return 0;
    }
}
