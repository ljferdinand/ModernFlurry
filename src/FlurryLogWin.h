#pragma once
/* FlurryLogWin.h: ModernFlurry's log on Windows (C12.18.2026a, 2026-12-18).
 *
 * One small text file a user can attach to a report:
 *     %LOCALAPPDATA%\ModernFlurry\ModernFlurry.log
 * Technical events only: the build, Windows and the GPU, the preset, device loss and
 * rebuilds, shader and Present failures. Never audio, and nothing personal. It replaces
 * %TEMP%\ModernFlurry-shaders.log, which held shader and Present failures alone.
 *
 * Each line carries the local time, the process id and the mode that wrote it: s the
 * screen saver, p the preview in Screen Saver Settings, c the settings dialog. They are
 * separate processes, and the preview starts a run of its own whenever that window
 * shows it, so the mode tells the runs apart.
 *
 * When the file passes kFlurryLogCap it is renamed ModernFlurry.old.log, replacing any
 * older one, so the two together stay under about half a megabyte. Every line also goes
 * to OutputDebugString, for a debugger or Sysinternals DebugView. Safe from any thread.
 */
#include "stdafx.h"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>

inline constexpr DWORD kFlurryLogCap = 256 * 1024;

// The log's folder, created if it is missing; false if LOCALAPPDATA is not set.
inline bool FlurryLogFolderWin(wchar_t (&dir)[MAX_PATH]) {
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH - 40) return false;
    if (wcscat_s(dir, L"\\ModernFlurry") != 0) return false;
    CreateDirectoryW(dir, NULL);   // fails harmlessly when it already exists
    return true;
}

inline bool FlurryLogPathWin(wchar_t (&path)[MAX_PATH]) {
    return FlurryLogFolderWin(path) && wcscat_s(path, L"\\ModernFlurry.log") == 0;
}

// The mode letter on each line, set once by the host as it starts: 's', 'p' or 'c'.
inline char& FlurryLogModeWin() {
    static char mode = '?';
    return mode;
}

inline void FlurryLogWin(const char* fmt, ...) {
    char msg[2048];   // a shader compiler's message can run long
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    const size_t len = strlen(msg);
    if (len > 0 && msg[len - 1] == '\n') msg[len - 1] = '\0';   // each entry is one line

    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[2200];
    snprintf(line, sizeof(line), "%04u-%02u-%02u %02u:%02u:%02u.%03u [%lu %c] %s\n",
             (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay, (unsigned)st.wHour,
             (unsigned)st.wMinute, (unsigned)st.wSecond, (unsigned)st.wMilliseconds,
             (unsigned long)GetCurrentProcessId(), FlurryLogModeWin(), msg);
    OutputDebugStringA(line);

    static SRWLOCK lock = SRWLOCK_INIT;   // one for the program: an inline function's static is shared
    AcquireSRWLockExclusive(&lock);
    wchar_t path[MAX_PATH];
    if (FlurryLogPathWin(path)) {
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (GetFileAttributesExW(path, GetFileExInfoStandard, &fa) &&
            (fa.nFileSizeHigh != 0 || fa.nFileSizeLow > kFlurryLogCap)) {
            wchar_t old[MAX_PATH];
            if (FlurryLogFolderWin(old) && wcscat_s(old, L"\\ModernFlurry.old.log") == 0) {
                MoveFileExW(path, old, MOVEFILE_REPLACE_EXISTING);
            }
        }
        FILE* f = NULL;
        if (_wfopen_s(&f, path, L"a") == 0 && f) {   // append: the other processes' lines stay whole
            fputs(line, f);
            fclose(f);
        }
    }
    ReleaseSRWLockExclusive(&lock);
}

/* "Windows 10.0 build 26100", from RtlGetVersion: GetVersionEx reports 6.2 to a program
 * that does not declare newer Windows in its manifest. */
inline void FlurryWindowsVersionText(char* out, size_t size) {
    typedef LONG (WINAPI *RtlGetVersionFn)(OSVERSIONINFOW*);
    OSVERSIONINFOW v = {};
    v.dwOSVersionInfoSize = sizeof(v);
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const RtlGetVersionFn fn = ntdll
        ? reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion")))
        : NULL;
    if (fn && fn(&v) == 0) {
        snprintf(out, size, "Windows %lu.%lu build %lu", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber);
    } else {
        snprintf(out, size, "Windows (version not read)");
    }
}
