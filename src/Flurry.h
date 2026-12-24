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

/* Flurry.h — Central type definitions and shared constants for ModernFlurry.
 *
 * This file is the shared spine of the cross-platform screensaver.  It defines:
 *   • global_info_t  — per-window GPU renderer + simulation state (platform-branched)
 *   • flurry_info_t  — one "flurry" scene: a star, N sparks, and a smoke particle bank
 *   • SmokeParticleV / SmokeV — SIMD Structure-of-Arrays particle storage
 *   • Star, Spark     — the attractor and orbital light sources
 *   • ColorModes      — the preset colour-cycle enum
 *   • Physics constants (gravity, fieldRange, etc.) that all simulation files share
 *
 * The file includes the platform renderer header (D3D11Renderer.h or MetalRenderer.h)
 * so that global_info_t can embed the renderer struct without a forward declaration.
 */
#pragma once

#ifndef __FLURRY_H__
#define __FLURRY_H__

#ifndef __private_extern__
#define __private_extern__
#endif

#include "stdafx.h"

#ifdef _WIN32
    #include "Resource.h"
    #include "D3D11Renderer.h"
    #ifndef IDC_MULTIMON
    #define IDC_MULTIMON 2100
    #endif
    #ifndef IDC_HDR
    #define IDC_HDR      2101
    #endif
#elif defined(__APPLE__)
    #include "MetalRenderer.h"
#endif

#define MAX_MONITORS 16

typedef struct _global_info_t global_info_t;
typedef struct _flurry_info_t flurry_info_t;

/* How the screensaver distributes its simulation across monitors.
 * On Windows, EnumDisplayMonitors gives one viewport per physical screen.
 * On macOS, each ScreenSaverView instance gets one screen; Span/Mirror
 * share a single gSharedFlurry state via a lock in FlurryMac.mm. */
typedef enum _MultiMonMode {
	MULTIMON_SPAN = 0,      // Single flurry spanning the entire virtual desktop
	MULTIMON_MIRROR = 1,    // Same flurry distributed identically to each monitor
	MULTIMON_SEPARATE = 2   // Separate independent flurry on each monitor
} MultiMonMode;

#ifdef _WIN32
typedef struct _monitor_viewport_t {
	int x;
	int y;
	int width;
	int height;
	flurry_info_t *flurry;
} MonitorViewport;
#endif

/* Cross-platform 16-byte aligned allocation for SIMD structs (SmokeV).
 * SmokeParticleV requires 16-byte alignment for SSE2 / NEON loads to work
 * correctly without generating unaligned-access exceptions. */
static inline void *FlurryAlignedAlloc(size_t size, size_t alignment)
{
#ifdef _WIN32
	return _aligned_malloc(size, alignment);
#else
	void *ptr = NULL;
	if (posix_memalign(&ptr, alignment, size) != 0) {
		return NULL;
	}
	return ptr;
#endif
}

static inline void FlurryAlignedFree(void *ptr)
{
#ifdef _WIN32
	_aligned_free(ptr);
#else
	free(ptr);
#endif
}

#define MIN_(a, b)  (((a) < (b)) ? (a) : (b))
#define MAX_(a, b)  (((a) > (b)) ? (a) : (b))

#ifdef _WIN32
#define random() rand()
#endif

/* RandFlt: uniform random float in [min, max].
 * RandBell: approximately bell-distributed random in [-scale, +scale].
 * Three samples summed and normalised approximates a Gaussian (Central Limit Theorem);
 * used for the noise kick added to spark positions each frame. */
#define RandFlt(min, max) (min + (max - min) * rand() / (float) RAND_MAX)
#define RandBell(scale) (scale * (1.0f - (rand() + rand() + rand()) / ((float) RAND_MAX * 1.5f)))

/* floatToVector / intToVector — SIMD lane-reinterpretation unions.
 * Each holds 4 values (one per SIMD lane) and can be read as either
 * a plain C array (.f[] / .i[]) or cast to a platform SIMD register.
 * The 16-byte alignment is mandatory for SSE2 _mm_load_ps / NEON vld1q_f32. */
typedef union alignas(16) {
    float		f[4];
} floatToVector;

typedef union alignas(16) {
    unsigned int	i[4];
} intToVector;

/* SmokeParticleV — Structure-of-Arrays particle slot holding FOUR particles simultaneously.
 *
 * The screensaver spawns thousands of smoke particles, so the physics loop in
 * UpdateSmoke_SIMD processes them 4-at-a-time using SSE2 (Windows/x64) or NEON
 * (macOS/Apple Silicon).  Each SmokeParticleV slot therefore stores 4 particles in
 * parallel SoA fields, e.g. position[0].f[] holds the X coordinates of particles
 * 0-3 in that slot, allowing one SIMD add/multiply to advance all four at once.
 *
 * Fields:
 *   color[4]       — RGBA per particle (colour computed by spark colour mode)
 *   position[3]    — current 3-D world position (X, Y, Z lanes)
 *   oldposition[3] — previous position used to draw streak quads between frames
 *   delta[3]       — velocity accumulated from gravity and drag
 *   dead           — non-zero means the slot is free and should be respawned
 *   age            — seconds since birth; particles older than 2.5 s are killed
 *   animFrame      — atlas tile index (0-63) cycling the smoke puff animation
 *   streamId       — which spark stream this particle belongs to (bias gravity)
 */
typedef struct alignas(16) SmokeParticleV
{
	floatToVector color[4];
	floatToVector position[3];
	floatToVector oldposition[3];
	floatToVector delta[3];
	intToVector dead;
	floatToVector age;
	intToVector animFrame;
	intToVector streamId;
} SmokeParticleV;

#define NUMSMOKEPARTICLES MAX_SMOKE_QUADS

/* SmokeV — the entire smoke particle bank for one flurry scene.
 *
 * Holds NUMSMOKEPARTICLES / 4 SmokeParticleV slots (each slot = 4 particles),
 * plus the spawn-cursor fields needed to cycle through slots in round-robin order.
 *
 *   p[]               — the SIMD particle slots (all particles for this flurry)
 *   nextParticle      — slot index where the next spawned particle will go
 *   nextSubParticle   — lane index (0-3) within that slot
 *   lastParticleTime  — timestamp of the last spawn; spawn is throttled to ~121 Hz
 *   firstTime         — flag cleared after the first frame to skip the spawn delay
 *   frame             — frame counter (unused in physics, kept for debugging)
 *   old[3]            — previous star position used to interpolate spawn origin
 */
typedef struct alignas(16) SmokeV
{
	SmokeParticleV p[NUMSMOKEPARTICLES/4];
	int nextParticle;
    int nextSubParticle;
	double lastParticleTime;
	int firstTime;
	long frame;
	float old[3];
} SmokeV;

void InitSmoke(SmokeV *s, int numStreams);
void UpdateSmoke_SIMD(global_info_t *global, flurry_info_t *flurry, SmokeV *s);
#define UpdateSmoke_SSE2 UpdateSmoke_SIMD
void DrawSmoke_Scalar(global_info_t *global, const flurry_info_t *flurry, const SmokeV *s, float brightness, float viewW, float viewH);

/* Star — the central attractor of a flurry scene.
 * The star moves along a 3-D Lissajous figure-eight path (see UpdateStar).
 * All sparks and smoke particles are gravitationally drawn toward it.
 *
 *   position[3] — current world-space location
 *   mystery     — per-instance phase offset (0-10) that makes each Star's path unique
 *   rotSpeed    — multiplier on the rotation matrices; slows/speeds the whole scene
 *   ate         — legacy flag cleared each frame (unused, kept for ABI compat)
 */
typedef struct Star
{
	float position[3];
	float mystery;
	float rotSpeed;
	int ate;
} Star;

void UpdateStar(global_info_t *global, flurry_info_t *flurry, Star *s);
void InitStar(Star *s);

/* Spark — an orbital light source that smoke particles are attracted to.
 * Each active stream gets one Spark.  Sparks orbit the star on a Lissajous
 * path at fieldRange radius (see UpdateSpark) and emit their colour into the
 * smoke via streamBias gravity.  Their colour is used both for particle tinting
 * and (on Windows) the Dynamic Lighting / LampArray RGB sync.
 *
 *   position[3] — world-space location, updated each frame
 *   mystery     — per-spark integer phase offset for unique orbit timing
 *   delta[3]    — velocity (position change / deltaTime), used as a direction hint
 *   color[4]    — RGBA colour emitted by this spark; set white each frame then recoloured
 */
typedef struct Spark
{
    float position[3];
    int mystery;
    float delta[3];
    float color[4];
} Spark;

void InitSpark(Spark *s);
void UpdateSpark(global_info_t *info, flurry_info_t *flurry, Spark *s);

/* ColorModes — the colour palette / cycle algorithm used for all sparks in a scene.
 * Fixed hue modes (red…yellow) oscillate slowly within a narrow HSV range.
 * Cyclic modes (slowCyclic…rainbow) sweep the hue over a cycle period that decreases
 * from 120 s (slowCyclic) through to ~1.5 s (rainbow).
 * tiedyeColorMode is the default (Classic preset): vivid hue spread across streams.
 * multiColorMode assigns each spark a different fixed hue using the golden angle.
 * darkColorMode is a deep indigo variant tuned for OLED/dark-room viewing. */
typedef enum _ColorModes
{
	redColorMode = 0,
	magentaColorMode,
	blueColorMode,
	cyanColorMode,
	greenColorMode,
	yellowColorMode,
	slowCyclicColorMode,
	cyclicColorMode,
	tiedyeColorMode,
	rainbowColorMode,
	whiteColorMode,
	multiColorMode,
	darkColorMode
} ColorModes;

/* Physics constants (tuned from the original Calum Robinson Flurry values).
 *
 * kFlurryGravity          — inverse-cube gravitational constant in the smoke attractor formula
 * kFlurryIncohesion       — per-frame random position noise applied to sparks (coherence ≈ 0 = chaotic)
 * kFlurryColorIncoherence — per-frame random hue jitter applied to spark colours
 * kFlurryStreamSpeed      — initial speed of a newly spawned smoke particle (px / s)
 * kFlurryFieldCoherence   — legacy; kept zero (fully incoherent spark field)
 * kFlurryFieldSpeed       — angular speed of the spark orbit (frequency multiplier)
 * kFlurryNumParticles     — legacy; particle count is now MAX_SMOKE_QUADS via the SIMD bank
 * kFlurryStarSpeed        — initial randomisation range for star position (±starSpeed * 1000)
 * kFlurrySeraphDistance   — distance the star is displaced from the orbit origin (depth offset)
 * kFlurryStreamSize       — spread multiplier for the smoke quad size (streamExpansion scales this)
 * kFlurryFieldRange       — radius of the spark orbit around the star (world units)
 * kFlurryStreamBias       — extra gravitational bias applied when a particle belongs to its own stream
 *
 * These were lowercase macros (#define streamSpeed 450.0), which rewrote any identifier of
 * the same name in every file included after this one: the modern presets' field
 * FlurryPresetConfig::streamSpeed became `float 450.0`, and the Windows build broke as soon
 * as Flurry.cpp included the modern headers after this file (2026-12-15). As prefixed,
 * typed constants they cannot collide with anything. Types and values are the literals'
 * own, so the classic simulation compiles to the same code: kFlurryStreamSpeed stays a
 * double and kFlurryFieldCoherence an int, as 450.0 and 0 were.
 */
static constexpr float  kFlurryGravity          = 1500000.0f;
static constexpr float  kFlurryIncohesion       = 0.07f;
static constexpr float  kFlurryColorIncoherence = 0.15f;
static constexpr double kFlurryStreamSpeed      = 450.0;
static constexpr int    kFlurryFieldCoherence   = 0;
static constexpr float  kFlurryFieldSpeed       = 12.0f;
static constexpr int    kFlurryNumParticles     = 250;
static constexpr int    kFlurryStarSpeed        = 50;
static constexpr float  kFlurrySeraphDistance   = 2000.0f;
static constexpr float  kFlurryStreamSize       = 25000.0f;
static constexpr float  kFlurryFieldRange       = 1000.0f;
static constexpr float  kFlurryStreamBias       = 7.0f;

#define MAX_SPARKS 64

/* flurry_info_t — one complete simulation scene.
 * A preset can build a linked list of these (e.g. Water = 9 nodes, RGB = 3 nodes);
 * each node has its own star, sparks and smoke bank, rendered independently but
 * within the same frame.  Multiple flurry_info_t nodes share the same global_info_t
 * GPU resources via the draw functions.
 *
 *   next            — singly-linked list pointer (NULL = last node)
 *   currentColorMode— which colour algorithm UpdateSpark uses this scene
 *   s               — pointer to the aligned SmokeV particle bank (heap-allocated)
 *   star            — the central Lissajous attractor
 *   spark[]         — up to MAX_SPARKS orbital light sources (numStreams are active)
 *   streamExpansion — scales the smoke quad size; large values give wide filaments
 *   drawExpansion   — streamExpansion as the smoke is drawn: UpdateFlurryList widens it
 *                     with the audio for the frame, and DrawSmoke_Scalar reads it
 *                     (C12.19.2026b, 2026-12-20; the widening never reached the screen
 *                     while it lived in streamExpansion, which is restored after the step)
 *   numStreams       — how many sparks (and smoke streams) are active in this scene
 *   flurryRandomSeed— phase offset added to fTime so instances look different at t=0
 *   fTime           — current simulation time in seconds (may differ from wall clock)
 *   fOldTime        — previous frame's fTime, used to compute fDeltaTime
 *   fDeltaTime      — elapsed seconds this frame (clamped to [0, 0.05])
 *   briteFactor     — per-scene brightness multiplier applied at draw time
 *   drag            — per-frame velocity decay factor computed from fDeltaTime
 *   dframe          — debug frame counter
 */
struct _flurry_info_t {
	flurry_info_t *next;
	ColorModes currentColorMode;
	SmokeV *s;
	Star *star;
	Spark *spark[MAX_SPARKS];
	float streamExpansion;
	float drawExpansion;
	int numStreams;
	double flurryRandomSeed;
	double fTime;
	double fOldTime;
	double fDeltaTime;
	double briteFactor;
	float drag;
	int dframe;
};

struct _global_info_t {
#ifdef _WIN32
	HWND hWnd;

	HANDLE renderThread;
	volatile LONG stopRequested;
	volatile LONG resizePending;
	volatile LONG pendingWidth;
	volatile LONG pendingHeight;
	volatile LONG lowPowerMode;

	float sys_glWidth;
	float sys_glHeight;

	D3D11Renderer renderer;
	SmokeVertex *smokeVertices;

	MultiMonMode multiMonMode;
	HdrMode hdrMode;
	MonitorViewport monitors[MAX_MONITORS];
	int monitorCount;
	PresentMonitorInfo presentMonitors[MAX_MONITORS];
	int presentMonitorCount;

	int hasOldFrameTime;
	double oldFrameTime;

	flurry_info_t *flurry;
#elif defined(__APPLE__)
	float sys_glWidth;
	float sys_glHeight;

	MetalRenderer *metalRenderer;
	SmokeVertex *smokeVertices;

	MultiMonMode multiMonMode;
	HdrMode hdrMode;

	int hasOldFrameTime;
	double oldFrameTime;

	flurry_info_t *flurry;
#endif
};

/* FastDistance2D — approximate 2-D Euclidean distance without sqrt.
 * Uses the Chebyshev + correction formula: dist ≈ max + 0.4142 * min.
 * The expanded form here (mn * coefficients) achieves the same approximation
 * with a maximum error of about 4%.  Used in DrawSmoke_Scalar for perspective
 * projection checks where precision is not critical but throughput is.
 */
static inline float FastDistance2D(float x, float y)
{
	float mn;
	x = (x < 0.0f) ? -x : x;
	y = (y < 0.0f) ? -y : y;
	mn = x < y ? x : y;
	return (x + y - (mn * 0.5f) - (mn * 0.25f) + (mn * 0.0625f));
}

double currentTime(void);
double TimeInSecondsSinceStart(void);
void MakeTexture(global_info_t *global);

#ifdef _WIN32
void init_flurry(global_info_t *global);
int  draw_flurry(global_info_t *global);
void release_flurry(global_info_t *global);
void reshape_flurry(global_info_t *global, int width, int height);

BOOL WINAPI ReadPresetFromRegistry();
BOOL WINAPI WritePresetToRegistry(const char* preset);
BOOL WINAPI WriteMultiMonToRegistry(MultiMonMode mode);
BOOL WINAPI WriteHdrModeToRegistry(HdrMode mode);
BOOL InitPresetList(HWND hwndDlg);
BOOL InitMultiMonList(HWND hwndDlg);
BOOL InitHdrModeList(HWND hwndDlg);
#endif

#define DEF_PRESET     "classic"
#define DEF_BRIGHTNESS "8"

#endif /* __FLURRY_H__ */