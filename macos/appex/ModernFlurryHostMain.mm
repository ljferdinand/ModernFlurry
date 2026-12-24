#import <Cocoa/Cocoa.h>
#import <CoreAudio/CoreAudio.h>
#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <atomic>
#import <memory>
#import <cmath>
#include <sys/sysctl.h>
#import "BuildInfo.h"

/* The window ModernFlurry.app shows when it is opened. The app is the screen saver's
 * container: it registers the embedded extension each time it opens, and gives the
 * person what they need around it. What it is and which build, whether macOS has it,
 * how to choose it, and the two audio permissions, each explained where it is offered.
 * Nothing here asks for a permission on its own: the system-audio check runs only from
 * its button, and the microphone is never requested by the app at all (it has no
 * audio-input entitlement; the screen saver asks, and only for Audio Input mode). */
static const CGFloat kContentWidth = 520.0;   // the window's width, less 20 pt each side

static NSTextField *MakeLabel(NSString *text, CGFloat size, NSFontWeight weight, NSColor *color, CGFloat width)
{
    NSTextField *label = [NSTextField wrappingLabelWithString:text];
    label.font = [NSFont systemFontOfSize:size weight:weight];
    label.textColor = color;
    label.selectable = NO;
    label.preferredMaxLayoutWidth = width;
    return label;
}

static NSImageView *MakeSymbol(NSString *name, NSColor *tint)
{
    NSImageView *view = [NSImageView imageViewWithImage:
        [NSImage imageWithSystemSymbolName:name accessibilityDescription:nil]];
    view.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:16 weight:NSFontWeightRegular];
    view.contentTintColor = tint;
    // One width for every symbol, so the rows' text lines up whatever the symbol's shape.
    [view.widthAnchor constraintEqualToConstant:22].active = YES;
    [view setContentHuggingPriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];
    return view;
}

// One status row: a symbol, a title over a detail line, and optional controls at the right.
static NSStackView *MakeRow(NSImageView *icon, NSString *title, NSTextField *detail, NSView *accessory)
{
    NSTextField *titleLabel = MakeLabel(title, 13, NSFontWeightMedium, NSColor.labelColor, kContentWidth - 170);
    NSStackView *text = [NSStackView stackViewWithViews:@[titleLabel, detail]];
    text.orientation = NSUserInterfaceLayoutOrientationVertical;
    text.alignment = NSLayoutAttributeLeading;
    text.spacing = 2;
    [text setContentHuggingPriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];

    NSStackView *row = [NSStackView stackViewWithViews:accessory ? @[icon, text, accessory] : @[icon, text]];
    row.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    row.alignment = NSLayoutAttributeCenterY;
    row.spacing = 10;
    [row.widthAnchor constraintEqualToConstant:kContentWidth].active = YES;
    return row;
}

static NSBox *MakeSeparator(void)
{
    NSBox *line = [[NSBox alloc] init];
    line.boxType = NSBoxSeparator;
    [line.widthAnchor constraintEqualToConstant:kContentWidth].active = YES;
    return line;
}

/* A rounded panel in the system's quaternary fill, sized by the Auto Layout content
 * pinned inside it. An NSBox does not take its size from Auto Layout content, which is
 * why the first version's steps overlapped the microphone row. Drawn in drawRect, so
 * the fill follows light and dark mode. */
@interface FlurryPanelView : NSView
@end

@implementation FlurryPanelView
- (void)drawRect:(NSRect)dirtyRect
{
    (void)dirtyRect;
    [NSColor.quaternarySystemFillColor setFill];
    [[NSBezierPath bezierPathWithRoundedRect:self.bounds xRadius:8 yRadius:8] fill];
}
@end

/* ── Copy Diagnostics and Email (C12.18.2026a, 2026-12-18) ───────────────────────────
 * Nothing is sent anywhere. Copy Diagnostics puts a plain-text summary on the clipboard;
 * Email… copies it too, then opens a new email to kReportAddress whose body asks for it to
 * be pasted (a mail link cannot carry much text). The summary holds the build, macOS, the
 * Mac's model and chip, the displays, this window's two status lines, the screen saver's
 * log from the past two hours (read with /usr/bin/log, as the window already runs
 * pluginkit) and the names of any ModernFlurry crash reports, never their contents. Paths
 * are written from ~; displays are described by kind and by their vendor and model
 * numbers, not their names, since a Sidecar iPad's or an AirPlay display's name is often
 * its owner's; and the Mac's host name is cut from the older crash reports' file names
 * (C12.19.2026b, 2026-12-20, from Gemini's review). So nothing this window writes carries
 * the user's name; the log lines are only what the screen saver itself logged. As on
 * Windows (src/Flurry.cpp). */
static NSString *const kReportAddress = @"modernflurry@lukeferdinand.com";

static NSString *SysctlString(const char *name)
{
    char value[128] = { 0 };
    size_t len = sizeof(value);
    if (sysctlbyname(name, value, &len, NULL, 0) != 0) return @"not read";
    return [NSString stringWithUTF8String:value] ?: @"not read";
}

// The last lines ModernFlurry logged in the past two hours. Run off the main thread.
static NSString *RecentLogLines(NSUInteger maxLines)
{
    NSTask *task = [[NSTask alloc] init];
    task.executableURL = [NSURL fileURLWithPath:@"/usr/bin/log"];
    task.arguments = @[@"show", @"--last", @"2h", @"--style", @"compact",
                       @"--predicate", @"subsystem == \"com.ljferdinand.modernflurry\""];
    NSPipe *pipe = [NSPipe pipe];
    task.standardOutput = pipe;
    task.standardError = [NSFileHandle fileHandleWithNullDevice];
    NSError *err = nil;
    if (![task launchAndReturnError:&err]) {
        return [NSString stringWithFormat:@"  (could not run log: %@)\n", err.localizedDescription];
    }
    /* The read runs on a helper queue, so this thread makes every call on the task itself:
     * a terminate from another queue could race waitUntilExit and throw as the task exits.
     * A big log store can be slow to search, so after 20 s the search is stopped rather than
     * leave the button waiting (from Gemini's review, 2026-12-20). */
    dispatch_semaphore_t readDone = dispatch_semaphore_create(0);
    __block NSData *data = nil;
    NSFileHandle *readHandle = pipe.fileHandleForReading;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        data = [readHandle readDataToEndOfFileAndReturnError:nil];   // returns when log exits
        dispatch_semaphore_signal(readDone);
    });
    if (dispatch_semaphore_wait(readDone, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(20 * NSEC_PER_SEC))) != 0) {
        if (task.running) [task terminate];
        dispatch_semaphore_wait(readDone, DISPATCH_TIME_FOREVER);
    }
    [task waitUntilExit];
    NSString *text = data ? ([[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] ?: @"") : @"";
    NSMutableArray<NSString *> *lines = [NSMutableArray array];
    for (NSString *line in [text componentsSeparatedByString:@"\n"]) {
        // log show opens with a line about its filter and a column header: keep only entries.
        if (line.length == 0 || [line hasPrefix:@"Filtering"] || [line hasPrefix:@"Timestamp"] ||
            [line hasPrefix:@"Skipping"]) continue;
        [lines addObject:line];
    }
    if (lines.count == 0) return @"  (nothing logged in the past two hours)\n";
    NSMutableString *out = [NSMutableString string];
    for (NSUInteger i = (lines.count > maxLines) ? lines.count - maxLines : 0; i < lines.count; ++i) {
        [out appendFormat:@"  %@\n", lines[i]];
    }
    return out;
}

// ModernFlurry's crash reports, by name, which carries the date: the reports stay on the Mac.
static NSString *CrashReportNames(void)
{
    NSString *dir = [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Logs/DiagnosticReports"];
    NSArray<NSString *> *names = [[NSFileManager defaultManager] contentsOfDirectoryAtPath:dir error:nil] ?: @[];
    NSMutableString *out = [NSMutableString string];
    for (NSString *name in [names sortedArrayUsingSelector:@selector(compare:)]) {
        if (![name hasPrefix:@"ModernFlurry"]) continue;
        /* The older .crash, .diag, .hang and .spin names run Process_Date_HostName.ext: the
         * host name, from the second underscore, is cut, keeping the extension. Host names
         * have no underscores, and the newer .ips names use dashes and carry no host. */
        NSString *shown = name;
        NSArray<NSString *> *parts = [name componentsSeparatedByString:@"_"];
        if (parts.count >= 3) {
            NSString *ext = name.pathExtension;
            shown = ext.length ? [NSString stringWithFormat:@"%@_%@.%@", parts[0], parts[1], ext]
                               : [NSString stringWithFormat:@"%@_%@", parts[0], parts[1]];
        }
        [out appendFormat:@"  %@\n", shown];
    }
    return out.length ? out : @"  (none)\n";
}

@interface ModernFlurryAppDelegate : NSObject <NSApplicationDelegate>
@property (nonatomic, strong) NSWindow *window;
@property (nonatomic, strong) NSTextField *statusLabel;          // the system-audio row's detail line
@property (nonatomic, strong) NSButton *audioButton;
@property (nonatomic, strong) NSImageView *registrationIcon;
@property (nonatomic, strong) NSTextField *registrationLabel;
@property (nonatomic, strong) NSTextField *reportLabel;          // the report row's detail line
@property (nonatomic, strong) NSButton *diagnosticsButton;
@property (nonatomic, strong) NSButton *emailButton;
@property (nonatomic, assign) BOOL systemAudioChecked;           // whether statusLabel holds a check's result
@end

@implementation ModernFlurryAppDelegate

- (NSString *)embeddedAppexPath
{
    return [[[NSBundle mainBundle] builtInPlugInsPath]
            stringByAppendingPathComponent:@"ModernFlurryExtension.appex"];
}

- (void)registerExtension
{
    NSString *appexPath = [self embeddedAppexPath];
    NSTask *task = [[NSTask alloc] init];
    task.executableURL = [NSURL fileURLWithPath:@"/usr/bin/pluginkit"];
    task.arguments = @[@"-a", appexPath];
    NSError *err = nil;
    if ([task launchAndReturnError:&err]) {
        [task waitUntilExit];
        if (task.terminationStatus == 0) {
            self.registrationLabel.stringValue = @"Installed, and registered with macOS.";
        } else {
            self.registrationIcon.image = [NSImage imageWithSystemSymbolName:@"exclamationmark.triangle" accessibilityDescription:nil];
            self.registrationIcon.contentTintColor = NSColor.systemYellowColor;
            self.registrationLabel.stringValue = [NSString stringWithFormat:
                @"macOS didn't accept the screen saver (pluginkit exit %d). Move ModernFlurry to Applications and open it again.",
                task.terminationStatus];
        }
    } else {
        self.registrationIcon.image = [NSImage imageWithSystemSymbolName:@"exclamationmark.triangle" accessibilityDescription:nil];
        self.registrationIcon.contentTintColor = NSColor.systemYellowColor;
        self.registrationLabel.stringValue = [NSString stringWithFormat:
            @"Couldn't run pluginkit to register the screen saver: %@", err.localizedDescription];
    }
}

- (void)openScreenSaverSettings:(id)sender
{
    (void)sender;
    /* macOS 26 removed the Screen Saver pane: screen savers are chosen from a button in
     * Wallpaper, and the old address opens General instead. The ?ScreenSaver anchor on
     * the Wallpaper pane opens that dialog directly (checked on Luke's Mac, 2026-12-17). */
    NSString *address = @"x-apple.systempreferences:com.apple.ScreenSaver-Settings.extension";
    if (@available(macOS 26.0, *)) {
        address = @"x-apple.systempreferences:com.apple.Wallpaper-Settings.extension?ScreenSaver";
    }
    [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:address]];
}

// The system's own screen saver engine, which runs whichever screen saver is selected.
- (NSURL *)screenSaverEngineURL
{
    NSString *path = @"/System/Library/CoreServices/ScreenSaverEngine.app";
    return [[NSFileManager defaultManager] fileExistsAtPath:path] ? [NSURL fileURLWithPath:path] : nil;
}

- (void)previewScreenSaver:(id)sender
{
    (void)sender;
    NSURL *engine = [self screenSaverEngineURL];
    if (!engine) return;
    [[NSWorkspace sharedWorkspace] openApplicationAtURL:engine
                                          configuration:[NSWorkspaceOpenConfiguration configuration]
                                      completionHandler:nil];
}

- (void)openMicrophoneSettings:(id)sender
{
    (void)sender;
    [[NSWorkspace sharedWorkspace] openURL:
        [NSURL URLWithString:@"x-apple.systempreferences:com.apple.preference.security?Privacy_Microphone"]];
}

- (void)requestSystemAudioAccess:(id)sender
{
    (void)sender;
    /* One probe at a time: the button stays off until this one reports, on every path. */
    if (!self.audioButton.enabled) return;
    self.audioButton.enabled = NO;
    self.statusLabel.stringValue = @"Listening for sound… If macOS asks for permission, click Allow.";

    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        CATapDescription *tapDesc = [[CATapDescription alloc]
            initStereoGlobalTapButExcludeProcesses:@[]];
        tapDesc.name = @"ModernFlurryPermissionProbe";
        tapDesc.muteBehavior = CATapUnmuted;

        AudioObjectID tapID = kAudioObjectUnknown;
        OSStatus status = AudioHardwareCreateProcessTap(tapDesc, &tapID);
        if (status != noErr || tapID == kAudioObjectUnknown) {
            dispatch_async(dispatch_get_main_queue(), ^{
                self.audioButton.enabled = YES;
                self.statusLabel.stringValue = [NSString stringWithFormat:
                    @"Couldn't start listening (Core Audio error %d).", (int)status];
            });
            return;
        }

        NSString *aggUID = [NSString stringWithFormat:@"com.ljferdinand.modernflurry.probe.%@",
                            [[NSUUID UUID] UUIDString]];
        NSDictionary *aggDesc = @{
            @(kAudioAggregateDeviceUIDKey): aggUID,
            @(kAudioAggregateDeviceNameKey): @"ModernFlurryProbeAggregate",
            @(kAudioAggregateDeviceIsPrivateKey): @YES,
            @(kAudioAggregateDeviceTapAutoStartKey): @YES,
            @(kAudioAggregateDeviceTapListKey): @[
                @{
                    @(kAudioSubTapUIDKey): tapDesc.UUID.UUIDString,
                    @(kAudioSubTapDriftCompensationKey): @YES
                }
            ]
        };

        AudioObjectID aggID = kAudioObjectUnknown;
        status = AudioHardwareCreateAggregateDevice((__bridge CFDictionaryRef)aggDesc, &aggID);
        if (status != noErr || aggID == kAudioObjectUnknown) {
            AudioHardwareDestroyProcessTap(tapID);
            dispatch_async(dispatch_get_main_queue(), ^{
                self.audioButton.enabled = YES;
                self.statusLabel.stringValue = [NSString stringWithFormat:
                    @"Couldn't start listening (Core Audio error %d).", (int)status];
            });
            return;
        }

        auto peakBits = std::make_shared<std::atomic<uint32_t>>(0);
        auto callbacks = std::make_shared<std::atomic<uint64_t>>(0);

        AudioDeviceIOProcID ioProcID = NULL;
        status = AudioDeviceCreateIOProcIDWithBlock(&ioProcID, aggID, NULL,
            ^(const AudioTimeStamp *inNow,
              const AudioBufferList *inInputData,
              const AudioTimeStamp *inInputTime,
              AudioBufferList *outOutputData,
              const AudioTimeStamp *inOutputTime) {
                (void)inNow; (void)inInputTime; (void)outOutputData; (void)inOutputTime;
                callbacks->fetch_add(1, std::memory_order_relaxed);
                if (!inInputData) return;
                float localPeak = 0.0f;
                for (UInt32 b = 0; b < inInputData->mNumberBuffers; ++b) {
                    const AudioBuffer &buf = inInputData->mBuffers[b];
                    if (!buf.mData || buf.mDataByteSize == 0) continue;
                    const float *samples = static_cast<const float *>(buf.mData);
                    const size_t count = buf.mDataByteSize / sizeof(float);
                    for (size_t i = 0; i < count; ++i) {
                        float a = fabsf(samples[i]);
                        if (a > localPeak) localPeak = a;
                    }
                }
                uint32_t prev = peakBits->load(std::memory_order_relaxed);
                while (true) {
                    float prevF;
                    memcpy(&prevF, &prev, sizeof(float));
                    if (localPeak <= prevF) break;
                    uint32_t next;
                    memcpy(&next, &localPeak, sizeof(float));
                    if (peakBits->compare_exchange_weak(prev, next, std::memory_order_relaxed)) break;
                }
            });

        if (status == noErr && ioProcID != NULL) {
            status = AudioDeviceStart(aggID, ioProcID);
            if (status == noErr) {
                /* Up to 10 s, in 100 ms steps, ending as soon as sound comes through. Starting
                 * the tap is what brings up macOS's permission prompt the first time, and half
                 * a second, as this used to wait, was over before anyone could answer it (from
                 * Gemini's review, 2026-12-20). */
                for (int step = 0; step < 100; ++step) {
                    usleep(100000);
                    const uint32_t nowBits = peakBits->load(std::memory_order_relaxed);
                    float nowPeak = 0.0f;
                    memcpy(&nowPeak, &nowBits, sizeof(float));
                    if (nowPeak > 0.0001f) break;
                }
                AudioDeviceStop(aggID, ioProcID);
            }
            AudioDeviceDestroyIOProcID(aggID, ioProcID);
        }

        AudioHardwareDestroyAggregateDevice(aggID);
        AudioHardwareDestroyProcessTap(tapID);

        uint32_t bits = peakBits->load(std::memory_order_relaxed);
        float maxPeak = 0.0f;
        memcpy(&maxPeak, &bits, sizeof(float));
        uint64_t cbCount = callbacks->load(std::memory_order_relaxed);

        dispatch_async(dispatch_get_main_queue(), ^{
            self.audioButton.enabled = YES;
            self.audioButton.title = @"Check Again";
            self.systemAudioChecked = YES;
            if (status != noErr) {
                self.statusLabel.stringValue = [NSString stringWithFormat:
                    @"Couldn't start listening (Core Audio error %d).", (int)status];
            } else if (cbCount == 0) {
                self.statusLabel.stringValue = @"macOS delivered no audio. Try again in a moment.";
            } else if (maxPeak > 0.0001f) {
                self.statusLabel.stringValue = @"Allowed. The screen saver can hear what your Mac is playing.";
            } else {
                /* Silence means nothing was playing, or the permission prompt is still up or
                 * was only just answered, or the permission is off: macOS delivers zeros, not
                 * an error, when it is not allowed. */
                self.statusLabel.stringValue =
                    @"No sound came through. If macOS asked, allow it, then play something and click Check "
                    @"Again. Otherwise turn on ModernFlurry in Privacy & Security, under Screen & System "
                    @"Audio Recording.";
            }
        });
    });
}

// Everything the window can say about this Mac. Main thread: it reads the screens and labels.
- (NSString *)diagnosticsHeader
{
    NSMutableString *out = [NSMutableString string];
    [out appendFormat:@"ModernFlurry %s on macOS %@\n", FLURRY_BUILD_LABEL,
                      NSProcessInfo.processInfo.operatingSystemVersionString];
    // On Apple silicon the chip is the GPU too.
    [out appendFormat:@"Mac: %@, %@\n", SysctlString("hw.model"), SysctlString("machdep.cpu.brand_string")];
    for (NSScreen *screen in NSScreen.screens) {
        const NSSize s = screen.frame.size;
        /* By kind and by the vendor and model numbers, not by name: a Sidecar iPad's or an
         * AirPlay display's name is often its owner's ("Luke's iPad"). */
        NSNumber *screenNumber = screen.deviceDescription[@"NSScreenNumber"];
        NSString *kind = @"unknown";
        if (screenNumber) {
            const CGDirectDisplayID displayID = (CGDirectDisplayID)screenNumber.unsignedIntValue;
            kind = [NSString stringWithFormat:@"%s, vendor 0x%04x, model 0x%04x",
                    CGDisplayIsBuiltin(displayID) ? "built in" : "external",
                    (unsigned)CGDisplayVendorNumber(displayID), (unsigned)CGDisplayModelNumber(displayID)];
        }
        [out appendFormat:@"Display: %@, %.0f x %.0f pt at %.0fx, EDR up to %.1f\n", kind,
                          s.width, s.height, screen.backingScaleFactor,
                          screen.maximumPotentialExtendedDynamicRangeColorComponentValue];
    }
    [out appendFormat:@"Screen saver: %@\n", self.registrationLabel.stringValue];
    [out appendFormat:@"System audio: %@\n", self.systemAudioChecked ? self.statusLabel.stringValue
                                                                       : @"not checked in this window"];
    return out;
}

// Gathers the diagnostics (the log search can take a few seconds), puts them on the clipboard, then calls done.
- (void)gatherDiagnosticsThen:(void (^)(void))done
{
    NSString *header = [self diagnosticsHeader];
    self.reportLabel.stringValue = @"Gathering diagnostics…";
    self.diagnosticsButton.enabled = NO;
    self.emailButton.enabled = NO;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSMutableString *text = [header mutableCopy];
        [text appendString:@"Log, past two hours (Console: subsystem com.ljferdinand.modernflurry):\n"];
        [text appendString:RecentLogLines(80)];
        [text appendString:@"Crash reports (~/Library/Logs/DiagnosticReports, or Console's Crash Reports):\n"];
        [text appendString:CrashReportNames()];
        dispatch_async(dispatch_get_main_queue(), ^{
            [NSPasteboard.generalPasteboard clearContents];
            [NSPasteboard.generalPasteboard setString:text forType:NSPasteboardTypeString];
            self.diagnosticsButton.enabled = YES;
            self.emailButton.enabled = YES;
            done();
        });
    });
}

- (void)copyDiagnostics:(id)sender
{
    (void)sender;
    [self gatherDiagnosticsThen:^{
        self.reportLabel.stringValue = @"Copied. Paste the diagnostics into your report.";
    }];
}

- (void)emailReport:(id)sender
{
    (void)sender;
    [self gatherDiagnosticsThen:^{
        // Percent-encoded by hand, all ASCII: %20 a space, %3F a question mark, %0D%0A a line break.
        NSURL *mail = [NSURL URLWithString:@"mailto:modernflurry@lukeferdinand.com?subject=ModernFlurry%20problem%20report"
                                           @"&body=What%20happened%3F%0D%0A%0D%0A%0D%0A"
                                           @"ModernFlurry%20has%20put%20its%20diagnostics%20on%20your%20clipboard.%20"
                                           @"Please%20paste%20them%20below.%0D%0A%0D%0A"];
        if (mail && [[NSWorkspace sharedWorkspace] openURL:mail]) {
            self.reportLabel.stringValue = @"The diagnostics are on your clipboard: paste them into the email.";
        } else {
            self.reportLabel.stringValue = [NSString stringWithFormat:
                @"No email app opened. The diagnostics are on your clipboard: please email them to %@.",
                kReportAddress];
        }
    }];
}

- (void)applicationDidFinishLaunching:(NSNotification *)notification
{
    (void)notification;
    self.window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, kContentWidth + 40, 400)
                                              styleMask:(NSWindowStyleMaskTitled |
                                                         NSWindowStyleMaskClosable |
                                                         NSWindowStyleMaskMiniaturizable)
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    self.window.title = @"ModernFlurry";

    // What it is, and which build: the screen saver's own thumbnail beside its name.
    NSMutableArray<NSView *> *headerViews = [NSMutableArray array];
    NSImage *thumbnail = [[NSBundle bundleWithPath:[self embeddedAppexPath]] imageForResource:@"thumbnail"];
    if (thumbnail) {
        NSImageView *thumbView = [NSImageView imageViewWithImage:thumbnail];
        thumbView.imageScaling = NSImageScaleProportionallyUpOrDown;
        thumbView.wantsLayer = YES;
        thumbView.layer.cornerRadius = 8;
        thumbView.layer.masksToBounds = YES;
        [thumbView.widthAnchor constraintEqualToConstant:176].active = YES;
        [thumbView.heightAnchor constraintEqualToConstant:110].active = YES;   // the thumbnail's 180 x 112 shape
        [headerViews addObject:thumbView];
    }
    const CGFloat headerTextWidth = kContentWidth - (thumbnail ? 192 : 0);
    NSTextField *name = MakeLabel(@"ModernFlurry", 20, NSFontWeightBold, NSColor.labelColor, headerTextWidth);
    NSTextField *version = MakeLabel([NSString stringWithUTF8String:FLURRY_BUILD_LABEL], 11, NSFontWeightRegular,
                                     NSColor.secondaryLabelColor, headerTextWidth);
    version.font = [NSFont monospacedDigitSystemFontOfSize:11 weight:NSFontWeightRegular];
    NSTextField *about = MakeLabel(@"The Flurry screen saver, rebuilt for Metal and HDR displays, with classic and "
                                   @"modern presets and optional audio reactivity.",
                                   13, NSFontWeightRegular, NSColor.secondaryLabelColor, headerTextWidth);
    NSStackView *headerText = [NSStackView stackViewWithViews:@[name, version, about]];
    headerText.orientation = NSUserInterfaceLayoutOrientationVertical;
    headerText.alignment = NSLayoutAttributeLeading;
    headerText.spacing = 4;
    [headerText setCustomSpacing:8 afterView:version];
    [headerViews addObject:headerText];
    NSStackView *header = [NSStackView stackViewWithViews:headerViews];
    header.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    header.alignment = NSLayoutAttributeTop;
    header.spacing = 16;

    // Whether macOS has it.
    self.registrationIcon = MakeSymbol(@"checkmark.circle", NSColor.systemGreenColor);
    self.registrationLabel = MakeLabel(@"Registering with macOS…", 12, NSFontWeightRegular,
                                       NSColor.secondaryLabelColor, kContentWidth - 170);
    NSStackView *registrationRow = MakeRow(self.registrationIcon, @"Screen saver", self.registrationLabel, nil);

    // System audio: explained, and checked only when asked.
    self.statusLabel = MakeLabel(@"Lets the screen saver react to what your Mac is playing. Needed only for "
                                 @"System Audio in Options.",
                                 12, NSFontWeightRegular, NSColor.secondaryLabelColor, kContentWidth - 170);
    self.audioButton = [NSButton buttonWithTitle:@"Allow…" target:self action:@selector(requestSystemAudioAccess:)];
    self.audioButton.controlSize = NSControlSizeSmall;
    NSStackView *audioRow = MakeRow(MakeSymbol(@"speaker.wave.2", NSColor.secondaryLabelColor), @"System audio",
                                    self.statusLabel, self.audioButton);

    // Microphone: explained, never requested from here.
    NSTextField *micDetail = MakeLabel(@"Used only if you choose Audio Input in Options. macOS asks the first time.",
                                       12, NSFontWeightRegular, NSColor.secondaryLabelColor, kContentWidth - 170);
    NSButton *micButton = [NSButton buttonWithTitle:@"Microphone Settings…" target:self
                                             action:@selector(openMicrophoneSettings:)];
    micButton.controlSize = NSControlSizeSmall;
    NSStackView *micRow = MakeRow(MakeSymbol(@"mic", NSColor.secondaryLabelColor), @"Microphone", micDetail, micButton);

    // How to choose it.
    NSTextField *stepsTitle = MakeLabel(@"Set it up", 13, NSFontWeightMedium, NSColor.labelColor, kContentWidth - 24);
    NSTextField *steps = MakeLabel(@"1. Click Open Screen Saver Settings.\n"
                                   @"2. Choose ModernFlurry.\n"
                                   @"3. Click Options to choose a preset, and audio if you want it.",
                                   12, NSFontWeightRegular, NSColor.secondaryLabelColor, kContentWidth - 24);
    // The app is only the container: once chosen, the screen saver runs without it.
    NSTextField *standalone = MakeLabel(@"You don't need to keep this app open. Once chosen, the screen saver runs on its own.",
                                        12, NSFontWeightRegular, NSColor.secondaryLabelColor, kContentWidth - 24);
    NSStackView *stepsStack = [NSStackView stackViewWithViews:@[stepsTitle, steps, standalone]];
    stepsStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    stepsStack.alignment = NSLayoutAttributeLeading;
    stepsStack.spacing = 4;
    [stepsStack setCustomSpacing:8 afterView:steps];
    stepsStack.translatesAutoresizingMaskIntoConstraints = NO;
    FlurryPanelView *stepsPanel = [[FlurryPanelView alloc] init];
    [stepsPanel addSubview:stepsStack];
    [NSLayoutConstraint activateConstraints:@[
        [stepsStack.leadingAnchor constraintEqualToAnchor:stepsPanel.leadingAnchor constant:12],
        [stepsStack.trailingAnchor constraintLessThanOrEqualToAnchor:stepsPanel.trailingAnchor constant:-12],
        [stepsStack.topAnchor constraintEqualToAnchor:stepsPanel.topAnchor constant:10],
        [stepsStack.bottomAnchor constraintEqualToAnchor:stepsPanel.bottomAnchor constant:-10],
        [stepsPanel.widthAnchor constraintEqualToConstant:kContentWidth],
    ]];

    // What it does not do. The extension's sandbox has no network entitlement, and no
    // code under macos/ writes a file.
    NSTextField *privacy = MakeLabel(@"The screen saver can't reach the network, and it never records or saves audio: "
                                     @"sound becomes motion and light, and nothing is kept.",
                                     11, NSFontWeightRegular, NSColor.tertiaryLabelColor, kContentWidth);

    // Reporting a problem: the diagnostics go on the clipboard, and nothing is sent on its own.
    self.reportLabel = MakeLabel([NSString stringWithFormat:@"Copies diagnostics for an email to %@. "
                                                            @"Nothing is sent on its own.", kReportAddress],
                                 12, NSFontWeightRegular, NSColor.secondaryLabelColor, kContentWidth - 250);
    self.diagnosticsButton = [NSButton buttonWithTitle:@"Copy Diagnostics" target:self action:@selector(copyDiagnostics:)];
    self.diagnosticsButton.controlSize = NSControlSizeSmall;
    self.emailButton = [NSButton buttonWithTitle:@"Email…" target:self action:@selector(emailReport:)];
    self.emailButton.controlSize = NSControlSizeSmall;
    NSStackView *reportButtons = [NSStackView stackViewWithViews:@[self.diagnosticsButton, self.emailButton]];
    reportButtons.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    reportButtons.spacing = 6;
    NSStackView *reportRow = MakeRow(MakeSymbol(@"envelope", NSColor.secondaryLabelColor), @"Report a problem",
                                     self.reportLabel, reportButtons);

    // The actions.
    NSButton *openButton = [NSButton buttonWithTitle:@"Open Screen Saver Settings" target:self
                                              action:@selector(openScreenSaverSettings:)];
    openButton.keyEquivalent = @"\r";
    NSStackView *buttons = [[NSStackView alloc] init];
    buttons.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    buttons.spacing = 8;
    // Quit at the far left, apart from the actions; Command-Q as well, since the app has no menu.
    NSButton *quitButton = [NSButton buttonWithTitle:@"Quit" target:NSApp action:@selector(terminate:)];
    quitButton.keyEquivalent = @"q";
    quitButton.keyEquivalentModifierMask = NSEventModifierFlagCommand;
    [buttons addView:quitButton inGravity:NSStackViewGravityLeading];
    if ([self screenSaverEngineURL]) {
        [buttons addView:[NSButton buttonWithTitle:@"Preview Now" target:self action:@selector(previewScreenSaver:)]
               inGravity:NSStackViewGravityTrailing];
    }
    [buttons addView:openButton inGravity:NSStackViewGravityTrailing];
    [buttons.widthAnchor constraintEqualToConstant:kContentWidth].active = YES;

    NSStackView *root = [NSStackView stackViewWithViews:@[header, MakeSeparator(), registrationRow, audioRow, micRow,
                                                          stepsPanel, privacy, reportRow, buttons]];
    root.orientation = NSUserInterfaceLayoutOrientationVertical;
    root.alignment = NSLayoutAttributeLeading;
    root.spacing = 14;
    root.edgeInsets = NSEdgeInsetsMake(20, 20, 20, 20);
    [root setCustomSpacing:18 afterView:header];
    [root setCustomSpacing:18 afterView:micRow];
    self.window.contentView = root;
    [root layoutSubtreeIfNeeded];
    [self.window setContentSize:root.fittingSize];
    [self.window center];

    [self.window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];

    [self registerExtension];
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender
{
    (void)sender;
    return YES;
}

@end

int main(int argc, const char *argv[])
{
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        ModernFlurryAppDelegate *delegate = [[ModernFlurryAppDelegate alloc] init];
        app.delegate = delegate;
        [app run];
    }
    return 0;
}
