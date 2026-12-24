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

/* FlurryClassicPresets.cpp — the classic presets, shared by both platforms.
 * See FlurryClassicPresets.h for what lives here and why. */
#include "FlurryClassicPresets.h"
#include <cmath>
#include <cstdlib>
#include <cstring>

static const ClassicCustomPreset kClassicCustomDefaults = { 5, tiedyeColorMode, 10000.0f, 1.0f, 1.0 };

ClassicCustomPreset ClassicCustomPresetDefaults(void)
{
    return kClassicCustomDefaults;
}

ClassicCustomPreset ClampClassicCustomPreset(ClassicCustomPreset c)
{
    if (c.streams < 1)          c.streams = 1;
    if (c.streams > MAX_SPARKS) c.streams = MAX_SPARKS;
    if ((int)c.colorMode < (int)redColorMode || (int)c.colorMode > (int)darkColorMode) c.colorMode = tiedyeColorMode;
    /* The low checks are written !(x >= lo), ClampUnit's shape: a NaN fails every
     * comparison, so it takes the low end instead of passing through. For any other
     * value they act exactly as x < lo. */
    if (!(c.thickness >= 50.0f)) c.thickness = 50.0f;
    if (c.thickness > 10000.0f)  c.thickness = 10000.0f;
    if (!(c.rotSpeed >= 0.0f))   c.rotSpeed = 0.0f;
    if (c.rotSpeed > 4.0f)       c.rotSpeed = 4.0f;
    if (!(c.brightness >= 0.2))  c.brightness = 0.2;
    if (c.brightness > 2.5)      c.brightness = 2.5;
    return c;
}

float ClassicThicknessFromUnit(double t)
{
    if (!(t >= 0.0)) t = 0.0;   // a NaN too
    if (t > 1.0) t = 1.0;
    return (float)(50.0 * pow(200.0, t));
}

double ClassicUnitFromThickness(float thickness)
{
    double v = (double)thickness;
    if (!(v >= 50.0)) v = 50.0;   // a NaN too
    if (v > 10000.0) v = 10000.0;
    return log(v / 50.0) / log(200.0);
}

void DeleteFlurryInfo(flurry_info_t *flurry)
{
    if (!flurry) return;
    if (flurry->s) FlurryAlignedFree(flurry->s);
    free(flurry->star);
    for (int i = 0; i < MAX_SPARKS; i++) {
        free(flurry->spark[i]);
    }
}

void FreeFlurryList(flurry_info_t *list)
{
    while (list) {
        flurry_info_t *next = list->next;
        DeleteFlurryInfo(list);
        free(list);
        list = next;
    }
}

/* One complete flurry: its own SmokeV bank, one Star and MAX_SPARKS Sparks. The
 * flurryRandomSeed offsets fTime, so several flurries in one preset (RGB's three
 * layers) drift apart in phase and colour.
 *
 * Everything is zeroed when allocated. Some fields are written only once the
 * simulation runs (drag before the first UpdateFlurryList, Star::ate, Spark::color[3]
 * beyond numStreams); nothing reads them before that, and
 * tests/classic_presets_equivalence.cpp shows the output does not depend on them,
 * but zero rather than whatever the heap held makes that safe by construction.
 * Returns NULL, with nothing leaked, if any allocation fails; CreatePresetFlurries
 * skips a NULL flurry. The allocation order does not touch the random sequence, so
 * InitSmoke, InitStar and InitSpark still draw their numbers in the same order. */
flurry_info_t *NewFlurryInfo(global_info_t *global, int streams, ColorModes colour, float thickness, float speed, double bf)
{
    flurry_info_t *flurry = (flurry_info_t *)calloc(1, sizeof(flurry_info_t));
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
    flurry->drawExpansion = thickness;   // until the first step widens it (Flurry.h)
    flurry->currentColorMode = colour;
    flurry->briteFactor = bf;

    flurry->s    = (SmokeV *)FlurryAlignedAlloc(sizeof(SmokeV), 16);
    flurry->star = (Star *)calloc(1, sizeof(Star));
    if (!flurry->s || !flurry->star) {
        DeleteFlurryInfo(flurry);   // frees whichever of the two was allocated
        free(flurry);
        return NULL;
    }
    memset(flurry->s, 0, sizeof(SmokeV));
    InitSmoke(flurry->s, streams);

    InitStar(flurry->star);
    flurry->star->rotSpeed = speed;

    for (int i = 0; i < MAX_SPARKS; i++) {
        flurry->spark[i] = (Spark *)calloc(1, sizeof(Spark));
        if (!flurry->spark[i]) {
            DeleteFlurryInfo(flurry);   // spark[] is zeroed, so the rest free as NULL
            free(flurry);
            return NULL;
        }
        InitSpark(flurry->spark[i]);
        flurry->spark[i]->mystery = 1800 * (i + 1) / 13;
        UpdateSpark(global, flurry, flurry->spark[i]);
    }

    flurry->next = NULL;
    return flurry;
}

flurry_info_t *CreatePresetFlurries(global_info_t *global, const char *preset, const ClassicCustomPreset *custom)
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

    if (ClassicNameEquals(p, "random"))           preset_num = (int)(rand() % PRESET_MAX);
    else if (ClassicNameEquals(p, "water"))       preset_num = PRESET_WATER;
    else if (ClassicNameEquals(p, "fire"))        preset_num = PRESET_FIRE;
    else if (ClassicNameEquals(p, "psychedelic")) preset_num = PRESET_PSYCHEDELIC;
    else if (ClassicNameEquals(p, "rgb"))         preset_num = PRESET_RGB;
    else if (ClassicNameEquals(p, "binary"))      preset_num = PRESET_BINARY;
    else if (ClassicNameEquals(p, "insane"))      preset_num = PRESET_INSANE;
    else if (ClassicNameEquals(p, "custom"))      preset_num = PRESET_CUSTOM;

    switch (preset_num) {
        case PRESET_CUSTOM: {
            /* Clamped here, so a Custom preset from any source (the saved
             * settings, an imported file) builds within the panel's ranges
             * (ClampClassicCustomPreset), whatever its caller did. */
            const ClassicCustomPreset c = ClampClassicCustomPreset(custom ? *custom : kClassicCustomDefaults);
            flurry_info_t *f = NewFlurryInfo(global, c.streams, c.colorMode, c.thickness, c.rotSpeed, c.brightness);
            if (f) { f->next = head; head = f; }
            break;
        }
        case PRESET_WATER:
            for (int i = 0; i < 9; i++) {
                flurry_info_t *f = NewFlurryInfo(global, 1, blueColorMode, 100.0f, 2.0f, 2.0);
                if (f) { f->next = head; head = f; }
            }
            break;
        case PRESET_FIRE: {
            flurry_info_t *f = NewFlurryInfo(global, 12, slowCyclicColorMode, 10000.0f, 0.0f, 1.0);
            if (f) { f->next = head; head = f; }
            break;
        }
        case PRESET_PSYCHEDELIC: {
            flurry_info_t *f = NewFlurryInfo(global, 10, rainbowColorMode, 200.0f, 2.0f, 1.0);
            if (f) { f->next = head; head = f; }
            break;
        }
        case PRESET_RGB: {
            flurry_info_t *f;
            f = NewFlurryInfo(global, 3, redColorMode,   100.0f, 0.8f, 1.0); if (f) { f->next = head; head = f; }
            f = NewFlurryInfo(global, 3, greenColorMode, 100.0f, 0.8f, 1.0); if (f) { f->next = head; head = f; }
            f = NewFlurryInfo(global, 3, blueColorMode,  100.0f, 0.8f, 1.0); if (f) { f->next = head; head = f; }
            break;
        }
        case PRESET_BINARY: {
            flurry_info_t *f;
            f = NewFlurryInfo(global, 16, tiedyeColorMode, 1000.0f, 0.5f, 1.0); if (f) { f->next = head; head = f; }
            f = NewFlurryInfo(global, 16, tiedyeColorMode, 1000.0f, 1.5f, 1.0); if (f) { f->next = head; head = f; }
            break;
        }
        case PRESET_INSANE: {
            flurry_info_t *f = NewFlurryInfo(global, 64, tiedyeColorMode, 1000.0f, 0.5f, 0.5);
            if (f) { f->next = head; head = f; }
            break;
        }
        case PRESET_CLASSIC:
        default: {
            flurry_info_t *f = NewFlurryInfo(global, 5, tiedyeColorMode, 10000.0f, 1.0f, 1.0);
            if (f) { f->next = head; head = f; }
            break;
        }
    }
    return head;
}

/* fDeltaTime is capped at 50 ms, so a pause (sleep, a window switch) is not one huge
 * step, and drag is recomputed from it each frame, so it holds at any frame rate.
 * Audio speeds the star's rotation (treble, beats) and widens the streams (bass,
 * beats) for this step only; both are restored afterwards. The rotation is used in
 * the step, but the width only when the smoke is drawn, after this returns, so the
 * widened width is kept in drawExpansion for the draw (C12.19.2026b, 2026-12-20, from
 * Gemini's review): restored at once, the widening never reached the screen. */
void UpdateFlurryList(global_info_t *global, flurry_info_t *list, const AudioReactiveFrame &audio)
{
    for (flurry_info_t *flurry = list; flurry; flurry = flurry->next) {
        flurry->dframe++;
        flurry->fOldTime = flurry->fTime;
        flurry->fTime = TimeInSecondsSinceStart() + flurry->flurryRandomSeed;
        flurry->fDeltaTime = flurry->fTime - flurry->fOldTime;
        if (flurry->fDeltaTime > 0.05) flurry->fDeltaTime = 0.05;
        if (flurry->fDeltaTime < 0.0)  flurry->fDeltaTime = 0.0;
        // Frame-rate-independent drag: 0.9965^(dt*85) ≈ 0.74 at 60 fps
        flurry->drag = (float)pow(0.9965, flurry->fDeltaTime * 85.0);

        float origRotSpeed  = flurry->star->rotSpeed;
        float origExpansion = flurry->streamExpansion;
        if (audio.active) {
            flurry->star->rotSpeed  = origRotSpeed  * (1.0f + 0.85f * audio.treble + 0.65f * audio.beatPulse);
            flurry->streamExpansion = origExpansion * (1.0f + 0.75f * audio.bass   + 0.50f * audio.beatPulse);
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
        flurry->drawExpansion   = flurry->streamExpansion;   // the widened width, for DrawSmoke_Scalar
        flurry->star->rotSpeed  = origRotSpeed;
        flurry->streamExpansion = origExpansion;
    }
}

/* decay = 1 - e^(-5dt) is about 0.08 at 60 fps and 0.04 at 120 fps. The fade's alpha
 * is capped at 0.25 so a trail never vanishes in one frame, and the smoke brightens
 * with decay so the integrated brightness stays about constant at any frame rate. */
ClassicFrameFade ClassicFadeForFrame(double dt, const AudioReactiveFrame &audio)
{
    if (dt > 0.05) dt = 0.05;
    if (dt < 0.0)  dt = 0.0;
    ClassicFrameFade out;
    out.dt = dt;
    const double decay = 1.0 - exp(-5.0 * dt);
    out.alpha = (float)decay;
    if (out.alpha > 0.25f) out.alpha = 0.25f;
    const double audioBrite = audio.active ? (0.78 + 0.65 * (double)audio.overall + 0.45 * (double)audio.beatPulse) : 1.0;
    out.brite = decay * 5.805 * audioBrite;
    return out;
}
