#import <os/log.h>
/* FlurryMac.mm — macOS ScreenSaverView entry point and Metal rendering coordinator.
 *
 * This file is the macOS equivalent of Flurry.cpp.  It wires together:
 *
 *   FlurryScreenSaverView  — ScreenSaverView subclass hosted by ModernFlurryExtension.appex,
 *                            the screen saver app extension inside ModernFlurry.app.  Uses a
 *                            CAMetalLayer backing layer and a CADisplayLink (60–120 Hz)
 *                            for animation.
 *
 *   Shared simulation      — Mirror/Span multi-monitor modes keep one single flurry_info_t
 *                            list alive (gSharedFlurry) protected by an os_unfair_lock.
 *                            All displays with that mode step and read from the same state so
 *                            they show identical imagery, like a hardware framebuffer clone.
 *
 *   Configure sheet        — built programmatically (no .xib) inside configureSheet.
 *                            Custom preset parameters (streams, colour mode, thickness, speed,
 *                            brightness) are persisted in ScreenSaverDefaults and broadcast
 *                            via kFlurrySettingsNotif so every running instance reloads.
 *
 *   Preset import/export   — JSON preset data is exchanged via NSPasteboard (clipboard)
 *                            because NSSavePanel / NSOpenPanel were blocked inside the
 *                            legacyScreenSaver.appex sandbox, the host before the app
 *                            extension. Not re-tested in ModernFlurryExtension.appex.
 */

#include "PresetIO.h"
#include "FlurryPresetRegistry.h"
#include "FlurryModernSimulation.h"
#include "FlurryModernTuning.h"
#include "FlurryHoliday.h"
#import "BuildInfo.h"
#import <ScreenSaver/ScreenSaver.h>
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#import <os/lock.h>
#import <Metal/Metal.h>                // the GPU's name, for the run's first log lines
#include <sys/sysctl.h>               // the Mac's model, likewise
#import <AVFoundation/AVFoundation.h>   // AVCaptureDevice: the microphone's authorization, for the sheet's note

#include "Flurry.h"
#include "AudioReactiveMac.h"
#include "FlurryClassicPresets.h"

static NSString * const kFlurryModuleName           = @"com.ljferdinand.modernflurry";
static NSString * const kFlurryPrefPreset           = @"preset";
static NSString * const kFlurryPrefMultiMon         = @"multimon";
static NSString * const kFlurryPrefHdrMode          = @"hdr";
static NSString * const kFlurryPrefAudioMode        = @"audioMode";
static NSString * const kFlurryPrefAudioGain        = @"audioGain";
static NSString * const kFlurryPrefCustomStreams    = @"customStreams";
static NSString * const kFlurryPrefCustomColorMode  = @"customColorMode";
static NSString * const kFlurryPrefCustomThickness  = @"customThickness";
static NSString * const kFlurryPrefCustomRotSpeed   = @"customRotSpeed";
static NSString * const kFlurryPrefCustomBrightness = @"customBrightness";
static NSString * const kFlurryPrefModernTuning     = @"modernTuning";   // { preset key: [four numbers] }
static NSString * const kFlurrySettingsNotif        = @"com.ljferdinand.modernflurry.settingsChanged";

static double gMacStartTime = 0.0;  // set once at class +initialize; used by TimeInSecondsSinceStart

/* CustomPresetConfig — the Custom preset's five parameters, persisted individually in
 * ScreenSaverDefaults. The type, defaults and ranges are shared with Windows
 * (ClassicCustomPreset in FlurryClassicPresets.h). */
typedef ClassicCustomPreset CustomPresetConfig;

/* currentTime — returns the current CACurrentMediaTime wall-clock seconds.
 * Satisfies the C-linkage declaration in Flurry.h used by both Star and Spark. */
double currentTime(void)
{
    return CACurrentMediaTime();
}

/* TimeInSecondsSinceStart — seconds since the screensaver instance first started.
 * Used as the base "simulation time" fed to Update* functions.  The start time is
 * lazily initialised so it is consistent across the first frame. */
double TimeInSecondsSinceStart(void)
{
    if (gMacStartTime == 0.0) {
        gMacStartTime = CACurrentMediaTime();
    }
    return CACurrentMediaTime() - gMacStartTime;
}

// ── Thickness log-scale slider helpers (50 .. 10000) ─────────────────────────
/* ThicknessFromSlider / SliderFromThickness — the configure sheet's slider [0, 1] to and
 * from streamExpansion, on the scale shared with Windows (ClassicThicknessFromUnit). */
static float ThicknessFromSlider(double t)
{
    return ClassicThicknessFromUnit(t);
}

static double SliderFromThickness(float thickness)
{
    return ClassicUnitFromThickness(thickness);
}

/* ── Simulation factory & update helpers ──
 * NewFlurryInfo, CreatePresetFlurries, UpdateFlurryList, DeleteFlurryInfo and
 * FreeFlurryList are shared with Windows (FlurryClassicPresets.cpp). This file
 * supplies the clock they read, the Custom preset's parameters and each frame's audio. */

/* ── Shared simulation coordinator for Mirror & Span modes across displays ────
 *
 * When multiMonMode is MIRROR or SPAN, all FlurryScreenSaverView instances on
 * different screens must render the exact same particle state.  A single
 * gSharedFlurry list is advanced at most once per 6 ms (gSharedLastStepTime) so
 * every display's CADisplayLink callback draws from the same frozen snapshot.
 * Reference counting (gSharedRefCount) keeps the list alive while any view holds
 * it, freeing only when the last view calls SharedSimRelease.
 */
static os_unfair_lock gSharedLock = OS_UNFAIR_LOCK_INIT;
static flurry_info_t *gSharedFlurry = NULL;
static char gSharedPreset[64] = "";
static CustomPresetConfig gSharedCustom = { 0 };
static double gSharedLastStepTime = 0.0;
static int gSharedRefCount = 0;
static float gSharedTuning[FlurryModern::kModernTuningSlots] = { 0 };   // the shared modern preset's panel values

/* A modern preset in Mirror or Span: one ModernSimulation for every display, under the
 * same lock and the same at-most-every-6-ms stepping as the classic list. It leaves
 * particle alpha unscaled (SetBakeTrailFade(false)), because each display fades and
 * deposits its own trail by its own frame time (FlurryModernMetalPass::SetExternal). */
static FlurryModern::ModernSimulation *gSharedModern = NULL;
static FlurryModern::ModernFrame gSharedModernFrame;
static bool   gSharedModernFrameValid = false;
static double gSharedModernLastStep = 0.0;

static void SharedSimAcquire(global_info_t *global, const char *preset, const CustomPresetConfig *custom,
                             const float tuning[FlurryModern::kModernTuningSlots])
{
    os_unfair_lock_lock(&gSharedLock);
    gSharedRefCount++;
    BOOL customChanged = (custom && memcmp(&gSharedCustom, custom, sizeof(CustomPresetConfig)) != 0);
    BOOL tuningChanged = (tuning && memcmp(gSharedTuning, tuning, sizeof(gSharedTuning)) != 0);
    if (!gSharedFlurry || strcmp(gSharedPreset, preset) != 0 || customChanged || tuningChanged) {
        FreeFlurryList(gSharedFlurry);
        strncpy(gSharedPreset, preset, sizeof(gSharedPreset) - 1);
        gSharedPreset[sizeof(gSharedPreset) - 1] = '\0';
        if (custom) {
            gSharedCustom = *custom;
        }
        if (tuning) {
            memcpy(gSharedTuning, tuning, sizeof(gSharedTuning));
        }
        gSharedFlurry = CreatePresetFlurries(global, gSharedPreset, &gSharedCustom);
        gSharedLastStepTime = 0.0;

        delete gSharedModern;
        gSharedModern = NULL;
        gSharedModernFrameValid = false;
        gSharedModernLastStep = 0.0;
        FlurryPresetConfig modernCfg{};
        if (FlurryModern::TryResolveTunedModernPresetByKey(gSharedPreset, gSharedTuning, modernCfg)) {
            gSharedModern = new FlurryModern::ModernSimulation();
            gSharedModern->SetPreset(modernCfg);
            gSharedModern->SetBakeTrailFade(false);
        }
    }
    os_unfair_lock_unlock(&gSharedLock);
}

static void SharedSimRelease(void)
{
    os_unfair_lock_lock(&gSharedLock);
    if (gSharedRefCount > 0) {
        gSharedRefCount--;
        if (gSharedRefCount == 0) {
            FreeFlurryList(gSharedFlurry);
            gSharedFlurry = NULL;
            gSharedPreset[0] = '\0';
            memset(&gSharedCustom, 0, sizeof(gSharedCustom));
            gSharedLastStepTime = 0.0;
            delete gSharedModern;
            gSharedModern = NULL;
            gSharedModernFrameValid = false;
            gSharedModernLastStep = 0.0;
        }
    }
    os_unfair_lock_unlock(&gSharedLock);
}

static void SharedSimStepAndDraw(global_info_t *global, double now, double brite, float viewW, float viewH,
                                 const AudioReactiveFrame &audio)
{
    os_unfair_lock_lock(&gSharedLock);
    if (gSharedFlurry) {
        // Step at most once per ~6ms so 2+ displays stay locked to the exact same state
        if (now - gSharedLastStepTime >= 0.006) {
            UpdateFlurryList(global, gSharedFlurry, audio);
            gSharedLastStepTime = now;
        }
        for (const flurry_info_t *f = gSharedFlurry; f; f = f->next) {
            DrawSmoke_Scalar(global, f, f->s, (float)(brite * f->briteFactor), viewW, viewH);
        }
    }
    os_unfair_lock_unlock(&gSharedLock);
}

/* Span with a roaming preset (C12.19.2026b, 2026-12-19). Each display's scene is its own,
 * so pictures shifted display by display could not carry the trails across the seams
 * between them: each would open a black band at its edge as the figure crossed it.
 * Windows' Span is one surface over every monitor and needs none of this. Here each
 * display draws a window of the union in the figure's own frame, unpanned, so the trails
 * build up around the figure as on one screen, wide enough for everything the roam can
 * bring onto this display, and shows its part of it, shifted by the union's roam. */
struct ModernSpanWindow {
    float cx, cy;       // this display's centre in the union, in world units, y up
    float vw, vh;       // its size, in world units
    float pxPerUnit;    // its drawable's pixels per world unit
};

/* This display's window for a roaming preset in Span: the scene's projection, its size in
 * pixels and the composite's shift, from the union's size and roam (Step's viewOffset) and
 * how far the roam reaches (RoamReach). The window is the display's rectangle widened by
 * the reach, cut to the figure's own frame (the tuned shape, which holds every roaming
 * figure, plus a margin for smoke that drifts past it), so it is never much larger than
 * the display. Its pixels are the display's own size, so the composite reads it at the
 * drawable's pixel positions plus an offset. */
static void SpanWindowFor(const ModernSpanWindow &w, float simW, float simH, float worldRadius,
                          const float reach[2], const float viewOffset[2], const float projection[16],
                          float windowProj[16], float shift[2], uint32_t &sceneW, uint32_t &sceneH)
{
    const float margin = 0.25f * worldRadius;
    const float fx = fminf(0.5f * simW, 0.5f * simW - reach[0] + margin);   // the figure's frame, each way
    const float fy = fminf(0.5f * simH, 0.5f * simH - reach[1] + margin);
    float x0 = fmaxf(w.cx - 0.5f * w.vw - reach[0], -fx);
    float x1 = fminf(w.cx + 0.5f * w.vw + reach[0],  fx);
    float y0 = fmaxf(w.cy - 0.5f * w.vh - reach[1], -fy);
    float y1 = fminf(w.cy + 0.5f * w.vh + reach[1],  fy);
    if (x1 <= x0 || y1 <= y0) {   // the roam never brings the figure here: a token scene, shown black
        x0 = -1.0f; x1 = 1.0f; y0 = -1.0f; y1 = 1.0f;
    }
    const float ppu = (w.pxPerUnit > 0.0f) ? w.pxPerUnit : 1.0f;
    sceneW = (uint32_t)fminf(8192.0f, fmaxf(1.0f, ceilf((x1 - x0) * ppu)));
    sceneH = (uint32_t)fminf(8192.0f, fmaxf(1.0f, ceilf((y1 - y0) * ppu)));
    x1 = x0 + (float)sceneW / ppu;   // whole pixels, keeping the top left corner
    y0 = y1 - (float)sceneH / ppu;

    std::memcpy(windowProj, projection, sizeof(float) * 16);   // keeps its depth range
    windowProj[0]  = 2.0f / (x1 - x0);
    windowProj[5]  = 2.0f / (y1 - y0);
    windowProj[12] = -(x1 + x0) / (x1 - x0);
    windowProj[13] = -(y1 + y0) / (y1 - y0);

    // The display's top left corner in the figure's frame, and so which scene pixel its own top left shows.
    const float left = w.cx - 0.5f * w.vw - viewOffset[0];
    const float top  = w.cy + 0.5f * w.vh - viewOffset[1];
    shift[0] = -((left - x0) * ppu) / (float)sceneW;
    shift[1] = -((y1 - top) * ppu) / (float)sceneH;   // v runs down
}

/* Steps the shared modern simulation if 6 ms have passed, and hands this display its
 * latest frame, to be drawn through `projection`. simW and simH are the simulation's
 * size in world units, the same for every display, and worldRadius its scale (Step's
 * worldRadiusOverride; 0 = half the shorter of simW and simH). roamView, if given, is
 * the part of the simulation this display shows, in world units, and needs a
 * worldRadius: the display then roams by its own shape (RoamOffsetFor), its picture
 * shifted in the composite by the roam's offset through `projection`. spanWindow, for
 * Span, is this display's place in the union: a roaming preset is then drawn through a
 * window of its own (SpanWindowFor). The first step has dt 0. */
static void SharedModernStepAndCapture(MetalRenderer *r, double now, const AudioReactiveFrame &audio,
                                       uint32_t simW, uint32_t simH, float worldRadius,
                                       const float projection[16], const float roamView[2],
                                       const ModernSpanWindow *spanWindow)
{
    os_unfair_lock_lock(&gSharedLock);
    if (gSharedModern) {
        const bool first = (gSharedModernLastStep == 0.0);
        if (first || now - gSharedModernLastStep >= 0.006) {
            double dt = first ? 0.0 : now - gSharedModernLastStep;
            if (dt > 0.05) dt = 0.05;
            gSharedModernFrameValid = gSharedModern->Step((float)dt, audio, simW, simH, gSharedModernFrame,
                                                          worldRadius);
            gSharedModernLastStep = now;
        }
        if (gSharedModernFrameValid) {
            float shift[2] = { 0.0f, 0.0f };
            float windowProj[16];
            const float *proj = projection;
            uint32_t sceneW = 0, sceneH = 0;
            if (spanWindow) {
                // The union is one surface, at its own scale, as Step takes it.
                const float radius = (float)MIN(simW, simH) * 0.5f;
                float reach[2];
                FlurryModern::RoamReach(gSharedModern->Preset(), (float)simW, (float)simH, radius, reach);
                if (reach[0] > 0.0f || reach[1] > 0.0f) {
                    SpanWindowFor(*spanWindow, (float)simW, (float)simH, radius, reach,
                                  gSharedModernFrame.viewOffset, projection, windowProj, shift, sceneW, sceneH);
                    proj = windowProj;
                }
            } else if (roamView && worldRadius > 0.0f) {
                float offset[2];
                gSharedModern->RoamOffsetFor(roamView[0], roamView[1], worldRadius, offset);
                // World units to texture coordinates by this display's projection, as the
                // single-display path does (FlurryModernMetalPass.h); v runs down.
                shift[0] =  offset[0] * projection[0] * 0.5f;
                shift[1] = -offset[1] * projection[5] * 0.5f;
            }
            MetalRenderer_CaptureSharedModernFrame(r, &gSharedModernFrame, proj, shift, sceneW, sceneH);
        }
    }
    os_unfair_lock_unlock(&gSharedLock);
}

/* ── Weak CADisplayLink proxy ────────────────────────────────────────────────
 * CADisplayLink retains its target strongly, so the
 * ScreenSaverView's retain graph can form a cycle if the view retains the display
 * link (which retains the view).  FlurryDisplayLinkProxy breaks this by holding a
 * weak reference to the view; if the view is deallocated the proxy self-invalidates
 * the display link on the next tick.
 */
@class FlurryScreenSaverView;

@interface FlurryDisplayLinkProxy : NSObject
@property (nonatomic, weak) FlurryScreenSaverView *target;
- (void)onDisplayLink:(CADisplayLink *)link;
@end

// ── Preferences helpers ──────────────────────────────────────────────────────
static ScreenSaverDefaults *GetFlurryDefaults(void)
{
    ScreenSaverDefaults *d = [ScreenSaverDefaults defaultsForModuleWithName:kFlurryModuleName];
    const ClassicCustomPreset custom = ClassicCustomPresetDefaults();
    [d registerDefaults:@{
        kFlurryPrefPreset:           @"classic",
        kFlurryPrefMultiMon:         @"separate",
        kFlurryPrefHdrMode:          @"auto",
        kFlurryPrefAudioMode:        @0,
        kFlurryPrefAudioGain:        @1.0,
        kFlurryPrefCustomStreams:    @(custom.streams),
        kFlurryPrefCustomColorMode:  @((NSInteger)custom.colorMode),
        kFlurryPrefCustomThickness:  @((double)custom.thickness),
        kFlurryPrefCustomRotSpeed:   @((double)custom.rotSpeed),
        kFlurryPrefCustomBrightness: @(custom.brightness)
    }];
    return d;
}

/* Every preset's storage key, in the Preset menu's order: the classic presets, then
 * the modern ones. */
static NSMutableArray<NSString *> *AllPresetKeys(void)
{
    NSMutableArray<NSString *> *keys = [NSMutableArray array];
    for (int i = 0; i < kClassicPresetCount; ++i) {
        [keys addObject:[NSString stringWithUTF8String:kClassicPresets[i].storageKey]];
    }
    for (int i = 0; i < FlurryModern::kModernPresetCount; ++i) {
        [keys addObject:[NSString stringWithUTF8String:FlurryModern::kModernPresets[i].storageKey]];
    }
    return keys;
}

// The position of a modern preset's storage key (any case) in kModernPresets, or -1 for any other key.
static int ModernIndexForKey(NSString *key)
{
    return key ? FlurryModern::ModernPresetIndexForKey(key.UTF8String) : -1;
}

/* A modern preset's four panel values (FlurryModernTuning.h) from the saved
 * { storage key: [four numbers] } dictionary. A missing or damaged entry gives the
 * preset's defaults, and every value is clamped and snapped as its slider would. */
static void ReadModernTuning(NSDictionary *tunings, int modernIndex, float out[FlurryModern::kModernTuningSlots])
{
    const FlurryModern::ModernTuningSpec &spec =
        FlurryModern::GetModernTuningSpec(FlurryModern::kModernPresets[modernIndex].id);
    NSString *key = [NSString stringWithUTF8String:FlurryModern::kModernPresets[modernIndex].storageKey];
    id stored = tunings[key];
    NSArray *values = [stored isKindOfClass:[NSArray class]] ? (NSArray *)stored : nil;
    for (int i = 0; i < FlurryModern::kModernTuningSlots; ++i) {
        float v = spec.slots[i].defaultValue;
        if (values.count == (NSUInteger)FlurryModern::kModernTuningSlots && [values[i] isKindOfClass:[NSNumber class]]) {
            v = [values[i] floatValue];
        }
        out[i] = FlurryModern::SnapTuningValue(spec.slots[i], v);
    }
}

static CustomPresetConfig ReadCustomPresetConfig(ScreenSaverDefaults *d)
{
    CustomPresetConfig c;
    NSInteger streams = [d integerForKey:kFlurryPrefCustomStreams];
    if (streams < 1)          streams = 1;
    if (streams > MAX_SPARKS) streams = MAX_SPARKS;
    c.streams = (int)streams;

    NSInteger cm = [d integerForKey:kFlurryPrefCustomColorMode];
    if (cm < (NSInteger)redColorMode || cm > (NSInteger)darkColorMode) {
        cm = (NSInteger)tiedyeColorMode;
    }
    c.colorMode = (ColorModes)cm;

    c.thickness  = (float)[d doubleForKey:kFlurryPrefCustomThickness];
    c.rotSpeed   = (float)[d doubleForKey:kFlurryPrefCustomRotSpeed];
    c.brightness = [d doubleForKey:kFlurryPrefCustomBrightness];
    return ClampClassicCustomPreset(c);   // the shared ranges
}

static MultiMonMode ParseMultiMonMode(NSString *s)
{
    if ([s isEqualToString:@"span"])   return MULTIMON_SPAN;
    if ([s isEqualToString:@"mirror"]) return MULTIMON_MIRROR;
    return MULTIMON_SEPARATE;
}

static HdrMode ParseHdrMode(NSString *s)
{
    if ([s isEqualToString:@"vivid"]) return HDR_MODE_VIVID;
    if ([s isEqualToString:@"off"])   return HDR_MODE_OFF;
    return HDR_MODE_AUTO;
}

/* ── Audio capture, shared by every animating view ──
 *
 * Capture is process-wide (AudioReactiveMac.mm runs one session), but there is one
 * FlurryScreenSaverView per display, plus views that never animate, such as the one
 * ModernFlurryConfigurationViewController builds only for its Options sheet. So capture
 * is reference-counted. A view holds it from startAnimation to stopAnimation (or
 * dealloc); the first holder starts it, and the last one out stops it.
 *
 * Safe by construction rather than by convention: only startAnimation acquires, so a
 * view that never animates can never start capture or raise a microphone prompt, and
 * its dealloc cannot stop capture another view is using. The saved mode stays the only
 * authority on what is captured: each settings save restarts capture once, with the
 * saved mode and gain, whichever view hears the save first. A save therefore also
 * retries after a microphone denial or an input that has gone away.
 *
 * Main thread only, like the lifecycle methods and the settings notification that call
 * these. */
static int gAudioHolders = 0;

static void ReadAudioSettings(int *mode, float *gain)
{
    ScreenSaverDefaults *d = GetFlurryDefaults();
    *mode = (int)[d integerForKey:kFlurryPrefAudioMode];
    float g = (float)[d doubleForKey:kFlurryPrefAudioGain];
    if (g < 0.25f) g = 0.25f;
    if (g > 2.50f) g = 2.50f;
    *gain = g;
}

// The first holder starts capture with the saved settings.
static void AudioCaptureAcquire(void)
{
    if (gAudioHolders++ > 0) return;
    int mode; float gain;
    ReadAudioSettings(&mode, &gain);
    StartAudioReactiveMac(mode, gain);
}

// The last holder out stops it.
static void AudioCaptureRelease(void)
{
    if (gAudioHolders <= 0) return;
    if (--gAudioHolders > 0) return;
    StopAudioReactiveMac();
}

/* A settings save, while anyone holds capture: restart it once with the saved settings.
 * Every view receives the same notification object for one save, so the first view to
 * see it restarts capture and the rest find it already done. Weak, so a later save's
 * notification can never be mistaken for this one's, even at the same address. */
static __weak NSNotification *gAudioRestartedFor = nil;

static void AudioCaptureRestartForSave(NSNotification *note)
{
    if (gAudioHolders <= 0 || !note || note == gAudioRestartedFor) return;
    gAudioRestartedFor = note;
    int mode; float gain;
    ReadAudioSettings(&mode, &gain);
    StartAudioReactiveMac(mode, gain);   // stops whatever is running first
}

// ── Main ScreenSaverView subclass ────────────────────────────────────────────
@interface FlurryScreenSaverView : ScreenSaverView {
    global_info_t *_global;
    CADisplayLink *_displayLink;
    double _lastDisplayLinkTick;
    BOOL _usesSharedSim;
    BOOL _holdsAudio;   // this view counts toward gAudioHolders (startAnimation to stopAnimation)
    /* Holiday's date for this run (MMDD), read when the view is made and again at each
     * startAnimation, and held in between, so a run never switches looks, or gains an
     * advent star, midway. */
    int _holidayDate;

    // Configure sheet UI
    NSWindow      *_configSheet;
    NSPopUpButton *_presetPopup;
    NSPopUpButton *_multiMonPopup;
    NSPopUpButton *_hdrPopup;
    NSPopUpButton *_audioPopup;
    NSSlider      *_audioGainSlider;
    NSTextField   *_audioGainValue;
    NSTextField   *_micDeniedLabel;   // shown for Audio Input when macOS has refused the microphone

    NSPopUpButton *_customColorPopup;
    NSSlider      *_customStreamsSlider;
    NSSlider      *_customThicknessSlider;
    NSSlider      *_customSpeedSlider;
    NSSlider      *_customBrightnessSlider;
    NSTextField   *_customStreamsValue;
    NSTextField   *_customThicknessValue;
    NSTextField   *_customSpeedValue;
    NSTextField   *_customBrightnessValue;
    NSButton      *_resetCustomBtn;
    NSButton      *_importCustomBtn;
    NSButton      *_exportCustomBtn;

    // The parameters group: its title and first two labels change with the preset.
    NSTextField   *_customSectionLabel;
    NSTextField   *_customSlot0Label;
    NSTextField   *_customSlot1Label;
    /* What the four sliders stand for while the sheet is open: every modern preset's
     * values ({ storage key: [four numbers] }) and the Custom preset's, so switching
     * presets in the menu loses nothing. OK saves them all. */
    NSMutableDictionary *_modernTunings;
    CustomPresetConfig   _customCache;
    NSInteger            _shownModernIndex;   // the modern preset the sliders show, or -1
    BOOL                 _customShown;        // the sliders show the Custom preset's values
    /* A preset was chosen in the menu or by an import since the sheet opened. Only
     * then does OK save the preset: out of season the menu cannot show a saved
     * Holiday, and OK must not replace it with what the menu shows instead. */
    BOOL                 _presetChosen;
    /* The Holiday phase the sheet opened in (FlurryHoliday.h), read once in configureSheet
     * and held while it stays open, as a run holds its date (C12.19.2026b, 2026-12-19). The
     * menu item and the Parameters heading then agree across midnight, and Holiday leaves
     * the menu when the sheet is next opened. */
    FlurryModern::HolidayPhase _sheetHolidayPhase;
}
- (void)renderFrameFromDisplayLink:(CADisplayLink *)link;
@end

@implementation FlurryDisplayLinkProxy
- (void)onDisplayLink:(CADisplayLink *)link
{
    FlurryScreenSaverView *v = self.target;
    if (!v) {
        [link invalidate];
        return;
    }
    [v renderFrameFromDisplayLink:link];
}
@end

@implementation FlurryScreenSaverView

+ (void)initialize
{
    if (self == [FlurryScreenSaverView class]) {
        unsigned int seed = arc4random();
        srand(seed);
        srandom(seed);
        gMacStartTime = CACurrentMediaTime();
    }
}

- (BOOL)wantsUpdateLayer
{
    return YES;
}

- (CALayer *)makeBackingLayer
{
    return [CAMetalLayer layer];
}

/* initWithFrame:isPreview: — primary setup.
 * Requests a CAMetalLayer backing (makeBackingLayer), builds the simulation, and
 * subscribes to settings / power / screen notifications so the simulation reacts to
 * changes while running. The Metal renderer and its texture atlas are created later,
 * on first need (ensureRenderer), so a view that never reaches a window, such as the
 * one built only for the Options sheet, compiles no shaders at all. */
- (instancetype)initWithFrame:(NSRect)frame isPreview:(BOOL)isPreview
{
    self = [super initWithFrame:frame isPreview:isPreview];
    if (self) {
        self.wantsLayer = YES;
        self.animationTimeInterval = 1.0 / 60.0; // Fallback timer if displayLink isn't active

        _global = (global_info_t *)calloc(1, sizeof(global_info_t));
        _global->smokeVertices = (SmokeVertex *)malloc(MAX_SMOKE_VERTICES * sizeof(SmokeVertex));

        ScreenSaverDefaults *defaults = GetFlurryDefaults();
        _global->hdrMode = ParseHdrMode([defaults stringForKey:kFlurryPrefHdrMode]);
        _global->multiMonMode = ParseMultiMonMode([defaults stringForKey:kFlurryPrefMultiMon]);

        _holidayDate = FlurryModern::HolidayDateNow();
        [self reloadSimulationFromDefaults];

        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        [nc addObserver:self
               selector:@selector(handleSettingsChanged:)
                   name:kFlurrySettingsNotif
                 object:nil];
        [nc addObserver:self
               selector:@selector(handlePowerStateChanged:)
                   name:NSProcessInfoPowerStateDidChangeNotification
                 object:nil];
        [nc addObserver:self
               selector:@selector(handleScreenParamsChanged:)
                   name:NSApplicationDidChangeScreenParametersNotification
                 object:nil];
    }
    return self;
}

- (void)dealloc
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [self releaseAudio];
    [self teardownDisplayLink];
    _configSheet = nil;

    if (_usesSharedSim) {
        SharedSimRelease();
        _usesSharedSim = NO;
    }

    if (_global) {
        if (_global->metalRenderer) MetalRenderer_Destroy(_global->metalRenderer);
        _global->metalRenderer = NULL;
        FreeFlurryList(_global->flurry);
        _global->flurry = NULL;
        free(_global->smokeVertices);
        _global->smokeVertices = NULL;
        free(_global);
        _global = NULL;
    }
}

/* reloadSimulationFromDefaults — tears down the current flurry list and rebuilds it
 * from the latest ScreenSaverDefaults values.  Called at init, and whenever the
 * settings notification fires (user changed options in another instance's sheet). */
- (void)reloadSimulationFromDefaults
{
    if (!_global) return;

    ScreenSaverDefaults *defaults = GetFlurryDefaults();
    NSString *presetStr = [defaults stringForKey:kFlurryPrefPreset] ?: @"classic";
    /* What runs: the saved preset, except that Holiday becomes its season look (with the
     * advent count's day), its fireworks or Classic by this run's date (FlurryHoliday.h).
     * The panel values stay the saved preset's, so both Holiday looks share one slider set. */
    char runKeyBuf[64];
    const char *runKey = FlurryModern::HolidayRunKeyForDate([presetStr UTF8String], _holidayDate,
                                                            runKeyBuf, sizeof(runKeyBuf));
    /* A modern preset's panel values (FlurryModernTuning.h). A classic preset has none,
     * so its tuning stays zero and is never read. */
    float tuning[FlurryModern::kModernTuningSlots] = { 0 };
    const int modernIndex = ModernIndexForKey(presetStr);
    if (modernIndex >= 0) ReadModernTuning([defaults dictionaryForKey:kFlurryPrefModernTuning], modernIndex, tuning);
    if (_global->metalRenderer) {
        MetalRenderer_SetModernPreset(_global->metalRenderer, runKey,
                                      (modernIndex >= 0) ? tuning : NULL);
    }
    MultiMonMode mode = ParseMultiMonMode([defaults stringForKey:kFlurryPrefMultiMon]);
    HdrMode hdr = ParseHdrMode([defaults stringForKey:kFlurryPrefHdrMode]);
    CustomPresetConfig custom = ReadCustomPresetConfig(defaults);

    // Preview thumbnail always runs its own isolated simulation (never shared)
    BOOL wantShared = (!self.isPreview && (mode == MULTIMON_MIRROR || mode == MULTIMON_SPAN));
    // A modern preset shares too: its pass draws the shared simulation's frames.
    if (_global->metalRenderer) MetalRenderer_SetModernShared(_global->metalRenderer, wantShared ? 1 : 0);

    if (_usesSharedSim) {
        SharedSimRelease();
        _usesSharedSim = NO;
    }
    FreeFlurryList(_global->flurry);
    _global->flurry = NULL;

    _global->multiMonMode = mode;
    _global->hdrMode = hdr;
    _global->hasOldFrameTime = 0;

    if (_global->metalRenderer) {
        MetalRenderer_SetHdrMode(_global->metalRenderer, hdr);
    }

    if (wantShared) {
        SharedSimAcquire(_global, runKey, &custom, tuning);
        _usesSharedSim = YES;
    } else {
        _global->flurry = CreatePresetFlurries(_global, runKey, &custom);
    }
}

- (void)handleSettingsChanged:(NSNotification *)note
{
    [self reloadSimulationFromDefaults];
    // Capture is shared by every animating view; one save restarts it once.
    AudioCaptureRestartForSave(note);
    [self syncLayerSizeAndHeadroom];
}

- (void)handlePowerStateChanged:(NSNotification *)note
{
    (void)note;
    [self updateDisplayLinkFrameRate];
}

- (void)handleScreenParamsChanged:(NSNotification *)note
{
    (void)note;
    [self syncLayerSizeAndHeadroom];
}

- (float)currentEdrHeadroom
{
    NSScreen *screen = self.window.screen ?: [NSScreen mainScreen];
    if (!screen) return 1.0f;
    CGFloat maxVal = screen.maximumExtendedDynamicRangeColorComponentValue;
    return (maxVal > 1.0) ? (float)maxVal : 1.0f;
}

- (void)syncLayerSizeAndHeadroom
{
    if (!_global || !_global->metalRenderer) return;

    NSRect bounds = self.bounds;
    if (bounds.size.width <= 0.0 || bounds.size.height <= 0.0) return;

    NSSize backing = [self convertSizeToBacking:bounds.size];
    int pxW = (int)llround(backing.width);
    int pxH = (int)llround(backing.height);
    if (pxW <= 0 || pxH <= 0) return;

    _global->sys_glWidth  = (float)pxW;
    _global->sys_glHeight = (float)pxH;

    MetalRenderer_Resize(_global->metalRenderer, pxW, pxH, [self currentEdrHeadroom]);
}

/* updateDisplayLinkFrameRate — throttles to 30 fps on Low Power Mode to save battery,
 * otherwise targets 60–120 Hz to match the display's ProMotion refresh rate. */
- (void)updateDisplayLinkFrameRate
{
    if (!_displayLink) return;
    if ([NSProcessInfo processInfo].isLowPowerModeEnabled) {
        _displayLink.preferredFrameRateRange = CAFrameRateRangeMake(24.0f, 30.0f, 30.0f);
    } else {
        _displayLink.preferredFrameRateRange = CAFrameRateRangeMake(60.0f, 120.0f, 120.0f);
    }
}

- (void)setupDisplayLinkIfNeeded
{
    if (_displayLink || !self.window || !self.isAnimating) return;

    FlurryDisplayLinkProxy *proxy = [FlurryDisplayLinkProxy new];
    proxy.target = self;

    _displayLink = [self displayLinkWithTarget:proxy selector:@selector(onDisplayLink:)];
    [self updateDisplayLinkFrameRate];
    [_displayLink addToRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];
}

- (void)teardownDisplayLink
{
    if (_displayLink) {
        [_displayLink invalidate];
        _displayLink = nil;
    }
}

- (void)viewDidMoveToWindow
{
    [super viewDidMoveToWindow];
    if (self.window) {
        [self ensureRenderer];
        [self syncLayerSizeAndHeadroom];
        [self setupDisplayLinkIfNeeded];
    } else {
        [self teardownDisplayLink];
    }
}

/* The Metal renderer, on first need: when the view joins a window or starts
 * animating. Creating it compiles the classic shaders and builds the smoke texture
 * atlas, which a view that never draws (the Options sheet's) should not pay for. The
 * reload then hands the new renderer the saved preset, its sharing mode and the HDR
 * setting, which init could not. */
- (void)ensureRenderer
{
    if (!_global || _global->metalRenderer) return;
    _global->metalRenderer = MetalRenderer_Create((CAMetalLayer *)self.layer, _global->hdrMode);
    if (!_global->metalRenderer) return;
    MakeTexture(_global);
    [self reloadSimulationFromDefaults];
}

- (void)viewDidChangeBackingProperties
{
    [super viewDidChangeBackingProperties];
    [self syncLayerSizeAndHeadroom];
}

- (void)setFrameSize:(NSSize)newSize
{
    [super setFrameSize:newSize];
    [self syncLayerSizeAndHeadroom];
}

- (void)layout
{
    [super layout];
    [self syncLayerSizeAndHeadroom];
}

/* What a report needs first, at the start of every run: which build, on which macOS,
 * Mac and GPU, showing what (C12.18.2026a, 2026-12-18). Read in Console by filtering for
 * the subsystem com.ljferdinand.modernflurry, or with log show (docs/INSTALL.md); the app
 * window's Copy Diagnostics gathers it too. Default level, so macOS keeps it. Every value
 * is marked public, since none of them is personal: os_log would otherwise hide the
 * strings as <private>. The system-audio tap logs its own start (AudioTap). */
static os_log_t FlurryRunLog(void)
{
    static os_log_t log = os_log_create("com.ljferdinand.modernflurry", "Run");
    return log;
}

- (void)logRunStart
{
    ScreenSaverDefaults *defaults = GetFlurryDefaults();
    NSString *presetStr = [defaults stringForKey:kFlurryPrefPreset] ?: @"classic";
    char runKeyBuf[64];
    const char *runKey = FlurryModern::HolidayRunKeyForDate([presetStr UTF8String], _holidayDate,
                                                            runKeyBuf, sizeof(runKeyBuf));
    char model[64] = "model not read";
    size_t modelLen = sizeof(model);
    if (sysctlbyname("hw.model", model, &modelLen, NULL, 0) != 0) strlcpy(model, "model not read", sizeof(model));
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    NSScreen *screen = self.window.screen ?: NSScreen.mainScreen;
    const NSSize size = self.bounds.size;

    os_log_t log = FlurryRunLog();
    os_log(log, "start: ModernFlurry %{public}s on macOS %{public}@, %{public}s%{public}s",
           FLURRY_BUILD_LABEL, NSProcessInfo.processInfo.operatingSystemVersionString, model,
           self.isPreview ? " (preview)" : "");
    os_log(log, "gpu: %{public}@; view %.0f x %.0f pt at %.0fx; EDR headroom %.2f now, %.2f possible",
           device.name ?: @"none", size.width, size.height, screen.backingScaleFactor,
           screen.maximumExtendedDynamicRangeColorComponentValue,
           screen.maximumPotentialExtendedDynamicRangeColorComponentValue);
    os_log(log, "preset %{public}@, running as %{public}s; multi-monitor %{public}@; HDR %{public}@",
           presetStr, runKey, [defaults stringForKey:kFlurryPrefMultiMon] ?: @"default",
           [defaults stringForKey:kFlurryPrefHdrMode] ?: @"default");
}

- (void)startAnimation
{
    [super startAnimation];
    /* A run's Holiday date is read when it starts and held to its end. A view the
     * extension keeps between activations still has the last run's date, so read it
     * again here, and reload if it changed and the renderer already exists: a new phase,
     * or a new advent star. A new renderer reloads by itself, with the date just read
     * (ensureRenderer). */
    const int date = FlurryModern::HolidayDateNow();
    const BOOL dateChanged = (date != _holidayDate);
    _holidayDate = date;
    const BOOL hadRenderer = (_global && _global->metalRenderer);
    [self ensureRenderer];
    if (dateChanged && hadRenderer) [self reloadSimulationFromDefaults];
    if (_global) {
        _global->hasOldFrameTime = 0;
    }
    [self syncLayerSizeAndHeadroom];
    [self setupDisplayLinkIfNeeded];
    [self acquireAudio];
    [self logRunStart];
}

- (void)stopAnimation
{
    [self releaseAudio];
    [self teardownDisplayLink];
    [super stopAnimation];
}

// This view's share of the process-wide capture (see AudioCaptureAcquire). Idempotent.
- (void)acquireAudio
{
    if (_holdsAudio) return;
    _holdsAudio = YES;
    AudioCaptureAcquire();
}

- (void)releaseAudio
{
    if (!_holdsAudio) return;
    _holdsAudio = NO;
    AudioCaptureRelease();
}

/* renderFrameFromDisplayLink: — primary frame callback, fired by CADisplayLink.
 * Timestamps the tick so animateOneFrame can detect when the display link is running. */
- (void)renderFrameFromDisplayLink:(CADisplayLink *)link
{
    (void)link;
    _lastDisplayLinkTick = currentTime();
    [self renderSingleFrame];
}

/* animateOneFrame — ScreenSaverView's NSTimer-based fallback callback.
 * Skips the render if the display link fired recently (within 250 ms) to avoid
 * double-rendering at startup before the display link is set up. */
- (void)animateOneFrame
{
    // If CADisplayLink is actively driving frames, skip redundant NSTimer tick
    if (_displayLink && (currentTime() - _lastDisplayLinkTick) < 0.25) {
        return;
    }
    [self renderSingleFrame];
}

/* computeSpanProjectionOffset — computes the view's position within the unified
 * multi-display virtual canvas for MULTIMON_SPAN mode.
 * In Span mode the simulation runs in the coordinate space of the union of all
 * screens, and each display renders only its own sub-rectangle via a viewport offset.
 * Falls through to full-screen values in Separate / Mirror mode or on a single display. */
- (void)computeSpanProjectionOffsetX:(float *)outOffX
                             offsetY:(float *)outOffY
                               projW:(float *)outProjW
                               projH:(float *)outProjH
                           simViewW:(float *)outSimW
                           simViewH:(float *)outSimH
{
    float pxW = _global->sys_glWidth;
    float pxH = _global->sys_glHeight;

    if (!self.isPreview && _global->multiMonMode == MULTIMON_SPAN && [NSScreen screens].count > 1 && self.window.screen) {
        NSRect unionRect = NSZeroRect;
        for (NSScreen *s in [NSScreen screens]) {
            unionRect = NSUnionRect(unionRect, s.frame);
        }
        NSRect myRect = self.window.screen.frame;
        if (unionRect.size.width > 0.0 && unionRect.size.height > 0.0 &&
            myRect.size.width > 0.0 && myRect.size.height > 0.0)
        {
            *outOffX  = (float)(myRect.origin.x - unionRect.origin.x);
            *outOffY  = (float)(myRect.origin.y - unionRect.origin.y);
            *outProjW = (float)myRect.size.width;
            *outProjH = (float)myRect.size.height;
            *outSimW  = (float)unionRect.size.width;
            *outSimH  = (float)unionRect.size.height;
            return;
        }
    }

    *outOffX  = 0.0f;
    *outOffY  = 0.0f;
    *outProjW = pxW;
    *outProjH = pxH;
    *outSimW  = pxW;
    *outSimH  = pxH;
}

/* stepAndCaptureSharedModern — Span and Mirror with a modern preset. Steps the
 * simulation the displays share and hands this display its frame, through a
 * projection of its own:
 *   Span:   the simulation covers the union of all screens, centred on the union's
 *           centre, and this display shows its own rectangle of it; a roaming preset
 *           draws through a window around the figure instead, so it roams across the
 *           seams (SpanWindowFor, C12.19.2026b, 2026-12-19);
 *   Mirror: the simulation covers every display at the main screen's scale (each
 *           display's shorter side taken to the main screen's), and each display shows
 *           its own centre of it, scaled by the ratio of shorter sides, never stretched,
 *           and roams by its own shape (C12.19.2026b, 2026-12-19, as Windows does).
 * World units are points times the main screen's backing scale: on a Retina main
 * screen that is the panel's pixels, the units the presets were tuned in (Separate
 * steps in drawable pixels), and every display shows particles at one physical size. */
- (void)stepAndCaptureSharedModern:(double)now audio:(const AudioReactiveFrame &)af
{
    NSArray<NSScreen *> *screens = [NSScreen screens];
    NSScreen *mine = self.window.screen ?: [NSScreen mainScreen];
    if (!mine || screens.count == 0) return;

    const CGFloat unit = (screens[0].backingScaleFactor > 0.0) ? screens[0].backingScaleFactor : 1.0;
    const BOOL span = (_global->multiMonMode == MULTIMON_SPAN);
    NSRect me = mine.frame;
    if (me.size.width <= 0.0 || me.size.height <= 0.0) return;
    const float vw = (float)(me.size.width * unit);
    const float vh = (float)(me.size.height * unit);

    NSRect sim = NSZeroRect;          // Span: the union of the screens
    float simW = 0.0f, simH = 0.0f;
    float mirrorShort = 0.0f;         // Mirror: the main screen's shorter side, in world units
    if (span) {
        for (NSScreen *s in screens) sim = NSUnionRect(sim, s.frame);
        simW = (float)(sim.size.width * unit);
        simH = (float)(sim.size.height * unit);
    } else {
        /* Mirror on displays of different shapes (C12.19.2026b, 2026-12-19; Windows since
         * 0ededa4). The one simulation steps at a size that covers every display, each
         * measured with its shorter side taken to the main screen's, so every display is
         * filled with the same flurry and a narrower one sees less of the sides. It used to
         * step at the main screen's size, so a wider display beside it showed the curtains
         * and Holiday ending short of its edges. Displays all of one shape step as before. */
        const NSRect mainFrame = screens[0].frame;   // the main screen, the one with the menu bar
        mirrorShort = (float)(MIN(mainFrame.size.width, mainFrame.size.height) * unit);
        CGFloat coverW = 0.0, coverH = 0.0;
        for (NSScreen *s in screens) {
            const CGFloat sw = s.frame.size.width * unit, sh = s.frame.size.height * unit;
            if (sw <= 0.0 || sh <= 0.0) continue;
            const CGFloat k = (CGFloat)mirrorShort / MIN(sw, sh);
            coverW = MAX(coverW, sw * k);
            coverH = MAX(coverH, sh * k);
        }
        simW = (float)llround(coverW);   // whole world units, as Step takes them
        simH = (float)llround(coverH);
    }
    if (simW <= 0.0f || simH <= 0.0f || (!span && mirrorShort <= 0.0f)) return;

    // Column-major, clip.w = 1, the same depth range as BuildModernOrthoProjection.
    float proj[16] = { 0.0f };
    float roamView[2] = { 0.0f, 0.0f };   // Mirror: the part of the simulation this display shows
    ModernSpanWindow window = { 0.0f, 0.0f, vw, vh, 0.0f };   // Span: this display's place in the union
    if (span) {
        const float cx = (float)((NSMidX(me) - NSMidX(sim)) * unit);   // this display's centre in the union
        const float cy = (float)((NSMidY(me) - NSMidY(sim)) * unit);   // (screen y is up, as world y)
        proj[0]  = 2.0f / vw;
        proj[5]  = 2.0f / vh;
        proj[12] = -2.0f * cx / vw;
        proj[13] = -2.0f * cy / vh;
        window.cx = cx;
        window.cy = cy;
        window.pxPerUnit = _global->sys_glWidth / vw;   // the drawable's pixels per world unit
    } else {
        const float k = fminf(vw, vh) / mirrorShort;
        proj[0]  = 2.0f * k / vw;
        proj[5]  = 2.0f * k / vh;
        roamView[0] = vw / k;
        roamView[1] = vh / k;
    }
    proj[10] = -1.0f / (8.0f * fminf(simW, simH));
    proj[14] = 0.5f;
    proj[15] = 1.0f;

    /* Mirror keeps the main screen's scale (Step's worldRadiusOverride): with portrait and
     * landscape displays mixed, the covering size's shorter side is longer than any display's.
     * Span's union is one surface, at its own scale, and a roaming preset in it is drawn
     * through this display's window (SpanWindowFor). */
    SharedModernStepAndCapture(_global->metalRenderer, now, af,
                               (uint32_t)lroundf(simW), (uint32_t)lroundf(simH),
                               span ? 0.0f : 0.5f * mirrorShort, proj, span ? nullptr : roamView,
                               span ? &window : nullptr);
}

/* renderSingleFrame — the core per-frame entry point called by both renderFrameFromDisplayLink:
 * and animateOneFrame.
 *
 * Frame structure:
 *   1. Sync CAMetalLayer size and EDR headroom to the current view bounds.
 *   2. Compute fade alpha and brightness from the elapsed delta time.
 *      alpha controls how opaque the fade-black quad is (trail persistence):
 *        - large dt → large alpha → more trail fade per frame → shorter tails.
 *        - capped at 0.25 so the trail never disappears in a single frame.
 *      brite scales the smoke brightness: larger dt → brighter quads to compensate
 *        for the stronger fade, keeping perceived luminance constant across frame rates.
 *   3. Call MetalRenderer_BeginFrame (clears the drawable and sets up the trail fade pass).
 *   4. Update + draw the flurry simulation (private or shared depending on multiMonMode).
 *   5. Call MetalRenderer_EndFrame to present the drawable.
 */
- (void)renderSingleFrame
{
    if (!_global || !_global->metalRenderer) return;

    [self syncLayerSizeAndHeadroom];
    if (_global->sys_glWidth <= 0.0f || _global->sys_glHeight <= 0.0f) return;

    double now = currentTime();
    float alpha = 1.0f;
    double brite = 0.0;
    /* Read once per frame, before the paths split, so the classic and modern
     * renderers, and every classic layer, step with the same audio. */
    AudioReactiveFrame af = GetAudioReactiveFrameMac();
    /* Real elapsed time, clamped like the classic path's; zero on the first
     * frame. The modern pass builds its clock from this, so a fixed step would
     * make it run fast at 120 Hz and slow at Low Power Mode's 30 fps. */
    double frameDt = 0.0;

    if (!_global->hasOldFrameTime) {
        alpha = 1.0f;  // first frame: fade the texture fully clear
        _global->hasOldFrameTime = 1;
    } else {
        // The classic trail fade and brightness, shared with Windows (FlurryClassicPresets.h).
        const ClassicFrameFade fade = ClassicFadeForFrame(now - _global->oldFrameTime, af);
        frameDt = fade.dt;
        alpha   = fade.alpha;
        brite   = fade.brite;
    }
    _global->oldFrameTime = now;

    float offX, offY, projW, projH, simW, simH;
    [self computeSpanProjectionOffsetX:&offX offsetY:&offY projW:&projW projH:&projH simViewW:&simW simViewH:&simH];

    /* The whole audio frame: the shared simulation applies "only while capture is
     * live" itself, so a preset can use any band, not just bass and treble.
     * In Span and Mirror the frame comes from the simulation the displays share. */
    if (_usesSharedSim && MetalRenderer_IsModernPreset(_global->metalRenderer)) {
        [self stepAndCaptureSharedModern:now audio:af];
    }
    if (MetalRenderer_RenderModernFrame(_global->metalRenderer, (float)frameDt, &af,
                                        [self currentEdrHeadroom])) {
        return;
    }

    if (!MetalRenderer_BeginFrame(_global->metalRenderer, alpha, offX, offY, projW, projH)) {
        return;
    }

    if (_usesSharedSim) {
        SharedSimStepAndDraw(_global, now, brite, simW, simH, af);
    } else if (_global->flurry) {
        UpdateFlurryList(_global, _global->flurry, af);
        for (const flurry_info_t *f = _global->flurry; f; f = f->next) {
            DrawSmoke_Scalar(_global, f, f->s, (float)(brite * f->briteFactor), simW, simH);
        }
    }

    MetalRenderer_EndFrame(_global->metalRenderer, [self currentEdrHeadroom]);
}

/* ── Native programmatic Configure Sheet (no .xib required) ──────────────────
 * The configure sheet is built entirely in code (no .xib or Storyboard).  That began
 * because the old .saver bundle could not reliably load resources through its host,
 * legacyScreenSaver.appex, and it keeps the extension free of nib resources.  Controls
 * are placed with explicit frames (NSMakeRect), not layout anchors.
 * Changes are applied to ScreenSaverDefaults immediately (live preview) and a
 * kFlurrySettingsNotif is posted so other running instances also reload.
 */
- (BOOL)hasConfigureSheet
{
    return YES;
}

// The modern preset selected in the Preset menu, as its position in kModernPresets, or -1.
- (NSInteger)selectedModernIndex
{
    const NSInteger i = _presetPopup.indexOfSelectedItem - kClassicPresetCount;
    return (i >= 0 && i < FlurryModern::kModernPresetCount) ? i : -1;
}

/* Puts what the four sliders show back where it came from, a modern preset's values or
 * the Custom preset's, before they show something else or are saved. */
- (void)captureShownParameters
{
    if (_shownModernIndex >= 0) {
        NSString *key = [NSString stringWithUTF8String:FlurryModern::kModernPresets[_shownModernIndex].storageKey];
        _modernTunings[key] = @[ @(_customStreamsSlider.doubleValue), @(_customThicknessSlider.doubleValue),
                                 @(_customSpeedSlider.doubleValue),   @(_customBrightnessSlider.doubleValue) ];
    } else if (_customShown) {
        _customCache.colorMode  = (ColorModes)_customColorPopup.indexOfSelectedItem;
        _customCache.streams    = (int)llround(_customStreamsSlider.doubleValue);
        _customCache.thickness  = ThicknessFromSlider(_customThicknessSlider.doubleValue);
        _customCache.rotSpeed   = (float)_customSpeedSlider.doubleValue;
        _customCache.brightness = _customBrightnessSlider.doubleValue;
    }
}

/* Points the parameters group at the selected preset. A modern preset shows its own
 * four parameters, labels and ranges from FlurryModernTuning.h, the same table Windows
 * reads; any classic preset shows the Custom preset's, live only for Custom itself. */
- (void)showParametersForSelection
{
    [self captureShownParameters];
    NSSlider *sliders[4] = { _customStreamsSlider, _customThicknessSlider, _customSpeedSlider, _customBrightnessSlider };
    const NSInteger m = [self selectedModernIndex];
    if (m >= 0) {
        const FlurryModern::ModernTuningSpec &spec = FlurryModern::GetModernTuningSpec(FlurryModern::kModernPresets[m].id);
        float values[FlurryModern::kModernTuningSlots];
        ReadModernTuning(_modernTunings, (int)m, values);
        for (int i = 0; i < FlurryModern::kModernTuningSlots; ++i) {
            sliders[i].minValue    = spec.slots[i].minValue;   // the range first, so the value is not clamped to the old one
            sliders[i].maxValue    = spec.slots[i].maxValue;
            sliders[i].doubleValue = values[i];
        }
        _customSectionLabel.stringValue = [NSString stringWithFormat:@"%s Parameters", FlurryModern::ModernPresetMenuName(m, _sheetHolidayPhase)];
        _customSlot0Label.stringValue   = [NSString stringWithFormat:@"%s:", spec.slots[0].label];
        _customSlot1Label.stringValue   = [NSString stringWithFormat:@"%s:", spec.slots[1].label];
        _shownModernIndex = m;
        _customShown      = NO;
    } else {
        // The Custom preset's own ranges, as the sheet builds them.
        _customStreamsSlider.minValue    = 1;    _customStreamsSlider.maxValue    = MAX_SPARKS;
        _customThicknessSlider.minValue  = 0.0;  _customThicknessSlider.maxValue  = 1.0;
        _customSpeedSlider.minValue      = 0.0;  _customSpeedSlider.maxValue      = 4.0;
        _customBrightnessSlider.minValue = 0.2;  _customBrightnessSlider.maxValue = 2.5;
        [_customColorPopup selectItemAtIndex:(NSInteger)_customCache.colorMode];
        _customStreamsSlider.doubleValue    = (double)_customCache.streams;
        _customThicknessSlider.doubleValue  = SliderFromThickness(_customCache.thickness);
        _customSpeedSlider.doubleValue      = (double)_customCache.rotSpeed;
        _customBrightnessSlider.doubleValue = _customCache.brightness;
        _customSectionLabel.stringValue = @"Custom Preset Parameters";
        _customSlot0Label.stringValue   = @"Streams:";
        _customSlot1Label.stringValue   = @"Thickness:";
        _shownModernIndex = -1;
        _customShown      = YES;
    }
    [self updateCustomControlsEnabled];
    [self updateCustomValueLabels];
}

- (void)updateCustomValueLabels
{
    if (_shownModernIndex >= 0) {
        // A modern preset's parameters, each in the format its table gives.
        const FlurryModern::ModernTuningSpec &spec =
            FlurryModern::GetModernTuningSpec(FlurryModern::kModernPresets[_shownModernIndex].id);
        NSSlider    *sliders[4] = { _customStreamsSlider, _customThicknessSlider, _customSpeedSlider, _customBrightnessSlider };
        NSTextField *labels[4]  = { _customStreamsValue, _customThicknessValue, _customSpeedValue, _customBrightnessValue };
        for (int i = 0; i < FlurryModern::kModernTuningSlots; ++i) {
            char text[32];
            snprintf(text, sizeof(text), spec.slots[i].format, sliders[i].doubleValue);
            labels[i].stringValue = [NSString stringWithUTF8String:text];
        }
    } else {
        int streams = (int)llround(_customStreamsSlider.doubleValue);
        float thick = ThicknessFromSlider(_customThicknessSlider.doubleValue);
        double speed = _customSpeedSlider.doubleValue;
        double brite = _customBrightnessSlider.doubleValue;

        _customStreamsValue.stringValue    = [NSString stringWithFormat:@"%d", streams];
        _customThicknessValue.stringValue  = [NSString stringWithFormat:@"%.0f", thick];
        _customSpeedValue.stringValue      = [NSString stringWithFormat:@"%.2fx", speed];
        _customBrightnessValue.stringValue = [NSString stringWithFormat:@"%.2fx", brite];
    }
    if (_audioGainSlider && _audioGainValue) {
        _audioGainValue.stringValue = [NSString stringWithFormat:@"%.2fx", _audioGainSlider.doubleValue];
    }
}

- (void)updateCustomControlsEnabled
{
    const BOOL isCustom = (_presetPopup.indexOfSelectedItem == kClassicCustomPresetIndex);
    const BOOL isModern = ([self selectedModernIndex] >= 0);
    const BOOL live     = isCustom || isModern;   // the sliders are this preset's own
    _customColorPopup.enabled       = isCustom;   // a modern preset's colours are its design
    _customStreamsSlider.enabled    = live;
    _customThicknessSlider.enabled  = live;
    _customSpeedSlider.enabled      = live;
    _customBrightnessSlider.enabled = live;
    _resetCustomBtn.enabled         = live;
}

- (void)updateAudioControlsEnabled
{
    BOOL active = (_audioPopup.indexOfSelectedItem > 0);
    _audioGainSlider.enabled = active;
}

/* Audio Input with the microphone refused: macOS remembers the refusal and never asks
 * again, and capture just stays silent (AudioReactiveMac.mm, the Denied and Restricted
 * cases), so the sheet says so and where to change it. Read in this process, which is
 * the screen saver extension's own, so it is the extension's permission. */
- (void)updateMicDeniedNote
{
    const BOOL input = (_audioPopup.indexOfSelectedItem == 1);
    const AVAuthorizationStatus s = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
    _micDeniedLabel.hidden = !(input && (s == AVAuthorizationStatusDenied || s == AVAuthorizationStatusRestricted));
}

- (void)audioPopupChanged:(id)sender
{
    (void)sender;
    [self updateAudioControlsEnabled];
    [self updateMicDeniedNote];
}

- (void)presetPopupChanged:(id)sender
{
    (void)sender;
    _presetChosen = YES;
    [self showParametersForSelection];
}

- (void)customSliderChanged:(id)sender
{
    // A modern preset's stepped parameters (Blooms, Symmetry) snap as the slider moves.
    if (_shownModernIndex >= 0) {
        NSSlider *sliders[4] = { _customStreamsSlider, _customThicknessSlider, _customSpeedSlider, _customBrightnessSlider };
        const FlurryModern::ModernTuningSpec &spec =
            FlurryModern::GetModernTuningSpec(FlurryModern::kModernPresets[_shownModernIndex].id);
        for (int i = 0; i < FlurryModern::kModernTuningSlots; ++i) {
            if (sender == sliders[i] && spec.slots[i].step > 0.0f) {
                sliders[i].doubleValue = FlurryModern::SnapTuningValue(spec.slots[i], (float)sliders[i].doubleValue);
            }
        }
    }
    [self updateCustomValueLabels];
}

- (void)resetCustomDefaults:(id)sender
{
    (void)sender;
    if (_shownModernIndex >= 0) {
        // The modern preset as designed.
        NSSlider *sliders[4] = { _customStreamsSlider, _customThicknessSlider, _customSpeedSlider, _customBrightnessSlider };
        const FlurryModern::ModernTuningSpec &spec =
            FlurryModern::GetModernTuningSpec(FlurryModern::kModernPresets[_shownModernIndex].id);
        for (int i = 0; i < FlurryModern::kModernTuningSlots; ++i) sliders[i].doubleValue = spec.slots[i].defaultValue;
        [self updateCustomValueLabels];
        return;
    }
    const ClassicCustomPreset defaults = ClassicCustomPresetDefaults();
    [_customColorPopup selectItemAtIndex:(NSInteger)defaults.colorMode];
    _customStreamsSlider.doubleValue    = (double)defaults.streams;
    _customThicknessSlider.doubleValue  = SliderFromThickness(defaults.thickness);
    _customSpeedSlider.doubleValue      = (double)defaults.rotSpeed;
    _customBrightnessSlider.doubleValue = defaults.brightness;
    [self updateCustomValueLabels];
}

- (NSWindow *)configureSheet
{

    if (!_configSheet) {
        NSRect panelRect = NSMakeRect(0, 0, 440, 534);   // 22 taller than before, for the microphone note
        _configSheet = [[NSWindow alloc] initWithContentRect:panelRect
                                                   styleMask:NSWindowStyleMaskTitled
                                                     backing:NSBackingStoreBuffered
                                                       defer:NO];
        _configSheet.title = @"ModernFlurry Options";
        _configSheet.releasedWhenClosed = NO;
        _configSheet.restorable = NO;

        NSView *content = _configSheet.contentView;

        auto makeLabel = ^NSTextField *(NSString *text, NSRect frame, NSTextAlignment align) {
            NSTextField *lbl = [NSTextField labelWithString:text];
            lbl.frame = frame;
            lbl.alignment = align;
            [content addSubview:lbl];
            return lbl;
        };

        // ── General settings ──
        makeLabel(@"Preset:",        NSMakeRect(16, 494, 110, 20), NSTextAlignmentRight);
        _presetPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(134, 490, 286, 26) pullsDown:NO];
        for (int i = 0; i < kClassicPresetCount; ++i) {
            [_presetPopup addItemWithTitle:[NSString stringWithUTF8String:kClassicPresets[i].displayName]];
        }
        for (int i = 0; i < FlurryModern::kModernPresetCount; ++i) {
            [_presetPopup addItemWithTitle:[NSString stringWithUTF8String:FlurryModern::kModernPresets[i].displayName]];
        }
        _presetPopup.target = self;
        _presetPopup.action = @selector(presetPopupChanged:);
        [content addSubview:_presetPopup];

        makeLabel(@"Multi-Monitor:", NSMakeRect(16, 458, 110, 20), NSTextAlignmentRight);
        _multiMonPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(134, 454, 286, 26) pullsDown:NO];
        [_multiMonPopup addItemsWithTitles:@[
            @"Span across all monitors",
            @"Same flurry on each monitor",
            @"Separate flurry on each monitor"
        ]];
        [content addSubview:_multiMonPopup];

        makeLabel(@"HDR / EDR:",     NSMakeRect(16, 422, 110, 20), NSTextAlignmentRight);
        _hdrPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(134, 418, 286, 26) pullsDown:NO];
        [_hdrPopup addItemsWithTitles:@[
            @"Auto (Match Display EDR)",
            @"Auto - Vivid Glow",
            @"Off (SDR)"
        ]];
        [content addSubview:_hdrPopup];

        makeLabel(@"Audio Reactivity:", NSMakeRect(16, 386, 110, 20), NSTextAlignmentRight);
        _audioPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(134, 382, 286, 26) pullsDown:NO];
        [_audioPopup addItemsWithTitles:@[
            @"Off",
            @"Audio Input (Mic / Loopback Device)",
            @"System Audio"
        ]];
        _audioPopup.target = self;
        _audioPopup.action = @selector(audioPopupChanged:);
        [content addSubview:_audioPopup];

        makeLabel(@"Sensitivity:",   NSMakeRect(16, 350, 110, 20), NSTextAlignmentRight);
        _audioGainSlider = [NSSlider sliderWithValue:1.0 minValue:0.25 maxValue:2.5 target:self action:@selector(customSliderChanged:)];
        _audioGainSlider.frame = NSMakeRect(134, 349, 224, 22);
        _audioGainSlider.continuous = YES;
        [content addSubview:_audioGainSlider];
        _audioGainValue = makeLabel(@"1.00x", NSMakeRect(364, 350, 56, 20), NSTextAlignmentRight);

        // The microphone note, in the strip under Sensitivity (updateMicDeniedNote).
        _micDeniedLabel = makeLabel(@"Microphone access is off. Turn it on in Privacy & Security.",
                                    NSMakeRect(134, 320, 286, 16), NSTextAlignmentLeft);
        _micDeniedLabel.font = [NSFont systemFontOfSize:[NSFont smallSystemFontSize]];
        _micDeniedLabel.textColor = NSColor.systemOrangeColor;
        _micDeniedLabel.hidden = YES;

        // ── Divider + Custom Preset section ──
        NSBox *sep = [[NSBox alloc] initWithFrame:NSMakeRect(20, 312, 400, 1)];
        sep.boxType = NSBoxSeparator;
        [content addSubview:sep];

        _customSectionLabel = makeLabel(@"Custom Preset Parameters", NSMakeRect(20, 286, 400, 18), NSTextAlignmentLeft);
        _customSectionLabel.font = [NSFont boldSystemFontOfSize:[NSFont smallSystemFontSize]];

        makeLabel(@"Color Mode:",    NSMakeRect(16, 252, 110, 20), NSTextAlignmentRight);
        _customColorPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(134, 248, 286, 26) pullsDown:NO];
        for (int i = 0; i < kClassicColorModeCount; ++i) {
            [_customColorPopup addItemWithTitle:[NSString stringWithUTF8String:kClassicColorModeNames[i]]];
        }
        [content addSubview:_customColorPopup];

        _customSlot0Label = makeLabel(@"Streams:",   NSMakeRect(16, 216, 110, 20), NSTextAlignmentRight);
        _customStreamsSlider = [NSSlider sliderWithValue:5 minValue:1 maxValue:MAX_SPARKS target:self action:@selector(customSliderChanged:)];
        _customStreamsSlider.frame = NSMakeRect(134, 215, 224, 22);
        _customStreamsSlider.continuous = YES;
        [content addSubview:_customStreamsSlider];
        _customStreamsValue = makeLabel(@"5", NSMakeRect(364, 216, 56, 20), NSTextAlignmentRight);

        _customSlot1Label = makeLabel(@"Thickness:", NSMakeRect(16, 180, 110, 20), NSTextAlignmentRight);
        _customThicknessSlider = [NSSlider sliderWithValue:1.0 minValue:0.0 maxValue:1.0 target:self action:@selector(customSliderChanged:)];
        _customThicknessSlider.frame = NSMakeRect(134, 179, 224, 22);
        _customThicknessSlider.continuous = YES;
        [content addSubview:_customThicknessSlider];
        _customThicknessValue = makeLabel(@"10000", NSMakeRect(364, 180, 56, 20), NSTextAlignmentRight);

        makeLabel(@"Speed:",         NSMakeRect(16, 144, 110, 20), NSTextAlignmentRight);
        _customSpeedSlider = [NSSlider sliderWithValue:1.0 minValue:0.0 maxValue:4.0 target:self action:@selector(customSliderChanged:)];
        _customSpeedSlider.frame = NSMakeRect(134, 143, 224, 22);
        _customSpeedSlider.continuous = YES;
        [content addSubview:_customSpeedSlider];
        _customSpeedValue = makeLabel(@"1.00x", NSMakeRect(364, 144, 56, 20), NSTextAlignmentRight);

        makeLabel(@"Brightness:",    NSMakeRect(16, 108, 110, 20), NSTextAlignmentRight);
        _customBrightnessSlider = [NSSlider sliderWithValue:1.0 minValue:0.2 maxValue:2.5 target:self action:@selector(customSliderChanged:)];
        _customBrightnessSlider.frame = NSMakeRect(134, 107, 224, 22);
        _customBrightnessSlider.continuous = YES;
        [content addSubview:_customBrightnessSlider];
        _customBrightnessValue = makeLabel(@"1.00x", NSMakeRect(364, 108, 56, 20), NSTextAlignmentRight);

        // ── Custom Preset Action Row ──
        _resetCustomBtn = [NSButton buttonWithTitle:@"Reset" target:self action:@selector(resetCustomDefaults:)];
        _resetCustomBtn.frame = NSMakeRect(10, 58, 72, 28);
        [content addSubview:_resetCustomBtn];

        _importCustomBtn = [NSButton buttonWithTitle:@"Import from Clipboard" target:self action:@selector(importCustomPreset:)];
        _importCustomBtn.frame = NSMakeRect(88, 58, 162, 28);
        [content addSubview:_importCustomBtn];

        _exportCustomBtn = [NSButton buttonWithTitle:@"Copy to Clipboard" target:self action:@selector(exportCustomPreset:)];
        _exportCustomBtn.frame = NSMakeRect(256, 58, 150, 28);
        [content addSubview:_exportCustomBtn];

        // ── Sheet Footer Buttons ──
        NSButton *cancelBtn = [NSButton buttonWithTitle:@"Cancel" target:self action:@selector(cancelConfigureSheet:)];
        cancelBtn.frame = NSMakeRect(252, 18, 80, 32);
        cancelBtn.keyEquivalent = @"\033";
        [content addSubview:cancelBtn];

        NSButton *okBtn = [NSButton buttonWithTitle:@"OK" target:self action:@selector(saveConfigureSheet:)];
        okBtn.frame = NSMakeRect(340, 18, 80, 32);
        okBtn.keyEquivalent = @"\r";
        [content addSubview:okBtn];

        NSTextField *buildLabel = makeLabel([NSString stringWithUTF8String:FLURRY_BUILD_LABEL], NSMakeRect(20, 26, 220, 16), NSTextAlignmentLeft);
        buildLabel.font = [NSFont monospacedDigitSystemFontOfSize:10.0 weight:NSFontWeightRegular];
        buildLabel.textColor = [NSColor secondaryLabelColor];
    }

    // Populate current selections from ScreenSaverDefaults. The saved key matches ignoring
    // case, as every preset key does.
    ScreenSaverDefaults *d = GetFlurryDefaults();
    NSMutableArray<NSString *> *presetKeys = AllPresetKeys();
    NSString *savedPreset = [d stringForKey:kFlurryPrefPreset] ?: @"classic";
    NSUInteger pIdx = NSNotFound;
    for (NSUInteger i = 0; i < presetKeys.count; ++i) {
        if ([presetKeys[i] caseInsensitiveCompare:savedPreset] == NSOrderedSame) { pIdx = i; break; }
    }
    /* Holiday is listed Dec 1 through Jan 1 (FlurryHoliday.h). Out of season its item is
     * hidden, not removed, so every other item keeps its position. A saved Holiday then
     * runs Classic, so the menu shows Classic, and OK leaves the saved key alone unless
     * a preset is chosen (_presetChosen). On Dec 31 and Jan 1, while the fireworks run,
     * the item reads Happy New Year (HolidayMenuName); the title is set each time, like
     * hidden, and only the label changes. */
    _sheetHolidayPhase = FlurryModern::HolidayPhaseNow();   // held until the sheet is next opened
    const FlurryModern::HolidayPhase holidayPhase = _sheetHolidayPhase;
    const BOOL holidayListed = FlurryModern::HolidayListed(holidayPhase);
    const NSInteger holidayItem = kClassicPresetCount + FlurryModern::kHolidayModernIndex;
    [_presetPopup itemAtIndex:holidayItem].hidden = !holidayListed;
    [_presetPopup itemAtIndex:holidayItem].title =
        [NSString stringWithUTF8String:FlurryModern::HolidayMenuName(holidayPhase)];
    if (!holidayListed && pIdx == (NSUInteger)holidayItem) pIdx = NSNotFound;   // Classic, which is what runs
    [_presetPopup selectItemAtIndex:(pIdx == NSNotFound ? 0 : (NSInteger)pIdx)];
    _presetChosen = NO;

    MultiMonMode mMode = ParseMultiMonMode([d stringForKey:kFlurryPrefMultiMon]);
    [_multiMonPopup selectItemAtIndex:(NSInteger)mMode];

    HdrMode hMode = ParseHdrMode([d stringForKey:kFlurryPrefHdrMode]);
    [_hdrPopup selectItemAtIndex:(NSInteger)hMode];

    // The Custom preset's values and every modern preset's, held until OK or Cancel.
    _customCache      = ReadCustomPresetConfig(d);
    _modernTunings    = [([d dictionaryForKey:kFlurryPrefModernTuning] ?: @{}) mutableCopy];
    _shownModernIndex = -1;
    _customShown      = NO;

    NSInteger aMode = [d integerForKey:kFlurryPrefAudioMode];
    NSInteger aIdx = 0;
    if (aMode == MAC_AUDIO_SOURCE_INPUT) aIdx = 1;
    else if (aMode == MAC_AUDIO_SOURCE_LOOPBACK) aIdx = 2;
    [_audioPopup selectItemAtIndex:aIdx];
    double aGain = [d doubleForKey:kFlurryPrefAudioGain];
    if (aGain < 0.25) aGain = 0.25;
    if (aGain > 2.50) aGain = 2.50;
    _audioGainSlider.doubleValue = aGain;

    [self showParametersForSelection];   // the parameters group, for the saved preset
    [self updateAudioControlsEnabled];
    [self updateMicDeniedNote];

    return _configSheet;
}

/* importCustomPreset: / exportCustomPreset:
 * NSSavePanel / NSOpenPanel were blocked inside legacyScreenSaver.appex, the old
 * host (PowerBox XPC is not permitted for app-extension processes).  We use the
 * clipboard instead:
 *   Export → serialize current UI controls to JSON → copy to NSPasteboard.
 *   Import → read NSPasteboard → parse JSON → apply values to UI controls.
 * The user is expected to paste the exported JSON into a text file for archiving,
 * and paste it back when restoring.
 *
 * Either kind of preset travels this way (PresetIO.h): the Custom preset's values, or a
 * modern preset's four panel values with the preset's key. Import tries the modern kind
 * first, selects that preset and shows its values; otherwise it reads a Custom preset.
 * Export writes whichever the sliders are showing. */
- (void)flashImportTitle:(NSString *)title
{
    _importCustomBtn.title = title;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(2 * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{ self->_importCustomBtn.title = @"Import from Clipboard"; });
}

- (void)importCustomPreset:(id)sender
{
    (void)sender;
    NSString *jsonStr = [[NSPasteboard generalPasteboard] stringForType:NSPasteboardTypeString];
    if (!jsonStr || jsonStr.length == 0) {
        [self flashImportTitle:@"Nothing on clipboard"];
        return;
    }
    std::string err;

    FlurryModernPresetData modern;
    if (FlurryModernPresetFromJson(jsonStr.UTF8String, modern, err)) {
        const int m = FlurryModern::ModernPresetIndexForKey(modern.presetKey.c_str());
        const NSInteger item = (NSInteger)(kClassicPresetCount + m);
        if ([_presetPopup itemAtIndex:item].hidden) {
            [self flashImportTitle:@"Holiday: Dec 1 to Jan 1"];   // out of season it cannot be chosen
            return;
        }
        [_presetPopup selectItemAtIndex:item];
        _presetChosen = YES;
        [self showParametersForSelection];   // the sliders on this preset's labels and ranges
        NSSlider *sliders[4] = { _customStreamsSlider, _customThicknessSlider, _customSpeedSlider, _customBrightnessSlider };
        for (int i = 0; i < FlurryModern::kModernTuningSlots; ++i) sliders[i].doubleValue = modern.values[i];
        [self updateCustomValueLabels];
        [self flashImportTitle:@"✓ Imported"];
        return;
    }

    FlurryCustomPresetData data;
    if (!FlurryPresetFromJson(jsonStr.UTF8String, data, err)) {
        [self flashImportTitle:@"Invalid preset JSON"];
        return;
    }
    [_presetPopup selectItemAtIndex:kClassicCustomPresetIndex];
    _presetChosen = YES;
    [self showParametersForSelection];   // the sliders back on the Custom preset's ranges
    NSInteger colorIdx = (NSInteger)data.colorMode;
    if (colorIdx < (NSInteger)redColorMode) colorIdx = (NSInteger)redColorMode;
    if (colorIdx > (NSInteger)darkColorMode) colorIdx = (NSInteger)darkColorMode;
    [_customColorPopup selectItemAtIndex:colorIdx];
    int streams = data.streams;
    if (streams < 1) streams = 1;
    if (streams > MAX_SPARKS) streams = MAX_SPARKS;
    _customStreamsSlider.doubleValue    = (double)streams;
    _customThicknessSlider.doubleValue  = SliderFromThickness((float)data.thickness);
    _customSpeedSlider.doubleValue      = data.rotSpeed;
    _customBrightnessSlider.doubleValue = data.brightness;
    [self updateCustomValueLabels];
    [self flashImportTitle:@"✓ Imported"];
}

- (void)exportCustomPreset:(id)sender
{
    (void)sender;
    std::string json;
    if (_shownModernIndex >= 0) {
        // The modern preset the sliders show, with its four values.
        FlurryModernPresetData modern;
        modern.presetKey = FlurryModern::kModernPresets[_shownModernIndex].storageKey;
        NSSlider *sliders[4] = { _customStreamsSlider, _customThicknessSlider, _customSpeedSlider, _customBrightnessSlider };
        for (int i = 0; i < FlurryModern::kModernTuningSlots; ++i) modern.values[i] = (float)sliders[i].doubleValue;
        json = FlurryModernPresetToJson(modern);
    } else {
        FlurryCustomPresetData data;
        data.name       = "Custom Preset";
        data.colorMode  = (int)_customColorPopup.indexOfSelectedItem;
        data.streams    = (int)llround(_customStreamsSlider.doubleValue);
        data.thickness  = (double)ThicknessFromSlider(_customThicknessSlider.doubleValue);
        data.rotSpeed   = _customSpeedSlider.doubleValue;
        data.brightness = _customBrightnessSlider.doubleValue;
        json = FlurryPresetToJson(data);
    }
    NSString *jsonStr = [NSString stringWithUTF8String:json.c_str()];
    NSPasteboard *pb = [NSPasteboard generalPasteboard];
    [pb clearContents];
    [pb setString:jsonStr forType:NSPasteboardTypeString];
    _exportCustomBtn.title = @"✓ Copied to Clipboard";
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(2 * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{ self->_exportCustomBtn.title = @"Copy to Clipboard"; });
}

- (void)dismissConfigureSheetWithReturnCode:(NSModalResponse)code
{
    if (!_configSheet) return;
    NSWindow *sheet = _configSheet;
    _configSheet = nil;
    /* End the sheet only if it was presented as one. In the app extension it never
     * is: ModernFlurryConfigurationViewController lifts its contents into its own
     * view and ends the session itself (configureSheetDidEnd). Ending a window that
     * never began as a sheet logged a ViewBridge fault, "endSheet:returnCode:
     * requires sheet to have begun", on every OK and Cancel; Aerial's notes report
     * that path can take the extension down. */
    if (sheet.sheetParent) {
        [sheet.sheetParent endSheet:sheet returnCode:code];
    } else if (sheet.isSheet) {
        [NSApp endSheet:sheet returnCode:code];
    }
    [sheet orderOut:nil];
}

- (void)cancelConfigureSheet:(id)sender
{
    (void)sender;
    [self dismissConfigureSheetWithReturnCode:NSModalResponseCancel];
}

- (void)saveConfigureSheet:(id)sender
{
    (void)sender;
    ScreenSaverDefaults *d = GetFlurryDefaults();

    NSMutableArray<NSString *> *presetKeys = AllPresetKeys();
    NSArray<NSString *> *multiMonKeys = @[@"span", @"mirror", @"separate"];
    NSArray<NSString *> *hdrKeys      = @[@"auto", @"vivid", @"off"];

    // What the sliders show now goes back to its cache, so every preset is saved alike.
    [self captureShownParameters];

    NSInteger pIdx = _presetPopup.indexOfSelectedItem;
    NSInteger mIdx = _multiMonPopup.indexOfSelectedItem;
    NSInteger hIdx = _hdrPopup.indexOfSelectedItem;

    // Only a chosen preset is saved (_presetChosen): see configureSheet's Holiday note.
    if (_presetChosen && pIdx >= 0 && pIdx < (NSInteger)presetKeys.count) [d setObject:presetKeys[pIdx] forKey:kFlurryPrefPreset];
    if (mIdx >= 0 && mIdx < (NSInteger)multiMonKeys.count) [d setObject:multiMonKeys[mIdx] forKey:kFlurryPrefMultiMon];
    if (hIdx >= 0 && hIdx < (NSInteger)hdrKeys.count)      [d setObject:hdrKeys[hIdx]      forKey:kFlurryPrefHdrMode];

    // The Custom preset, from its cache: the sliders may be showing a modern preset.
    const CustomPresetConfig custom = ClampClassicCustomPreset(_customCache);
    if ((NSInteger)custom.colorMode >= (NSInteger)redColorMode && (NSInteger)custom.colorMode <= (NSInteger)darkColorMode) {
        [d setInteger:(NSInteger)custom.colorMode forKey:kFlurryPrefCustomColorMode];
    }
    [d setInteger:custom.streams forKey:kFlurryPrefCustomStreams];
    [d setDouble:(double)custom.thickness forKey:kFlurryPrefCustomThickness];
    [d setDouble:(double)custom.rotSpeed forKey:kFlurryPrefCustomRotSpeed];
    [d setDouble:custom.brightness forKey:kFlurryPrefCustomBrightness];
    // Every modern preset's panel values, edited or not.
    if (_modernTunings) [d setObject:[_modernTunings copy] forKey:kFlurryPrefModernTuning];
    NSInteger aSel = _audioPopup.indexOfSelectedItem;
    NSInteger savedAudioMode = MAC_AUDIO_SOURCE_OFF;
    if (aSel == 1) savedAudioMode = MAC_AUDIO_SOURCE_INPUT;
    else if (aSel == 2) savedAudioMode = MAC_AUDIO_SOURCE_LOOPBACK;
    [d setInteger:savedAudioMode forKey:kFlurryPrefAudioMode];
    [d setDouble:_audioGainSlider.doubleValue forKey:kFlurryPrefAudioGain];

    [d synchronize];
    [[NSNotificationCenter defaultCenter] postNotificationName:kFlurrySettingsNotif object:nil];

    [self dismissConfigureSheetWithReturnCode:NSModalResponseOK];
}

@end