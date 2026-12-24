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

/* Star.cpp — The central attractor object of a Flurry scene.
 *
 * The Star moves along a 3-D Lissajous figure-eight path in UpdateStar; its
 * position each frame is computed from multiple cosine frequencies (11, 12, 23 Hz)
 * then rotated by two successive rotation matrices whose angle changes over time.
 * This gives the characteristic looping, drifting motion seen in the screensaver.
 *
 * All sparks and smoke particles are gravitationally drawn toward the star's
 * current position (the inverse-cube gravity in UpdateSmoke_SIMD uses it).
 */

#include "Flurry.h"

/* InitStar — randomises a star's starting position and dynamics.
 * The wide ±10000 position range is in world space; it places the star somewhere
 * along the Lissajous path at a random initial phase so instances look different. */
void InitStar(Star *s)
{
    int i;
    for (i=0;i<3;i++) {
        s->position[i] = RandFlt(-10000.0, 10000.0);
    }
    s->rotSpeed = RandFlt(0.4, 0.9);
    s->mystery = RandFlt(0.0, 10.0);
}

#define BIGMYSTERY 1800.0   // Denominator that maps mystery (0-10) into a unique phase fraction
#define MAXANGLES 16384     // Angular resolution; together with 12.0 sets the base angular frequency

/* UpdateStar — advances the star along its Lissajous path for the current frame.
 *
 * The path is computed in three stages:
 *   1. A 3-D Lissajous position using cosine frequencies 11, 12, 23 multiplied by
 *      an overall amplitude modulator (cf = sum of three cosines / 6 + 0.75).
 *      The asymmetric frequencies produce a figure-eight that never exactly repeats.
 *   2. Three successive rotation-matrix passes (XY, XZ, YZ planes) whose angles
 *      advance with time and are offset by the star's unique 'mystery' phase.
 *      This creates the slow tumbling of the orbit over time.
 *   3. A seraphDistance translation along Z so the star sits in front of the camera.
 *
 * The final position is written back into s->position[] for use by gravity in
 * UpdateSmoke_SIMD and by the spark orbit in UpdateSpark.
 */
void UpdateStar(global_info_t *global, flurry_info_t *flurry, Star *s)
{
    float rotationsPerSecond = (float) (2.0*M_PI*12.0/MAXANGLES) * s->rotSpeed /* speed control */;
    double thisPointInRadians;
    double thisAngle = flurry->fTime*rotationsPerSecond;
    float cf;
    double tmpX1,tmpY1,tmpZ1;
    double tmpX2,tmpY2,tmpZ2;
    double tmpX3,tmpY3,tmpZ3;
    double tmpX4,tmpY4,tmpZ4;
    double rotation;
    double cr;
    double sr;

    s->ate = 0;  // legacy flag; cleared here but never read in modern code

    // Amplitude modulator: three cosines at different frequencies → smooth envelope [0.75-1.25]
    cf = ((float) (cos(7.0*((flurry->fTime)*rotationsPerSecond))+cos(3.0*((flurry->fTime)*rotationsPerSecond))+cos(13.0*((flurry->fTime)*rotationsPerSecond))));
    cf /= 6.0f;
    cf += 0.75f;

    // Phase offset unique to this star instance (maps mystery into [0, 2π])
    thisPointInRadians = 2.0 * M_PI * (double) s->mystery / (double) BIGMYSTERY;

    // Stage 1: 3-D Lissajous position (frequencies 11, 12, 23 → never-repeating figure-eight)
    s->position[0] = 250.0f * cf * (float) cos(11.0 * (thisPointInRadians + (3.0*thisAngle)));
    s->position[1] = 250.0f * cf * (float) sin(12.0 * (thisPointInRadians + (4.0*thisAngle)));
    s->position[2] = 250.0f * (float) cos((23.0 * (thisPointInRadians + (12.0*thisAngle))));

    // Stage 2: three rotation-matrix passes (XY, XZ, YZ) that evolve with time
    rotation = thisAngle*0.501 + 5.01 * (double) s->mystery / (double) BIGMYSTERY;
    cr = cos(rotation);
    sr = sin(rotation);
    // Pass 1: rotate in XY plane
    tmpX1 = s->position[0] * cr - s->position[1] * sr;
    tmpY1 = s->position[1] * cr + s->position[0] * sr;
    tmpZ1 = s->position[2];
    // Pass 2: rotate in XZ plane
    tmpX2 = tmpX1 * cr - tmpZ1 * sr;
    tmpY2 = tmpY1;
    tmpZ2 = tmpZ1 * cr + tmpX1 * sr;
    // Pass 3: rotate in YZ plane and push forward by seraphDistance (depth offset)
    tmpX3 = tmpX2;
    tmpY3 = tmpY2 * cr - tmpZ2 * sr;
    tmpZ3 = tmpZ2 * cr + tmpY2 * sr + kFlurrySeraphDistance;

    // Stage 3: second rotation pass at a faster rate for extra tumbling motion
    rotation = thisAngle*2.501 + 85.01 * (double) s->mystery / (double) BIGMYSTERY;
    cr = cos(rotation);
    sr = sin(rotation);
    tmpX4 = tmpX3 * cr - tmpY3 * sr;
    tmpY4 = tmpY3 * cr + tmpX3 * sr;
    tmpZ4 = tmpZ3;

    s->position[0] = (float) tmpX4;
    s->position[1] = (float) tmpY4;
    s->position[2] = (float) tmpZ4;
}
