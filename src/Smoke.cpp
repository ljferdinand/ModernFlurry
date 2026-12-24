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

/* Smoke.cpp — NEON (Apple Silicon) and SSE2 (Windows x64) smoke physics engine.
 *
 * This file contains the two most performance-critical functions in Flurry:
 *
 *   UpdateSmoke_SIMD — per-frame physics tick.
 *     Processes NUMSMOKEPARTICLES (2000) particles in groups of four using
 *     SIMD intrinsics.  Each group maps to one SmokeParticleV slot (Structure of
 *     Arrays layout).  For every spark it applies an inverse-cube gravitational
 *     force, then applies drag and clamps velocity.  Particles age out after 2.5 s
 *     or if they exceed the speed cap.  New particles are spawned at ~121 Hz at the
 *     star's current position, inheriting their owning spark's colour.
 *
 *   DrawSmoke_Scalar — CPU-side quad builder.
 *     Projects each live particle from 3-D world space to 2-D screen space, orients
 *     a textured quad along the particle's velocity direction, and writes four
 *     SmokeVertex structs into a pre-allocated vertex buffer.  The buffer is then
 *     handed to MetalRenderer_DrawSmoke (macOS) or D3D11Renderer_DrawSmoke (Windows)
 *     for a single instanced draw call.
 *
 * The NEON and SSE2 paths are functionally identical; the platform branch is chosen
 * at compile time by the __ARM_NEON / __aarch64__ versus everything-else guards.
 */

#include "Flurry.h"

/* InitSmoke — zeroes the SmokeV bank and prepares it for the first physics tick.
 * streamId assignment round-robins particles across the available spark streams so
 * each stream attracts roughly the same number of particles. */
void InitSmoke(SmokeV *s, int numStreams)
{
    int i, k;
    memset(s, 0, sizeof(SmokeV));

    s->nextParticle = 0;
    s->nextSubParticle = 0;
    s->lastParticleTime = 0.25;
    s->firstTime = 1;
    s->frame = 0;
    for (i = 0; i < 3; i++) {
        s->old[i] = RandFlt(-100.0f, 100.0f);
    }

    int streams = (numStreams > 0) ? numStreams : 1;
    for (i = 0; i < NUMSMOKEPARTICLES / 4; i++) {
        for (k = 0; k < 4; k++) {
            s->p[i].dead.i[k] = 1;
            s->p[i].streamId.i[k] = (unsigned int)((i * 4 + k) % streams);
        }
    }
}

/* UpdateSmoke_SIMD — full per-frame smoke physics tick (NEON on ARM, SSE2 on x86).
 *
 * Per-slot (4 particles at a time) the loop:
 *   1. Skips if all 4 particles are dead (early-out saves most of the work).
 *   2. For each spark: computes vector from particle to spark, computes 1/r³ via a
 *      one-step Newton-Raphson refined rsqrt, applies a bias for the particle's own
 *      stream (streamBias), and accumulates a gravitational velocity impulse.
 *   3. Applies per-frame drag (vV *= drag).
 *   4. Clamps: kills particles that exceed the speed cap (25,000,000 units²/s²) or
 *      that have aged past 2.5 s.
 *   5. Integrates position (vP += vV * dt) and stores oldposition.
 *   6. Advances the texture animFrame (0–63, wrapping).
 *
 * New particles are spawned at the top of the function at ~121 Hz (every 1/121 s)
 * from the star's current position with velocity proportional to the star's last-frame
 * displacement.  Each new particle gets its owning spark's colour ± colorIncoherence.
 */
void UpdateSmoke_SIMD(global_info_t *global, flurry_info_t *flurry, SmokeV *s)
{
    (void)global;
    int i, j;
    const int numStreams = flurry->numStreams;
    float sx = flurry->star->position[0];
    float sy = flurry->star->position[1];
    float sz = flurry->star->position[2];

    float sparkX[MAX_SPARKS];
    float sparkY[MAX_SPARKS];
    float sparkZ[MAX_SPARKS];
    for (j = 0; j < numStreams; j++) {
        sparkX[j] = flurry->spark[j]->position[0];
        sparkY[j] = flurry->spark[j]->position[1];
        sparkZ[j] = flurry->spark[j]->position[2];
    }

    s->frame++;

    if (!s->firstTime) {
        const double spawnInterval = 1.0 / 121.0;  // spawn rate: 121 particles/s per stream
        if (flurry->fTime - s->lastParticleTime >= spawnInterval) {
            // Inherit velocity from star's displacement scaled by 5 to give initial kick
            float dx = s->old[0] - sx;
            float dy = s->old[1] - sy;
            float dz = s->old[2] - sz;
            float deltax = dx * 5.0f;
            float deltay = dy * 5.0f;
            float deltaz = dz * 5.0f;

            for (i = 0; i < numStreams; i++) {
                int np = s->nextParticle;
                int nsp = s->nextSubParticle;
                SmokeParticleV *p = &s->p[np];

                p->delta[0].f[nsp] = deltax;
                p->delta[1].f[nsp] = deltay;
                p->delta[2].f[nsp] = deltaz;
                p->position[0].f[nsp] = sx;
                p->position[1].f[nsp] = sy;
                p->position[2].f[nsp] = sz;
                p->oldposition[0].f[nsp] = sx;
                p->oldposition[1].f[nsp] = sy;
                p->oldposition[2].f[nsp] = sz;

                // Kick the new particle toward its owning spark with per-particle speed variation
                float streamSpeedCoherenceFactor = MAX_(0.0f, 1.0f + RandBell(0.25f * kFlurryIncohesion));
                float sdx = sx - sparkX[i];
                float sdy = sy - sparkY[i];
                float sdz = sz - sparkZ[i];
                float rsquared = MAX_(sdx * sdx + sdy * sdy + sdz * sdz, 1e-6f);
                float f = (float)(kFlurryStreamSpeed * streamSpeedCoherenceFactor);
                float mag = f / sqrtf(rsquared);

                p->delta[0].f[nsp] -= sdx * mag;
                p->delta[1].f[nsp] -= sdy * mag;
                p->delta[2].f[nsp] -= sdz * mag;

                const float *sc = flurry->spark[i]->color;
                p->color[0].f[nsp] = sc[0] * (1.0f + RandBell(kFlurryColorIncoherence));
                p->color[1].f[nsp] = sc[1] * (1.0f + RandBell(kFlurryColorIncoherence));
                p->color[2].f[nsp] = sc[2] * (1.0f + RandBell(kFlurryColorIncoherence));
                p->color[3].f[nsp] = 0.85f * (1.0f + RandBell(0.5f * kFlurryColorIncoherence));
                p->age.f[nsp] = 0.0f;
                p->dead.i[nsp] = 0;
                p->animFrame.i[nsp] = (unsigned int)(random() & 63);

                s->nextSubParticle++;
                if (s->nextSubParticle == 4) {
                    s->nextParticle++;
                    s->nextSubParticle = 0;
                }
                if (s->nextParticle >= NUMSMOKEPARTICLES / 4) {
                    s->nextParticle = 0;
                    s->nextSubParticle = 0;
                }
            }

            s->lastParticleTime += spawnInterval;
            if (flurry->fTime - s->lastParticleTime > spawnInterval * 2.0) {
                s->lastParticleTime = flurry->fTime;
            }
        }
    } else {
        s->lastParticleTime = flurry->fTime;
        s->firstTime = 0;
    }

    s->old[0] = sx;
    s->old[1] = sy;
    s->old[2] = sz;

    const float dt = (float)flurry->fDeltaTime;
    const float gravMod = kFlurryGravity * dt * 42.5f;  // combined gravity impulse per frame

// ---- NEON path (Apple Silicon / AArch64) ----
#if defined(__ARM_NEON) || defined(__aarch64__)
    const float32x4_t vGravMod    = vdupq_n_f32(gravMod);
    const float32x4_t vGravBiased = vdupq_n_f32(gravMod * (1.0f + kFlurryStreamBias));  // own-stream bonus
    const float32x4_t vDrag       = vdupq_n_f32(flurry->drag);
    const float32x4_t vDt         = vdupq_n_f32(dt);
    const float32x4_t vMinR2      = vdupq_n_f32(1e-6f);
    const float32x4_t vMaxSpeedSq = vdupq_n_f32(25000000.0f);
    const float32x4_t vMaxAge     = vdupq_n_f32(2.5f);
    const uint32x4_t  vZeroU      = vdupq_n_u32(0);
    const uint32x4_t  vOneU       = vdupq_n_u32(1);
    const uint32x4_t  vMask63U    = vdupq_n_u32(63);

    for (i = 0; i < NUMSMOKEPARTICLES / 4; i++) {
        SmokeParticleV *p = &s->p[i];

        uint32x4_t vDead = vld1q_u32(p->dead.i);
        uint32x4_t vAliveMask = vceqq_u32(vDead, vZeroU);  // 0xFFFFFFFF for alive slots
        if (vmaxvq_u32(vAliveMask) == 0) {
            continue;  // all 4 dead — skip entire slot
        }

        float32x4_t vPx = vld1q_f32(p->position[0].f);
        float32x4_t vPy = vld1q_f32(p->position[1].f);
        float32x4_t vPz = vld1q_f32(p->position[2].f);

        float32x4_t vVx = vld1q_f32(p->delta[0].f);
        float32x4_t vVy = vld1q_f32(p->delta[1].f);
        float32x4_t vVz = vld1q_f32(p->delta[2].f);

        uint32x4_t vStreamId = vld1q_u32(p->streamId.i);

        for (j = 0; j < numStreams; j++) {
            float32x4_t vDx = vsubq_f32(vPx, vdupq_n_f32(sparkX[j]));
            float32x4_t vDy = vsubq_f32(vPy, vdupq_n_f32(sparkY[j]));
            float32x4_t vDz = vsubq_f32(vPz, vdupq_n_f32(sparkZ[j]));

            float32x4_t vR2 = vfmaq_f32(vfmaq_f32(vmulq_f32(vDx, vDx), vDy, vDy), vDz, vDz);
            vR2 = vmaxq_f32(vR2, vMinR2);

            // One Newton-Raphson step to refine the NEON rsqrt estimate to ~24-bit precision
            float32x4_t vInvR = vrsqrteq_f32(vR2);
            vInvR = vmulq_f32(vInvR, vrsqrtsq_f32(vmulq_f32(vR2, vInvR), vInvR));

            float32x4_t vInvR3 = vmulq_f32(vmulq_f32(vInvR, vInvR), vInvR);  // 1/r³

            // Particles in their own stream get a stronger pull (streamBias bonus)
            uint32x4_t vBiasMask = vceqq_u32(vStreamId, vdupq_n_u32((uint32_t)j));
            float32x4_t vF   = vbslq_f32(vBiasMask, vGravBiased, vGravMod);
            float32x4_t vMag = vmulq_f32(vF, vInvR3);

            vVx = vfmsq_f32(vVx, vDx, vMag);  // vV -= vD * vMag (attract toward spark)
            vVy = vfmsq_f32(vVy, vDy, vMag);
            vVz = vfmsq_f32(vVz, vDz, vMag);
        }

        vVx = vmulq_f32(vVx, vDrag);
        vVy = vmulq_f32(vVy, vDrag);
        vVz = vmulq_f32(vVz, vDrag);

        float32x4_t vSpeedSq = vfmaq_f32(vfmaq_f32(vmulq_f32(vVx, vVx), vVy, vVy), vVz, vVz);
        uint32x4_t vTooFast  = vcgeq_f32(vSpeedSq, vMaxSpeedSq);

        float32x4_t vDtAlive = vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(vDt), vAliveMask));
        float32x4_t vNewAge  = vaddq_f32(vld1q_f32(p->age.f), vDtAlive);
        uint32x4_t  vTooOld  = vcgeq_f32(vNewAge, vMaxAge);

        // Kill only alive particles that exceeded the speed cap or max age
        uint32x4_t vKill    = vandq_u32(vAliveMask, vorrq_u32(vTooFast, vTooOld));
        uint32x4_t vNewDead = vorrq_u32(vDead, vandq_u32(vKill, vOneU));
        vst1q_u32(p->dead.i, vNewDead);
        vst1q_f32(p->age.f, vNewAge);

        // Zero velocity for newly-dead slots so they don't influence next frame
        uint32x4_t vKeepAlive = vceqq_u32(vNewDead, vZeroU);
        vVx = vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(vVx), vKeepAlive));
        vVy = vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(vVy), vKeepAlive));
        vVz = vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(vVz), vKeepAlive));

        vst1q_f32(p->delta[0].f, vVx);
        vst1q_f32(p->delta[1].f, vVy);
        vst1q_f32(p->delta[2].f, vVz);

        vst1q_f32(p->oldposition[0].f, vPx);
        vst1q_f32(p->oldposition[1].f, vPy);
        vst1q_f32(p->oldposition[2].f, vPz);

        vst1q_f32(p->position[0].f, vfmaq_f32(vPx, vVx, vDt));
        vst1q_f32(p->position[1].f, vfmaq_f32(vPy, vVy, vDt));
        vst1q_f32(p->position[2].f, vfmaq_f32(vPz, vVz, vDt));

        uint32x4_t vAnim = vld1q_u32(p->animFrame.i);
        vst1q_u32(p->animFrame.i, vandq_u32(vaddq_u32(vAnim, vOneU), vMask63U));
    }
// ---- SSE2 path (Windows x64 / Intel/AMD) ----
#else
    const __m128  vGravMod       = _mm_set1_ps(gravMod);
    const __m128  vGravBiasExtra = _mm_set1_ps(gravMod * kFlurryStreamBias);  // added only for own-stream
    const __m128  vDrag          = _mm_set1_ps(flurry->drag);
    const __m128  vDt            = _mm_set1_ps(dt);
    const __m128  vMinR2         = _mm_set1_ps(1e-6f);
    const __m128  vHalf          = _mm_set1_ps(0.5f);
    const __m128  vOneHalf       = _mm_set1_ps(1.5f);
    const __m128  vMaxSpeedSq    = _mm_set1_ps(25000000.0f);
    const __m128  vMaxAge        = _mm_set1_ps(2.5f);
    const __m128i vZeroI         = _mm_setzero_si128();
    const __m128i vOneI          = _mm_set1_epi32(1);
    const __m128i vMask63I       = _mm_set1_epi32(63);

    for (i = 0; i < NUMSMOKEPARTICLES / 4; i++) {
        SmokeParticleV *p = &s->p[i];

        __m128i vDead = _mm_load_si128((const __m128i *)p->dead.i);
        __m128i vAliveMaskI = _mm_cmpeq_epi32(vDead, vZeroI);
        if (_mm_movemask_epi8(vAliveMaskI) == 0) {
            continue;
        }

        __m128 vPx = _mm_load_ps(p->position[0].f);
        __m128 vPy = _mm_load_ps(p->position[1].f);
        __m128 vPz = _mm_load_ps(p->position[2].f);

        __m128 vVx = _mm_load_ps(p->delta[0].f);
        __m128 vVy = _mm_load_ps(p->delta[1].f);
        __m128 vVz = _mm_load_ps(p->delta[2].f);

        __m128i vStreamId = _mm_load_si128((const __m128i *)p->streamId.i);

        for (j = 0; j < numStreams; j++) {
            __m128 vDx = _mm_sub_ps(vPx, _mm_set1_ps(sparkX[j]));
            __m128 vDy = _mm_sub_ps(vPy, _mm_set1_ps(sparkY[j]));
            __m128 vDz = _mm_sub_ps(vPz, _mm_set1_ps(sparkZ[j]));

            __m128 vR2 = _mm_add_ps(_mm_add_ps(_mm_mul_ps(vDx, vDx), _mm_mul_ps(vDy, vDy)), _mm_mul_ps(vDz, vDz));
            vR2 = _mm_max_ps(vR2, vMinR2);

            // One Newton-Raphson step: refine SSE rsqrt (12-bit) to ~23-bit precision
            __m128 vInvR = _mm_rsqrt_ps(vR2);
            __m128 vInvR2 = _mm_mul_ps(vInvR, vInvR);
            vInvR = _mm_mul_ps(vInvR, _mm_sub_ps(vOneHalf, _mm_mul_ps(_mm_mul_ps(vHalf, vR2), vInvR2)));

            __m128 vInvR3 = _mm_mul_ps(_mm_mul_ps(vInvR, vInvR), vInvR);  // 1/r³

            __m128 vBiasMask = _mm_castsi128_ps(_mm_cmpeq_epi32(vStreamId, _mm_set1_epi32(j)));
            __m128 vF = _mm_add_ps(vGravMod, _mm_and_ps(vBiasMask, vGravBiasExtra));
            __m128 vMag = _mm_mul_ps(vF, vInvR3);

            vVx = _mm_sub_ps(vVx, _mm_mul_ps(vDx, vMag));
            vVy = _mm_sub_ps(vVy, _mm_mul_ps(vDy, vMag));
            vVz = _mm_sub_ps(vVz, _mm_mul_ps(vDz, vMag));
        }

        vVx = _mm_mul_ps(vVx, vDrag);
        vVy = _mm_mul_ps(vVy, vDrag);
        vVz = _mm_mul_ps(vVz, vDrag);

        __m128 vSpeedSq = _mm_add_ps(_mm_add_ps(_mm_mul_ps(vVx, vVx), _mm_mul_ps(vVy, vVy)), _mm_mul_ps(vVz, vVz));
        __m128i vTooFastI = _mm_castps_si128(_mm_cmpge_ps(vSpeedSq, vMaxSpeedSq));

        __m128 vAliveF = _mm_castsi128_ps(vAliveMaskI);
        __m128 vNewAge = _mm_add_ps(_mm_load_ps(p->age.f), _mm_and_ps(vDt, vAliveF));
        __m128i vTooOldI = _mm_castps_si128(_mm_cmpge_ps(vNewAge, vMaxAge));

        __m128i vKillI = _mm_and_si128(vAliveMaskI, _mm_or_si128(vTooFastI, vTooOldI));
        __m128i vNewDead = _mm_or_si128(vDead, _mm_and_si128(vKillI, vOneI));
        _mm_store_si128((__m128i *)p->dead.i, vNewDead);
        _mm_store_ps(p->age.f, vNewAge);

        __m128 vKeepAlive = _mm_castsi128_ps(_mm_cmpeq_epi32(vNewDead, vZeroI));
        vVx = _mm_and_ps(vVx, vKeepAlive);
        vVy = _mm_and_ps(vVy, vKeepAlive);
        vVz = _mm_and_ps(vVz, vKeepAlive);

        _mm_store_ps(p->delta[0].f, vVx);
        _mm_store_ps(p->delta[1].f, vVy);
        _mm_store_ps(p->delta[2].f, vVz);

        _mm_store_ps(p->oldposition[0].f, vPx);
        _mm_store_ps(p->oldposition[1].f, vPy);
        _mm_store_ps(p->oldposition[2].f, vPz);

        _mm_store_ps(p->position[0].f, _mm_add_ps(vPx, _mm_mul_ps(vVx, vDt)));
        _mm_store_ps(p->position[1].f, _mm_add_ps(vPy, _mm_mul_ps(vVy, vDt)));
        _mm_store_ps(p->position[2].f, _mm_add_ps(vPz, _mm_mul_ps(vVz, vDt)));

        __m128i vAnim = _mm_load_si128((const __m128i *)p->animFrame.i);
        __m128i vNextAnim = _mm_and_si128(_mm_add_epi32(vAnim, vOneI), vMask63I);
        _mm_store_si128((__m128i *)p->animFrame.i, vNextAnim);
    }
#endif
}

/* DrawSmoke_Scalar — projects live particles to screen-space quads for the GPU.
 *
 * For each live particle:
 *   1. Perspective-projects current and previous positions to screen (x/z, y/z).
 *   2. Computes the quad's size (w / ow) in screen pixels proportional to the
 *      particle's depth (z) and age (thisWidth grows with streamExpansion).
 *   3. Orients the quad rectangle along the velocity direction (dx, dy) so quads
 *      streak in the direction of motion — the classic motion-blur look.
 *   4. Computes UV coordinates from animFrame (column = frame & 7, row = frame >> 3)
 *      to index into the 8×8 tile atlas.
 *   5. Writes four SmokeVertex structs per particle (a quad, wound as two triangles
 *      by the index buffer in the renderer).
 *
 * "Scalar" in the name means the loop is straightforward C++ (not SIMD), because
 * the per-particle branching (clipping, culling) makes vectorisation impractical here.
 */
void DrawSmoke_Scalar(global_info_t *global, const flurry_info_t *flurry, const SmokeV *s, float brightness, float viewW, float viewH)
{
    SmokeVertex *verts = global->smokeVertices;
    if (!verts || viewW <= 0.0f || viewH <= 0.0f) return;

    int si = 0;
    float screenRatio = viewW / 1024.0f;  // scale sizes to 1024-reference resolution
    float hslash2 = viewH * 0.5f;
    float wslash2 = viewW * 0.5f;
    // Maximum projected quad width; skip particles that have grown too large. The same
    // (audio-widened) expansion as each quad's below, or widened particles die early.
    float width = (kFlurryStreamSize + 2.5f * flurry->drawExpansion) * screenRatio;
    float invWidth = 1.0f / width;
    float expansion = flurry->drawExpansion;   // streamExpansion as UpdateFlurryList widened it (Flurry.h)
    int i, k;

    for (i = 0; i < NUMSMOKEPARTICLES / 4; i++)
    {
        const SmokeParticleV *p = &s->p[i];
        if (p->dead.i[0] && p->dead.i[1] && p->dead.i[2] && p->dead.i[3]) {
            continue;
        }

        for (k = 0; k < 4; k++) {
            if (p->dead.i[k]) {
                continue;
            }

            float thisWidth = (kFlurryStreamSize + p->age.f[k] * expansion) * screenRatio;
            if (thisWidth >= width) {
                continue;
            }

            float z = p->position[2].f[k];
            float oldz = p->oldposition[2].f[k];
            if (z < 25.0f || oldz < 25.0f) {
                continue;  // behind or too close to the camera
            }

            // Perspective divide: x/z * viewW gives screen X (Y uses same projection scale)
            float invZ = 1.0f / z;
            float sx = p->position[0].f[k] * viewW * invZ + wslash2;
            float sy = p->position[1].f[k] * viewW * invZ + hslash2;
            if (sx > viewW + 50.0f || sx < -50.0f || sy > viewH + 50.0f || sy < -50.0f) {
                continue;  // off-screen: skip (50 px margin for large quads)
            }

            float invOldZ = 1.0f / oldz;
            float oldscreenx = p->oldposition[0].f[k] * viewW * invOldZ + wslash2;
            float oldscreeny = p->oldposition[1].f[k] * viewW * invOldZ + hslash2;
            float dx = sx - oldscreenx;
            float dy = sy - oldscreeny;

            float w  = MAX_(1.0f, thisWidth * invZ);
            float ow = MAX_(1.0f, thisWidth * invOldZ);
            float d  = FastDistance2D(dx, dy);

            float sm = 0.0f;
            float os = 0.0f;
            if (d > 0.0f) {
                float invD = 1.0f / d;
                sm = w * invD;
                os = ow * invD;
            }

            float m = 1.0f + sm;
            float dxs  = dx * sm;
            float dys  = dy * sm;
            float dxos = dx * os;
            float dyos = dy * os;
            float dxm  = dx * m;
            float dym  = dy * m;

            unsigned int frame = p->animFrame.i[k] & 63;

            // Map tile index (0–63) to UV rect in the 8×8 atlas; each tile is 1/8 wide
            float u0 = (frame & 7) * 0.125f;    // column
            float v0 = (frame >> 3) * 0.125f;   // row
            float u1 = u0 + 0.125f;
            float v1 = v0 + 0.125f;

            // Fade brightness as the particle expands toward the max width
            float cm = (1.375f - thisWidth * invWidth) * brightness;

            float cr = p->color[0].f[k] * cm;
            float cg = p->color[1].f[k] * cm;
            float cb = p->color[2].f[k] * cm;
            float ca = p->color[3].f[k] * cm;

            SmokeVertex *v = &verts[si * 4];

            v[0].x = sx + dxm - dys;
            v[0].y = sy + dym + dxs;
            v[0].u = u0; v[0].v = v0;
            v[0].r = cr; v[0].g = cg; v[0].b = cb; v[0].a = ca;

            v[1].x = sx + dxm + dys;
            v[1].y = sy + dym - dxs;
            v[1].u = u0; v[1].v = v1;
            v[1].r = cr; v[1].g = cg; v[1].b = cb; v[1].a = ca;

            v[2].x = oldscreenx - dxm + dyos;
            v[2].y = oldscreeny - dym - dxos;
            v[2].u = u1; v[2].v = v1;
            v[2].r = cr; v[2].g = cg; v[2].b = cb; v[2].a = ca;

            v[3].x = oldscreenx - dxm - dyos;
            v[3].y = oldscreeny - dym + dxos;
            v[3].u = u1; v[3].v = v0;
            v[3].r = cr; v[3].g = cg; v[3].b = cb; v[3].a = ca;

            si++;
        }
    }

    if (si > 0) {
#ifdef _WIN32
        D3D11Renderer_DrawSmoke(&global->renderer, verts, si);
#elif defined(__APPLE__)
        MetalRenderer_DrawSmoke(global->metalRenderer, verts, si);
#endif
    }
}