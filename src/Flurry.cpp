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

#include "BuildInfo.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
/* Flurry.cpp — Windows 10/11 screensaver host.
 *
 * This file is the Windows counterpart of FlurryMac.mm.  It wires together:
 *
 *   ScreenSaverProc / ScreenSaverConfigureDialog — standard Win32 screensaver SDK
 *                     entry points called by scrnsave.lib.
 *
 *   RenderThreadProc — dedicated render thread that owns the D3D11 device,
 *                     drives the physics at ~60 fps, and handles multi-monitor layout
 *                     (Separate / Mirror / Span).
 *
 *   D3D11Renderer    — opaque backend (D3D11Renderer.cpp) analogous to MetalRenderer;
 *                     builds the same vertex stream from DrawSmoke_Scalar and
 *                     renders it with additive blending onto a persistent FP16
 *                     trail render target.
 *
 *   RgbSyncThreadProc — optional Windows 11 Dynamic Lighting (LampArray) thread that
 *                     reads the current spark colours and writes them to the system
 *                     ILampArrayEffectPlaylist API for RGB keyboard/peripheral sync.
 *
 *   HDR detection    — DXGI 1.6 output descriptor query (QueryDxgiMonitorHdr) and
 *                     SDR white-point nit detection (QueryMonitorSdrWhiteNits) drive
 *                     the same EDR brightness-scaling logic as the macOS path.
 *
 *   Registry persistence — preset, multi-monitor mode, HDR mode, and custom preset
 *                     parameters are stored under HKCU\Software\Flurry.
 */

#include "Flurry.h"
#include "PresetIO.h"
#include "AudioReactiveWin.h"
#include "FlurryClassicPresets.h"
#include "FlurryPresetRegistry.h"
#include "FlurryModernTuning.h"
#include "FlurryHoliday.h"
#include <commdlg.h>

#include <roapi.h>
#include <winstring.h>
#include <windows.devices.enumeration.h>
#include <windows.devices.lights.h>

#include <vector>
#include <cmath>
#include <cstdio>
#include <cstring>

// The Custom preset's parameters; the type, defaults and ranges are shared (FlurryClassicPresets.h).
typedef ClassicCustomPreset CustomPresetConfig;

static const char *kRegKeyPath              = "Software\\Flurry";
static const char *kRegValPreset            = "Preset";
static const char *kRegValMultiMon          = "MultiMon";
static const char *kRegValHdrMode           = "HdrMode";
static const char *kRegValRgbSync           = "RgbSync";
static const char *kRegValRgbUdpDebug       = "RgbUdpDebug";
static const char *kRegValCustomStreams     = "CustomStreams";
static const char *kRegValCustomColorMode   = "CustomColorMode";
static const char *kRegValCustomThickness   = "CustomThickness";
static const char *kRegValCustomRotSpeed    = "CustomRotSpeed";
static const char *kRegValCustomBrightness  = "CustomBrightness";
static const char *kRegValAudioMode         = "AudioMode";
static const char *kRegValAsioDriver        = "AsioDriver";
static const char *kRegValAudioGain         = "AudioGain";

static char               gPresetName[64] = DEF_PRESET;
/* What this run shows: gPresetName, except that Holiday becomes its season look (with the
 * advent count's day, "modern_holiday@12"), its fireworks or Classic by the date the run
 * started (FlurryHoliday.h). Set once in init_flurry and held to the end of the run.
 * Panel values stay gPresetName's. */
static char               gRunPresetName[64] = DEF_PRESET;
static MultiMonMode       gMultiMonMode   = MULTIMON_SEPARATE;
static HdrMode            gHdrMode        = HDR_MODE_AUTO;
static BOOL               gRgbSyncEnabled = TRUE;
static BOOL               gRgbUdpDebugEnabled = FALSE;
static CustomPresetConfig gCustomPreset   = ClassicCustomPresetDefaults();
static AudioSourceMode    gAudioMode      = AUDIO_SOURCE_OFF;
static char               gAsioDriver[128]= "";
static float              gAudioGain      = 1.0f;
static std::vector<AsioDriverDescriptor> gDialogAsioDrivers;

static LARGE_INTEGER gPerfFreq  = { 0 };
static LARGE_INTEGER gPerfStart = { 0 };

static HBRUSH gDarkBgBrush      = NULL;
static HBRUSH gDarkCtrlBrush    = NULL;
static BOOL   gDarkModeActive   = FALSE;

/* The About box's Credits and License text (C12.19.2026b, 2026-12-19). The BSD license that
 * Flurry and its Windows port came under asks a binary distribution to reproduce its notice
 * in the materials that come with it, and the .scr is a single file, so the whole notice is
 * here, word for word as in LICENSE. The box wraps each paragraph to its width (IDC_LICENSE
 * in Flurry.rc has no ES_AUTOHSCROLL) and scrolls. */
static const char *kLicenseText =
    "ModernFlurry, a modernization of Flurry. The original Mac OS X screen saver is by Calum Robinson, "
    "the xscreensaver port by Tobias Sargeant, and the Windows port, Flurry32, by Phuong LeCong. "
    "Modernized with Direct3D 11, DXGI 1.6 scRGB HDR, Windows 11 Dynamic Lighting, and SIMD physics.\r\n\r\n"
    "Copyright (c) 2002-2003, Calum Robinson, Tobias Sargeant, Phuong LeCong\r\n"
    "Copyright (c) 2026, Luke Ferdinand\r\n"
    "All rights reserved.\r\n\r\n"
    "Redistribution and use in source and binary forms, with or without modification, are permitted "
    "provided that the following conditions are met:\r\n\r\n"
    "* Redistributions of source code must retain the above copyright notice, this list of conditions "
    "and the following disclaimer.\r\n\r\n"
    "* Redistributions in binary form must reproduce the above copyright notice, this list of conditions "
    "and the following disclaimer in the documentation and/or other materials provided with the "
    "distribution.\r\n\r\n"
    "* Neither the name of the author nor the names of its contributors may be used to endorse or promote "
    "products derived from this software without specific prior written permission.\r\n\r\n"
    "THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS \"AS IS\" AND ANY EXPRESS OR "
    "IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND "
    "FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR "
    "CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL "
    "DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, "
    "DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER "
    "IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT "
    "OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.";

/* ── High-resolution QPC timing ──────────────────────────────────────────────
 * QueryPerformanceCounter gives sub-microsecond resolution on modern hardware.
 * EnsureTimerInit is called lazily to avoid issues with the DLL init order.
 * currentTime / TimeInSecondsSinceStart satisfy the C-linkage declarations used
 * by the physics engine (UpdateStar, UpdateSpark, UpdateSmoke_SIMD).
 */
static void EnsureTimerInit(void)
{
    if (gPerfFreq.QuadPart == 0) {
        QueryPerformanceFrequency(&gPerfFreq);
        QueryPerformanceCounter(&gPerfStart);
    }
}

double currentTime(void)
{
    EnsureTimerInit();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart / (double)gPerfFreq.QuadPart;
}

double TimeInSecondsSinceStart(void)
{
    EnsureTimerInit();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)(now.QuadPart - gPerfStart.QuadPart) / (double)gPerfFreq.QuadPart;
}

/* ── Thickness slider helpers (trackbar 0..1000 ↔ streamExpansion 50..10000) ──
 * The scale itself is shared with the Mac (ClassicThicknessFromUnit); these only
 * map it onto the Win32 trackbar's integer positions. */
static float ThicknessFromTrackPos(int pos)
{
    if (pos < 0)    pos = 0;
    if (pos > 1000) pos = 1000;
    return ClassicThicknessFromUnit((double)pos / 1000.0);
}

static int TrackPosFromThickness(float thickness)
{
    int pos = (int)llround(ClassicUnitFromThickness(thickness) * 1000.0);
    if (pos < 0)    pos = 0;
    if (pos > 1000) pos = 1000;
    return pos;
}

/* ── Windows 11 Platform Helpers (dynamically loaded at runtime, zero extra .libs) ──
 * Runtime-loaded via GetProcAddress so the binary runs on Windows 10 without issues.
 * On older Windows the calls are silently skipped when the proc pointer is NULL.
 */
/* EnablePerMonitorDpiV2 — opts the process into per-monitor DPI v2 so the configure
 * dialog scales correctly on mixed-DPI setups (e.g. 4K + FHD external monitors). */
static void EnablePerMonitorDpiV2(void)
{
    typedef BOOL (WINAPI *PFN_SetProcessDpiAwarenessContext)(DPI_AWARENESS_CONTEXT);
    HMODULE hUser = GetModuleHandleA("user32.dll");
    if (!hUser) return;
    PFN_SetProcessDpiAwarenessContext pSetDpi =
        (PFN_SetProcessDpiAwarenessContext)GetProcAddress(hUser, "SetProcessDpiAwarenessContext");
    if (pSetDpi) {
        pSetDpi(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    }
}

/* QueryLowPowerMode — returns 1 if the machine is on battery or in Energy Saver mode.
 * Used to halve the render target frame rate and enable EcoQoS throttling. */
static LONG QueryLowPowerMode(void)
{
    SYSTEM_POWER_STATUS sps;
    if (GetSystemPowerStatus(&sps)) {
        if (sps.ACLineStatus == 0 || (sps.SystemStatusFlag & 1) != 0) {
            return 1;
        }
    }
    return 0;
}

/* SetEcoQoS — opts the process into (or out of) Windows 11 EcoQoS (Efficiency Mode)
 * via PROCESS_POWER_THROTTLING_STATE.  On battery this reduces CPU frequency so the
 * screensaver doesn't drain the battery more than necessary. */
static void SetEcoQoS(BOOL enable)
{
    typedef struct _FLURRY_POWER_THROTTLING_STATE {
        ULONG Version;
        ULONG ControlMask;
        ULONG StateMask;
    } FLURRY_POWER_THROTTLING_STATE;

    typedef BOOL (WINAPI *PFN_SetProcessInformation)(HANDLE, int, LPVOID, DWORD);

    HMODULE hKernel = GetModuleHandleA("kernel32.dll");
    if (!hKernel) return;

    PFN_SetProcessInformation pSetProcInfo =
        (PFN_SetProcessInformation)GetProcAddress(hKernel, "SetProcessInformation");
    if (!pSetProcInfo) return;

    FLURRY_POWER_THROTTLING_STATE state;
    state.Version     = 1;
    state.ControlMask = 0x1;                // PROCESS_POWER_THROTTLING_EXECUTION_SPEED
    state.StateMask   = enable ? 0x1 : 0x0; // Only throttle on battery / Energy Saver

    pSetProcInfo(GetCurrentProcess(), 4, &state, sizeof(state));
}

static BOOL IsWindowsDarkModeEnabled(void)
{
    HKEY hKey = NULL;
    DWORD val = 1;
    DWORD size = sizeof(val);
    if (RegOpenKeyExA(HKEY_CURRENT_USER,
                      "Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_READ, &hKey) == ERROR_SUCCESS)
    {
        RegQueryValueExA(hKey, "AppsUseLightTheme", NULL, NULL, (LPBYTE)&val, &size);
        RegCloseKey(hKey);
    }
    return (val == 0);
}

/* ── Dark mode for the options dialog ──
 * Two Win32 controls ignore WM_CTLCOLORSTATIC's text colour in dark mode:
 *   - a disabled static control draws its text embossed, grey with a white highlight
 *     one pixel down and right, which on the dark background reads as a halo;
 *   - a themed group box draws its caption in black.
 * So in dark mode a group's labels, values and group box stay enabled and are dimmed
 * by colour (IsDimmedText), only the controls you use are disabled, and group boxes
 * are painted here (DarkGroupBoxProc). Light mode keeps Windows' own drawing.
 * The colours match Windows' own dark controls, sampled from the dialog on 2026-12-15. */
static BOOL gCustomControlsActive = TRUE;   // the Custom preset is selected
static BOOL gCustomColorActive    = TRUE;   // the Colour Mode menu is live (Custom only, never a modern preset)
static BOOL gAudioControlsActive  = TRUE;   // an audio source is selected
static const COLORREF kDarkText       = RGB(240, 240, 240);
static const COLORREF kDarkTextDimmed = RGB(109, 109, 109);   // a disabled dark combo box's text
static const COLORREF kDarkFrame      = RGB(155, 155, 155);   // dark combo box and button borders

static const int kCustomTextIds[] = {
    IDC_CUSTOM_GROUP,
    IDC_CUSTOM_COLOR_LBL,
    IDC_CUSTOM_STREAMS_LBL,    IDC_CUSTOM_STREAMS_VAL,
    IDC_CUSTOM_THICKNESS_LBL,  IDC_CUSTOM_THICKNESS_VAL,
    IDC_CUSTOM_SPEED_LBL,      IDC_CUSTOM_SPEED_VAL,
    IDC_CUSTOM_BRIGHTNESS_LBL, IDC_CUSTOM_BRIGHTNESS_VAL
};
static const int kAudioTextIds[] = { IDC_AUDIO_GAIN_LBL, IDC_AUDIO_GAIN_VAL };

static BOOL IdInList(int id, const int *ids, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        if (ids[i] == id) return TRUE;
    }
    return FALSE;
}

static BOOL IsDimmedText(int id)
{
    if (!gCustomColorActive && id == IDC_CUSTOM_COLOR_LBL)
        return TRUE;
    if (!gCustomControlsActive && IdInList(id, kCustomTextIds, sizeof(kCustomTextIds) / sizeof(kCustomTextIds[0])))
        return TRUE;
    if (!gAudioControlsActive && IdInList(id, kAudioTextIds, sizeof(kAudioTextIds) / sizeof(kAudioTextIds[0])))
        return TRUE;
    return FALSE;
}

/* Enables or disables a group of controls. Its text (labels, values, group box) is
 * disabled only in light mode; in dark mode it stays enabled and IsDimmedText greys it. */
static void SetControlGroupEnabled(HWND hDlg, const int *controls, size_t nControls,
                                   const int *texts, size_t nTexts, BOOL enabled)
{
    for (size_t i = 0; i < nControls; i++) {
        HWND h = GetDlgItem(hDlg, controls[i]);
        if (h) EnableWindow(h, enabled);
    }
    for (size_t i = 0; i < nTexts; i++) {
        HWND h = GetDlgItem(hDlg, texts[i]);
        if (!h) continue;
        EnableWindow(h, gDarkModeActive ? TRUE : enabled);
        InvalidateRect(h, NULL, TRUE);
    }
}

/* A group box in dark mode: a one-pixel frame in the dark border colour, open at the top
 * for the caption, and the caption in the label colour, dimmed with its group. The frame's
 * proportions follow the caption's height, so they scale with the dialog's DPI. Only the
 * frame and caption are drawn, never the interior, which belongs to the controls inside. */
static LRESULT CALLBACK DarkGroupBoxProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                         UINT_PTR subclassId, DWORD_PTR refData)
{
    (void)refData;
    switch (msg) {
        case WM_PAINT: {
            if (!gDarkModeActive) break;
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hWnd, &ps);
            RECT rc;
            GetClientRect(hWnd, &rc);

            char text[128] = "";
            const int len = GetWindowTextA(hWnd, text, (int)sizeof(text));
            HFONT font = (HFONT)SendMessageA(hWnd, WM_GETFONT, 0, 0);
            HGDIOBJ oldFont = font ? SelectObject(hdc, font) : NULL;
            SIZE ts = { 0, 0 };
            GetTextExtentPoint32A(hdc, text, len, &ts);

            const int lineY = rc.top + ts.cy / 2;
            const int textX = rc.left + ts.cy / 2;     // about 8 px at 96 dpi, like Windows' own
            const int gap   = (ts.cy + 7) / 8;          // about 2 px either side of the caption

            HPEN pen = CreatePen(PS_SOLID, 1, kDarkFrame);
            HGDIOBJ oldPen = SelectObject(hdc, pen);
            MoveToEx(hdc, textX - gap, lineY, NULL);
            LineTo(hdc, rc.left, lineY);
            LineTo(hdc, rc.left, rc.bottom - 1);
            LineTo(hdc, rc.right - 1, rc.bottom - 1);
            LineTo(hdc, rc.right - 1, lineY);
            LineTo(hdc, (len > 0) ? textX + ts.cx + gap : textX - gap, lineY);
            SelectObject(hdc, oldPen);
            DeleteObject(pen);

            /* Clear the caption's strip first, so a change between bright and dimmed does
             * not leave the old glyphs' edges behind. Nothing else sits in that strip. */
            RECT cap = { textX - gap, rc.top, textX + ts.cx + gap, rc.top + ts.cy };
            if (gDarkBgBrush) FillRect(hdc, &cap, gDarkBgBrush);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, IsDimmedText(GetDlgCtrlID(hWnd)) ? kDarkTextDimmed : kDarkText);
            TextOutA(hdc, textX, rc.top, text, len);

            if (oldFont) SelectObject(hdc, oldFont);
            EndPaint(hWnd, &ps);
            return 0;
        }
        case WM_NCDESTROY:
            RemoveWindowSubclass(hWnd, DarkGroupBoxProc, subclassId);
            break;
    }
    return DefSubclassProc(hWnd, msg, wParam, lParam);
}

static void ApplyDialogDarkMode(HWND hDlg)
{
    gDarkModeActive = IsWindowsDarkModeEnabled();
    if (!gDarkModeActive) return;

    // Enable dark titlebar via DWMWA_USE_IMMERSIVE_DARK_MODE (attribute 20)
    HMODULE hDwm = LoadLibraryA("dwmapi.dll");
    if (hDwm) {
        typedef HRESULT (WINAPI *PFN_DwmSetWindowAttribute)(HWND, DWORD, LPCVOID, DWORD);
        PFN_DwmSetWindowAttribute pDwmSet =
            (PFN_DwmSetWindowAttribute)GetProcAddress(hDwm, "DwmSetWindowAttribute");
        if (pDwmSet) {
            BOOL useDark = TRUE;
            pDwmSet(hDlg, 20, &useDark, sizeof(useDark));
        }
        FreeLibrary(hDwm);
    }

    // Apply Windows 11 dark control themes via uxtheme.dll
    HMODULE hUx = LoadLibraryA("uxtheme.dll");
    if (hUx) {
        typedef int (WINAPI *PFN_SetPreferredAppMode)(int);
        typedef HRESULT (WINAPI *PFN_SetWindowTheme)(HWND, LPCWSTR, LPCWSTR);

        PFN_SetPreferredAppMode pSetAppMode =
            (PFN_SetPreferredAppMode)GetProcAddress(hUx, MAKEINTRESOURCEA(135));
        if (pSetAppMode) {
            pSetAppMode(2); // AllowDark
        }

        PFN_SetWindowTheme pSetTheme =
            (PFN_SetWindowTheme)GetProcAddress(hUx, "SetWindowTheme");
        if (pSetTheme) {
            for (HWND child = GetWindow(hDlg, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
                char cls[64] = "";
                GetClassNameA(child, cls, sizeof(cls));
                if (_stricmp(cls, "ComboBox") == 0) {
                    pSetTheme(child, L"DarkMode_CFD", NULL);
                } else if (_stricmp(cls, "Button") == 0 ||
                           _stricmp(cls, "Edit") == 0 ||
                           _stricmp(cls, "msctls_trackbar32") == 0)
                {
                    pSetTheme(child, L"DarkMode_Explorer", NULL);
                }
            }
        }
        FreeLibrary(hUx);
    }

    if (!gDarkBgBrush)   gDarkBgBrush   = CreateSolidBrush(RGB(32, 32, 32));
    if (!gDarkCtrlBrush) gDarkCtrlBrush = CreateSolidBrush(RGB(45, 45, 45));

    // Group boxes: the themed caption is black in dark mode, so DarkGroupBoxProc paints them.
    for (HWND child = GetWindow(hDlg, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        char cls[64] = "";
        GetClassNameA(child, cls, sizeof(cls));
        if (_stricmp(cls, "Button") == 0 &&
            (GetWindowLongPtrA(child, GWL_STYLE) & BS_TYPEMASK) == BS_GROUPBOX)
        {
            SetWindowSubclass(child, DarkGroupBoxProc, 1, 0);
        }
    }
}

/* ── Windows 11 Dynamic Lighting (HID LampArray) Engine ─────────────────────
 * Windows 11 22H2+ exposes RGB keyboards and peripherals via ILampArray / WinRT.
 * RgbSyncThreadProc runs on a background thread and writes the current screensaver
 * colour to all attached devices once per second.  It is kept in an anonymous
 * namespace so its helpers don't pollute the global symbol table.
 *
 * EvaluateFlurryStreamColor re-derives the colour for a given stream using the same
 * colour-mode formulas as UpdateSpark, but expressed in HSV for direct WinRT
 * submission.  HsvToColor converts to Windows::UI::Color for the LampArray API.
 */
namespace {

constexpr int kRgbPaletteMax = 16;   // the most stream colours a modern preset passes to the lamps
constexpr int kRgbModeMax    = 8;    // the most colour modes a classic preset's flurries can mix

/* One colour mode of a classic preset whose flurries mix them (RGB: red, green and blue),
 * with what the lamps need to draw it (C12.19.2026b, 2026-12-20, from Gemini's review). */
struct RgbModeEntry {
    ColorModes colorMode;
    int        numStreams;
    double     fTime;
    double     brightness;
};

/* RgbStateSnapshot — shared state between the render thread and the RGB sync thread.
 * Protected by an SRWLOCK so the render thread can update it without blocking. */
struct RgbStateSnapshot {
    SRWLOCK    lock;
    ColorModes colorMode;
    int        numStreams;
    double     fTime;
    double     brightness;
    BOOL       active;
    /* A modern preset's stream colours, {r, g, b, weight}, brightest channel 1. When
     * paletteCount is above 0 the lamps show these instead of colorMode's formula. */
    int        paletteCount;
    float      palette[kRgbPaletteMax][4];
    /* A classic preset's distinct colour modes, in the order its flurries were made, when
     * there is more than one: each lights its own stretch of a device (EvaluateClassicColor).
     * The RGB preset lit only blue before, since colorMode is the list's head, the flurry
     * made last. Below 2, colorMode alone, as always. */
    int          modeCount;
    RgbModeEntry modes[kRgbModeMax];
};

static RgbStateSnapshot gRgbSnapshot = {
    SRWLOCK_INIT, tiedyeColorMode, 5, 0.0, 1.0, FALSE, 0, {}
};

static HANDLE gRgbThread        = NULL;
static LONG   gRgbStopRequested = 0;

/* HsvToColor — standard HSV → RGB conversion, then packs into WinRT Color struct. */
static ABI::Windows::UI::Color HsvToColor(double hDeg, double s, double v)
{
    while (hDeg < 0.0)    hDeg += 360.0;
    while (hDeg >= 360.0) hDeg -= 360.0;
    if (s < 0.0) s = 0.0; else if (s > 1.0) s = 1.0;
    if (v < 0.0) v = 0.0; else if (v > 1.0) v = 1.0;

    double c = v * s;
    double x = c * (1.0 - fabs(fmod(hDeg / 60.0, 2.0) - 1.0));
    double m = v - c;

    double r1 = 0.0, g1 = 0.0, b1 = 0.0;
    if (hDeg < 60.0)       { r1 = c; g1 = x; b1 = 0; }
    else if (hDeg < 120.0) { r1 = x; g1 = c; b1 = 0; }
    else if (hDeg < 180.0) { r1 = 0; g1 = c; b1 = x; }
    else if (hDeg < 240.0) { r1 = 0; g1 = x; b1 = c; }
    else if (hDeg < 300.0) { r1 = x; g1 = 0; b1 = c; }
    else                   { r1 = c; g1 = 0; b1 = x; }

    ABI::Windows::UI::Color out;
    out.A = 255;
    out.R = (BYTE)llround((r1 + m) * 255.0);
    out.G = (BYTE)llround((g1 + m) * 255.0);
    out.B = (BYTE)llround((b1 + m) * 255.0);
    return out;
}

/* EvaluateFlurryStreamColor — maps the current time, stream phase offset, and colour
 * mode to a WinRT Color.  Mirrors UpdateSpark's colour formulas so the keyboard lights
 * match what is visually on screen.  'phase' is derived from the spark's mystery value
 * so each stream lights a different lamp with a different hue. */
static ABI::Windows::UI::Color EvaluateFlurryStreamColor(
    ColorModes mode, double fTime, double phase, double brightness)
{
    double val = 0.72 * brightness;
    if (val > 1.0) val = 1.0;
    if (val < 0.15) val = 0.15;

    switch (mode) {
        case redColorMode:
            return HsvToColor(4.0 + 10.0 * sin(fTime * 1.4 + phase), 0.96, val);
        case magentaColorMode:
            return HsvToColor(305.0 + 16.0 * sin(fTime * 1.4 + phase), 0.92, val);
        case blueColorMode:
            return HsvToColor(225.0 + 16.0 * sin(fTime * 1.4 + phase), 0.95, val);
        case cyanColorMode:
            return HsvToColor(190.0 + 14.0 * sin(fTime * 1.4 + phase), 0.92, val);
        case greenColorMode:
            return HsvToColor(128.0 + 16.0 * sin(fTime * 1.4 + phase), 0.94, val);
        case yellowColorMode:
            return HsvToColor(50.0 + 10.0 * sin(fTime * 1.4 + phase), 0.95, val);
        case slowCyclicColorMode:
            return HsvToColor(fTime * 14.0 + phase * 18.0, 0.94, val);
        case cyclicColorMode:
            return HsvToColor(fTime * 38.0 + phase * 24.0, 0.94, val);
        case tiedyeColorMode:
            return HsvToColor(fTime * 52.0 + phase * 55.0, 0.95, val);
        case rainbowColorMode:
            return HsvToColor(fTime * 68.0 + phase * 90.0, 0.96, val);
        case whiteColorMode:
            return HsvToColor(215.0, 0.12, val);
        case multiColorMode:
            return HsvToColor(phase * 137.508 + fTime * 18.0, 0.95, val);
        case darkColorMode:
            return HsvToColor(262.0 + 20.0 * sin(fTime * 1.6 + phase), 0.95, val * 0.48);
        default:
            return HsvToColor(fTime * 52.0 + phase * 55.0, 0.95, val);
    }
}

/* A modern preset's colour at position x (0 to 1) along a device: its streams' current
 * colours spread across the lamps in stream order, blending between neighbours, each as
 * bright as its stream is present. Absent streams (a pond lotus between blooms) are
 * skipped; if every stream is absent the lamps go dark. The 0.72 matches the classic
 * colours' value at brightness 1 (EvaluateFlurryStreamColor). */
static ABI::Windows::UI::Color EvaluatePaletteColor(float palette[][4], int count, double x)
{
    int idx[kRgbPaletteMax];
    int n = 0;
    for (int i = 0; i < count && i < kRgbPaletteMax; i++) {
        if (palette[i][3] > 0.05f) idx[n++] = i;
    }
    ABI::Windows::UI::Color out;
    out.A = 255;
    out.R = out.G = out.B = 0;
    if (n == 0) return out;

    if (x < 0.0) x = 0.0;
    if (x > 1.0) x = 1.0;
    const double f = x * (double)(n - 1);
    int i0 = (int)floor(f);
    if (i0 > n - 1) i0 = n - 1;
    const int i1 = (i0 + 1 < n) ? i0 + 1 : i0;
    const double t = f - (double)i0;
    const float *a = palette[idx[i0]];
    const float *b = palette[idx[i1]];

    double w = a[3] + (b[3] - a[3]) * t;
    if (w < 0.2) w = 0.2;
    if (w > 1.0) w = 1.0;
    const double v = 0.72 * w;
    double rgb[3];
    for (int c = 0; c < 3; c++) {
        const double ch = (a[c] + (b[c] - a[c]) * t) * v;
        rgb[c] = (ch < 0.0) ? 0.0 : ((ch > 1.0) ? 1.0 : ch);
    }
    out.R = (BYTE)llround(rgb[0] * 255.0);
    out.G = (BYTE)llround(rgb[1] * 255.0);
    out.B = (BYTE)llround(rgb[2] * 255.0);
    return out;
}

/* A classic preset's colour at position x (0 to 1) along a device: colorMode's formula,
 * with the streams' phases spread along it; or, when the preset's flurries mix colour
 * modes (modeCount above 1), each mode over its own equal stretch, in the order the
 * flurries were made, its streams spread across that stretch. One helper for the lamps
 * and the debug preview, so the two cannot drift apart. */
static ABI::Windows::UI::Color EvaluateClassicColor(ColorModes mode, int streams, double fTime, double brightness,
                                                    const RgbModeEntry *modes, int modeCount, double x)
{
    if (modeCount > 1) {
        const double scaled = x * (double)modeCount;
        int idx = (int)scaled;
        if (idx < 0) idx = 0;
        if (idx > modeCount - 1) idx = modeCount - 1;
        double local = scaled - (double)idx;
        if (local < 0.0) local = 0.0;
        if (local > 1.0) local = 1.0;
        const RgbModeEntry &e = modes[idx];
        const double spread = (e.numStreams > 1) ? (double)(e.numStreams < 8 ? e.numStreams : 8) * 0.45 : 1.0;
        return EvaluateFlurryStreamColor(e.colorMode, e.fTime, local * spread, e.brightness);
    }
    const double spread = (streams > 1) ? (double)(streams < 8 ? streams : 8) * 0.45 : 1.0;
    return EvaluateFlurryStreamColor(mode, fTime, x * spread, brightness);
}

struct CombaseWinRtApi {
    HMODULE hCombase;
    HRESULT (WINAPI *pRoInitialize)(RO_INIT_TYPE);
    void    (WINAPI *pRoUninitialize)(void);
    HRESULT (WINAPI *pRoGetActivationFactory)(HSTRING, REFIID, void **);
    HRESULT (WINAPI *pWindowsCreateStringReference)(PCWSTR, UINT32, HSTRING_HEADER *, HSTRING *);
    HRESULT (WINAPI *pWindowsDeleteString)(HSTRING);
};

static BOOL LoadCombaseWinRt(CombaseWinRtApi *api)
{
    ZeroMemory(api, sizeof(*api));
    api->hCombase = LoadLibraryA("combase.dll");
    if (!api->hCombase) return FALSE;

    api->pRoInitialize =
        (HRESULT (WINAPI *)(RO_INIT_TYPE))GetProcAddress(api->hCombase, "RoInitialize");
    api->pRoUninitialize =
        (void (WINAPI *)(void))GetProcAddress(api->hCombase, "RoUninitialize");
    api->pRoGetActivationFactory =
        (HRESULT (WINAPI *)(HSTRING, REFIID, void **))GetProcAddress(api->hCombase, "RoGetActivationFactory");
    api->pWindowsCreateStringReference =
        (HRESULT (WINAPI *)(PCWSTR, UINT32, HSTRING_HEADER *, HSTRING *))
        GetProcAddress(api->hCombase, "WindowsCreateStringReference");
    api->pWindowsDeleteString =
        (HRESULT (WINAPI *)(HSTRING))GetProcAddress(api->hCombase, "WindowsDeleteString");

    if (!api->pRoInitialize || !api->pRoUninitialize ||
        !api->pRoGetActivationFactory || !api->pWindowsCreateStringReference ||
        !api->pWindowsDeleteString)
    {
        FreeLibrary(api->hCombase);
        api->hCombase = NULL;
        return FALSE;
    }
    return TRUE;
}

template <typename TAsync>
static BOOL WaitForAsyncOp(TAsync *op, LONG *stopFlag)
{
    if (!op) return FALSE;
    IAsyncInfo *info = NULL;
    if (FAILED(op->QueryInterface(__uuidof(IAsyncInfo), (void **)&info)) || !info) {
        return FALSE;
    }

    AsyncStatus status = AsyncStatus::Started;
    for (int i = 0; i < 400; i++) { // Max 2s wait
        if (stopFlag && InterlockedCompareExchange(stopFlag, 0, 0) != 0) {
            info->Release();
            return FALSE;
        }
        if (FAILED(info->get_Status(&status))) {
            info->Release();
            return FALSE;
        }
        if (status != AsyncStatus::Started) {
            break;
        }
        Sleep(5);
    }

    info->Release();
    return (status == AsyncStatus::Completed);
}

struct ManagedLampDevice {
    ABI::Windows::Devices::Lights::ILampArray *lampArray;
    std::vector<INT32>                        indices;
    std::vector<float>                        normPos;
    std::vector<ABI::Windows::UI::Color>      colors;
};

static void ReleaseManagedLampDevices(std::vector<ManagedLampDevice> &devices)
{
    for (size_t i = 0; i < devices.size(); i++) {
        if (devices[i].lampArray) {
            devices[i].lampArray->Release();
            devices[i].lampArray = NULL;
        }
    }
    devices.clear();
}

static void DiscoverLampArrays(
    CombaseWinRtApi *api,
    ABI::Windows::Devices::Enumeration::IDeviceInformationStatics *devStatics,
    ABI::Windows::Devices::Lights::ILampArrayStatics *lampStatics,
    std::vector<ManagedLampDevice> &outDevices,
    LONG *stopFlag)
{
    ReleaseManagedLampDevices(outDevices);

    HSTRING aqs = NULL;
    if (FAILED(lampStatics->GetDeviceSelector(&aqs)) || !aqs) return;

    __FIAsyncOperation_1_Windows__CDevices__CEnumeration__CDeviceInformationCollection *findOp = NULL;
    HRESULT hr = devStatics->FindAllAsyncAqsFilter(aqs, &findOp);
    api->pWindowsDeleteString(aqs);
    if (FAILED(hr) || !findOp) return;

    if (!WaitForAsyncOp(findOp, stopFlag)) {
        findOp->Release();
        return;
    }

    __FIVectorView_1_Windows__CDevices__CEnumeration__CDeviceInformation *collection = NULL;
    hr = findOp->GetResults(&collection);
    findOp->Release();
    if (FAILED(hr) || !collection) return;

    unsigned int count = 0;
    collection->get_Size(&count);

    for (unsigned int i = 0; i < count; i++) {
        if (stopFlag && InterlockedCompareExchange(stopFlag, 0, 0) != 0) break;

        ABI::Windows::Devices::Enumeration::IDeviceInformation *devInfo = NULL;
        if (FAILED(collection->GetAt(i, &devInfo)) || !devInfo) continue;

        HSTRING devId = NULL;
        if (SUCCEEDED(devInfo->get_Id(&devId)) && devId) {
            __FIAsyncOperation_1_Windows__CDevices__CLights__CLampArray *lampOp = NULL;
            if (SUCCEEDED(lampStatics->FromIdAsync(devId, &lampOp)) && lampOp) {
                if (WaitForAsyncOp(lampOp, stopFlag)) {
                    ABI::Windows::Devices::Lights::ILampArray *lamp = NULL;
                    if (SUCCEEDED(lampOp->GetResults(&lamp)) && lamp) {
                        boolean isConnected = 0;
                        INT32 lampCount = 0;
                        lamp->get_IsConnected(&isConnected);
                        lamp->get_LampCount(&lampCount);

                        if (isConnected && lampCount > 0) {
                            lamp->put_IsEnabled(1);

                            ABI::Windows::Foundation::Numerics::Vector3 box = { 0.0f, 0.0f, 0.0f };
                            lamp->get_BoundingBox(&box);

                            ManagedLampDevice md;
                            md.lampArray = lamp;
                            md.indices.resize((size_t)lampCount);
                            md.normPos.resize((size_t)lampCount);
                            md.colors.resize((size_t)lampCount);

                            for (INT32 li = 0; li < lampCount; li++) {
                                md.indices[(size_t)li] = li;
                                float nx = (lampCount > 1) ? ((float)li / (float)(lampCount - 1)) : 0.5f;

                                ABI::Windows::Devices::Lights::ILampInfo *info = NULL;
                                if (SUCCEEDED(lamp->GetLampInfo(li, &info)) && info) {
                                    ABI::Windows::Foundation::Numerics::Vector3 pos = { 0.0f, 0.0f, 0.0f };
                                    if (SUCCEEDED(info->get_Position(&pos)) && box.X > 0.0001f) {
                                        nx = pos.X / box.X;
                                        if (box.Y > 0.0001f) {
                                            nx = 0.75f * nx + 0.25f * (pos.Y / box.Y);
                                        }
                                        if (nx < 0.0f) nx = 0.0f;
                                        if (nx > 1.0f) nx = 1.0f;
                                    }
                                    info->Release();
                                }
                                md.normPos[(size_t)li] = nx;
                            }

                            outDevices.push_back(std::move(md));
                        } else {
                            lamp->Release();
                        }
                    }
                }
                lampOp->Release();
            }
            api->pWindowsDeleteString(devId);
        }
        devInfo->Release();
    }

    collection->Release();
}

static unsigned __stdcall RgbSyncThreadProc(void *arg)
{
    (void)arg;
    CombaseWinRtApi api;
    if (!LoadCombaseWinRt(&api)) return 0;

    HRESULT hrInit = api.pRoInitialize(RO_INIT_MULTITHREADED);
    if (FAILED(hrInit) && hrInit != RPC_E_CHANGED_MODE) {
        FreeLibrary(api.hCombase);
        return 0;
    }

    const WCHAR *kDevClassName  = RuntimeClass_Windows_Devices_Enumeration_DeviceInformation;
    const WCHAR *kLampClassName = RuntimeClass_Windows_Devices_Lights_LampArray;

    HSTRING_HEADER devHdr, lampHdr;
    HSTRING devStr = NULL, lampStr = NULL;
    ABI::Windows::Devices::Enumeration::IDeviceInformationStatics *devStatics = NULL;
    ABI::Windows::Devices::Lights::ILampArrayStatics *lampStatics = NULL;

    if (SUCCEEDED(api.pWindowsCreateStringReference(kDevClassName, (UINT32)wcslen(kDevClassName), &devHdr, &devStr)) &&
        SUCCEEDED(api.pWindowsCreateStringReference(kLampClassName, (UINT32)wcslen(kLampClassName), &lampHdr, &lampStr)) &&
        SUCCEEDED(api.pRoGetActivationFactory(devStr, __uuidof(ABI::Windows::Devices::Enumeration::IDeviceInformationStatics), (void **)&devStatics)) &&
        SUCCEEDED(api.pRoGetActivationFactory(lampStr, __uuidof(ABI::Windows::Devices::Lights::ILampArrayStatics), (void **)&lampStatics)))
    {
        std::vector<ManagedLampDevice> devices;
        ULONGLONG lastScanTick = 0;

        while (InterlockedCompareExchange(&gRgbStopRequested, 0, 0) == 0) {
            ULONGLONG nowTick = GetTickCount64();
            if (nowTick - lastScanTick >= 5000ULL) {
                DiscoverLampArrays(&api, devStatics, lampStatics, devices, &gRgbStopRequested);
                lastScanTick = nowTick;
            }

            AcquireSRWLockShared(&gRgbSnapshot.lock);
            ColorModes mode   = gRgbSnapshot.colorMode;
            int streams       = gRgbSnapshot.numStreams;
            double fTime      = gRgbSnapshot.fTime;
            double brightness = gRgbSnapshot.brightness;
            BOOL active       = gRgbSnapshot.active;
            int paletteCount  = gRgbSnapshot.paletteCount;
            float palette[kRgbPaletteMax][4];
            if (paletteCount > 0) memcpy(palette, gRgbSnapshot.palette, sizeof(palette));
            int modeCount     = gRgbSnapshot.modeCount;
            if (modeCount > kRgbModeMax) modeCount = kRgbModeMax;
            RgbModeEntry modes[kRgbModeMax];
            if (modeCount > 1) memcpy(modes, gRgbSnapshot.modes, sizeof(RgbModeEntry) * (size_t)modeCount);
            ReleaseSRWLockShared(&gRgbSnapshot.lock);

            if (active && gRgbUdpDebugEnabled) {
                // Emit 8-zone virtual RGB strip telemetry to localhost:19876, for scripts/virtual_rgb_preview.py
                /* One socket for the life of the process, made on first use and never
                 * closed: Windows closes it when the process ends. It is tried once, so
                 * a failed socket() does not call WSAStartup again on every pass of this
                 * loop, each call taking a reference that no WSACleanup would return. */
                static bool sUdpTried = false;
                static SOCKET sUdpSock = INVALID_SOCKET;
                static sockaddr_in sUdpAddr = {};
                if (!sUdpTried) {
                    sUdpTried = true;
                    WSADATA wsa;
                    if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
                        sUdpSock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
                        if (sUdpSock == INVALID_SOCKET) {
                            WSACleanup();
                        } else {
                            sUdpAddr.sin_family = AF_INET;
                            sUdpAddr.sin_port = htons(19876);
                            sUdpAddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                        }
                    }
                }
                if (sUdpSock != INVALID_SOCKET) {
                    uint8_t pkt[24];
                    for (int z = 0; z < 8; z++) {
                        ABI::Windows::UI::Color c = (paletteCount > 0)
                            ? EvaluatePaletteColor(palette, paletteCount, (double)z / 7.0)
                            : EvaluateClassicColor(mode, streams, fTime, brightness, modes, modeCount, (double)z / 7.0);
                        pkt[z * 3 + 0] = c.R;
                        pkt[z * 3 + 1] = c.G;
                        pkt[z * 3 + 2] = c.B;
                    }
                    sendto(sUdpSock, (const char *)pkt, sizeof(pkt), 0,
                           (const sockaddr *)&sUdpAddr, sizeof(sUdpAddr));
                }
            }

            if (active && !devices.empty()) {
                for (size_t d = 0; d < devices.size(); d++) {
                    ManagedLampDevice &md = devices[d];
                    if (!md.lampArray || md.indices.empty()) continue;

                    boolean connected = 0;
                    if (FAILED(md.lampArray->get_IsConnected(&connected)) || !connected) {
                        lastScanTick = 0; // Trigger re-scan on next tick
                        continue;
                    }

                    const size_t n = md.indices.size();
                    for (size_t li = 0; li < n; li++) {
                        md.colors[li] = (paletteCount > 0)
                            ? EvaluatePaletteColor(palette, paletteCount, (double)md.normPos[li])
                            : EvaluateClassicColor(mode, streams, fTime, brightness, modes, modeCount,
                                                   (double)md.normPos[li]);
                    }

                    md.lampArray->SetColorsForIndices(
                        (UINT32)n, md.colors.data(),
                        (UINT32)n, md.indices.data()
                    );
                }
            }

            Sleep(33); // ~30 Hz smooth HID lighting cadence
        }

        ReleaseManagedLampDevices(devices);
    }

    if (lampStatics) lampStatics->Release();
    if (devStatics)  devStatics->Release();
    if (SUCCEEDED(hrInit)) {
        api.pRoUninitialize();
    }
    FreeLibrary(api.hCombase);
    return 0;
}

} // namespace

static void StartRgbSyncIfEnabled(void)
{
    if (!gRgbSyncEnabled || gRgbThread) return;
    InterlockedExchange(&gRgbStopRequested, 0);
    gRgbThread = (HANDLE)_beginthreadex(NULL, 0, RgbSyncThreadProc, NULL, 0, NULL);
}

static void StopRgbSync(void)
{
    if (!gRgbThread) return;
    InterlockedExchange(&gRgbStopRequested, 1);
    WaitForSingleObject(gRgbThread, 2500);
    CloseHandle(gRgbThread);
    gRgbThread = NULL;
}

static void PublishRgbSyncFrame(const flurry_info_t *list)
{
    if (!gRgbSyncEnabled || !list) return;
    /* The list's distinct colour modes. CreatePresetFlurries prepends each flurry, so the
     * modes are gathered head to tail and reversed into the order the flurries were made:
     * red, green, blue for RGB. */
    RgbModeEntry found[kRgbModeMax];
    int foundCount = 0;
    for (const flurry_info_t *f = list; f && foundCount < kRgbModeMax; f = f->next) {
        bool seen = false;
        for (int i = 0; i < foundCount; ++i) {
            if (found[i].colorMode == f->currentColorMode) { seen = true; break; }
        }
        if (!seen) {
            found[foundCount].colorMode  = f->currentColorMode;
            found[foundCount].numStreams = f->numStreams;
            found[foundCount].fTime      = f->fTime;
            found[foundCount].brightness = f->briteFactor;
            ++foundCount;
        }
    }
    AcquireSRWLockExclusive(&gRgbSnapshot.lock);
    gRgbSnapshot.colorMode    = list->currentColorMode;
    gRgbSnapshot.numStreams   = list->numStreams;
    gRgbSnapshot.fTime        = list->fTime;
    gRgbSnapshot.brightness   = list->briteFactor;
    gRgbSnapshot.paletteCount = 0;   // a classic preset: the lamps use colorMode's formula
    gRgbSnapshot.modeCount    = foundCount;
    for (int i = 0; i < foundCount; ++i) gRgbSnapshot.modes[i] = found[foundCount - 1 - i];
    gRgbSnapshot.active       = TRUE;
    ReleaseSRWLockExclusive(&gRgbSnapshot.lock);
}

/* A modern preset's frame: its streams' current colours, for the lamps to show. */
static void PublishRgbSyncPalette(D3D11Renderer *renderer)
{
    if (!gRgbSyncEnabled) return;
    float palette[kRgbPaletteMax][4];
    const int n = D3D11Renderer_ModernPalette(renderer, palette, kRgbPaletteMax);
    if (n <= 0) return;
    AcquireSRWLockExclusive(&gRgbSnapshot.lock);
    gRgbSnapshot.paletteCount = n;
    memcpy(gRgbSnapshot.palette, palette, sizeof(float) * 4 * (size_t)n);
    gRgbSnapshot.active = TRUE;
    ReleaseSRWLockExclusive(&gRgbSnapshot.lock);
}

/* ── Registry Persistence ────────────────────────────────────────────────────
 * All user preferences (preset, multimon mode, HDR, RGB sync, custom parameters)
 * are stored under HKCU\Software\Flurry as REG_SZ (preset name) or REG_DWORD
 * (everything else).  Custom rotSpeed and brightness are stored as integers
 * scaled ×100 to avoid DWORD floating-point encoding issues.
 */
/* ReadPresetFromRegistry — loads all user preferences from the registry into the
 * global g* variables.  Called once at screensaver startup by ScreenSaverProc. */
BOOL WINAPI ReadPresetFromRegistry()
{
    HKEY hKey = NULL;
    strncpy(gPresetName, DEF_PRESET, sizeof(gPresetName) - 1);
    gPresetName[sizeof(gPresetName) - 1] = '\0';
    gMultiMonMode              = MULTIMON_SEPARATE;
    gHdrMode                   = HDR_MODE_AUTO;
    gRgbSyncEnabled            = TRUE;
    gRgbUdpDebugEnabled        = FALSE;
    gCustomPreset              = ClassicCustomPresetDefaults();
    gAudioMode                 = AUDIO_SOURCE_OFF;
    gAsioDriver[0]             = '\0';
    gAudioGain                 = 1.0f;

    if (RegOpenKeyExA(HKEY_CURRENT_USER, kRegKeyPath, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return FALSE;
    }

    char buf[64];
    DWORD bufSize = sizeof(buf);
    DWORD type = 0;
    if (RegQueryValueExA(hKey, kRegValPreset, NULL, &type, (LPBYTE)buf, &bufSize) == ERROR_SUCCESS && type == REG_SZ) {
        /* A REG_SZ need not end in a NUL, so the string ends at the length returned, as in
         * ReadModernTuningFromRegistry (from Gemini's review, 2026-12-20). */
        buf[(bufSize < sizeof(buf)) ? bufSize : sizeof(buf) - 1] = '\0';
        if (buf[0]) {
            strncpy(gPresetName, buf, sizeof(gPresetName) - 1);
            gPresetName[sizeof(gPresetName) - 1] = '\0';
        }
    }

    DWORD dwVal = 0;
    DWORD dwSize = sizeof(dwVal);
    if (RegQueryValueExA(hKey, kRegValMultiMon, NULL, &type, (LPBYTE)&dwVal, &dwSize) == ERROR_SUCCESS && type == REG_DWORD) {
        if (dwVal <= MULTIMON_SEPARATE) gMultiMonMode = (MultiMonMode)dwVal;
    }

    dwSize = sizeof(dwVal);
    if (RegQueryValueExA(hKey, kRegValHdrMode, NULL, &type, (LPBYTE)&dwVal, &dwSize) == ERROR_SUCCESS && type == REG_DWORD) {
        if (dwVal <= HDR_MODE_OFF) gHdrMode = (HdrMode)dwVal;
    }

    dwSize = sizeof(dwVal);
    if (RegQueryValueExA(hKey, kRegValRgbSync, NULL, &type, (LPBYTE)&dwVal, &dwSize) == ERROR_SUCCESS && type == REG_DWORD) {
        gRgbSyncEnabled = (dwVal != 0);
    }

    dwSize = sizeof(dwVal);
    if (RegQueryValueExA(hKey, kRegValRgbUdpDebug, NULL, &type, (LPBYTE)&dwVal, &dwSize) == ERROR_SUCCESS && type == REG_DWORD) {
        gRgbUdpDebugEnabled = (dwVal != 0);
    }

    dwSize = sizeof(dwVal);
    if (RegQueryValueExA(hKey, kRegValCustomStreams, NULL, &type, (LPBYTE)&dwVal, &dwSize) == ERROR_SUCCESS && type == REG_DWORD) {
        if (dwVal >= 1 && dwVal <= MAX_SPARKS) gCustomPreset.streams = (int)dwVal;
    }

    dwSize = sizeof(dwVal);
    if (RegQueryValueExA(hKey, kRegValCustomColorMode, NULL, &type, (LPBYTE)&dwVal, &dwSize) == ERROR_SUCCESS && type == REG_DWORD) {
        if (dwVal <= (DWORD)darkColorMode) gCustomPreset.colorMode = (ColorModes)dwVal;
    }

    dwSize = sizeof(dwVal);
    if (RegQueryValueExA(hKey, kRegValCustomThickness, NULL, &type, (LPBYTE)&dwVal, &dwSize) == ERROR_SUCCESS && type == REG_DWORD) {
        if (dwVal >= 50 && dwVal <= 10000) gCustomPreset.thickness = (float)dwVal;
    }

    dwSize = sizeof(dwVal);
    if (RegQueryValueExA(hKey, kRegValCustomRotSpeed, NULL, &type, (LPBYTE)&dwVal, &dwSize) == ERROR_SUCCESS && type == REG_DWORD) {
        if (dwVal <= 400) gCustomPreset.rotSpeed = (float)dwVal / 100.0f;
    }

    dwSize = sizeof(dwVal);
    if (RegQueryValueExA(hKey, kRegValCustomBrightness, NULL, &type, (LPBYTE)&dwVal, &dwSize) == ERROR_SUCCESS && type == REG_DWORD) {
        if (dwVal >= 20 && dwVal <= 250) gCustomPreset.brightness = (double)dwVal / 100.0;
    }

    dwSize = sizeof(dwVal);
    if (RegQueryValueExA(hKey, kRegValAudioMode, NULL, &type, (LPBYTE)&dwVal, &dwSize) == ERROR_SUCCESS && type == REG_DWORD) {
        if (dwVal <= AUDIO_SOURCE_ASIO) gAudioMode = (AudioSourceMode)dwVal;
    }

    dwSize = sizeof(dwVal);
    if (RegQueryValueExA(hKey, kRegValAudioGain, NULL, &type, (LPBYTE)&dwVal, &dwSize) == ERROR_SUCCESS && type == REG_DWORD) {
        if (dwVal >= 25 && dwVal <= 250) gAudioGain = (float)dwVal / 100.0f;
    }

    DWORD asioBufSize = sizeof(gAsioDriver);
    if (RegQueryValueExA(hKey, kRegValAsioDriver, NULL, &type, (LPBYTE)gAsioDriver, &asioBufSize) == ERROR_SUCCESS && type == REG_SZ) {
        gAsioDriver[(asioBufSize < sizeof(gAsioDriver)) ? asioBufSize : sizeof(gAsioDriver) - 1] = '\0';   // as above
    }

    RegCloseKey(hKey);
    return TRUE;
}

BOOL WINAPI WritePresetToRegistry(const char *preset)
{
    if (!preset || !preset[0]) preset = DEF_PRESET;
    strncpy(gPresetName, preset, sizeof(gPresetName) - 1);
    gPresetName[sizeof(gPresetName) - 1] = '\0';

    HKEY hKey = NULL;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, kRegKeyPath, 0, NULL, 0, KEY_WRITE, NULL, &hKey, NULL) != ERROR_SUCCESS) {
        return FALSE;
    }
    RegSetValueExA(hKey, kRegValPreset, 0, REG_SZ, (const BYTE *)gPresetName, (DWORD)(strlen(gPresetName) + 1));
    RegCloseKey(hKey);
    return TRUE;
}

BOOL WINAPI WriteMultiMonToRegistry(MultiMonMode mode)
{
    gMultiMonMode = mode;
    HKEY hKey = NULL;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, kRegKeyPath, 0, NULL, 0, KEY_WRITE, NULL, &hKey, NULL) != ERROR_SUCCESS) {
        return FALSE;
    }
    DWORD val = (DWORD)mode;
    RegSetValueExA(hKey, kRegValMultiMon, 0, REG_DWORD, (const BYTE *)&val, sizeof(val));
    RegCloseKey(hKey);
    return TRUE;
}

BOOL WINAPI WriteHdrModeToRegistry(HdrMode mode)
{
    gHdrMode = mode;
    HKEY hKey = NULL;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, kRegKeyPath, 0, NULL, 0, KEY_WRITE, NULL, &hKey, NULL) != ERROR_SUCCESS) {
        return FALSE;
    }
    DWORD val = (DWORD)mode;
    RegSetValueExA(hKey, kRegValHdrMode, 0, REG_DWORD, (const BYTE *)&val, sizeof(val));
    RegCloseKey(hKey);
    return TRUE;
}

static BOOL WriteExtendedSettingsToRegistry(BOOL rgbSync, const CustomPresetConfig *custom)
{
    gRgbSyncEnabled = rgbSync;
    if (custom) {
        gCustomPreset = *custom;
    }

    HKEY hKey = NULL;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, kRegKeyPath, 0, NULL, 0, KEY_WRITE, NULL, &hKey, NULL) != ERROR_SUCCESS) {
        return FALSE;
    }

    DWORD dwRgb     = rgbSync ? 1 : 0;
    DWORD dwStreams = (DWORD)gCustomPreset.streams;
    DWORD dwColor   = (DWORD)gCustomPreset.colorMode;
    DWORD dwThick   = (DWORD)llround(gCustomPreset.thickness);
    DWORD dwSpeed   = (DWORD)llround(gCustomPreset.rotSpeed * 100.0f);
    DWORD dwBrite   = (DWORD)llround(gCustomPreset.brightness * 100.0);

    RegSetValueExA(hKey, kRegValRgbSync,          0, REG_DWORD, (const BYTE *)&dwRgb,     sizeof(dwRgb));
    RegSetValueExA(hKey, kRegValCustomStreams,    0, REG_DWORD, (const BYTE *)&dwStreams, sizeof(dwStreams));
    RegSetValueExA(hKey, kRegValCustomColorMode,  0, REG_DWORD, (const BYTE *)&dwColor,   sizeof(dwColor));
    RegSetValueExA(hKey, kRegValCustomThickness,  0, REG_DWORD, (const BYTE *)&dwThick,   sizeof(dwThick));
    RegSetValueExA(hKey, kRegValCustomRotSpeed,   0, REG_DWORD, (const BYTE *)&dwSpeed,   sizeof(dwSpeed));
    RegSetValueExA(hKey, kRegValCustomBrightness, 0, REG_DWORD, (const BYTE *)&dwBrite,   sizeof(dwBrite));
    DWORD dwAudioMode = (DWORD)gAudioMode;
    DWORD dwAudioGain = (DWORD)llround(gAudioGain * 100.0f);
    RegSetValueExA(hKey, kRegValAudioMode,        0, REG_DWORD, (const BYTE *)&dwAudioMode, sizeof(dwAudioMode));
    RegSetValueExA(hKey, kRegValAudioGain,        0, REG_DWORD, (const BYTE *)&dwAudioGain, sizeof(dwAudioGain));
    RegSetValueExA(hKey, kRegValAsioDriver,       0, REG_SZ,    (const BYTE *)gAsioDriver,  (DWORD)(strlen(gAsioDriver) + 1));

    RegCloseKey(hKey);
    return TRUE;
}

/* ── Simulation factory & lifecycle ──
 * NewFlurryInfo, CreatePresetFlurries, UpdateFlurryList, DeleteFlurryInfo and
 * FreeFlurryList are shared with the Mac (FlurryClassicPresets.cpp). This file
 * supplies the clock they read, the Custom preset's parameters (gCustomPreset) and
 * each frame's audio. */

/* ── Per-Monitor Geometry, HDR Capability & SDR Content White Level ──────────
 * QueryMonitorSdrWhiteNits uses the Win32 Display Configuration API to read the
 * SDR white point in nits for a specific GDI device name.  The nit value is used
 * to compute an EDR headroom equivalent that feeds the same D3D11 tone-mapping
 * logic as the macOS NSScreen.maximumExtendedDynamicRangeColorComponentValue path.
 *
 * QueryDxgiMonitorHdr uses DXGI 1.6 to check whether a monitor has HDR enabled,
 * and reads its max luminance for the headroom calculation.
 */
static float QueryMonitorSdrWhiteNits(const WCHAR *gdiDeviceName)
{
    float nits = 200.0f;
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS || pathCount == 0) {
        return nits;
    }

    DISPLAYCONFIG_PATH_INFO *paths = (DISPLAYCONFIG_PATH_INFO *)malloc(pathCount * sizeof(DISPLAYCONFIG_PATH_INFO));
    DISPLAYCONFIG_MODE_INFO *modes = (DISPLAYCONFIG_MODE_INFO *)malloc(modeCount * sizeof(DISPLAYCONFIG_MODE_INFO));
    if (!paths || !modes) {
        free(paths);
        free(modes);
        return nits;
    }

    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths, &modeCount, modes, NULL) == ERROR_SUCCESS) {
        for (UINT32 i = 0; i < pathCount; i++) {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME srcName;
            ZeroMemory(&srcName, sizeof(srcName));
            srcName.header.type      = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            srcName.header.size      = sizeof(srcName);
            srcName.header.adapterId = paths[i].sourceInfo.adapterId;
            srcName.header.id        = paths[i].sourceInfo.id;

            if (DisplayConfigGetDeviceInfo(&srcName.header) == ERROR_SUCCESS &&
                _wcsicmp(srcName.viewGdiDeviceName, gdiDeviceName) == 0)
            {
                DISPLAYCONFIG_SDR_WHITE_LEVEL white;
                ZeroMemory(&white, sizeof(white));
                white.header.type      = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
                white.header.size      = sizeof(white);
                white.header.adapterId = paths[i].targetInfo.adapterId;
                white.header.id        = paths[i].targetInfo.id;

                if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS && white.SDRWhiteLevel > 0) {
                    nits = ((float)white.SDRWhiteLevel / 1000.0f) * 80.0f;
                }
                break;
            }
        }
    }

    free(paths);
    free(modes);
    return nits;
}

static void QueryDxgiMonitorHdr(IDXGIFactory2 *factory, HMONITOR hMon, int *outIsHdr, float *outMaxNits)
{
    *outIsHdr   = 0;
    *outMaxNits = 250.0f;
    if (!factory || !hMon) return;

    IDXGIAdapter1 *adapter = NULL;
    for (UINT a = 0; SUCCEEDED(factory->EnumAdapters1(a, &adapter)); a++) {
        IDXGIOutput *output = NULL;
        for (UINT o = 0; SUCCEEDED(adapter->EnumOutputs(o, &output)); o++) {
            IDXGIOutput6 *output6 = NULL;
            if (SUCCEEDED(output->QueryInterface(__uuidof(IDXGIOutput6), (void **)&output6))) {
                DXGI_OUTPUT_DESC1 desc1;
                if (SUCCEEDED(output6->GetDesc1(&desc1)) && desc1.Monitor == hMon) {
                    if (desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
                        *outIsHdr = 1;
                        *outMaxNits = (desc1.MaxLuminance > 100.0f) ? desc1.MaxLuminance : 600.0f;
                    }
                    output6->Release();
                    output->Release();
                    adapter->Release();
                    return;
                }
                output6->Release();
            }
            output->Release();
        }
        adapter->Release();
    }
}

static BOOL CALLBACK MonitorEnumProc(HMONITOR hMon, HDC hdc, LPRECT lprcMon, LPARAM dwData)
{
    (void)hdc;
    (void)lprcMon;
    global_info_t *global = (global_info_t *)dwData;
    if (!global || global->monitorCount >= MAX_MONITORS) return FALSE;

    MONITORINFOEXW mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hMon, &mi)) return TRUE;

    RECT clientRc = mi.rcMonitor;
    MapWindowPoints(NULL, global->hWnd, (LPPOINT)&clientRc, 2);

    // Clip to window bounds
    if (clientRc.left   < 0) clientRc.left   = 0;
    if (clientRc.top    < 0) clientRc.top    = 0;
    if (clientRc.right  > (LONG)global->sys_glWidth)  clientRc.right  = (LONG)global->sys_glWidth;
    if (clientRc.bottom > (LONG)global->sys_glHeight) clientRc.bottom = (LONG)global->sys_glHeight;

    int w = clientRc.right - clientRc.left;
    int h = clientRc.bottom - clientRc.top;
    if (w <= 0 || h <= 0) return TRUE;

    int idx = global->monitorCount++;
    global->monitors[idx].x      = clientRc.left;
    global->monitors[idx].y      = clientRc.top;
    global->monitors[idx].width  = w;
    global->monitors[idx].height = h;
    global->monitors[idx].flurry = NULL;

    int isHdr = 0;
    float maxNits = 250.0f;
    QueryDxgiMonitorHdr(global->renderer.factory, hMon, &isHdr, &maxNits);
    float sdrWhite = isHdr ? QueryMonitorSdrWhiteNits(mi.szDevice) : 80.0f;

    int pIdx = global->presentMonitorCount++;
    global->presentMonitors[pIdx].left             = (float)clientRc.left;
    global->presentMonitors[pIdx].top              = (float)clientRc.top;
    global->presentMonitors[pIdx].right            = (float)clientRc.right;
    global->presentMonitors[pIdx].bottom           = (float)clientRc.bottom;
    global->presentMonitors[pIdx].isHDR            = isHdr;
    global->presentMonitors[pIdx].sdrWhiteNits     = sdrWhite;
    global->presentMonitors[pIdx].maxLuminanceNits = maxNits;

    return TRUE;
}

static void ClearMonitorFlurries(global_info_t *global)
{
    for (int i = 0; i < global->monitorCount; i++) {
        FreeFlurryList(global->monitors[i].flurry);
        global->monitors[i].flurry = NULL;
    }
    global->monitorCount        = 0;
    global->presentMonitorCount = 0;
}

static void RebuildMonitorsAndFlurries(global_info_t *global)
{
    ClearMonitorFlurries(global);
    FreeFlurryList(global->flurry);
    global->flurry = NULL;

    if (!fChildPreview) {
        EnumDisplayMonitors(NULL, NULL, MonitorEnumProc, (LPARAM)global);
    }

    if (global->monitorCount == 0) {
        global->monitorCount = 1;
        global->monitors[0].x      = 0;
        global->monitors[0].y      = 0;
        global->monitors[0].width  = (int)global->sys_glWidth;
        global->monitors[0].height = (int)global->sys_glHeight;
        global->monitors[0].flurry = NULL;

        HMONITOR hMon = MonitorFromWindow(global->hWnd, MONITOR_DEFAULTTOPRIMARY);
        int isHdr = 0;
        float maxNits = 250.0f;
        QueryDxgiMonitorHdr(global->renderer.factory, hMon, &isHdr, &maxNits);
        float sdrWhite = 200.0f;
        if (isHdr) {
            MONITORINFOEXW mi;
            ZeroMemory(&mi, sizeof(mi));
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(hMon, &mi)) {
                sdrWhite = QueryMonitorSdrWhiteNits(mi.szDevice);
            }
        }

        global->presentMonitorCount = 1;
        global->presentMonitors[0].left             = 0.0f;
        global->presentMonitors[0].top              = 0.0f;
        global->presentMonitors[0].right            = global->sys_glWidth;
        global->presentMonitors[0].bottom           = global->sys_glHeight;
        global->presentMonitors[0].isHDR            = isHdr;
        global->presentMonitors[0].sdrWhiteNits     = sdrWhite;
        global->presentMonitors[0].maxLuminanceNits = maxNits;
    }

    if (!fChildPreview && global->multiMonMode == MULTIMON_SEPARATE && global->monitorCount > 1) {
        for (int i = 0; i < global->monitorCount; i++) {
            global->monitors[i].flurry = CreatePresetFlurries(global, gRunPresetName, &gCustomPreset);
        }
    } else {
        global->flurry = CreatePresetFlurries(global, gRunPresetName, &gCustomPreset);
    }
}

/* ── The modern presets' panel values (FlurryModernTuning.h) in the registry ──
 * One REG_SZ per preset under HKCU\Software\Flurry, named "Tune_<storage key>", holding
 * the four numbers separated by spaces. A missing or damaged value gives the preset's
 * defaults, and every value is clamped and snapped as its slider would. */
static const char kTuneRegKey[] = "Software\\Flurry";

// A modern preset's position in kModernPresets for its storage key (any case), or -1.
static int ModernIndexForKey(const char *key)
{
    return FlurryModern::ModernPresetIndexForKey(key);
}

static void ReadModernTuningFromRegistry(int modernIndex, float out[FlurryModern::kModernTuningSlots])
{
    const FlurryModern::ModernPresetEntry &entry = FlurryModern::kModernPresets[modernIndex];
    const FlurryModern::ModernTuningSpec &spec = FlurryModern::GetModernTuningSpec(entry.id);
    for (int i = 0; i < FlurryModern::kModernTuningSlots; i++) out[i] = spec.slots[i].defaultValue;

    char name[96];
    snprintf(name, sizeof(name), "Tune_%s", entry.storageKey);
    HKEY hKey;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, kTuneRegKey, 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        char buf[128] = "";
        DWORD type = 0, size = sizeof(buf) - 1;
        if (RegQueryValueExA(hKey, name, NULL, &type, (LPBYTE)buf, &size) == ERROR_SUCCESS && type == REG_SZ) {
            buf[(size < sizeof(buf)) ? size : sizeof(buf) - 1] = '\0';
            float v[FlurryModern::kModernTuningSlots];
            if (sscanf(buf, "%f %f %f %f", &v[0], &v[1], &v[2], &v[3]) == FlurryModern::kModernTuningSlots) {
                for (int i = 0; i < FlurryModern::kModernTuningSlots; i++) out[i] = v[i];
            }
        }
        RegCloseKey(hKey);
    }
    for (int i = 0; i < FlurryModern::kModernTuningSlots; i++) out[i] = FlurryModern::SnapTuningValue(spec.slots[i], out[i]);
}

static void WriteModernTuningToRegistry(int modernIndex, const float v[FlurryModern::kModernTuningSlots])
{
    char name[96], buf[128];
    snprintf(name, sizeof(name), "Tune_%s", FlurryModern::kModernPresets[modernIndex].storageKey);
    snprintf(buf, sizeof(buf), "%.4f %.4f %.4f %.4f", v[0], v[1], v[2], v[3]);
    HKEY hKey;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, kTuneRegKey, 0, NULL, 0, KEY_WRITE, NULL, &hKey, NULL) == ERROR_SUCCESS) {
        RegSetValueExA(hKey, name, 0, REG_SZ, (const BYTE *)buf, (DWORD)strlen(buf) + 1);
        RegCloseKey(hKey);
    }
}

/* The saved panel values for the preset named by key, for the renderer: out, filled,
 * for a modern preset, or NULL for a classic one, which has none. */
static const float *ModernTuningForKey(const char *key, float out[FlurryModern::kModernTuningSlots])
{
    const int m = ModernIndexForKey(key);
    if (m < 0) return NULL;
    ReadModernTuningFromRegistry(m, out);
    return out;
}

// ── Core Render Entry Points ─────────────────────────────────────────────────
void init_flurry(global_info_t *global)
{
    if (!global) return;

    ReadPresetFromRegistry();
    {
        char runKeyBuf[64];
        strncpy(gRunPresetName, FlurryModern::HolidayRunKeyForDate(gPresetName, FlurryModern::HolidayDateNow(),
                                                                    runKeyBuf, sizeof(runKeyBuf)),
                sizeof(gRunPresetName) - 1);
        gRunPresetName[sizeof(gRunPresetName) - 1] = '\0';
    }
    global->multiMonMode = gMultiMonMode;
    global->hdrMode      = gHdrMode;

    RECT rc;
    GetClientRect(global->hWnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0) w = 1;
    if (h <= 0) h = 1;

    global->sys_glWidth  = (float)w;
    global->sys_glHeight = (float)h;
    InterlockedExchange(&global->pendingWidth,  w);
    InterlockedExchange(&global->pendingHeight, h);

    if (!global->smokeVertices) {
        global->smokeVertices = (SmokeVertex *)malloc(MAX_SMOKE_VERTICES * sizeof(SmokeVertex));
    }

    if (!D3D11Renderer_Init(&global->renderer, global->hWnd, w, h, global->hdrMode)) {
        return;
    }

    MakeTexture(global);
    {
        float tuning[FlurryModern::kModernTuningSlots];
        D3D11Renderer_SetModernPreset(&global->renderer, gRunPresetName, ModernTuningForKey(gPresetName, tuning));
    }
    RebuildMonitorsAndFlurries(global);
    StartRgbSyncIfEnabled();
    StartAudioReactiveWin(gAudioMode, gAsioDriver, gAudioGain);
    global->hasOldFrameTime = 0;
}

void reshape_flurry(global_info_t *global, int width, int height)
{
    if (!global || width <= 0 || height <= 0) return;

    global->sys_glWidth  = (float)width;
    global->sys_glHeight = (float)height;

    if (global->renderer.initialized) {
        if (!D3D11Renderer_Resize(&global->renderer, width, height)) {
            /* A failed resize leaves the swap chain or its targets missing while the renderer
             * still counts as initialized: every frame would then draw nothing, report no
             * device loss, and run unpaced on a black screen, and Resize itself refuses every
             * later try. So it is shut down here, and the render loop rebuilds it as after a
             * device loss (C12.19.2026b, 2026-12-24, from Gemini's review). */
            const HRESULT why = global->renderer.device
                ? global->renderer.device->GetDeviceRemovedReason() : S_OK;
            FlurryLogWin("resize to %dx%d failed (reason 0x%08lx); rebuilding the renderer",
                         width, height, (unsigned long)why);
            D3D11Renderer_Shutdown(&global->renderer);
            return;
        }
        RebuildMonitorsAndFlurries(global);
        global->hasOldFrameTime = 0;
    }
}

/* draw_flurry — renders one frame across all monitors.
 *
 * The same exponential decay formulas are used as on macOS (renderSingleFrame).
 * Multi-monitor handling:
 *   SEPARATE  — each monitor has its own independent flurry_info_t list; each is
 *               updated and drawn into its own D3D11 viewport.
 *   MIRROR    — a single flurry list is updated once then drawn into every monitor
 *               viewport so all displays show the same state.
 *   SPAN      — the flurry is sized to the union of all monitors; each monitor
 *               shows its portion via its viewport (handled in RebuildMonitorsAndFlurries).
 *
 * Returns -1 when the device was lost (from RenderModernFrame or EndFrame), so the render
 * loop rebuilds the renderer, and 0 otherwise, including when there is no renderer.
 */
int draw_flurry(global_info_t *global)
{
    if (!global || !global->renderer.initialized) return 0;

    double now = currentTime();
    float alpha = 1.0f;
    double brite = 0.0;
    double frameDt = 0.0;   // real elapsed time, clamped; zero on the first frame
    // One audio frame for the whole frame: every layer and monitor steps with the same one.
    AudioReactiveFrame af = GetAudioReactiveFrameWin();

    if (!global->hasOldFrameTime) {
        alpha = 1.0f;
        global->hasOldFrameTime = 1;
    } else {
        // The classic trail fade and brightness, shared with the Mac (FlurryClassicPresets.h).
        const ClassicFrameFade fade = ClassicFadeForFrame(now - global->oldFrameTime, af);
        alpha   = fade.alpha;
        brite   = fade.brite;
        frameDt = fade.dt;
    }
    global->oldFrameTime = now;

    const int syncInterval = (InterlockedCompareExchange(&global->lowPowerMode, 0, 0) != 0) ? 2 : 1;

    /* A modern preset draws and presents the whole frame itself. The multi-monitor
     * setting chooses how the monitors share it, as for the classic presets: a pattern
     * per monitor, one mirrored on each, or one spanning them all. The settings
     * preview is one view, so it always spans. */
    int modernViews = MODERN_VIEWS_SPAN;
    if (!fChildPreview && global->presentMonitorCount > 1) {
        if (global->multiMonMode == MULTIMON_SEPARATE)    modernViews = MODERN_VIEWS_SEPARATE;
        else if (global->multiMonMode == MULTIMON_MIRROR) modernViews = MODERN_VIEWS_MIRROR;
    }
    const int modern = D3D11Renderer_RenderModernFrame(&global->renderer, (float)frameDt, &af,
                                                       global->presentMonitors, global->presentMonitorCount,
                                                       modernViews, syncInterval);
    if (modern > 0) {
        PublishRgbSyncPalette(&global->renderer);   // the lamps follow the modern preset's colours
        return 0;
    }
    if (modern < 0) return -1;

    D3D11Renderer_BeginFrame(&global->renderer, alpha);

    if (!fChildPreview && global->multiMonMode == MULTIMON_SEPARATE && global->monitorCount > 1) {
        for (int i = 0; i < global->monitorCount; i++) {
            MonitorViewport *mv = &global->monitors[i];
            if (!mv->flurry || mv->width <= 0 || mv->height <= 0) continue;

            UpdateFlurryList(global, mv->flurry, af);
            if (i == 0) PublishRgbSyncFrame(mv->flurry);
            D3D11Renderer_SetViewport(&global->renderer, mv->x, mv->y, mv->width, mv->height);
            for (const flurry_info_t *f = mv->flurry; f; f = f->next) {
                DrawSmoke_Scalar(global, f, f->s, (float)(brite * f->briteFactor), (float)mv->width, (float)mv->height);
            }
        }
    } else if (!fChildPreview && global->multiMonMode == MULTIMON_MIRROR && global->monitorCount > 1) {
        if (global->flurry) {
            UpdateFlurryList(global, global->flurry, af);
            PublishRgbSyncFrame(global->flurry);
            for (int i = 0; i < global->monitorCount; i++) {
                MonitorViewport *mv = &global->monitors[i];
                if (mv->width <= 0 || mv->height <= 0) continue;

                D3D11Renderer_SetViewport(&global->renderer, mv->x, mv->y, mv->width, mv->height);
                for (const flurry_info_t *f = global->flurry; f; f = f->next) {
                    DrawSmoke_Scalar(global, f, f->s, (float)(brite * f->briteFactor), (float)mv->width, (float)mv->height);
                }
            }
        }
    } else {
        if (global->flurry) {
            UpdateFlurryList(global, global->flurry, af);
            PublishRgbSyncFrame(global->flurry);
            D3D11Renderer_SetViewport(&global->renderer, 0, 0, (int)global->sys_glWidth, (int)global->sys_glHeight);
            for (const flurry_info_t *f = global->flurry; f; f = f->next) {
                DrawSmoke_Scalar(global, f, f->s, (float)(brite * f->briteFactor), global->sys_glWidth, global->sys_glHeight);
            }
        }
    }

    return D3D11Renderer_EndFrame(&global->renderer, global->presentMonitors, global->presentMonitorCount, syncInterval);
}

void release_flurry(global_info_t *global)
{
    if (!global) return;

    StopAudioReactiveWin();
    StopRgbSync();
    ClearMonitorFlurries(global);
    FreeFlurryList(global->flurry);
    global->flurry = NULL;

    D3D11Renderer_Shutdown(&global->renderer);

    free(global->smokeVertices);
    global->smokeVertices = NULL;
}

/* Rebuilds the renderer after a device loss: a new device and swap chain, the smoke
 * texture, the modern preset (the new device's pass starts unset), fresh frame timing,
 * and a resize so the views are rebuilt. 1 on success; on 0 there is no renderer, and
 * the render loop tries again later. failures counts the tries that failed in a row,
 * for the log: the first failure is logged, then one line every ten seconds or so. */
static int RestoreRenderer(global_info_t *global, int *failures)
{
    LONG w = InterlockedCompareExchange(&global->pendingWidth, 0, 0);
    LONG h = InterlockedCompareExchange(&global->pendingHeight, 0, 0);
    if (!D3D11Renderer_Init(&global->renderer, global->hWnd, (int)w, (int)h, global->hdrMode)) {
        ++*failures;
        if (*failures == 1 || *failures % 40 == 0) {
            FlurryLogWin("renderer rebuild failed (%d in a row); trying again every 250 ms", *failures);
        }
        return 0;
    }
    MakeTexture(global);
    float tuning[FlurryModern::kModernTuningSlots];
    D3D11Renderer_SetModernPreset(&global->renderer, gRunPresetName, ModernTuningForKey(gPresetName, tuning));
    global->hasOldFrameTime = 0;
    InterlockedExchange(&global->resizePending, 1);
    char gpu[320];
    D3D11Renderer_DescribeAdapter(&global->renderer, gpu, sizeof(gpu));
    if (*failures == 0) FlurryLogWin("renderer rebuilt: %s", gpu);
    else                FlurryLogWin("renderer rebuilt after %d failed tries: %s", *failures, gpu);
    *failures = 0;
    return 1;
}

/* What a report needs first: which build, on which Windows and GPU, showing what. One
 * block at the start of every run, in the log (FlurryLogWin.h). */
static void LogRunStart(global_info_t *global)
{
    char windows[64], gpu[320];
    FlurryWindowsVersionText(windows, sizeof(windows));
    D3D11Renderer_DescribeAdapter(&global->renderer, gpu, sizeof(gpu));
    const bool asio = (gAudioMode == AUDIO_SOURCE_ASIO);
    const char *audio = (gAudioMode == AUDIO_SOURCE_WASAPI_LOOPBACK) ? "system audio (WASAPI loopback)"
                      : asio                                          ? "ASIO"
                      :                                                 "off";
    FlurryLogWin("start: ModernFlurry %s on %s", FLURRY_BUILD_LABEL, windows);
    FlurryLogWin("gpu: %s", gpu);
    FlurryLogWin("preset %s, running as %s; multi-monitor %d; HDR setting %d; audio %s%s%s",
                 gPresetName, gRunPresetName, (int)global->multiMonMode, (int)global->hdrMode,
                 audio, asio ? " " : "", asio ? gAsioDriver : "");
}

/* ── Dedicated Render Thread ─────────────────────────────────────────────────
 * RenderThreadProc owns the entire D3D11 render loop.  It is spawned from WM_CREATE
 * in ScreenSaverProc and signals itself to stop via global->stopRequested.
 *
 * The loop:
 *   1. Waits on DXGI's waitable swapchain (D3D11Renderer_WaitForNextFrame) to sync to
 *      the monitor's VSync without spinning.
 *   2. Calls draw_flurry, which advances the simulation and submits the frame.
 *   3. If draw_flurry returns a device-lost error code, the renderer is rebuilt
 *      (RestoreRenderer). If the rebuild fails, the loop tries again every 250 ms
 *      instead of drawing: draw_flurry does nothing without a renderer, so the loop is
 *      the only place that can bring it back.
 *   4. Applies THREAD_PRIORITY_ABOVE_NORMAL normally, THREAD_PRIORITY_NORMAL when in
 *      Low Power Mode so battery impact is reduced.
 *
 * All simulation and render state lives on this thread.  The ScreenSaverProc window
 * message handler communicates via Interlocked variables only.
 */
static unsigned __stdcall RenderThreadProc(void *arg)
{
    global_info_t *global = (global_info_t *)arg;

    srand((unsigned int)(GetTickCount64() ^ (ULONGLONG)GetCurrentProcessId() ^ (ULONGLONG)GetCurrentThreadId()));

    init_flurry(global);
    if (!global->renderer.initialized) {
        FlurryLogWin("start failed: ModernFlurry %s could not create a renderer, so nothing is drawn", FLURRY_BUILD_LABEL);
        release_flurry(global);
        return 0;
    }
    LogRunStart(global);

    LONG appliedLowPower = -1;
    int  failedRebuilds  = 0;   // tries in a row, for RestoreRenderer's log lines

    while (InterlockedCompareExchange(&global->stopRequested, 0, 0) == 0) {
        LONG lp = InterlockedCompareExchange(&global->lowPowerMode, 0, 0);
        if (lp != appliedLowPower) {
            SetThreadPriority(GetCurrentThread(), lp ? THREAD_PRIORITY_NORMAL : THREAD_PRIORITY_ABOVE_NORMAL);
            appliedLowPower = lp;
        }

        /* No renderer: a device loss whose rebuild failed (below). draw_flurry returns 0
         * without one, so nothing else would try again, and the loop would spin at full
         * speed on a black screen until the screen saver ended. */
        if (!global->renderer.initialized) {
            if (!RestoreRenderer(global, &failedRebuilds)) {
                Sleep(250);
                continue;
            }
        }

        if (InterlockedExchange(&global->resizePending, 0) != 0 ||
            D3D11Renderer_NeedsDisplayRefresh(&global->renderer))
        {
            LONG w = InterlockedCompareExchange(&global->pendingWidth, 0, 0);
            LONG h = InterlockedCompareExchange(&global->pendingHeight, 0, 0);
            if (w > 0 && h > 0) {
                reshape_flurry(global, (int)w, (int)h);
            }
            /* reshape_flurry shut a failed resize down. The top of the loop rebuilds, after a
             * pause, so a resize that keeps failing after each rebuild cannot spin through
             * Init and Shutdown. */
            if (!global->renderer.initialized) {
                Sleep(250);
                continue;
            }
        }

        if (global->sys_glWidth <= 0.0f || global->sys_glHeight <= 0.0f) {
            Sleep(50);
            continue;
        }

        // Sync simulation start directly to DXGI's waitable swapchain signal
        D3D11Renderer_WaitForNextFrame(&global->renderer);

        int rc = draw_flurry(global);
        if (rc < 0) {
            // Why Windows says the device went, before the device is released.
            const HRESULT why = global->renderer.device ? global->renderer.device->GetDeviceRemovedReason() : S_OK;
            FlurryLogWin("device lost (reason 0x%08lx); rebuilding the renderer", (unsigned long)why);
            D3D11Renderer_Shutdown(&global->renderer);
            if (!RestoreRenderer(global, &failedRebuilds)) Sleep(250);   // the top of the loop keeps trying
        }
    }

    release_flurry(global);
    return 0;
}

/* ── Screen Saver Window Procedure ──────────────────────────────────────────
 * ScreenSaverProc is the Windows screensaver entry point, called by scrnsavw.lib.
 *
 * Key message handling:
 *   WM_CREATE   — allocates global_info_t, reads registry, spawns RenderThreadProc.
 *   WM_SIZE     — posts new dimensions to the render thread via Interlocked variables.
 *   WM_DESTROY  — sets stopRequested, waits for render thread to exit, then frees state.
 *   WM_POWERBROADCAST — detects Battery/Energy-Saver transitions and updates EcoQoS.
 *   WM_SETTINGCHANGE  — re-checks Low Power Mode when Windows notifies power settings changed.
 *
 * The render thread is intentionally separate from the message thread so WM_SIZE storms
 * during monitor reconfiguration don't stall rendering.
 */
LRESULT WINAPI ScreenSaverProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    global_info_t *flurry_info = (global_info_t *)GetWindowLongPtr(hWnd, GWLP_USERDATA);

    switch (message) {
        case WM_CREATE: {
            EnablePerMonitorDpiV2();
            EnsureTimerInit();

            flurry_info = (global_info_t *)calloc(1, sizeof(global_info_t));
            if (!flurry_info) return -1;

            flurry_info->hWnd = hWnd;
            FlurryLogModeWin() = fChildPreview ? 'p' : 's';   // the log marks the preview's runs apart
            flurry_info->lowPowerMode = QueryLowPowerMode();
            SetEcoQoS(flurry_info->lowPowerMode != 0);

            RECT rc;
            GetClientRect(hWnd, &rc);
            flurry_info->pendingWidth  = rc.right - rc.left;
            flurry_info->pendingHeight = rc.bottom - rc.top;

            SetWindowLongPtr(hWnd, GWLP_USERDATA, (LONG_PTR)flurry_info);

            flurry_info->renderThread = (HANDLE)_beginthreadex(
                NULL, 0, RenderThreadProc, flurry_info, 0, NULL
            );
            return 0;
        }

        case WM_SIZE:
            if (flurry_info) {
                int w = LOWORD(lParam);
                int h = HIWORD(lParam);
                if (w > 0 && h > 0) {
                    InterlockedExchange(&flurry_info->pendingWidth,  w);
                    InterlockedExchange(&flurry_info->pendingHeight, h);
                    InterlockedExchange(&flurry_info->resizePending, 1);
                }
            }
            return 0;

        case WM_DISPLAYCHANGE:
            if (flurry_info) {
                RECT rc;
                GetClientRect(hWnd, &rc);
                InterlockedExchange(&flurry_info->pendingWidth,  rc.right - rc.left);
                InterlockedExchange(&flurry_info->pendingHeight, rc.bottom - rc.top);
                InterlockedExchange(&flurry_info->resizePending, 1);
            }
            return 0;

        case WM_POWERBROADCAST:
            if (wParam == PBT_APMPOWERSTATUSCHANGE && flurry_info) {
                LONG lp = QueryLowPowerMode();
                InterlockedExchange(&flurry_info->lowPowerMode, lp);
                SetEcoQoS(lp != 0);
            }
            return TRUE;

        case WM_ERASEBKGND:
            return 1;

        case WM_DESTROY:
            if (flurry_info) {
                InterlockedExchange(&flurry_info->stopRequested, 1);
                BOOL threadStopped = TRUE;
                if (flurry_info->renderThread) {
                    threadStopped = (WaitForSingleObject(flurry_info->renderThread, 5000) == WAIT_OBJECT_0);
                    CloseHandle(flurry_info->renderThread);
                    flurry_info->renderThread = NULL;
                }
                SetWindowLongPtr(hWnd, GWLP_USERDATA, 0);
                /* Freed only once the render thread has stopped. Its teardown can outlast the
                 * wait (audio's 2.5 s, the lamps' 2.5 s, then Direct3D), and freeing its state
                 * under it would crash; the process ends straight after PostQuitMessage, and
                 * Windows reclaims the memory then (from Gemini's review, 2026-12-20). */
                if (threadStopped) {
                    free(flurry_info);
                } else {
                    FlurryLogWin("render thread still running 5 s after stop; its state is left to the process exit");
                }
            }
            PostQuitMessage(0);
            return 0;
    }

    return DefScreenSaverProc(hWnd, message, wParam, lParam);
}

// ── Configure & About Dialogs ────────────────────────────────────────────────
// The preset and colour-mode menus list the shared tables (kClassicPresets and
// kClassicColorModeNames in FlurryClassicPresets.h), in the same order as the Mac.

/* The parameters group's four trackbars stand for the Custom preset's values or, for a
 * modern preset, its own four parameters (FlurryModernTuning.h, the table the Mac reads).
 * While the dialog is open every preset's values are held here, so switching presets in
 * the menu loses nothing; OK saves them all. */
static CustomPresetConfig gDialogCustom;
static float gDialogTuning[FlurryModern::kModernPresetCount][FlurryModern::kModernTuningSlots];
static int   gShownModern = -1;        // the modern preset the trackbars show, or -1
static BOOL  gCustomShown = FALSE;     // the trackbars show the Custom preset's values
/* A preset was chosen in the menu or by an import since the dialog opened. Only then
 * does OK save the preset: out of season the menu cannot show a saved Holiday, and OK
 * must not replace it with what the menu shows instead. */
static BOOL  gDialogPresetChosen = FALSE;
/* The Holiday phase the dialog opened in (FlurryHoliday.h), read once in WM_INITDIALOG and
 * held while it stays open, as a run holds its date (C12.19.2026b, 2026-12-19). The Preset
 * menu and the Parameters heading then agree across midnight, and Holiday leaves the menu
 * when the dialog is next opened. */
static FlurryModern::HolidayPhase gDialogHolidayPhase = FlurryModern::HolidayPhase::OffSeason;
static const int kTuningTrackIds[FlurryModern::kModernTuningSlots] = {
    IDC_CUSTOM_STREAMS, IDC_CUSTOM_THICKNESS, IDC_CUSTOM_SPEED, IDC_CUSTOM_BRIGHTNESS
};
static const int kTuningValueIds[FlurryModern::kModernTuningSlots] = {
    IDC_CUSTOM_STREAMS_VAL, IDC_CUSTOM_THICKNESS_VAL, IDC_CUSTOM_SPEED_VAL, IDC_CUSTOM_BRIGHTNESS_VAL
};

/* A modern parameter on a trackbar: one notch per step for a stepped one (Blooms,
 * Symmetry), 1000 notches across the range for a continuous one. */
static int TuningTrackMax(const FlurryModern::ModernTuningSlot &s)
{
    return (s.step > 0.0f) ? (int)lroundf((s.maxValue - s.minValue) / s.step) : 1000;
}

static int TuningToTrackPos(const FlurryModern::ModernTuningSlot &s, float v)
{
    const float notch = (s.step > 0.0f) ? s.step : (s.maxValue - s.minValue) / 1000.0f;
    return (int)lroundf((FlurryModern::SnapTuningValue(s, v) - s.minValue) / notch);
}

static float TuningFromTrackPos(const FlurryModern::ModernTuningSlot &s, int pos)
{
    const float notch = (s.step > 0.0f) ? s.step : (s.maxValue - s.minValue) / 1000.0f;
    return FlurryModern::SnapTuningValue(s, s.minValue + (float)pos * notch);
}

/* The Preset menu leaves Holiday out of season (FlurryHoliday.h), so a menu position is
 * not a preset's place in the full list. Each item carries that place as its item data:
 * 0 .. kClassicPresetCount - 1 for the classic presets, then kClassicPresetCount plus
 * the position in kModernPresets, the numbering the Mac's menu uses. */
static int SelectedPresetSlot(HWND hDlg)
{
    const LRESULT sel = SendDlgItemMessageA(hDlg, IDC_PRESET, CB_GETCURSEL, 0, 0);
    if (sel == CB_ERR) return -1;
    return (int)SendDlgItemMessageA(hDlg, IDC_PRESET, CB_GETITEMDATA, (WPARAM)sel, 0);
}

// Selects the item for a place in the full list; FALSE if the menu does not list it now.
static BOOL SelectPresetSlot(HWND hDlg, int slot)
{
    const LRESULT n = SendDlgItemMessageA(hDlg, IDC_PRESET, CB_GETCOUNT, 0, 0);
    for (LRESULT i = 0; i < n; i++) {
        if ((int)SendDlgItemMessageA(hDlg, IDC_PRESET, CB_GETITEMDATA, (WPARAM)i, 0) == slot) {
            SendDlgItemMessageA(hDlg, IDC_PRESET, CB_SETCURSEL, (WPARAM)i, 0);
            return TRUE;
        }
    }
    return FALSE;
}

// The modern preset selected in the Preset menu, as its position in kModernPresets, or -1.
static int SelectedModernIndex(HWND hDlg)
{
    const int m = SelectedPresetSlot(hDlg) - kClassicPresetCount;
    return (m >= 0 && m < FlurryModern::kModernPresetCount) ? m : -1;
}

static float TrackPosValue(HWND hDlg, int id)
{
    return (float)SendDlgItemMessageA(hDlg, id, TBM_GETPOS, 0, 0);
}

static void UpdateCustomValueLabels(HWND hDlg)
{
    char buf[32];
    if (gShownModern >= 0) {
        // A modern preset's parameters, each in the format its table gives.
        const FlurryModern::ModernTuningSpec &spec =
            FlurryModern::GetModernTuningSpec(FlurryModern::kModernPresets[gShownModern].id);
        for (int i = 0; i < FlurryModern::kModernTuningSlots; i++) {
            const float v = TuningFromTrackPos(spec.slots[i], (int)TrackPosValue(hDlg, kTuningTrackIds[i]));
            snprintf(buf, sizeof(buf), spec.slots[i].format, (double)v);
            SetDlgItemTextA(hDlg, kTuningValueIds[i], buf);
        }
    } else {
        int streams = (int)SendDlgItemMessageA(hDlg, IDC_CUSTOM_STREAMS, TBM_GETPOS, 0, 0);
        int thickPos = (int)SendDlgItemMessageA(hDlg, IDC_CUSTOM_THICKNESS, TBM_GETPOS, 0, 0);
        int speedPos = (int)SendDlgItemMessageA(hDlg, IDC_CUSTOM_SPEED, TBM_GETPOS, 0, 0);
        int britePos = (int)SendDlgItemMessageA(hDlg, IDC_CUSTOM_BRIGHTNESS, TBM_GETPOS, 0, 0);

        float thick  = ThicknessFromTrackPos(thickPos);
        double speed = (double)speedPos / 100.0;
        double brite = (double)britePos / 100.0;

        snprintf(buf, sizeof(buf), "%d", streams);
        SetDlgItemTextA(hDlg, IDC_CUSTOM_STREAMS_VAL, buf);

        snprintf(buf, sizeof(buf), "%.0f", thick);
        SetDlgItemTextA(hDlg, IDC_CUSTOM_THICKNESS_VAL, buf);

        snprintf(buf, sizeof(buf), "%.2fx", speed);
        SetDlgItemTextA(hDlg, IDC_CUSTOM_SPEED_VAL, buf);

        snprintf(buf, sizeof(buf), "%.2fx", brite);
        SetDlgItemTextA(hDlg, IDC_CUSTOM_BRIGHTNESS_VAL, buf);
    }

    int audioGainPos = (int)SendDlgItemMessageA(hDlg, IDC_AUDIO_GAIN, TBM_GETPOS, 0, 0);
    snprintf(buf, sizeof(buf), "%.2fx", (double)audioGainPos / 100.0);
    SetDlgItemTextA(hDlg, IDC_AUDIO_GAIN_VAL, buf);
}

static void UpdateCustomControlsEnabled(HWND hDlg)
{
    const BOOL isCustom = (SelectedPresetSlot(hDlg) == kClassicCustomPresetIndex);
    const BOOL isModern = (SelectedModernIndex(hDlg) >= 0);
    gCustomControlsActive = isCustom || isModern;   // the trackbars are this preset's own
    gCustomColorActive    = isCustom;               // a modern preset's colours are its design

    static const int kCustomControlIds[] = {
        IDC_CUSTOM_STREAMS,
        IDC_CUSTOM_THICKNESS,
        IDC_CUSTOM_SPEED,
        IDC_CUSTOM_BRIGHTNESS,
        IDC_CUSTOM_RESET
    };
    SetControlGroupEnabled(hDlg, kCustomControlIds, sizeof(kCustomControlIds) / sizeof(kCustomControlIds[0]),
                           kCustomTextIds, sizeof(kCustomTextIds) / sizeof(kCustomTextIds[0]),
                           gCustomControlsActive);
    EnableWindow(GetDlgItem(hDlg, IDC_CUSTOM_COLOR), gCustomColorActive);
    if (!gDarkModeActive) EnableWindow(GetDlgItem(hDlg, IDC_CUSTOM_COLOR_LBL), gCustomColorActive);
    InvalidateRect(GetDlgItem(hDlg, IDC_CUSTOM_COLOR_LBL), NULL, TRUE);
}

static std::string WideToUtf8(const wchar_t* wstr)
{
    if (!wstr || !wstr[0]) return std::string();
    int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return std::string();
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, &out[0], len, nullptr, nullptr);
    return out;
}

static void PopulateCustomControlsFromConfig(HWND hDlg, const CustomPresetConfig *cfg);
static void ShowParametersForSelection(HWND hDlg);

/* Import and Export carry either kind of preset (PresetIO.h): the Custom preset's
 * values, or a modern preset's four panel values with the preset's key. Import tries the
 * modern kind first, selects that preset and shows its values; otherwise it reads a
 * Custom preset. Export writes whichever the trackbars are showing. */
static void HandleImportCustomPresetWin(HWND hDlg)
{
    wchar_t fileBuf[MAX_PATH] = { 0 };
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = hDlg;
    ofn.lpstrFilter = L"ModernFlurry Preset (*.json)\0*.json\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile   = fileBuf;
    ofn.nMaxFile    = MAX_PATH;
    ofn.lpstrDefExt = L"json";
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (!GetOpenFileNameW(&ofn)) return;

    std::string text, err;
    if (!FlurryLoadTextFile(WideToUtf8(fileBuf), text, err)) {
        MessageBoxA(hDlg, err.c_str(), "Could Not Import Preset", MB_OK | MB_ICONWARNING);
        return;
    }

    FlurryModernPresetData modern;
    if (FlurryModernPresetFromJson(text, modern, err)) {
        // Switch the Preset menu to that modern preset and show its imported values.
        const int m = FlurryModern::ModernPresetIndexForKey(modern.presetKey.c_str());
        if (!SelectPresetSlot(hDlg, kClassicPresetCount + m)) {
            // Out of season the menu does not list Holiday, so there is nothing to select.
            MessageBoxA(hDlg, "The Holiday preset can be chosen from December 1 through January 1.",
                        "Could Not Import Preset", MB_OK | MB_ICONINFORMATION);
            return;
        }
        gDialogPresetChosen = TRUE;
        ShowParametersForSelection(hDlg);   // the trackbars on this preset's labels and ranges
        const FlurryModern::ModernTuningSpec &spec =
            FlurryModern::GetModernTuningSpec(FlurryModern::kModernPresets[m].id);
        for (int i = 0; i < FlurryModern::kModernTuningSlots; i++) {
            SendDlgItemMessageA(hDlg, kTuningTrackIds[i], TBM_SETPOS, TRUE,
                                (LPARAM)TuningToTrackPos(spec.slots[i], modern.values[i]));
        }
        UpdateCustomValueLabels(hDlg);
        return;
    }
    // A file naming a modern preset this build does not know says so, rather than
    // reporting the Custom fields it was never meant to have.
    const std::string modernErr = err;

    FlurryCustomPresetData data;
    if (!FlurryPresetFromJson(text, data, err)) {
        const bool unknownModern = modernErr.rfind("Unknown modern preset", 0) == 0;
        MessageBoxA(hDlg, (unknownModern ? modernErr : err).c_str(), "Could Not Import Preset", MB_OK | MB_ICONWARNING);
        return;
    }

    // Switch the Preset menu to Custom and fill in its controls
    SelectPresetSlot(hDlg, kClassicCustomPresetIndex);
    gDialogPresetChosen = TRUE;
    ShowParametersForSelection(hDlg);   // the trackbars back on the Custom preset's ranges

    CustomPresetConfig cfg;
    cfg.colorMode  = (ColorModes)data.colorMode;
    cfg.streams    = data.streams;
    cfg.thickness  = (float)data.thickness;
    cfg.rotSpeed   = (float)data.rotSpeed;
    cfg.brightness = data.brightness;
    PopulateCustomControlsFromConfig(hDlg, &cfg);
}

static void HandleExportCustomPresetWin(HWND hDlg)
{
    const int shownModern = gShownModern;   // the modern preset the trackbars show, or -1
    wchar_t fileBuf[MAX_PATH] = L"ModernFlurry-Preset.json";
    if (shownModern >= 0) {
        swprintf_s(fileBuf, MAX_PATH, L"ModernFlurry-%hs.json", FlurryModern::kModernPresets[shownModern].displayName);
    }
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = hDlg;
    ofn.lpstrFilter = L"ModernFlurry Preset (*.json)\0*.json\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile   = fileBuf;
    ofn.nMaxFile    = MAX_PATH;
    ofn.lpstrDefExt = L"json";
    ofn.Flags       = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (!GetSaveFileNameW(&ofn)) return;

    std::string utf8Path = WideToUtf8(fileBuf);
    std::string err;

    if (shownModern >= 0) {
        // The modern preset the trackbars show, with its four values.
        FlurryModernPresetData modern;
        modern.presetKey = FlurryModern::kModernPresets[shownModern].storageKey;
        const FlurryModern::ModernTuningSpec &spec =
            FlurryModern::GetModernTuningSpec(FlurryModern::kModernPresets[shownModern].id);
        for (int i = 0; i < FlurryModern::kModernTuningSlots; i++) {
            modern.values[i] = TuningFromTrackPos(spec.slots[i], (int)TrackPosValue(hDlg, kTuningTrackIds[i]));
        }
        if (!FlurrySaveTextFile(utf8Path, FlurryModernPresetToJson(modern), err)) {
            MessageBoxA(hDlg, err.c_str(), "Could Not Export Preset", MB_OK | MB_ICONWARNING);
        }
        return;
    }

    FlurryCustomPresetData data;
    size_t slash = utf8Path.find_last_of("\\/");
    size_t dot   = utf8Path.find_last_of('.');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
        size_t start = (slash == std::string::npos) ? 0 : slash + 1;
        data.name = utf8Path.substr(start, dot - start);
    }
    if (data.name.empty()) data.name = "Custom Preset";

    data.colorMode  = (int)SendDlgItemMessageA(hDlg, IDC_CUSTOM_COLOR, CB_GETCURSEL, 0, 0);
    data.streams    = (int)SendDlgItemMessageA(hDlg, IDC_CUSTOM_STREAMS, TBM_GETPOS, 0, 0);
    data.thickness  = (double)ThicknessFromTrackPos((int)SendDlgItemMessageA(hDlg, IDC_CUSTOM_THICKNESS, TBM_GETPOS, 0, 0));
    data.rotSpeed   = (double)SendDlgItemMessageA(hDlg, IDC_CUSTOM_SPEED, TBM_GETPOS, 0, 0) / 100.0;
    data.brightness = (double)SendDlgItemMessageA(hDlg, IDC_CUSTOM_BRIGHTNESS, TBM_GETPOS, 0, 0) / 100.0;

    if (!FlurrySavePresetFile(utf8Path, data, err)) {
        MessageBoxA(hDlg, err.c_str(), "Could Not Export Preset", MB_OK | MB_ICONWARNING);
    }
}

static void PopulateCustomControlsFromConfig(HWND hDlg, const CustomPresetConfig *cfg)
{
    SendDlgItemMessageA(hDlg, IDC_CUSTOM_COLOR, CB_SETCURSEL, (WPARAM)cfg->colorMode, 0);
    SendDlgItemMessageA(hDlg, IDC_CUSTOM_STREAMS, TBM_SETPOS, TRUE, (LPARAM)cfg->streams);
    SendDlgItemMessageA(hDlg, IDC_CUSTOM_THICKNESS, TBM_SETPOS, TRUE, (LPARAM)TrackPosFromThickness(cfg->thickness));
    SendDlgItemMessageA(hDlg, IDC_CUSTOM_SPEED, TBM_SETPOS, TRUE, (LPARAM)llround(cfg->rotSpeed * 100.0f));
    SendDlgItemMessageA(hDlg, IDC_CUSTOM_BRIGHTNESS, TBM_SETPOS, TRUE, (LPARAM)llround(cfg->brightness * 100.0));
    UpdateCustomValueLabels(hDlg);
}

/* Puts what the four trackbars show back where it came from, a modern preset's values or
 * the Custom preset's, before they show something else or are saved. */
static void CaptureShownParameters(HWND hDlg)
{
    if (gShownModern >= 0) {
        const FlurryModern::ModernTuningSpec &spec =
            FlurryModern::GetModernTuningSpec(FlurryModern::kModernPresets[gShownModern].id);
        for (int i = 0; i < FlurryModern::kModernTuningSlots; i++) {
            gDialogTuning[gShownModern][i] = TuningFromTrackPos(spec.slots[i], (int)TrackPosValue(hDlg, kTuningTrackIds[i]));
        }
    } else if (gCustomShown) {
        LRESULT cIdx = SendDlgItemMessageA(hDlg, IDC_CUSTOM_COLOR, CB_GETCURSEL, 0, 0);
        gDialogCustom.colorMode  = (cIdx >= (LRESULT)redColorMode && cIdx <= (LRESULT)darkColorMode)
                                       ? (ColorModes)cIdx : tiedyeColorMode;
        gDialogCustom.streams    = (int)TrackPosValue(hDlg, IDC_CUSTOM_STREAMS);
        gDialogCustom.thickness  = ThicknessFromTrackPos((int)TrackPosValue(hDlg, IDC_CUSTOM_THICKNESS));
        gDialogCustom.rotSpeed   = TrackPosValue(hDlg, IDC_CUSTOM_SPEED) / 100.0f;
        gDialogCustom.brightness = (double)TrackPosValue(hDlg, IDC_CUSTOM_BRIGHTNESS) / 100.0;
        gDialogCustom = ClampClassicCustomPreset(gDialogCustom);
    }
}

/* Points the parameters group at the selected preset: a modern preset's own four
 * parameters, with its labels and ranges, or the Custom preset's for any classic one
 * (live only for Custom itself). */
static void ShowParametersForSelection(HWND hDlg)
{
    CaptureShownParameters(hDlg);
    const int m = SelectedModernIndex(hDlg);
    if (m >= 0) {
        const FlurryModern::ModernTuningSpec &spec =
            FlurryModern::GetModernTuningSpec(FlurryModern::kModernPresets[m].id);
        for (int i = 0; i < FlurryModern::kModernTuningSlots; i++) {
            SendDlgItemMessageA(hDlg, kTuningTrackIds[i], TBM_SETRANGE, FALSE, MAKELPARAM(0, TuningTrackMax(spec.slots[i])));
            SendDlgItemMessageA(hDlg, kTuningTrackIds[i], TBM_SETPOS, TRUE,
                                (LPARAM)TuningToTrackPos(spec.slots[i], gDialogTuning[m][i]));
        }
        char text[96];
        snprintf(text, sizeof(text), "%s Parameters", FlurryModern::ModernPresetMenuName(m, gDialogHolidayPhase));
        SetDlgItemTextA(hDlg, IDC_CUSTOM_GROUP, text);
        snprintf(text, sizeof(text), "%s:", spec.slots[0].label);
        SetDlgItemTextA(hDlg, IDC_CUSTOM_STREAMS_LBL, text);
        snprintf(text, sizeof(text), "%s:", spec.slots[1].label);
        SetDlgItemTextA(hDlg, IDC_CUSTOM_THICKNESS_LBL, text);
        gShownModern = m;
        gCustomShown = FALSE;
    } else {
        // The Custom preset's own ranges, as InitCustomControls first set them.
        SendDlgItemMessageA(hDlg, IDC_CUSTOM_STREAMS, TBM_SETRANGE, FALSE, MAKELPARAM(1, MAX_SPARKS));
        SendDlgItemMessageA(hDlg, IDC_CUSTOM_THICKNESS, TBM_SETRANGE, FALSE, MAKELPARAM(0, 1000));
        SendDlgItemMessageA(hDlg, IDC_CUSTOM_SPEED, TBM_SETRANGE, FALSE, MAKELPARAM(0, 400));
        SendDlgItemMessageA(hDlg, IDC_CUSTOM_BRIGHTNESS, TBM_SETRANGE, FALSE, MAKELPARAM(20, 250));
        SetDlgItemTextA(hDlg, IDC_CUSTOM_GROUP, "Custom Preset Parameters");
        SetDlgItemTextA(hDlg, IDC_CUSTOM_STREAMS_LBL, "Streams:");
        SetDlgItemTextA(hDlg, IDC_CUSTOM_THICKNESS_LBL, "Thickness:");
        gShownModern = -1;
        gCustomShown = TRUE;
        PopulateCustomControlsFromConfig(hDlg, &gDialogCustom);
    }
    UpdateCustomControlsEnabled(hDlg);
    UpdateCustomValueLabels(hDlg);
    InvalidateRect(GetDlgItem(hDlg, IDC_CUSTOM_GROUP), NULL, TRUE);
}

BOOL InitPresetList(HWND hwndDlg)
{
    HWND hCombo = GetDlgItem(hwndDlg, IDC_PRESET);
    if (!hCombo) return FALSE;

    SendMessageA(hCombo, CB_RESETCONTENT, 0, 0);
    int sel = 0;
    for (int i = 0; i < kClassicPresetCount; i++) {
        const LRESULT item = SendMessageA(hCombo, CB_ADDSTRING, 0, (LPARAM)kClassicPresets[i].displayName);
        SendMessageA(hCombo, CB_SETITEMDATA, (WPARAM)item, (LPARAM)i);
        if (ClassicNameEquals(gPresetName, kClassicPresets[i].storageKey)) {
            sel = (int)item;
        }
    }
    /* The modern presets follow the classic ones, in the same order as the Mac's menu.
     * Holiday is listed Dec 1 through Jan 1 only; out of season a saved Holiday runs
     * Classic, so the menu shows Classic (sel stays 0). On Dec 31 and Jan 1, while the
     * fireworks run, it is named Happy New Year (HolidayMenuName); only the label changes. */
    const FlurryModern::HolidayPhase holidayPhase = gDialogHolidayPhase;   // read when the dialog opened
    const bool holidayListed = FlurryModern::HolidayListed(holidayPhase);
    for (int i = 0; i < FlurryModern::kModernPresetCount; i++) {
        if (i == FlurryModern::kHolidayModernIndex && !holidayListed) continue;
        const LRESULT item = SendMessageA(hCombo, CB_ADDSTRING, 0, (LPARAM)FlurryModern::ModernPresetMenuName(i, holidayPhase));
        SendMessageA(hCombo, CB_SETITEMDATA, (WPARAM)item, (LPARAM)(kClassicPresetCount + i));
        if (ClassicNameEquals(gPresetName, FlurryModern::kModernPresets[i].storageKey)) {
            sel = (int)item;
        }
    }
    SendMessageA(hCombo, CB_SETCURSEL, (WPARAM)sel, 0);
    return TRUE;
}

BOOL InitMultiMonList(HWND hwndDlg)
{
    HWND hCombo = GetDlgItem(hwndDlg, IDC_MULTIMON);
    if (!hCombo) return FALSE;

    SendMessageA(hCombo, CB_RESETCONTENT, 0, 0);
    SendMessageA(hCombo, CB_ADDSTRING, 0, (LPARAM)"Span across all monitors");
    SendMessageA(hCombo, CB_ADDSTRING, 0, (LPARAM)"Same flurry on each monitor");
    SendMessageA(hCombo, CB_ADDSTRING, 0, (LPARAM)"Separate flurry on each monitor");
    SendMessageA(hCombo, CB_SETCURSEL, (WPARAM)gMultiMonMode, 0);
    return TRUE;
}

BOOL InitHdrModeList(HWND hwndDlg)
{
    HWND hCombo = GetDlgItem(hwndDlg, IDC_HDR);
    if (!hCombo) return FALSE;

    SendMessageA(hCombo, CB_RESETCONTENT, 0, 0);
    SendMessageA(hCombo, CB_ADDSTRING, 0, (LPARAM)"Auto (Match Windows HDR)");
    SendMessageA(hCombo, CB_ADDSTRING, 0, (LPARAM)"Auto - Vivid Glow");
    SendMessageA(hCombo, CB_ADDSTRING, 0, (LPARAM)"Off (SDR)");
    SendMessageA(hCombo, CB_SETCURSEL, (WPARAM)gHdrMode, 0);
    return TRUE;
}

static void UpdateAudioControlsEnabled(HWND hDlg)
{
    LRESULT sel = SendDlgItemMessageA(hDlg, IDC_AUDIO_SOURCE, CB_GETCURSEL, 0, 0);
    gAudioControlsActive = (sel > 0);
    static const int kAudioControlIds[] = { IDC_AUDIO_GAIN };
    SetControlGroupEnabled(hDlg, kAudioControlIds, 1, kAudioTextIds,
                           sizeof(kAudioTextIds) / sizeof(kAudioTextIds[0]), gAudioControlsActive);
}

static void InitAudioControls(HWND hwndDlg)
{
    HWND hCombo = GetDlgItem(hwndDlg, IDC_AUDIO_SOURCE);
    if (hCombo) {
        SendMessageA(hCombo, CB_RESETCONTENT, 0, 0);
        SendMessageA(hCombo, CB_ADDSTRING, 0, (LPARAM)"Off");
        SendMessageA(hCombo, CB_ADDSTRING, 0, (LPARAM)"System Audio (WASAPI Loopback)");
        gDialogAsioDrivers = EnumerateInstalledAsioDrivers();
        int sel = (gAudioMode == AUDIO_SOURCE_WASAPI_LOOPBACK) ? 1 : 0;
        for (size_t i = 0; i < gDialogAsioDrivers.size(); ++i) {
            std::string label = "[ASIO] " + gDialogAsioDrivers[i].name;
            SendMessageA(hCombo, CB_ADDSTRING, 0, (LPARAM)label.c_str());
            if (gAudioMode == AUDIO_SOURCE_ASIO && _stricmp(gAsioDriver, gDialogAsioDrivers[i].name.c_str()) == 0) {
                sel = (int)(2 + i);
            }
        }
        if (gAudioMode == AUDIO_SOURCE_ASIO && sel == 0 && !gDialogAsioDrivers.empty()) sel = 2;
        SendMessageA(hCombo, CB_SETCURSEL, (WPARAM)sel, 0);
    }
    SendDlgItemMessageA(hwndDlg, IDC_AUDIO_GAIN, TBM_SETRANGE, FALSE, MAKELPARAM(25, 250));
    SendDlgItemMessageA(hwndDlg, IDC_AUDIO_GAIN, TBM_SETPOS, TRUE, (LPARAM)llround(gAudioGain * 100.0f));
    UpdateAudioControlsEnabled(hwndDlg);
}

static void InitCustomControls(HWND hwndDlg)
{
    HWND hColor = GetDlgItem(hwndDlg, IDC_CUSTOM_COLOR);
    if (hColor) {
        SendMessageA(hColor, CB_RESETCONTENT, 0, 0);
        for (int i = 0; i < kClassicColorModeCount; i++) {
            SendMessageA(hColor, CB_ADDSTRING, 0, (LPARAM)kClassicColorModeNames[i]);
        }
    }

    SendDlgItemMessageA(hwndDlg, IDC_CUSTOM_STREAMS, TBM_SETRANGE, FALSE, MAKELPARAM(1, MAX_SPARKS));
    SendDlgItemMessageA(hwndDlg, IDC_CUSTOM_THICKNESS, TBM_SETRANGE, FALSE, MAKELPARAM(0, 1000));
    SendDlgItemMessageA(hwndDlg, IDC_CUSTOM_SPEED, TBM_SETRANGE, FALSE, MAKELPARAM(0, 400));
    SendDlgItemMessageA(hwndDlg, IDC_CUSTOM_BRIGHTNESS, TBM_SETRANGE, FALSE, MAKELPARAM(20, 250));

    // The Custom preset's values and every modern preset's, held until OK or Cancel.
    gDialogCustom = gCustomPreset;
    for (int m = 0; m < FlurryModern::kModernPresetCount; m++) ReadModernTuningFromRegistry(m, gDialogTuning[m]);
    gShownModern = -1;
    gCustomShown = FALSE;
    ShowParametersForSelection(hwndDlg);
}

/* ── Copy Diagnostics and Report a Problem (the About box) ───────────────────
 * C12.18.2026a, 2026-12-18. Nothing is sent anywhere: Copy Diagnostics puts a plain-text
 * summary on the clipboard, and Report a Problem copies it too, then opens a new email to
 * kReportAddress in the user's mail app, whose body asks them to paste it. The summary
 * goes by clipboard rather than in the email link because mail apps cut long links short.
 * It holds the build, Windows, the GPUs and displays, the settings and the end of the log,
 * and names the log's folder as %LOCALAPPDATA% rather than spelling out the user's own. */
#include <shellapi.h>   // ShellExecuteW; windows.h leaves it out under WIN32_LEAN_AND_MEAN

static const wchar_t kReportAddress[] = L"modernflurry@lukeferdinand.com";

// The hardware adapters DXGI lists, with their driver versions; Windows' software renderer is skipped.
static void AppendAdapters(std::string &out)
{
    IDXGIFactory1 *factory = NULL;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&factory)) || !factory) {
        out += "GPU: could not list the adapters\r\n";
        return;
    }
    IDXGIAdapter1 *a = NULL;
    for (UINT i = 0; factory->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d = {};
        if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            char name[128] = "unnamed adapter";
            WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, name, (int)sizeof(name), NULL, NULL);
            char driver[48] = "driver version not read";
            LARGE_INTEGER umd = {};
            if (SUCCEEDED(a->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd))) {
                snprintf(driver, sizeof(driver), "driver %u.%u.%u.%u",
                         (unsigned)HIWORD(umd.HighPart), (unsigned)LOWORD(umd.HighPart),
                         (unsigned)HIWORD(umd.LowPart), (unsigned)LOWORD(umd.LowPart));
            }
            char line[256];
            snprintf(line, sizeof(line), "GPU %u: %s (vendor 0x%04x, %s)\r\n", i, name, (unsigned)d.VendorId, driver);
            out += line;
        }
        a->Release();
    }
    factory->Release();
}

static BOOL CALLBACK AppendDisplay(HMONITOR mon, HDC, LPRECT, LPARAM data)
{
    std::string &out = *(std::string *)data;
    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        char line[128];
        snprintf(line, sizeof(line), "Display: %ld x %ld at (%ld, %ld)%s\r\n",
                 mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                 mi.rcMonitor.left, mi.rcMonitor.top, (mi.dwFlags & MONITORINFOF_PRIMARY) ? ", primary" : "");
        out += line;
    }
    return TRUE;
}

// The log's last lines (FlurryLogWin.h), each indented, or a line saying there is none yet.
static void AppendLogTail(std::string &out, size_t maxLines)
{
    wchar_t path[MAX_PATH];
    FILE *f = NULL;
    if (!FlurryLogPathWin(path) || _wfopen_s(&f, path, L"rb") != 0 || !f) {
        out += "Log (%LOCALAPPDATA%\\ModernFlurry\\ModernFlurry.log): none yet\r\n";
        return;
    }
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
    fclose(f);
    std::vector<std::string> lines;
    for (size_t start = 0; start < text.size();) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
        start = end + 1;
    }
    out += "Log, last lines (%LOCALAPPDATA%\\ModernFlurry\\ModernFlurry.log):\r\n";
    for (size_t i = (lines.size() > maxLines) ? lines.size() - maxLines : 0; i < lines.size(); ++i) {
        out += "  ";
        out += lines[i];
        out += "\r\n";
    }
}

static std::string BuildDiagnostics()
{
    std::string out;
    char line[512], windows[64];
    FlurryWindowsVersionText(windows, sizeof(windows));
    snprintf(line, sizeof(line), "ModernFlurry %s on %s\r\n", FLURRY_BUILD_LABEL, windows);
    out += line;
    AppendAdapters(out);
    EnumDisplayMonitors(NULL, NULL, AppendDisplay, (LPARAM)&out);
    const bool asio = (gAudioMode == AUDIO_SOURCE_ASIO);
    const char *audio = (gAudioMode == AUDIO_SOURCE_WASAPI_LOOPBACK) ? "system audio (WASAPI loopback)"
                      : asio                                          ? "ASIO"
                      :                                                 "off";
    snprintf(line, sizeof(line),
             "Settings: preset %s; multi-monitor %d; HDR %d; RGB sync %s; audio %s%s%s, sensitivity %.2f\r\n",
             gPresetName, (int)gMultiMonMode, (int)gHdrMode, gRgbSyncEnabled ? "on" : "off",
             audio, asio ? " " : "", asio ? gAsioDriver : "", (double)gAudioGain);
    out += line;
    AppendLogTail(out, 60);
    out += "Crashes, if there were any, are listed in Reliability Monitor (run perfmon /rel).\r\n";
    return out;
}

static BOOL CopyTextToClipboard(HWND owner, const std::string &utf8)
{
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, NULL, 0);
    if (wlen <= 0) return FALSE;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)wlen * sizeof(wchar_t));
    if (!mem) return FALSE;
    wchar_t *dst = (wchar_t *)GlobalLock(mem);
    if (!dst) { GlobalFree(mem); return FALSE; }
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, dst, wlen);
    GlobalUnlock(mem);
    if (!OpenClipboard(owner)) { GlobalFree(mem); return FALSE; }
    EmptyClipboard();
    const BOOL ok = SetClipboardData(CF_UNICODETEXT, mem) != NULL;   // the clipboard owns mem from here
    CloseClipboard();
    if (!ok) GlobalFree(mem);
    return ok;
}

static void HandleCopyDiagnostics(HWND hDlg)
{
    if (CopyTextToClipboard(hDlg, BuildDiagnostics())) {
        MessageBoxW(hDlg, L"The diagnostics are on your clipboard, ready to paste into a report.",
                    L"Copy Diagnostics", MB_OK | MB_ICONINFORMATION);
    } else {
        MessageBoxW(hDlg, L"The diagnostics could not be copied to the clipboard.",
                    L"Copy Diagnostics", MB_OK | MB_ICONWARNING);
    }
}

static void HandleReportProblem(HWND hDlg)
{
    const BOOL copied = CopyTextToClipboard(hDlg, BuildDiagnostics());
    // Percent-encoded by hand, all ASCII: %20 a space, %3F a question mark, %0D%0A a line break.
    const wchar_t *url = copied
        ? L"mailto:modernflurry@lukeferdinand.com?subject=ModernFlurry%20problem%20report"
          L"&body=What%20happened%3F%0D%0A%0D%0A%0D%0A"
          L"ModernFlurry%20has%20put%20its%20diagnostics%20on%20your%20clipboard.%20"
          L"Please%20paste%20them%20below.%0D%0A%0D%0A"
        : L"mailto:modernflurry@lukeferdinand.com?subject=ModernFlurry%20problem%20report"
          L"&body=What%20happened%3F%0D%0A";
    const INT_PTR r = (INT_PTR)ShellExecuteW(hDlg, L"open", url, NULL, NULL, SW_SHOWNORMAL);
    if (r <= 32) {   // no mail app is set up for mailto links
        std::wstring msg = L"No email app opened. ";
        msg += copied ? L"The diagnostics are on your clipboard: please paste them into an email to "
                      : L"Please describe what happened in an email to ";
        msg += kReportAddress;
        msg += L".";
        MessageBoxW(hDlg, msg.c_str(), L"Report a Problem", MB_OK | MB_ICONINFORMATION);
    }
}

static INT_PTR CALLBACK AboutDialogProc(HWND hDlg, UINT message, WPARAM wParam, LPARAM lParam)
{
    (void)lParam;
    switch (message) {
        case WM_INITDIALOG:
            ApplyDialogDarkMode(hDlg);
            SetDlgItemTextA(hDlg, IDC_LICENSE, kLicenseText);
            {
                char version[96];   // "ModernFlurry v1.0.123 (abc1234)", the same label Options shows
                snprintf(version, sizeof(version), "ModernFlurry %s", FLURRY_BUILD_LABEL);
                SetDlgItemTextA(hDlg, IDC_ABOUT_VERSION, version);
            }
            return TRUE;

        case WM_CTLCOLORDLG:
        case WM_CTLCOLORSTATIC:
            if (gDarkModeActive && gDarkBgBrush) {
                HDC hdc = (HDC)wParam;
                SetTextColor(hdc, RGB(240, 240, 240));
                SetBkColor(hdc, RGB(32, 32, 32));
                return (INT_PTR)gDarkBgBrush;
            }
            break;

        case WM_CTLCOLOREDIT:
            if (gDarkModeActive && gDarkCtrlBrush) {
                HDC hdc = (HDC)wParam;
                SetTextColor(hdc, RGB(230, 230, 230));
                SetBkColor(hdc, RGB(45, 45, 45));
                return (INT_PTR)gDarkCtrlBrush;
            }
            break;

        case WM_COMMAND:
            if (LOWORD(wParam) == IDC_COPY_DIAGNOSTICS) {
                HandleCopyDiagnostics(hDlg);
                return TRUE;
            }
            if (LOWORD(wParam) == IDC_REPORT_PROBLEM) {
                HandleReportProblem(hDlg);
                return TRUE;
            }
            if (LOWORD(wParam) == IDOK2 || LOWORD(wParam) == IDOK || LOWORD(wParam) == IDCANCEL) {
                EndDialog(hDlg, LOWORD(wParam));
                return TRUE;
            }
            break;
    }
    return FALSE;
}

/* ScreenSaverConfigureDialog — WM_INITDIALOG builds the preset combo, RGB sync checkbox,
 * HDR mode combo, and custom-preset controls.  ApplyDialogDarkMode is called each time
 * the dialog opens so it tracks Windows dark mode.  OK/Apply write settings back via
 * WritePresetToRegistry; Cancel discards changes. */
BOOL WINAPI ScreenSaverConfigureDialog(HWND hDlg, UINT message, WPARAM wParam, LPARAM lParam)
{
    (void)lParam;
    switch (message) {
        case WM_INITDIALOG: {
            INITCOMMONCONTROLSEX icc;
            icc.dwSize = sizeof(icc);
            icc.dwICC  = ICC_STANDARD_CLASSES | ICC_BAR_CLASSES;
            InitCommonControlsEx(&icc);

            EnablePerMonitorDpiV2();
            /* First, so the Init* calls below already know whether the dialog is dark:
             * they decide which labels to disable or dim. */
            ApplyDialogDarkMode(hDlg);
            FlurryLogModeWin() = 'c';
            ReadPresetFromRegistry();
            gDialogPresetChosen = FALSE;
            gDialogHolidayPhase = FlurryModern::HolidayPhaseNow();   // held until the dialog is next opened
            InitPresetList(hDlg);
            SetDlgItemTextA(hDlg, IDC_BUILD_VERSION, FLURRY_BUILD_LABEL);
            InitMultiMonList(hDlg);
            InitHdrModeList(hDlg);
            CheckDlgButton(hDlg, IDC_RGB_SYNC, gRgbSyncEnabled ? BST_CHECKED : BST_UNCHECKED);
            InitAudioControls(hDlg);
            InitCustomControls(hDlg);
            return TRUE;
        }

        case WM_HSCROLL:
            UpdateCustomValueLabels(hDlg);
            return TRUE;

        case WM_CTLCOLORDLG:
        case WM_CTLCOLORSTATIC:
            if (gDarkModeActive && gDarkBgBrush) {
                HDC hdc = (HDC)wParam;
                const BOOL dimmed = (message == WM_CTLCOLORSTATIC) && IsDimmedText(GetDlgCtrlID((HWND)lParam));
                SetTextColor(hdc, dimmed ? kDarkTextDimmed : kDarkText);
                SetBkColor(hdc, RGB(32, 32, 32));
                return (INT_PTR)gDarkBgBrush;
            }
            break;

        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLOREDIT:
            if (gDarkModeActive && gDarkCtrlBrush) {
                HDC hdc = (HDC)wParam;
                SetTextColor(hdc, RGB(240, 240, 240));
                SetBkColor(hdc, RGB(45, 45, 45));
                return (INT_PTR)gDarkCtrlBrush;
            }
            break;

        case WM_COMMAND:
            switch (LOWORD(wParam)) {
                case IDC_PRESET:
                    if (HIWORD(wParam) == CBN_SELCHANGE) {
                        gDialogPresetChosen = TRUE;
                        ShowParametersForSelection(hDlg);
                    }
                    return TRUE;

                case IDC_AUDIO_SOURCE:
                    if (HIWORD(wParam) == CBN_SELCHANGE) {
                        UpdateAudioControlsEnabled(hDlg);
                    }
                    return TRUE;

                case IDC_CUSTOM_RESET: {
                    if (gShownModern >= 0) {
                        // The modern preset as designed.
                        const FlurryModern::ModernTuningSpec &spec =
                            FlurryModern::GetModernTuningSpec(FlurryModern::kModernPresets[gShownModern].id);
                        for (int i = 0; i < FlurryModern::kModernTuningSlots; i++) {
                            SendDlgItemMessageA(hDlg, kTuningTrackIds[i], TBM_SETPOS, TRUE,
                                                (LPARAM)TuningToTrackPos(spec.slots[i], spec.slots[i].defaultValue));
                        }
                        UpdateCustomValueLabels(hDlg);
                        return TRUE;
                    }
                    CustomPresetConfig defCfg = ClassicCustomPresetDefaults();
                    PopulateCustomControlsFromConfig(hDlg, &defCfg);
                    return TRUE;
                }

                case IDC_CUSTOM_IMPORT:
                    HandleImportCustomPresetWin(hDlg);
                    return TRUE;

                case IDC_CUSTOM_EXPORT:
                    HandleExportCustomPresetWin(hDlg);
                    return TRUE;

                case IDC_ABOUTBUTTON:
                    DialogBoxA(hMainInstance, MAKEINTRESOURCEA(IDD_ABOUTBOX), hDlg, AboutDialogProc);
                    return TRUE;

                case IDOK: {
                    // Only a chosen preset is saved (gDialogPresetChosen).
                    const int slot = gDialogPresetChosen ? SelectedPresetSlot(hDlg) : -1;
                    if (slot >= 0 && slot < kClassicPresetCount) {
                        WritePresetToRegistry(kClassicPresets[slot].storageKey);
                    } else if (slot >= kClassicPresetCount &&
                               slot < kClassicPresetCount + FlurryModern::kModernPresetCount) {
                        WritePresetToRegistry(FlurryModern::kModernPresets[slot - kClassicPresetCount].storageKey);
                    }

                    LRESULT mIdx = SendDlgItemMessageA(hDlg, IDC_MULTIMON, CB_GETCURSEL, 0, 0);
                    if (mIdx >= MULTIMON_SPAN && mIdx <= MULTIMON_SEPARATE) {
                        WriteMultiMonToRegistry((MultiMonMode)mIdx);
                    }

                    LRESULT hIdx = SendDlgItemMessageA(hDlg, IDC_HDR, CB_GETCURSEL, 0, 0);
                    if (hIdx >= HDR_MODE_AUTO && hIdx <= HDR_MODE_OFF) {
                        WriteHdrModeToRegistry((HdrMode)hIdx);
                    }

                    BOOL rgbSync = (IsDlgButtonChecked(hDlg, IDC_RGB_SYNC) == BST_CHECKED);

                    /* What the trackbars show now goes back to its cache, so every preset is
                     * saved alike: the Custom preset from its cache (the trackbars may be
                     * showing a modern preset), and every modern preset's values. */
                    CaptureShownParameters(hDlg);
                    CustomPresetConfig cfg = ClampClassicCustomPreset(gDialogCustom);
                    for (int m = 0; m < FlurryModern::kModernPresetCount; m++) WriteModernTuningToRegistry(m, gDialogTuning[m]);

                    LRESULT aIdx = SendDlgItemMessageA(hDlg, IDC_AUDIO_SOURCE, CB_GETCURSEL, 0, 0);
                    if (aIdx == 1) {
                        gAudioMode = AUDIO_SOURCE_WASAPI_LOOPBACK;
                        gAsioDriver[0] = '\0';
                    } else if (aIdx >= 2 && (size_t)(aIdx - 2) < gDialogAsioDrivers.size()) {
                        gAudioMode = AUDIO_SOURCE_ASIO;
                        strncpy(gAsioDriver, gDialogAsioDrivers[(size_t)(aIdx - 2)].name.c_str(), sizeof(gAsioDriver) - 1);
                        gAsioDriver[sizeof(gAsioDriver) - 1] = '\0';
                    } else {
                        gAudioMode = AUDIO_SOURCE_OFF;
                        gAsioDriver[0] = '\0';
                    }
                    int aGainPos = (int)SendDlgItemMessageA(hDlg, IDC_AUDIO_GAIN, TBM_GETPOS, 0, 0);
                    if (aGainPos < 25)  aGainPos = 25;
                    if (aGainPos > 250) aGainPos = 250;
                    gAudioGain = (float)aGainPos / 100.0f;

                    WriteExtendedSettingsToRegistry(rgbSync, &cfg);

                    EndDialog(hDlg, IDOK);
                    return TRUE;
                }

                case IDCANCEL:
                    EndDialog(hDlg, IDCANCEL);
                    return TRUE;
            }
            break;

        case WM_DESTROY:
            if (gDarkBgBrush)   { DeleteObject(gDarkBgBrush);   gDarkBgBrush   = NULL; }
            if (gDarkCtrlBrush) { DeleteObject(gDarkCtrlBrush); gDarkCtrlBrush = NULL; }
            break;
    }
    return FALSE;
}

BOOL WINAPI RegisterDialogClasses(HANDLE hInst)
{
    (void)hInst;
    INITCOMMONCONTROLSEX icc;
    icc.dwSize = sizeof(icc);
    icc.dwICC  = ICC_STANDARD_CLASSES | ICC_BAR_CLASSES;
    InitCommonControlsEx(&icc);
    return TRUE;
}