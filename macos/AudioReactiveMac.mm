/* AudioReactiveMac.mm — macOS audio capture: an input device through
 * AVAudioEngine, or the system's output through a Core Audio process tap.
 *
 * Either way it downmixes to mono and feeds AudioAnalyzer.  The Windows
 * counterpart is src/AudioReactiveWin.cpp.  The interface, and what each source
 * captures, are in AudioReactiveMac.h.
 *
 * THE TWO PATTERNS THAT SHAPE THIS FILE
 *
 * 1. A SERIAL QUEUE owns the engine.  Every mutation of gAudioEngine and
 *    gTapInstalled happens on the queue from GetAudioQueue, never anywhere
 *    else.  That is why those globals are plain statics with no lock and no
 *    atomics: a serial queue runs one block at a time, so they are effectively
 *    single-threaded even though Start and Stop are called from elsewhere.
 *
 * 2. A GENERATION COUNTER discards superseded work.  Because the real work is
 *    dispatched asynchronously, a quick Start / Stop / Start sequence can queue
 *    up several blocks whose order no longer reflects what the caller wants.
 *    Every entry point bumps gAudioGen, every queued block carries the
 *    generation it was created for, and anything that finds the counter has
 *    moved on abandons its work.  Without it, a Stop arriving while a Start was
 *    still negotiating with the hardware would leave a live engine nobody
 *    intended to be running.
 *
 * WHY ANY OF THIS IS ASYNCHRONOUS AT ALL
 *
 * Building an AVAudioEngine and querying the TCC microphone authorisation can
 * both block for a noticeable time.  Doing either synchronously on the main
 * thread hangs System Settings while it is hosting the screensaver preview —
 * a real fault this project has already had to fix.  The dispatch_async calls
 * in the extern "C" functions at the bottom are that fix, and the reason the
 * generation counter above has to exist.  Do not move this work back to the
 * caller's thread.
 */
#import <Foundation/Foundation.h>
#import <AVFoundation/AVFoundation.h>
#import <CoreAudio/CoreAudio.h>
#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <os/log.h>
#include "AudioReactiveMac.h"
#include <atomic>
#include <vector>
#include <algorithm>   /* std::min, std::fill - the chunked downmix */
#include <memory>      /* std::shared_ptr - the downmix scratch buffer */

/* Module state. One capture session per process, as on Windows.
 *
 * gMacAnalyzer is a namespace-scope object with a non-trivial constructor, so
 * it is constructed before main. Safe here because nothing else in this
 * translation unit touches it during static initialisation.
 *
 * gTapInstalled is tracked separately from gAudioEngine because removeTapOnBus
 * throws if no tap is installed, so the teardown path needs to know. BOOL
 * rather than bool to match the Objective-C APIs around it.
 *
 * gAudioGen is the only one of these module statics that is atomic, because it
 * is the only one touched off the serial queue — the extern "C" functions bump
 * it directly on the caller's thread. The Core Audio process-tap handles below
 * (gProcessTapID, gAggregateDevID, gTapIOProcID) are likewise accessed only on
 * the serial queue. */
static AudioAnalyzer         gMacAnalyzer;
static AVAudioEngine        *gAudioEngine  = nil;
static BOOL                  gTapInstalled = NO;
static std::atomic<uint64_t> gAudioGen{0};
static AudioObjectID       gProcessTapID   = kAudioObjectUnknown;
static AudioObjectID       gAggregateDevID = kAudioObjectUnknown;
static AudioDeviceIOProcID gTapIOProcID    = NULL;

static os_log_t GetAudioTapLog(void)
{
    static os_log_t log = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        log = os_log_create("com.ljferdinand.modernflurry", "AudioTap");
    });
    return log;
}

/* The serial queue, created once on first use. dispatch_once is the correct
 * idiom rather than a plain static initialiser: it is thread-safe by
 * construction and the queue is created lazily, so a build that never enables
 * audio never creates it.
 *
 * DISPATCH_QUEUE_SERIAL is the load-bearing part. A concurrent queue would let
 * a Start and a Stop block run simultaneously and the unsynchronised globals
 * above would immediately be a race. */
static dispatch_queue_t GetAudioQueue(void)
{
    static dispatch_queue_t q = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        q = dispatch_queue_create("com.ljferdinand.modernflurry.audio", DISPATCH_QUEUE_SERIAL);
    });
    return q;
}

/* Tear down whatever is running. Must only be called on the serial queue — the
 * name says so, and the unsynchronised globals depend on it.
 *
 * Safe to call when nothing is running, which is why Start calls it
 * unconditionally before setting up: the null check short-circuits and only the
 * SetInactive at the end runs.
 *
 * Order matters. The tap is removed before the engine is stopped, so no new callback
 * starts against a stopping engine. One already running can still finish after this:
 * the generation check at the top of each callback stops it pushing once a Stop or a
 * new Start has been called, and the analyzer's one-writer gate (m_writing in
 * AudioAnalyzer.h) keeps it from racing SetInactive and Reset below
 * (C12.19.2026b, 2026-12-20, from Gemini's review). */
static void StopAudioEngineOnQueue(void)
{
    if (gAudioEngine) {
        /* AVAudioEngine signals configuration errors by throwing NSException
         * rather than by returning an error, and removeTapOnBus and stop can
         * both throw if the engine is in an unexpected state — most often
         * because the input device disappeared underneath us. There is nothing
         * useful to do about it during teardown, so it is caught and dropped;
         * the point is to reach gAudioEngine = nil regardless. */
        @try {
            if (gTapInstalled) {
                [[gAudioEngine inputNode] removeTapOnBus:0];
                gTapInstalled = NO;
            }
            if ([gAudioEngine isRunning]) {
                [gAudioEngine stop];
            }
        } @catch (NSException *ex) {
            (void)ex;   /* deliberately swallowed; see above */
        }
        /* ARC releases the engine here. */
        gAudioEngine = nil;
    }
    if (gTapIOProcID != NULL || gAggregateDevID != kAudioObjectUnknown || gProcessTapID != kAudioObjectUnknown) {
        @try {
            if (gAggregateDevID != kAudioObjectUnknown) {
                AudioDeviceStop(gAggregateDevID, gTapIOProcID);
                if (gTapIOProcID != NULL) {
                    AudioDeviceDestroyIOProcID(gAggregateDevID, gTapIOProcID);
                    gTapIOProcID = NULL;
                }
                AudioHardwareDestroyAggregateDevice(gAggregateDevID);
                gAggregateDevID = kAudioObjectUnknown;
            }
            if (gProcessTapID != kAudioObjectUnknown) {
                AudioHardwareDestroyProcessTap(gProcessTapID);
                gProcessTapID = kAudioObjectUnknown;
            }
        } @catch (NSException *ex) {
            (void)ex;
        }
    }

    /* Outside the if, so the analyzer is marked inactive even when there was no
     * engine to stop. The render thread needs to stop reacting either way. */
    gMacAnalyzer.SetInactive();
}

/* Bring up the engine and install the capture tap. Serial queue only.
 *
 * `gen` is the generation this attempt belongs to. It is checked twice: once on
 * entry, and again after the engine has actually started, because starting is
 * the slow step and a Stop can easily arrive during it. The second check is the
 * one that earns the pattern — without it a superseded Start would publish a
 * running engine into gAudioEngine after the Stop that was meant to prevent it
 * had already completed. */
static void StartAudioEngineOnQueue(uint64_t gen)
{
    if (gAudioGen.load(std::memory_order_acquire) != gen) return;

    @try {
        AVAudioEngine *engine = [[AVAudioEngine alloc] init];
        AVAudioInputNode *inputNode = [engine inputNode];
        /* The hardware's own format, rather than one we request. Asking for a
         * format the device does not provide makes installTapOnBus throw, so
         * taking what it offers and adapting downstream is the robust
         * direction. */
        AVAudioFormat *fmt = [inputNode outputFormatForBus:0];

        /* A zero channel count or sample rate is how this presents when there
         * is no usable input device at all — the node exists but describes
         * nothing. Bail out marked inactive rather than installing a tap that
         * will never fire. */
        if (!fmt || fmt.channelCount == 0 || fmt.sampleRate <= 0.0) {
            gMacAnalyzer.SetInactive();
            return;
        }

        /* Captured by value into the tap block below, so the block carries the
         * format it was installed with. A device format change arrives as a new
         * tap, not as a mutation of this one. */
        const double sampleRate = fmt.sampleRate;
        const int channels = static_cast<int>(fmt.channelCount);
        /* Retune the filter bank for this device before any audio arrives.
         * Push* would notice the rate itself, but doing it here means the first
         * buffer is analysed correctly rather than triggering a reset from
         * inside the audio callback. */
        gMacAnalyzer.Reset(sampleRate);

        /* FIX 3: the downmix scratch, allocated ONCE here on the serial queue
         * rather than per buffer on the audio thread.
         *
         * Held through a shared_ptr so the tap block can capture it by value.
         * A block captures C++ objects as const copies, so a std::vector
         * captured directly could not be written to; a const shared_ptr still
         * yields a mutable vector through operator*. The shared_ptr is copied
         * once, when installTapOnBus copies the block to the heap - that is the
         * only atomic refcount operation, and it happens here, not per buffer.
         *
         * 4096 frames is roughly 85 ms at 48 kHz, comfortably above the 1024
         * requested below. It is not a hard ceiling: the block chunks anything
         * larger rather than resizing, so the size only affects how many
         * chunks a pathologically large buffer is split into.
         *
         * Allocated even for mono input, where it goes unused. Sixteen
         * kilobytes once per session is not worth a conditional that a future
         * edit could get wrong into a null dereference. Each Start gets its own
         * buffer, so an old and a new tap never share one. */
        auto scratch = std::make_shared<std::vector<float>>(4096, 0.0f);

        /* bufferSize is a request, not a contract — AVAudioEngine may deliver
         * more or fewer frames. frameLength inside the block is the authority,
         * which is why nothing below assumes 1024. */
        [inputNode installTapOnBus:0
                        bufferSize:1024
                            format:fmt
                             block:^(AVAudioPCMBuffer *buffer, AVAudioTime *when) {
            /* THIS BLOCK RUNS ON A REAL-TIME AUDIO THREAD, not on the serial
             * queue. It must not block. It touches only gMacAnalyzer, whose
             * Push path is designed for exactly this. */
            (void)when;   /* timestamps unused; analysis is not time-aligned */
            /* Superseded: a Stop or a new Start has been called since this tap was
             * installed, so this engine is on its way out. */
            if (gAudioGen.load(std::memory_order_relaxed) != gen) return;
            AVAudioFrameCount frames = buffer.frameLength;
            if (frames == 0) return;

            /* AVAudioPCMBuffer is PLANAR: floatChannelData is an array of
             * per-channel pointers, not one interleaved block. That is the
             * opposite of what WASAPI and ASIO hand over, and it is why this
             * file downmixes itself and then calls PushInterleavedFloat with a
             * channel count of 1. The method name is about the format being
             * passed in, which after the downmix is a single mono channel —
             * trivially "interleaved".
             *
             * A null here means the buffer is not float-formatted. Nothing to
             * convert from, so drop it. */
            float *const *chData = buffer.floatChannelData;
            if (!chData) return;

            if (channels == 1) {
                /* Already mono: hand the channel straight through with no copy
                 * and no allocation. This is the good path. */
                gMacAnalyzer.PushInterleavedFloat(chData[0], frames, 1, sampleRate);
            } else {
                /* FIX 3: downmix into the preallocated scratch, so this callback
                 * never touches the heap. Previously a std::vector was built
                 * here per buffer, and malloc can take a lock - the one thing a
                 * real-time audio callback must not do.
                 *
                 * CHUNKED, because frameLength is not actually bounded. The
                 * bufferSize passed to installTapOnBus is a request, so a buffer
                 * can exceed the scratch capacity. (An earlier comment here
                 * claimed frames was bounded; it was wrong.) Rather than
                 * resizing - which would allocate, defeating the point - an
                 * oversized buffer is processed in scratch-sized pieces.
                 *
                 * Chunking changes nothing about the analysis. ProcessMonoSample
                 * is stateful per sample, so feeding the same samples in two
                 * calls produces exactly the same envelopes as one call. The
                 * only difference is that PublishBlock runs once per chunk
                 * rather than once per buffer, which the render thread, reading
                 * at frame rate, cannot observe.
                 *
                 * Windows never had this problem: interleaved input goes
                 * straight to the analyzer, which downmixes in place. */
                std::vector<float> &mono = *scratch;
                const size_t cap = mono.size();
                /* Scale folded in per sample, so the accumulate and the average
                 * are one multiply-add rather than a second pass. */
                const float invCh = 1.0f / static_cast<float>(channels);
                for (AVAudioFrameCount off = 0; off < frames;
                     off += static_cast<AVAudioFrameCount>(cap)) {
                    const size_t n = std::min<size_t>(cap,
                                         static_cast<size_t>(frames - off));
                    /* Clear only what this chunk uses; the accumulate below
                     * depends on starting from zero. */
                    std::fill(mono.begin(),
                              mono.begin() + static_cast<std::ptrdiff_t>(n), 0.0f);
                    for (int c = 0; c < channels; ++c) {
                        const float *src = chData[c];
                        if (!src) continue;   /* tolerate a missing channel */
                        for (size_t i = 0; i < n; ++i) {
                            mono[i] += src[off + i] * invCh;
                        }
                    }
                    gMacAnalyzer.PushInterleavedFloat(mono.data(), n, 1, sampleRate);
                }
            }
        }];

        gTapInstalled = YES;
        NSError *err = nil;
        /* The one AVAudioEngine call here that reports failure by return value
         * rather than by throwing. err is populated but deliberately unused —
         * there is no channel to surface it on, since the public Start function
         * returns void. Failure reaches the caller as active staying false. */
        if (![engine startAndReturnError:&err]) {
            /* Unwind what was built: the tap exists even though the engine
             * never ran, so it has to come off explicitly. */
            [inputNode removeTapOnBus:0];
            gTapInstalled = NO;
            gMacAnalyzer.SetInactive();
            return;
        }

        /* The second generation check, and the reason the whole pattern is
         * here. Starting the engine above may have taken long enough for a Stop
         * to have been issued and its queued block to have already run. If so,
         * this engine is unwanted: tear it down rather than publishing it into
         * gAudioEngine, where nothing would ever stop it. */
        if (gAudioGen.load(std::memory_order_acquire) != gen) {
            [inputNode removeTapOnBus:0];
            gTapInstalled = NO;
            [engine stop];
            gMacAnalyzer.SetInactive();
            return;
        }

        /* Publication point. Until this line the engine is local and invisible
         * to the teardown path, which is precisely why both abort branches
         * above have to clean up by hand. */
        gAudioEngine = engine;
    } @catch (NSException *ex) {
        /* Covers the throwing calls above — alloc/init, inputNode,
         * outputFormatForBus and installTapOnBus can all raise, most often
         * when the input device vanishes mid-setup. Teardown is routed through
         * the shared helper so partial state (a tap installed on an engine that
         * never started) is cleaned up the same way as a normal stop. */
        (void)ex;
        StopAudioEngineOnQueue();
    }
}

/* Public entry points. All four are callable from any thread; the first two
 * hand their real work to the serial queue. */

static void StartLoopbackTapOnQueue(uint64_t gen)
{
    os_log_t log = GetAudioTapLog();
    if (gAudioGen.load(std::memory_order_acquire) != gen) return;

    CATapDescription *tapDesc = [[CATapDescription alloc]
        initStereoGlobalTapButExcludeProcesses:@[]];
    if (!tapDesc) {
        os_log_error(log, "Failed to create CATapDescription");
        gMacAnalyzer.SetInactive();
        return;
    }
    tapDesc.name = @"ModernFlurrySystemTap";
    tapDesc.muteBehavior = CATapUnmuted;

    AudioObjectID tapID = kAudioObjectUnknown;
    OSStatus status = AudioHardwareCreateProcessTap(tapDesc, &tapID);
    if (status != noErr || tapID == kAudioObjectUnknown) {
        os_log_error(log, "AudioHardwareCreateProcessTap failed (status %d); system audio off", (int)status);
        gMacAnalyzer.SetInactive();
        return;
    }

    AudioObjectPropertyAddress fmtAddr = {
        kAudioTapPropertyFormat,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    AudioStreamBasicDescription asbd{};
    UInt32 fmtSize = sizeof(asbd);
    status = AudioObjectGetPropertyData(tapID, &fmtAddr, 0, NULL, &fmtSize, &asbd);
    if (status != noErr || asbd.mSampleRate <= 0.0 || asbd.mChannelsPerFrame == 0) {
        os_log_error(log, "Could not read the tap's format (status %d, %.0f Hz, %u channels); system audio off",
                     (int)status, asbd.mSampleRate, (unsigned)asbd.mChannelsPerFrame);
        AudioHardwareDestroyProcessTap(tapID);
        gMacAnalyzer.SetInactive();
        return;
    }
    /* The IOProc below reads every buffer as 32-bit float. A process tap delivers
     * that in practice, but nothing guarantees it, so any other format is refused
     * here rather than misread as floats. */
    if (asbd.mFormatID != kAudioFormatLinearPCM ||
        (asbd.mFormatFlags & kAudioFormatFlagIsFloat) == 0 ||
        asbd.mBitsPerChannel != 32) {
        os_log_error(log, "Tap format is not 32-bit float PCM (flags 0x%x, %u bits); system audio off",
                     (unsigned)asbd.mFormatFlags, (unsigned)asbd.mBitsPerChannel);
        AudioHardwareDestroyProcessTap(tapID);
        gMacAnalyzer.SetInactive();
        return;
    }

    NSString *tapUID = tapDesc.UUID.UUIDString;
    NSString *aggUID = [NSString stringWithFormat:@"com.ljferdinand.modernflurry.agg.%@", [[NSUUID UUID] UUIDString]];
    NSDictionary *aggDesc = @{
        @(kAudioAggregateDeviceUIDKey): aggUID,
        @(kAudioAggregateDeviceNameKey): @"ModernFlurryTapAggregate",
        @(kAudioAggregateDeviceIsPrivateKey): @YES,
        @(kAudioAggregateDeviceTapAutoStartKey): @YES,
        @(kAudioAggregateDeviceTapListKey): @[
            @{
                @(kAudioSubTapUIDKey): tapUID,
                @(kAudioSubTapDriftCompensationKey): @YES
            }
        ]
    };

    AudioObjectID aggID = kAudioObjectUnknown;
    status = AudioHardwareCreateAggregateDevice((__bridge CFDictionaryRef)aggDesc, &aggID);
    if (status != noErr || aggID == kAudioObjectUnknown) {
        os_log_error(log, "AudioHardwareCreateAggregateDevice failed (status %d); system audio off", (int)status);
        AudioHardwareDestroyProcessTap(tapID);
        gMacAnalyzer.SetInactive();
        return;
    }

    const double sampleRate = asbd.mSampleRate;
    const int channels = static_cast<int>(asbd.mChannelsPerFrame);
    const bool isNonInterleaved = (asbd.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0;
    gMacAnalyzer.Reset(sampleRate);

    auto scratch = std::make_shared<std::vector<float>>(4096, 0.0f);

    AudioDeviceIOProcID ioProcID = NULL;
    status = AudioDeviceCreateIOProcIDWithBlock(&ioProcID, aggID, NULL,
        ^(const AudioTimeStamp *inNow,
          const AudioBufferList *inInputData,
          const AudioTimeStamp *inInputTime,
          AudioBufferList *outOutputData,
          const AudioTimeStamp *inOutputTime) {
            (void)inNow; (void)inInputTime; (void)outOutputData; (void)inOutputTime;
            if (!inInputData || inInputData->mNumberBuffers == 0) return;
            // Superseded by a Stop or a new Start, as in the input tap above.
            if (gAudioGen.load(std::memory_order_relaxed) != gen) return;

            std::vector<float> &mono = *scratch;
            const size_t cap = mono.size();

            if (isNonInterleaved) {
                const UInt32 nBufs = inInputData->mNumberBuffers;
                /* The shortest buffer sets the frame count, so a short one is never read
                 * past its end (C12.19.2026b, 2026-12-20, from Gemini's review). */
                UInt32 frames = 0;
                bool anyBuffer = false;
                for (UInt32 b = 0; b < nBufs; ++b) {
                    if (!inInputData->mBuffers[b].mData) continue;
                    const UInt32 bufFrames = inInputData->mBuffers[b].mDataByteSize / sizeof(float);
                    frames = anyBuffer ? std::min(frames, bufFrames) : bufFrames;
                    anyBuffer = true;
                }
                if (frames == 0 || nBufs == 0) return;
                const float invCh = 1.0f / static_cast<float>(nBufs);
                for (UInt32 off = 0; off < frames; off += static_cast<UInt32>(cap)) {
                    const size_t n = std::min<size_t>(cap, static_cast<size_t>(frames - off));
                    std::fill(mono.begin(), mono.begin() + static_cast<std::ptrdiff_t>(n), 0.0f);
                    for (UInt32 b = 0; b < nBufs; ++b) {
                        const float *src = static_cast<const float *>(inInputData->mBuffers[b].mData);
                        if (!src) continue;
                        for (size_t i = 0; i < n; ++i) {
                            mono[i] += src[off + i] * invCh;
                        }
                    }
                    gMacAnalyzer.PushInterleavedFloat(mono.data(), n, 1, sampleRate);
                }
            } else {
                const AudioBuffer &buf = inInputData->mBuffers[0];
                const int ch = (buf.mNumberChannels > 0) ? static_cast<int>(buf.mNumberChannels) : channels;
                if (ch <= 0 || !buf.mData) return;
                const size_t totalSamples = buf.mDataByteSize / sizeof(float);
                const size_t frames = totalSamples / static_cast<size_t>(ch);
                if (frames == 0) return;
                const float invCh = 1.0f / static_cast<float>(ch);
                const float *interleaved = static_cast<const float *>(buf.mData);

                for (size_t off = 0; off < frames; off += cap) {
                    const size_t n = std::min<size_t>(cap, frames - off);
                    for (size_t i = 0; i < n; ++i) {
                        float sum = 0.0f;
                        const size_t base = (off + i) * static_cast<size_t>(ch);
                        for (int c = 0; c < ch; ++c) {
                            sum += interleaved[base + static_cast<size_t>(c)];
                        }
                        mono[i] = sum * invCh;
                    }
                    gMacAnalyzer.PushInterleavedFloat(mono.data(), n, 1, sampleRate);
                }
            }
        });

    if (status != noErr || ioProcID == NULL) {
        os_log_error(log, "AudioDeviceCreateIOProcIDWithBlock failed (status %d); system audio off", (int)status);
        AudioHardwareDestroyAggregateDevice(aggID);
        AudioHardwareDestroyProcessTap(tapID);
        gMacAnalyzer.SetInactive();
        return;
    }

    status = AudioDeviceStart(aggID, ioProcID);
    if (status != noErr) {
        os_log_error(log, "AudioDeviceStart failed on the tap's aggregate device (status %d); system audio off", (int)status);
        AudioDeviceDestroyIOProcID(aggID, ioProcID);
        AudioHardwareDestroyAggregateDevice(aggID);
        AudioHardwareDestroyProcessTap(tapID);
        gMacAnalyzer.SetInactive();
        return;
    }

    if (gAudioGen.load(std::memory_order_acquire) != gen) {
        AudioDeviceStop(aggID, ioProcID);
        AudioDeviceDestroyIOProcID(aggID, ioProcID);
        AudioHardwareDestroyAggregateDevice(aggID);
        AudioHardwareDestroyProcessTap(tapID);
        gMacAnalyzer.SetInactive();
        return;
    }

    gProcessTapID = tapID;
    gAggregateDevID = aggID;
    gTapIOProcID = ioProcID;
    /* One line per start, so a log with neither this nor an error above means the tap was
     * never asked for, and a log with this but no reaction means the tap runs but hears
     * nothing. Numbers are public in os_log, so none of this is redacted. */
    os_log(log, "System audio tap started (%.0f Hz, %d channels)", sampleRate, channels);
}

extern "C" void StartAudioReactiveMac(int mode, float gain)
{
    /* Claim a generation. fetch_add returns the PREVIOUS value, so the +1 makes
     * gen the value now stored — unique to this call, and the thing every
     * queued block below will check itself against. acq_rel because this both
     * publishes the new generation to the queue and must not be reordered
     * against the state the queued blocks will read. */
    uint64_t gen = gAudioGen.fetch_add(1, std::memory_order_acq_rel) + 1;
    /* Set synchronously, not on the queue: gain is an atomic inside the
     * analyzer and applies whether or not an engine ever starts, so there is no
     * reason to make the user's setting wait on device negotiation. */
    gMacAnalyzer.SetGain(gain);

    dispatch_async(GetAudioQueue(), ^{
        /* Always stop first. This is how MAC_AUDIO_SOURCE_OFF is implemented —
         * stop, then return before starting anything — and it also makes a
         * Start-over-a-running-session work without the caller having to pair
         * it with a Stop. */
        StopAudioEngineOnQueue();
        if (mode == MAC_AUDIO_SOURCE_LOOPBACK) {
            if (gAudioGen.load(std::memory_order_acquire) != gen) {
                return;
            }
            StartLoopbackTapOnQueue(gen);
            return;
        }
        if (mode != MAC_AUDIO_SOURCE_INPUT) {
            return;
        }
        if (gAudioGen.load(std::memory_order_acquire) != gen) {
            return;
        }

        /* TCC microphone authorisation. Querying it is one of the two things
         * that must stay off the main thread, so it runs here rather than in
         * the caller.
         *
         * Three outcomes, and only two of them are handled:
         *
         *   Authorized     - go straight to setup.
         *   NotDetermined  - ask. The system prompt appears, and setup runs
         *                    from the completion handler if the user agrees.
         *                    Note the nested dispatch_async: the handler runs
         *                    on an arbitrary queue, and StartAudioEngineOnQueue
         *                    must be on the serial one, so it is bounced back.
         *                    `gen` is captured through both hops, so a user who
         *                    sits on the prompt for a while and then agrees
         *                    after the session was stopped is correctly
         *                    ignored.
         *   Denied /
         *   Restricted     - falls off the end of the if-chain. Nothing
         *                    happens and the analyzer stays inactive. A denial
         *                    persists until it is changed in System Settings, so
         *                    the Options sheet says so (_micDeniedLabel in
         *                    FlurryMac.mm), above this layer. */
        AVAuthorizationStatus status = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
        if (status == AVAuthorizationStatusAuthorized) {
            StartAudioEngineOnQueue(gen);
        } else if (status == AVAuthorizationStatusNotDetermined) {
            [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL granted) {
                if (granted) {
                    dispatch_async(GetAudioQueue(), ^{
                        StartAudioEngineOnQueue(gen);
                    });
                }
            }];
        }
    });
}

extern "C" void StopAudioReactiveMac(void)
{
    /* Bumping the generation is the important half and happens synchronously,
     * before the dispatch: it invalidates any Start already queued or in
     * progress the moment Stop is called, rather than whenever its own block
     * gets to run. The teardown itself can then be asynchronous without
     * racing. */
    gAudioGen.fetch_add(1, std::memory_order_acq_rel);
    dispatch_async(GetAudioQueue(), ^{
        StopAudioEngineOnQueue();
    });
}

/* These two need no queue hop. Both touch only gMacAnalyzer, whose gain is
 * atomic and whose GetFrame is the lock-free read described in
 * AudioAnalyzer.cpp — so both are safe from any thread, including the render
 * thread calling GetAudioReactiveFrameMac once a frame. */
extern "C" void SetAudioReactiveGainMac(float gain)
{
    gMacAnalyzer.SetGain(gain);
}

extern "C" AudioReactiveFrame GetAudioReactiveFrameMac(void)
{
    return gMacAnalyzer.GetFrame();
}
