/* stdafx.h — Platform-conditional precompiled header.
 *
 * Selects SIMD intrinsics and OS APIs based on the compile target.
 * On Windows (_WIN32): includes the screensaver SDK shim (scrnsave.h),
 * Win32 UI headers, SSE2 intrinsics (emmintrin.h) for the physics loop,
 * and _aligned_malloc helpers for 16-byte SIMD alignment.
 * On Apple (__APPLE__): includes ARM NEON intrinsics (arm_neon.h) for the
 * equivalent Apple Silicon SIMD path in Smoke.cpp.
 * Standard C/C++ math and string headers are shared by both platforms.
 */
#pragma once

#ifdef _WIN32
    #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
    #include <scrnsave.h>   // Windows screensaver SDK: ScreenSaverProc, fChildPreview, etc.
    #include <commctrl.h>
    #include <process.h>
    #include <emmintrin.h>  // SSE2: __m128, _mm_add_ps, _mm_mul_ps, etc. for physics SIMD
    #include <malloc.h>
#elif defined(__APPLE__)
    #include <arm_neon.h>   // ARM NEON: float32x4_t, vaddq_f32, etc. for physics SIMD
    #include <unistd.h>
#endif

#include <stdlib.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>
#include <stdio.h>