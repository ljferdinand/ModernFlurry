/*

Copyright (c) 2002-2003, Calum Robinson, Tobias Sargeant, Phuong LeCong
Copyright (c) 2026, Luke Ferdinand
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

* Redistributions of source code must retain the above copyright notice, this
  list of conditions and the following disclaimer.

* Redistributions in binary form must reproduce the above copyright notice,
  this list of conditions and the following disclaimer in the documentation
  and/or other materials provided with the distribution.

* Neither the name of the author nor the names of its contributors may be used
  to endorse or promote products derived from this software without specific
  prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

*/

/* classic_presets_equivalence.cpp — checks src/FlurryClassicPresets against the
 * classic preset code it replaced in macos/FlurryMac.mm. The old code is copied
 * below, in namespace legacy, as it was at d77aec6, with each change marked.
 *
 * The classic simulation reads a wall clock and rand(), so the test supplies the
 * clock (TimeInSecondsSinceStart and currentTime) and seeds rand() the same way
 * before each run. Each preset is built and stepped 720 frames by the old code,
 * then by the new, and every frame's full state is hashed in four parts: the
 * flurries' own fields, the stars, the sparks and the smoke banks. They must match.
 * The schedule: 120 Hz and 60 Hz with jitter, 30 Hz, a zero step, a step over the
 * 0.05 s cap, and audio that drops out, overshoots 1.0 and pulses.
 *
 * Also compared exactly: the frame fade and brightness over a grid of frame times
 * and audio; the thickness slider's scale (the Mac's helpers and Windows' new
 * trackbar wrappers); the Custom preset's defaults and ranges; and the preset and
 * colour-mode lists both interfaces show.
 *
 * Deliberate differences, checked as such: names now match ignoring case ("WATER"
 * builds Water, where the Mac built Classic), and "random" now draws from rand(),
 * so it is only checked to build one of the six presets it can pick. Checked on the
 * new code only: a NaN in the Custom preset, or in either thickness helper, takes
 * the low end of its range.
 *
 * From the repo root; it links the real simulation core, with no Metal and no app:
 *   c++ -std=c++17 -O2 -Isrc -Imacos tests/classic_presets_equivalence.cpp src/FlurryClassicPresets.cpp \
 *       src/Smoke.cpp src/Spark.cpp src/Star.cpp -o /tmp/mf_classic && /tmp/mf_classic
 */
#include "FlurryClassicPresets.h"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

// ---- The platform hooks the simulation core calls, supplied by the test ----
static double gTestClock = 0.0;
double TimeInSecondsSinceStart(void) { return gTestClock; }
double currentTime(void) { return 1000.0 + gTestClock; }
#ifdef _WIN32
void D3D11Renderer_DrawSmoke(D3D11Renderer *, const SmokeVertex *, int) {}   // DrawSmoke_Scalar's; never called
#else
void MetalRenderer_DrawSmoke(MetalRenderer *, const SmokeVertex *, int) {}   // DrawSmoke_Scalar's; never called
#endif

static AudioReactiveFrame gTestAudio{};

// ---- Reference: macos/FlurryMac.mm at d77aec6 ----
namespace legacy {

typedef struct {
    int        streams;
    ColorModes colorMode;
    float      thickness;
    float      rotSpeed;
    double     brightness;
} CustomPresetConfig;

static float ThicknessFromSlider(double t)
{
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    return (float)(50.0 * pow(200.0, t));
}

static double SliderFromThickness(float thickness)
{
    double v = (double)thickness;
    if (v < 50.0)    v = 50.0;
    if (v > 10000.0) v = 10000.0;
    return log(v / 50.0) / log(200.0);
}

static void DeleteFlurryInfo(flurry_info_t *flurry)
{
    if (!flurry) return;
    if (flurry->s) FlurryAlignedFree(flurry->s);
    free(flurry->star);
    for (int i = 0; i < MAX_SPARKS; i++) {
        free(flurry->spark[i]);
    }
}

static void FreeFlurryList(flurry_info_t *list)
{
    while (list) {
        flurry_info_t *next = list->next;
        legacy::DeleteFlurryInfo(list);   // [qualified: the shared one is also found through its argument]
        free(list);
        list = next;
    }
}

static flurry_info_t *NewFlurryInfo(global_info_t *global, int streams, ColorModes colour, float thickness, float speed, double bf)
{
    flurry_info_t *flurry = (flurry_info_t *)malloc(sizeof(flurry_info_t));
    if (!flurry) return NULL;

    if (streams < 1)          streams = 1;
    if (streams > MAX_SPARKS) streams = MAX_SPARKS;

    flurry->flurryRandomSeed = RandFlt(0.0, 300.0);
    flurry->dframe = 0;
    flurry->fTime = TimeInSecondsSinceStart() + flurry->flurryRandomSeed;
    flurry->fOldTime = flurry->fTime;
    flurry->fDeltaTime = 0.0;

    flurry->numStreams = streams;
    flurry->streamExpansion = thickness;
    flurry->currentColorMode = colour;
    flurry->briteFactor = bf;

    flurry->s = (SmokeV *)FlurryAlignedAlloc(sizeof(SmokeV), 16);
    InitSmoke(flurry->s, streams);

    flurry->star = (Star *)malloc(sizeof(Star));
    InitStar(flurry->star);
    flurry->star->rotSpeed = speed;

    for (int i = 0; i < MAX_SPARKS; i++) {
        flurry->spark[i] = (Spark *)malloc(sizeof(Spark));
        InitSpark(flurry->spark[i]);
        flurry->spark[i]->mystery = 1800 * (i + 1) / 13;
        UpdateSpark(global, flurry, flurry->spark[i]);
    }

    flurry->next = NULL;
    return flurry;
}

static flurry_info_t *CreatePresetFlurries(global_info_t *global, const char *preset, const CustomPresetConfig *custom)
{
    enum presets {
        PRESET_CUSTOM = -2,
        PRESET_INSANE = -1,
        PRESET_WATER = 0,
        PRESET_FIRE,
        PRESET_PSYCHEDELIC,
        PRESET_RGB,
        PRESET_BINARY,
        PRESET_CLASSIC,
        PRESET_MAX
    };

    int preset_num = PRESET_CLASSIC;
    flurry_info_t *head = NULL;
    const char *p = (preset && preset[0]) ? preset : DEF_PRESET;

    if (!strcmp(p, "random"))           preset_num = (int)(random() % PRESET_MAX);
    else if (!strcmp(p, "water"))       preset_num = PRESET_WATER;
    else if (!strcmp(p, "fire"))        preset_num = PRESET_FIRE;
    else if (!strcmp(p, "psychedelic")) preset_num = PRESET_PSYCHEDELIC;
    else if (!strcmp(p, "rgb"))         preset_num = PRESET_RGB;
    else if (!strcmp(p, "binary"))      preset_num = PRESET_BINARY;
    else if (!strcmp(p, "insane"))      preset_num = PRESET_INSANE;
    else if (!strcmp(p, "custom"))      preset_num = PRESET_CUSTOM;

    switch (preset_num) {   // [NewFlurryInfo qualified as legacy:: throughout, as above]
        case PRESET_CUSTOM: {
            int streams = custom ? custom->streams : 5;
            ColorModes cm = custom ? custom->colorMode : tiedyeColorMode;
            float thick = custom ? custom->thickness : 10000.0f;
            float speed = custom ? custom->rotSpeed : 1.0f;
            double brite = custom ? custom->brightness : 1.0;
            flurry_info_t *f = legacy::NewFlurryInfo(global, streams, cm, thick, speed, brite);
            if (f) { f->next = head; head = f; }
            break;
        }
        case PRESET_WATER:
            for (int i = 0; i < 9; i++) {
                flurry_info_t *f = legacy::NewFlurryInfo(global, 1, blueColorMode, 100.0f, 2.0f, 2.0);
                if (f) { f->next = head; head = f; }
            }
            break;
        case PRESET_FIRE: {
            flurry_info_t *f = legacy::NewFlurryInfo(global, 12, slowCyclicColorMode, 10000.0f, 0.0f, 1.0);
            if (f) { f->next = head; head = f; }
            break;
        }
        case PRESET_PSYCHEDELIC: {
            flurry_info_t *f = legacy::NewFlurryInfo(global, 10, rainbowColorMode, 200.0f, 2.0f, 1.0);
            if (f) { f->next = head; head = f; }
            break;
        }
        case PRESET_RGB: {
            flurry_info_t *f;
            f = legacy::NewFlurryInfo(global, 3, redColorMode,   100.0f, 0.8f, 1.0); if (f) { f->next = head; head = f; }
            f = legacy::NewFlurryInfo(global, 3, greenColorMode, 100.0f, 0.8f, 1.0); if (f) { f->next = head; head = f; }
            f = legacy::NewFlurryInfo(global, 3, blueColorMode,  100.0f, 0.8f, 1.0); if (f) { f->next = head; head = f; }
            break;
        }
        case PRESET_BINARY: {
            flurry_info_t *f;
            f = legacy::NewFlurryInfo(global, 16, tiedyeColorMode, 1000.0f, 0.5f, 1.0); if (f) { f->next = head; head = f; }
            f = legacy::NewFlurryInfo(global, 16, tiedyeColorMode, 1000.0f, 1.5f, 1.0); if (f) { f->next = head; head = f; }
            break;
        }
        case PRESET_INSANE: {
            flurry_info_t *f = legacy::NewFlurryInfo(global, 64, tiedyeColorMode, 1000.0f, 0.5f, 0.5);
            if (f) { f->next = head; head = f; }
            break;
        }
        case PRESET_CLASSIC:
        default: {
            flurry_info_t *f = legacy::NewFlurryInfo(global, 5, tiedyeColorMode, 10000.0f, 1.0f, 1.0);
            if (f) { f->next = head; head = f; }
            break;
        }
    }
    return head;
}

static void UpdateFlurryList(global_info_t *global, flurry_info_t *list)
{
    for (flurry_info_t *flurry = list; flurry; flurry = flurry->next) {
        flurry->dframe++;
        flurry->fOldTime = flurry->fTime;
        flurry->fTime = TimeInSecondsSinceStart() + flurry->flurryRandomSeed;
        flurry->fDeltaTime = flurry->fTime - flurry->fOldTime;
        if (flurry->fDeltaTime > 0.05) flurry->fDeltaTime = 0.05;  // prevent spiral-of-death after sleep
        if (flurry->fDeltaTime < 0.0)  flurry->fDeltaTime = 0.0;
        // Frame-rate-independent drag: 0.9965^(dt*85) ≈ 0.74 at 60 fps
        flurry->drag = (float)pow(0.9965, flurry->fDeltaTime * 85.0);

        AudioReactiveFrame af = gTestAudio;   // [was: GetAudioReactiveFrameMac(), once per flurry]
        float origRotSpeed  = flurry->star->rotSpeed;
        float origExpansion = flurry->streamExpansion;
        if (af.active) {
            flurry->star->rotSpeed  = origRotSpeed  * (1.0f + 0.85f * af.treble + 0.65f * af.beatPulse);
            flurry->streamExpansion = origExpansion * (1.0f + 0.75f * af.bass   + 0.50f * af.beatPulse);
        }
        UpdateStar(global, flurry, flurry->star);

        for (int i = 0; i < flurry->numStreams; i++) {
            flurry->spark[i]->color[0] = 1.0f;
            flurry->spark[i]->color[1] = 1.0f;
            flurry->spark[i]->color[2] = 1.0f;
            flurry->spark[i]->color[3] = 1.0f;
            UpdateSpark(global, flurry, flurry->spark[i]);
        }

        UpdateSmoke_SIMD(global, flurry, flurry->s);
        flurry->star->rotSpeed  = origRotSpeed;
        flurry->streamExpansion = origExpansion;
    }
}

// renderSingleFrame's fade and brightness, for a frame after the first.
static void Fade(double dt, const AudioReactiveFrame &af, float *alpha, double *brite, double *frameDt)
{
    if (dt > 0.05) dt = 0.05;
    if (dt < 0.0)  dt = 0.0;
    *frameDt = dt;

    double decay = 1.0 - exp(-5.0 * dt);
    *alpha = (float)decay;
    if (*alpha > 0.25f) *alpha = 0.25f;
    double audioBrite = af.active ? (0.78 + 0.65 * (double)af.overall + 0.45 * (double)af.beatPulse) : 1.0;
    *brite = decay * 5.805 * audioBrite;
}

// The lists both interfaces showed. Mac: configureSheet's titles and keys; Windows: Flurry.cpp.
static const char *kMacPresetTitles[] = { "Classic", "Water", "Fire", "Psychedelic", "RGB", "Binary", "Intense", "Random", "Custom" };
static const char *kMacPresetKeys[]   = { "classic", "water", "fire", "psychedelic", "rgb", "binary", "insane", "random", "custom" };
static const char *kWinPresetKeys[]   = { "classic", "water", "fire", "psychedelic", "rgb", "binary", "insane", "random", "custom" };
static const char *kWinPresetLabels[] = { "Classic", "Water", "Fire", "Psychedelic", "RGB", "Binary", "Intense", "Random", "Custom" };
static const char *kColorModeLabels[] = { "Red", "Magenta", "Blue", "Cyan", "Green", "Yellow",
                                          "Slow Cyclic", "Cyclic", "Tie-Dye", "Rainbow", "White", "Multi", "Dark" };

// Windows' trackbar helpers (Flurry.cpp), old.
static float ThicknessFromTrackPos(int pos)
{
    if (pos < 0)    pos = 0;
    if (pos > 1000) pos = 1000;
    double t = (double)pos / 1000.0;
    return (float)(50.0 * pow(200.0, t));
}

static int TrackPosFromThickness(float thickness)
{
    double v = (double)thickness;
    if (v < 50.0)    v = 50.0;
    if (v > 10000.0) v = 10000.0;
    double t = log(v / 50.0) / log(200.0);
    int pos = (int)llround(t * 1000.0);
    if (pos < 0)    pos = 0;
    if (pos > 1000) pos = 1000;
    return pos;
}

} // namespace legacy

// Windows' trackbar helpers as Flurry.cpp now writes them, on the shared scale (copied here).
static float NewThicknessFromTrackPos(int pos)
{
    if (pos < 0)    pos = 0;
    if (pos > 1000) pos = 1000;
    return ClassicThicknessFromUnit((double)pos / 1000.0);
}

static int NewTrackPosFromThickness(float thickness)
{
    int pos = (int)llround(ClassicUnitFromThickness(thickness) * 1000.0);
    if (pos < 0)    pos = 0;
    if (pos > 1000) pos = 1000;
    return pos;
}

// ---- The schedule ----
static double FrameDt(int n)
{
    if (n < 240)  return 1.0 / 120.0 + 0.0004 * std::sin(0.7 * n);   // 120 Hz with jitter
    if (n == 300) return 0.0;                                         // a zero step
    if (n == 301) return 0.09;                                        // over the 0.05 s cap
    if (n < 480)  return 1.0 / 60.0 + 0.0008 * std::sin(1.3 * n);     // 60 Hz with jitter
    return 1.0 / 30.0;                                                // Low Power Mode
}

static AudioReactiveFrame FrameAudio(int n)
{
    AudioReactiveFrame a{};
    a.active    = ((n / 97) % 4) != 3;
    a.bass      = (float)std::fmax(0.0, 0.55 + 0.7 * std::sin(0.031 * n));
    a.treble    = (float)(0.5 + 0.5 * std::sin(0.11 * n + 1.0));
    a.mid       = 0.4f;
    a.overall   = 0.5f * (a.bass + a.treble);
    a.beatPulse = (n % 50 < 5) ? 1.0f : 0.0f;
    return a;
}

// ---- State hashing ----
static uint64_t Fnv(uint64_t h, const void *data, size_t n)
{
    const unsigned char *p = (const unsigned char *)data;
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

struct StateHash {
    uint64_t own = 1469598103934665603ull, star = 1469598103934665603ull,
             sparks = 1469598103934665603ull, smoke = 1469598103934665603ull;
    int layers = 0;
};

static StateHash HashList(const flurry_info_t *list)
{
    StateHash h;
    for (const flurry_info_t *f = list; f; f = f->next) {
        ++h.layers;
        h.own = Fnv(h.own, &f->currentColorMode, sizeof(f->currentColorMode));
        h.own = Fnv(h.own, &f->streamExpansion, sizeof(f->streamExpansion));
        h.own = Fnv(h.own, &f->numStreams, sizeof(f->numStreams));
        h.own = Fnv(h.own, &f->flurryRandomSeed, sizeof(f->flurryRandomSeed));
        h.own = Fnv(h.own, &f->fTime, sizeof(f->fTime));
        h.own = Fnv(h.own, &f->fOldTime, sizeof(f->fOldTime));
        h.own = Fnv(h.own, &f->fDeltaTime, sizeof(f->fDeltaTime));
        h.own = Fnv(h.own, &f->briteFactor, sizeof(f->briteFactor));
        if (f->dframe > 0) h.own = Fnv(h.own, &f->drag, sizeof(f->drag));
        h.own = Fnv(h.own, &f->dframe, sizeof(f->dframe));
        h.star = Fnv(h.star, f->star->position, sizeof(f->star->position));
        h.star = Fnv(h.star, &f->star->mystery, sizeof(f->star->mystery));
        h.star = Fnv(h.star, &f->star->rotSpeed, sizeof(f->star->rotSpeed));
        if (f->dframe > 0) h.star = Fnv(h.star, &f->star->ate, sizeof(f->star->ate));
        for (int i = 0; i < MAX_SPARKS; ++i) {
            const Spark *sp = f->spark[i];
            h.sparks = Fnv(h.sparks, sp->position, sizeof(sp->position));
            h.sparks = Fnv(h.sparks, &sp->mystery, sizeof(sp->mystery));
            h.sparks = Fnv(h.sparks, sp->delta, sizeof(sp->delta));
            h.sparks = Fnv(h.sparks, sp->color, sizeof(float) * 3);
            if (f->dframe > 0 && i < f->numStreams) {
                h.sparks = Fnv(h.sparks, &sp->color[3], sizeof(float));
            }
        }
        h.smoke = Fnv(h.smoke, f->s->p, sizeof(f->s->p));
        h.smoke = Fnv(h.smoke, &f->s->nextParticle, sizeof(f->s->nextParticle));
        h.smoke = Fnv(h.smoke, &f->s->nextSubParticle, sizeof(f->s->nextSubParticle));
        h.smoke = Fnv(h.smoke, &f->s->lastParticleTime, sizeof(f->s->lastParticleTime));
        h.smoke = Fnv(h.smoke, &f->s->firstTime, sizeof(f->s->firstTime));
        h.smoke = Fnv(h.smoke, &f->s->frame, sizeof(f->s->frame));
        h.smoke = Fnv(h.smoke, f->s->old, sizeof(f->s->old));
    }
    return h;
}

static const char *Differs(const StateHash &a, const StateHash &b)
{
    if (a.layers != b.layers) return "number of layers";
    if (a.own    != b.own)    return "flurry fields";
    if (a.star   != b.star)   return "star";
    if (a.sparks != b.sparks) return "sparks";
    if (a.smoke  != b.smoke)  return "smoke";
    return nullptr;
}

constexpr int      kFrames = 720;
constexpr unsigned kSeed   = 12345u;

int main()
{
    bool ok = true;
    global_info_t *global = (global_info_t *)calloc(1, sizeof(global_info_t));
    global->sys_glWidth  = 3024.0f;
    global->sys_glHeight = 1964.0f;

    struct Case { const char *label; const char *key; bool custom; bool customDefaults; };
    const Case cases[] = {
        {"classic", "classic", false, false}, {"water", "water", false, false}, {"fire", "fire", false, false},
        {"psychedelic", "psychedelic", false, false}, {"rgb", "rgb", false, false}, {"binary", "binary", false, false},
        {"insane (Intense)", "insane", false, false}, {"custom", "custom", true, false},
        {"custom, no parameters", "custom", false, true}, {"empty name", "", false, false},
        {"no name", nullptr, false, false}, {"unknown name", "nonsense", false, false},
    };
    const legacy::CustomPresetConfig oldCustom = { 12, rainbowColorMode, 800.0f, 1.7f, 1.4 };
    const ClassicCustomPreset newCustom        = { 12, rainbowColorMode, 800.0f, 1.7f, 1.4 };

    for (const Case &c : cases) {
        std::vector<StateHash> ref;
        ref.reserve(kFrames + 1);

        srand(kSeed);
#ifndef _WIN32
        srandom(kSeed);
#endif
        gTestClock = 0.0;
        flurry_info_t *old = legacy::CreatePresetFlurries(global, c.key, c.custom ? &oldCustom : nullptr);
        ref.push_back(HashList(old));
        for (int n = 0; n < kFrames; ++n) {
            gTestClock += FrameDt(n);
            gTestAudio = FrameAudio(n);
            legacy::UpdateFlurryList(global, old);
            ref.push_back(HashList(old));
        }
        legacy::FreeFlurryList(old);

        srand(kSeed);
#ifndef _WIN32
        srandom(kSeed);
#endif
        gTestClock = 0.0;
        flurry_info_t *now = CreatePresetFlurries(global, c.key, c.custom ? &newCustom : nullptr);
        int badFrame = -1;
        const char *what = Differs(HashList(now), ref[0]);
        if (what) badFrame = 0;
        for (int n = 0; n < kFrames && badFrame < 0; ++n) {
            gTestClock += FrameDt(n);
            const AudioReactiveFrame a = FrameAudio(n);
            UpdateFlurryList(global, now, a);
            what = Differs(HashList(now), ref[static_cast<size_t>(n) + 1]);
            if (what) badFrame = n + 1;
        }
        FreeFlurryList(now);

        if (badFrame >= 0) {
            std::printf("%-22s FAIL at frame %d: %s differ\n", c.label, badFrame, what);
            ok = false;
        } else {
            std::printf("%-22s identical: %d layers, %d frames, smoke hash %016llx\n", c.label, ref.back().layers,
                        kFrames, (unsigned long long)ref.back().smoke);
        }
    }

    // Deliberate difference 1: names ignore case now.
    {
        srand(kSeed); gTestClock = 0.0;
        flurry_info_t *upper = CreatePresetFlurries(global, "WATER", nullptr);
        srand(kSeed); gTestClock = 0.0;
        flurry_info_t *lower = CreatePresetFlurries(global, "water", nullptr);
        srand(kSeed); gTestClock = 0.0;
        flurry_info_t *oldUpper = legacy::CreatePresetFlurries(global, "WATER", nullptr);
        const StateHash hu = HashList(upper), hl = HashList(lower), ho = HashList(oldUpper);
        const bool pass = !Differs(hu, hl) && hu.layers == 9 && ho.layers == 1 && oldUpper->numStreams == 5;
        std::printf("\"WATER\"                %s: now builds Water (%d layers, same as \"water\"); the Mac built Classic (%d layer, %d streams)\n",
                    pass ? "as intended" : "FAIL", hu.layers, ho.layers, oldUpper->numStreams);
        ok = ok && pass;
        FreeFlurryList(upper); FreeFlurryList(lower); legacy::FreeFlurryList(oldUpper);
    }

    // Deliberate difference 2: "random" draws from rand(); check it builds one of the six it can pick.
    {
        int hits[6] = {0, 0, 0, 0, 0, 0};
        bool pass = true;
        const char *pickable[6] = { "water", "fire", "psychedelic", "rgb", "binary", "classic" };
        for (unsigned seed = 1; seed <= 60; ++seed) {
            srand(seed); gTestClock = 0.0;
            flurry_info_t *r = CreatePresetFlurries(global, "random", nullptr);
            const StateHash hr = HashList(r);
            int match = -1;
            for (int k = 0; k < 6 && match < 0; ++k) {
                srand(seed); gTestClock = 0.0;
                (void)rand();   // the draw "random" made, so the layers' seeds line up
                flurry_info_t *t = CreatePresetFlurries(global, pickable[k], nullptr);
                if (!Differs(HashList(t), hr)) match = k;
                FreeFlurryList(t);
            }
            FreeFlurryList(r);
            if (match < 0) pass = false; else ++hits[match];
        }
        std::printf("\"random\"               %s: 60 seeds, each built one of the six (water %d, fire %d, psychedelic %d, "
                    "rgb %d, binary %d, classic %d)\n",
                    pass ? "as intended" : "FAIL", hits[0], hits[1], hits[2], hits[3], hits[4], hits[5]);
        ok = ok && pass;
    }

    // The frame fade and brightness.
    {
        const double dts[] = { -0.01, 0.0, 1.0 / 240.0, 1.0 / 120.0, 1.0 / 60.0, 1.0 / 30.0, 0.05, 0.08 };
        int compared = 0, bad = 0;
        for (double dt : dts) {
            for (int n = 0; n < 400; n += 7) {
                const AudioReactiveFrame a = FrameAudio(n);
                float oa; double ob, od;
                legacy::Fade(dt, a, &oa, &ob, &od);
                const ClassicFrameFade f = ClassicFadeForFrame(dt, a);
                ++compared;
                if (std::memcmp(&oa, &f.alpha, sizeof(float)) || std::memcmp(&ob, &f.brite, sizeof(double)) ||
                    std::memcmp(&od, &f.dt, sizeof(double))) ++bad;
            }
        }
        std::printf("frame fade             %s: %d frame-time and audio pairs, %d differ\n", bad ? "FAIL" : "identical",
                    compared, bad);
        ok = ok && !bad;
    }

    // The thickness scale.
    {
        int bad = 0, compared = 0;
        for (int i = -50; i <= 150; ++i) {
            const double t = i / 100.0;
            const float a = legacy::ThicknessFromSlider(t), b = ClassicThicknessFromUnit(t);
            ++compared; if (std::memcmp(&a, &b, sizeof(float))) ++bad;
        }
        const float thick[] = { 1.0f, 49.9f, 50.0f, 73.5f, 100.0f, 999.0f, 5000.0f, 9999.9f, 10000.0f, 20000.0f };
        for (float v : thick) {
            const double a = legacy::SliderFromThickness(v), b = ClassicUnitFromThickness(v);
            ++compared; if (std::memcmp(&a, &b, sizeof(double))) ++bad;
            const int pa = legacy::TrackPosFromThickness(v), pb = NewTrackPosFromThickness(v);
            ++compared; if (pa != pb) ++bad;
        }
        for (int pos = -10; pos <= 1010; ++pos) {
            const float a = legacy::ThicknessFromTrackPos(pos), b = NewThicknessFromTrackPos(pos);
            ++compared; if (std::memcmp(&a, &b, sizeof(float))) ++bad;
        }
        std::printf("thickness scale        %s: %d values (Mac slider, both directions; Windows trackbar), %d differ\n",
                    bad ? "FAIL" : "identical", compared, bad);
        ok = ok && !bad;
    }

    // The Custom preset's defaults and ranges.
    {
        const ClassicCustomPreset d = ClassicCustomPresetDefaults();
        bool pass = d.streams == 5 && d.colorMode == tiedyeColorMode && d.thickness == 10000.0f &&
                    d.rotSpeed == 1.0f && d.brightness == 1.0;
        ClassicCustomPreset lo = { 0, (ColorModes)99, 1.0f, -1.0f, 0.0 };
        ClassicCustomPreset hi = { 999, tiedyeColorMode, 1e6f, 9.0f, 9.0 };
        lo = ClampClassicCustomPreset(lo);
        hi = ClampClassicCustomPreset(hi);
        pass = pass && lo.streams == 1 && lo.colorMode == tiedyeColorMode && lo.thickness == 50.0f &&
               lo.rotSpeed == 0.0f && lo.brightness == 0.2 && hi.streams == MAX_SPARKS && hi.thickness == 10000.0f &&
               hi.rotSpeed == 4.0f && hi.brightness == 2.5;
        std::printf("custom defaults        %s: 5 streams, Tie-Dye, 10000, 1.00, 1.00; ranges 1..%d, 50..10000, 0..4, 0.2..2.5\n",
                    pass ? "identical" : "FAIL", MAX_SPARKS);
        ok = ok && pass;
    }

    // A NaN takes the low end of its range (new code only; the comparisons are !(x >= lo)).
    {
        ClassicCustomPreset n = { 5, tiedyeColorMode, std::nanf(""), std::nanf(""), std::nan("") };
        n = ClampClassicCustomPreset(n);
        const bool pass = n.thickness == 50.0f && n.rotSpeed == 0.0f && n.brightness == 0.2 &&
                          ClassicThicknessFromUnit(std::nan("")) == 50.0f &&
                          ClassicUnitFromThickness(std::nanf("")) == 0.0;
        std::printf("custom NaN             %s: thickness, speed and brightness clamp to 50, 0, 0.2; both thickness helpers too\n",
                    pass ? "as intended" : "FAIL");
        ok = ok && pass;
    }

    // The lists both interfaces show.
    {
        bool pass = kClassicPresetCount == 9 && kClassicColorModeCount == 13 &&
                    std::strcmp(kClassicPresets[kClassicCustomPresetIndex].storageKey, "custom") == 0;
        for (int i = 0; pass && i < kClassicPresetCount; ++i) {
            pass = !std::strcmp(kClassicPresets[i].storageKey, legacy::kMacPresetKeys[i]) &&
                   !std::strcmp(kClassicPresets[i].storageKey, legacy::kWinPresetKeys[i]) &&
                   !std::strcmp(kClassicPresets[i].displayName, legacy::kMacPresetTitles[i]) &&
                   !std::strcmp(kClassicPresets[i].displayName, legacy::kWinPresetLabels[i]);
        }
        for (int i = 0; pass && i < kClassicColorModeCount; ++i)
            pass = !std::strcmp(kClassicColorModeNames[i], legacy::kColorModeLabels[i]);
        std::printf("interface lists        %s: 9 presets in the same order (Custom at %d), 13 colour modes\n",
                    pass ? "identical" : "FAIL", kClassicCustomPresetIndex);
        ok = ok && pass;
    }

    free(global);
    std::printf("%s\n", ok ? "PASS: the shared classic presets match the Mac's code, apart from the two intended changes"
                           : "FAIL");
    return ok ? 0 : 1;
}
