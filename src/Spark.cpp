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

/* Spark.cpp — Orbital light sources that anchor and colour the smoke streams.
 *
 * Each active stream gets one Spark.  Sparks orbit the star on the same
 * Lissajous path as the star but at fieldRange radius (1000 world units),
 * creating a cluster of moving attractors around which smoke particles swirl.
 *
 * UpdateSpark computes both the colour and the position each physics tick.
 *
 * The spark colours are fed into smoke particle tinting (each newly spawned
 * particle inherits its owning spark's colour) and into the Windows Dynamic
 * Lighting / LampArray RGB sync (Flurry.cpp RgbSyncThreadProc).
 */

#include "Flurry.h"

/* InitSpark — sets an initial random position in a ±100 world-unit cube.
 * The position is overwritten on the very first UpdateSpark call; this just
 * prevents the spark from being at the origin before its first tick. */
void InitSpark(Spark *s)
{
	int i;
	for (i = 0; i < 3; i++)
	{
		s->position[i] = RandFlt(-100.0, 100.0);
	}
}

#define BIGMYSTERY 1800.0
#define MAXANGLES 16384

/* UpdateSpark — advances the spark's colour and 3-D position for the current frame.
 *
 * Colour is computed as a base RGB (from the colour mode) plus a small per-channel
 * cosine wobble keyed to the spark's 'mystery' phase and the current time.
 * cycleTime controls how quickly the whole-scene hue rotates:
 *   rainbow = 1.5 s, tiedye = 4.5 s, cyclic = 20 s, slowCyclic = 120 s.
 * Fixed hue modes (red…yellow) lock colorTime to a position in the cycle so the
 * hue stays within a narrow range rather than sweeping.
 *
 * Position follows the same Lissajous + rotation-matrix pipeline as UpdateStar
 * but uses fieldRange (1000) instead of 250 for the orbit radius, so sparks
 * orbit at a wider radius around the star's current position.
 *
 * A tiny RandBell noise kick is added to each axis (fieldCoherence = 0, so
 * the kick is 0 in this release; kept for future configuration).
 *
 * s->delta[] is set to the velocity (position change / deltaTime) so that
 * DrawSmoke_Scalar can use it to tilt new particle quads along the direction
 * of motion.
 */
void UpdateSpark(global_info_t *global, flurry_info_t *flurry, Spark *s)
{
    const float rotationsPerSecond = (float)(2.0 * M_PI * kFlurryFieldSpeed / MAXANGLES);
    double thisPointInRadians;
    double thisAngle = flurry->fTime * rotationsPerSecond;
    float cf;
    int i;
    double tmpX1, tmpY1, tmpZ1;
    double tmpX2, tmpY2, tmpZ2;
    double tmpX3, tmpY3, tmpZ3;
    double tmpX4, tmpY4, tmpZ4;
    double rotation;
    double cr;
    double sr;
    float cycleTime = 20.0f;
    float colorRot;
    float redPhaseShift;
    float greenPhaseShift; 
    float bluePhaseShift;
    float baseRed;
    float baseGreen;
    float baseBlue;
    float colorTime;
    
    float old[3];
    
    if (flurry->currentColorMode == rainbowColorMode) {
        cycleTime = 1.5f;
    } else if (flurry->currentColorMode == tiedyeColorMode) {
        cycleTime = 4.5f;
    } else if (flurry->currentColorMode == cyclicColorMode) {
        cycleTime = 20.0f;
    } else if (flurry->currentColorMode == slowCyclicColorMode) {
        cycleTime = 120.0f;
    }
    colorRot = (float)(2.0 * M_PI / cycleTime);
    redPhaseShift = 0.0f;
    greenPhaseShift = cycleTime / 3.0f; 
    bluePhaseShift = cycleTime * 2.0f / 3.0f;
    colorTime = (float)flurry->fTime;
    if (flurry->currentColorMode == whiteColorMode) {
        baseRed = 0.1875f;
        baseGreen = 0.1875f;
        baseBlue = 0.1875f;
    } else if (flurry->currentColorMode == multiColorMode) {
        baseRed = 0.0625f;
        baseGreen = 0.0625f;
        baseBlue = 0.0625f;
    } else if (flurry->currentColorMode == darkColorMode) {
        baseRed = 0.0f;
        baseGreen = 0.0f;
        baseBlue = 0.0f;
    } else {
        if (flurry->currentColorMode < slowCyclicColorMode) {
            colorTime = (flurry->currentColorMode / 6.0f) * cycleTime;
        } else {
            colorTime = (float)(flurry->fTime + flurry->flurryRandomSeed);
        }
        baseRed = 0.109375f * ((float)cos((colorTime + redPhaseShift) * colorRot) + 1.0f);
        baseGreen = 0.109375f * ((float)cos((colorTime + greenPhaseShift) * colorRot) + 1.0f);
        baseBlue = 0.109375f * ((float)cos((colorTime + bluePhaseShift) * colorRot) + 1.0f);
    }
    
    for (i = 0; i < 3; i++) {
        old[i] = s->position[i];
    }
    
    cf = ((float)(cos(7.0 * ((flurry->fTime) * rotationsPerSecond)) + cos(3.0 * ((flurry->fTime) * rotationsPerSecond)) + cos(13.0 * ((flurry->fTime) * rotationsPerSecond))));
    cf /= 6.0f;
    cf += 2.0f;
    thisPointInRadians = 2.0 * M_PI * (double)s->mystery / (double)BIGMYSTERY;
    
    s->color[0] = baseRed + 0.0625f * (0.5f + (float)cos((15.0 * (thisPointInRadians + 3.0 * thisAngle))) + (float)sin((7.0 * (thisPointInRadians + thisAngle))));
    s->color[1] = baseGreen + 0.0625f * (0.5f + (float)sin(((thisPointInRadians) + thisAngle)));
    s->color[2] = baseBlue + 0.0625f * (0.5f + (float)cos((37.0 * (thisPointInRadians + thisAngle))));
    // Lissajous orbit at fieldRange radius (sparks orbit wider than the star path)
    s->position[0] = kFlurryFieldRange * cf * (float)cos(11.0 * (thisPointInRadians + (3.0 * thisAngle)));
    s->position[1] = kFlurryFieldRange * cf * (float)sin(12.0 * (thisPointInRadians + (4.0 * thisAngle)));
    s->position[2] = kFlurryFieldRange * (float)cos((23.0 * (thisPointInRadians + (12.0 * thisAngle))));
    
    rotation = thisAngle * 0.501 + 5.01 * (double)s->mystery / (double)BIGMYSTERY;
    cr = cos(rotation);
    sr = sin(rotation);
    tmpX1 = s->position[0] * cr - s->position[1] * sr;
    tmpY1 = s->position[1] * cr + s->position[0] * sr;
    tmpZ1 = s->position[2];
    
    tmpX2 = tmpX1 * cr - tmpZ1 * sr;
    tmpY2 = tmpY1;
    tmpZ2 = tmpZ1 * cr + tmpX1 * sr;
    
    tmpX3 = tmpX2;
    tmpY3 = tmpY2 * cr - tmpZ2 * sr;
    tmpZ3 = tmpZ2 * cr + tmpY2 * sr + kFlurrySeraphDistance;
    
    rotation = thisAngle * 2.501 + 85.01 * (double)s->mystery / (double)BIGMYSTERY;
    cr = cos(rotation);
    sr = sin(rotation);
    tmpX4 = tmpX3 * cr - tmpY3 * sr;
    tmpY4 = tmpY3 * cr + tmpX3 * sr;
    tmpZ4 = tmpZ3;
    
    s->position[0] = (float)tmpX4 + RandBell(5.0f * kFlurryFieldCoherence);
    s->position[1] = (float)tmpY4 + RandBell(5.0f * kFlurryFieldCoherence);
    s->position[2] = (float)tmpZ4 + RandBell(5.0f * kFlurryFieldCoherence);

    if (flurry->fDeltaTime > 1e-6) {
        for (i = 0; i < 3; i++) {
            s->delta[i] = (s->position[i] - old[i]) / (float)flurry->fDeltaTime;
        }
    } else {
        for (i = 0; i < 3; i++) {
            s->delta[i] = 0.0f;
        }
    }
}