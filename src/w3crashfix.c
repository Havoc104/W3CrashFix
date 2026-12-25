// W3CrashFix - crash reporter for The Witcher 3: Wild Hunt Remastered (DX12).
// Copyright (c) 2026 Onno Struijk (Havoc104). GNU General Public License v3.0 or later, see LICENSE.
//
// Up to 2.3.0 this was an in-memory fix for the game's descriptor heap leak (a crash at witcher3.exe+0x280ad3d in
// game version 5.0.16). Game patch 5.02 (26 Nov 2026) fixes that leak in the game itself, so since 3.0.0 the fix is
// left out entirely (Onno, 26 Nov 2026: "newer versions should leave the original fix out entirely as it's obsolete").
// What remains: when the game crashes, whatever the cause, the mod saves a crash report on the player's PC and shows
// a page that explains it. It also logs descriptor heap statistics to W3CrashFix.activity.log next to the module.
// Built as dinput8.dll (standalone proxy) or W3CrashFix.asi (for Ultimate ASI Loader). The mod changes no file of the
// game; in memory it changes game code only for the texture list guard and the object list guard (3.5.0) and the game bug guard (3.2.0; since 3.3.0 also where its code search finds the two functions in another game version; see there).

#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <stdio.h>
#include <limits.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <cpuid.h>
#include <dbghelp.h>     // only the types of MiniDumpWriteDump; dbghelp.dll is loaded at run time, see "crash dump"

// ---------------------------------------------------------------- dinput8 proxy
static HMODULE g_real;
static FARPROC real(const char *name) {
    if (!g_real) {
        wchar_t p[MAX_PATH];
        GetSystemDirectoryW(p, MAX_PATH);
        lstrcatW(p, L"\\dinput8.dll");
        g_real = LoadLibraryW(p);
    }
    return g_real ? GetProcAddress(g_real, name) : NULL;
}
typedef HRESULT (WINAPI *DI8Create_t)(HINSTANCE, DWORD, REFIID, LPVOID *, LPUNKNOWN);
HRESULT WINAPI Proxy_DirectInput8Create(HINSTANCE h, DWORD v, REFIID r, LPVOID *o, LPUNKNOWN u) {
    DI8Create_t f = (DI8Create_t)real("DirectInput8Create");
    return f ? f(h, v, r, o, u) : E_FAIL;
}
HRESULT WINAPI Proxy_DllCanUnloadNow(void) { FARPROC f = real("DllCanUnloadNow"); return f ? ((HRESULT (WINAPI *)(void))f)() : S_FALSE; }
HRESULT WINAPI Proxy_DllGetClassObject(REFCLSID c, REFIID r, LPVOID *o) { FARPROC f = real("DllGetClassObject"); return f ? ((HRESULT (WINAPI *)(REFCLSID, REFIID, LPVOID *))f)(c, r, o) : E_FAIL; }
HRESULT WINAPI Proxy_DllRegisterServer(void) { FARPROC f = real("DllRegisterServer"); return f ? ((HRESULT (WINAPI *)(void))f)() : E_FAIL; }
HRESULT WINAPI Proxy_DllUnregisterServer(void) { FARPROC f = real("DllUnregisterServer"); return f ? ((HRESULT (WINAPI *)(void))f)() : E_FAIL; }
void *WINAPI Proxy_GetdfDIJoystick(void) { FARPROC f = real("GetdfDIJoystick"); return f ? ((void *(WINAPI *)(void))f)() : NULL; }

// exports are defined in dinput8.def

// ---------------------------------------------------------------- logging
static HANDLE g_log = INVALID_HANDLE_VALUE;
static DWORD g_t0;
static void logf(const char *fmt, ...) {
    if (g_log == INVALID_HANDLE_VALUE) return;
    char buf[1024];
    SYSTEMTIME st; GetLocalTime(&st);
    DWORD up = (GetTickCount() - g_t0) / 1000;
    int n = snprintf(buf, sizeof buf, "%02d:%02d:%02d +%5lus  ", st.wHour, st.wMinute, st.wSecond, (unsigned long)up);
    va_list ap; va_start(ap, fmt);
    n += vsnprintf(buf + n, sizeof buf - n - 2, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof buf - 2) n = sizeof buf - 2;
    buf[n++] = '\r'; buf[n++] = '\n';
    DWORD w; WriteFile(g_log, buf, n, &w, NULL);   // unbuffered: survives a crash
}

// ---------------------------------------------------------------- heap tracking
typedef struct { void *p; int type, flags, num; } Ent;
#define CAP (1 << 17)
static Ent g_tab[CAP];
static SRWLOCK g_lk = SRWLOCK_INIT;
#define TOMB ((void *)1)
static long long g_live[4][2], g_liveDesc[4][2], g_created[4][2], g_failed;
static long long g_failedGone;                       // of g_failed: with the graphics card already dropped out (3.7.0)
static long long g_peakSv[2];                        // highest live shader-visible heap count (CBV_SRV_UAV, SAMPLER)

static size_t hsh(void *p) { return (((size_t)p >> 4) * 0x9E3779B97F4A7C15ull) >> (64 - 17); }
static void tab_add(void *p, int t, int f, int n) {
    size_t i = hsh(p);
    for (int k = 0; k < CAP; k++, i = (i + 1) & (CAP - 1))
        if (!g_tab[i].p || g_tab[i].p == TOMB) { g_tab[i] = (Ent){p, t, f, n}; return; }
}
static int tab_del(void *p, Ent *out) {
    size_t i = hsh(p);
    for (int k = 0; k < CAP; k++, i = (i + 1) & (CAP - 1)) {
        if (!g_tab[i].p) return 0;
        if (g_tab[i].p == p) { *out = g_tab[i]; g_tab[i].p = TOMB; return 1; }
    }
    return 0;
}

// ---------------------------------------------------------------- video memory
static IDXGIAdapter3 *g_adapter;
static ID3D12Device *g_dev;                          // the game's D3D12 device (set by init; see "GPU state" below)
static char g_driver[64] = "unknown";                // graphics driver version (see init)
static int g_dredWanted, g_dredOn;                   // GpuCrashDetails=1 in W3CrashFix.ini / DRED really switched on in time
static int g_dumpWanted;                             // CrashDump=1 in W3CrashFix.ini (see "crash dump")
#ifdef W3_CRASHTEST
static HRESULT g_testGpu;                            // GpuReasonTest=0x887A0001 (TEST BUILDS only): see gpu_query
static int g_unknownTest;                            // UnknownCrashTest=1 (TEST BUILDS only): a test-key crash counts as unknown
#endif
static int g_dumpDone;                               // this crash's dump was written (see "crash dump")
static void vram(char *out, size_t n) {
    DXGI_QUERY_VIDEO_MEMORY_INFO l = {0}, nl = {0};
    if (g_adapter) {
        IDXGIAdapter3_QueryVideoMemoryInfo(g_adapter, 0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &l);
        IDXGIAdapter3_QueryVideoMemoryInfo(g_adapter, 0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &nl);
    }
    MEMORYSTATUSEX ms = { sizeof ms }; GlobalMemoryStatusEx(&ms);
    snprintf(out, n, "VRAM %llu/%llu MB, shared %llu/%llu MB, commit avail %llu MB",
             l.CurrentUsage >> 20, l.Budget >> 20, nl.CurrentUsage >> 20, nl.Budget >> 20,
             ms.ullAvailPageFile >> 20);
}

static const char *tname(int t) {
    static const char *n[] = {"CBV_SRV_UAV", "SAMPLER", "RTV", "DSV"};
    return (t >= 0 && t < 4) ? n[t] : "?";
}
static void summary(const char *why) {
    char v[256]; vram(v, sizeof v);
    AcquireSRWLockShared(&g_lk);
    logf("[%s] live shader-visible: CBV_SRV_UAV %lld heaps / %lld desc, SAMPLER %lld heaps / %lld desc | "
         "live cpu-only: CBV %lld, SMP %lld, RTV %lld, DSV %lld | created sv: %lld/%lld, failed %lld | %s",
         why, g_live[0][1], g_liveDesc[0][1], g_live[1][1], g_liveDesc[1][1],
         g_live[0][0], g_live[1][0], g_live[2][0], g_live[3][0],
         g_created[0][1], g_created[1][1], g_failed, v);
    ReleaseSRWLockShared(&g_lk);
}

// ---------------------------------------------------------------- events before a crash (since 2.0.0)
// Onno, 19 Nov 2026 ("all of them", idea 5): many crashes come right after a loading screen, a fast travel, a save load
// or an alt-tab (Onno's own second crash in Nov 2026 came on fast travel). The mod can't see those directly, but it sees
// their traces: graphics memory jumps by a gigabyte or more within seconds at a load, and the game window loses or
// gets the focus at an alt-tab. Every 2 seconds the work thread looks; what it notices goes into the log as
// "event: ..." and the last 8 into the crash summary ("Before the crash:"). Reading only, no hooks.
#define EV_N 8
static struct { DWORD t; char s[120]; } g_ev[EV_N];
static volatile LONG g_evCount;
static void event_add(const char *fmt, ...) {
    LONG i = g_evCount % EV_N;
    va_list a; va_start(a, fmt);
    vsnprintf(g_ev[i].s, sizeof g_ev[i].s, fmt, a);
    va_end(a);
    g_ev[i].t = GetTickCount();
    InterlockedIncrement(&g_evCount);
    logf("event: %s", g_ev[i].s);
}
static void sg_watch(void);                          // the game bug guard's log lines (see there)
static void watch_events(void) {
    sg_watch();
    // graphics memory: a window of the last 15 samples (30 s); a change of 1 GB or more inside it is one event
    static unsigned long long mb[15]; static DWORD at[15]; static int n;
    if (g_adapter) {
        DXGI_QUERY_VIDEO_MEMORY_INFO l = {0};
        if (SUCCEEDED(IDXGIAdapter3_QueryVideoMemoryInfo(g_adapter, 0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &l))) {
            if (n == 15) { memmove(mb, mb + 1, 14 * sizeof mb[0]); memmove(at, at + 1, 14 * sizeof at[0]); n = 14; }
            mb[n] = l.CurrentUsage >> 20; at[n] = GetTickCount(); n++;
            int lo = 0, hi = 0;
            for (int i = 1; i < n; i++) { if (mb[i] < mb[lo]) lo = i; if (mb[i] > mb[hi]) hi = i; }
            if (mb[hi] >= mb[lo] + 1000) {
                int a = lo < hi ? lo : hi, b = lo < hi ? hi : lo, rose = lo < hi;
                // Since test49 (Onno, 20 Nov 2026: "yes"): a load climbs in steps over several seconds, and each step of
                // 1 GB or more used to be an event of its own (four lines for one loading screen in Onno's F9 test).
                // A jump in the same direction within 10 s of the previous one, while that is still the newest event,
                // now extends it: "rose from <first start> to <new end> within <whole time>".
                static int lastDir; static DWORD lastEnd, lastStart; static unsigned long long lastFrom; static LONG lastSlot = -1;
                LONG newest = g_evCount - 1;
                if (lastSlot >= 0 && newest == lastSlot && lastDir == (rose ? 1 : -1) && at[a] - lastEnd <= 10000) {
                    LONG i = lastSlot % EV_N;
                    snprintf(g_ev[i].s, sizeof g_ev[i].s, "graphics memory %s from %llu to %llu MB within %lu s (a loading screen, fast travel, save load or menu?)",
                             rose ? "rose" : "fell", lastFrom, mb[b], (unsigned long)((at[b] - lastStart) / 1000));
                    g_ev[i].t = GetTickCount();
                    logf("event (continued): %s", g_ev[i].s);
                } else {
                    event_add("graphics memory %s from %llu to %llu MB within %lu s (a loading screen, fast travel, save load or menu?)",
                              rose ? "rose" : "fell", mb[a], mb[b], (unsigned long)((at[b] - at[a]) / 1000));
                    lastSlot = g_evCount - 1; lastFrom = mb[a]; lastStart = at[a];
                }
                lastDir = rose ? 1 : -1; lastEnd = at[b];
                mb[0] = mb[n - 1]; at[0] = at[n - 1]; n = 1;   // start a new window
            }
        }
    }
    // the game window in front or not (alt-tab, another program, the game's own crash dialog)
    static int was = -1;
    DWORD pid = 0; HWND fg = GetForegroundWindow();
    if (fg) GetWindowThreadProcessId(fg, &pid);
    int now = fg && pid == GetCurrentProcessId();
    if (was != -1 && now != was)
        event_add(now ? "the game window came to the front" : "the game window went to the background (alt-tab or another window)");
    was = now;
}
// "Before the crash:" for the summary: the last events, newest first, with how long before the crash they were
static void fmt_events(char *out, int sz) {
    LONG c = g_evCount; int n = 0; DWORD now = GetTickCount();
    out[0] = 0;
    for (int k = 0; k < EV_N && k < c && n < sz - 1; k++) {
        LONG i = (c - 1 - k) % EV_N;
        DWORD ago = (now - g_ev[i].t) / 1000;
        int w = ago < 120 ? snprintf(out + n, sz - n, "%s%lu s ago: %s", k ? "; " : "", (unsigned long)ago, g_ev[i].s)
                          : snprintf(out + n, sz - n, "%s%lu min ago: %s", k ? "; " : "", (unsigned long)(ago / 60), g_ev[i].s);
        if (w < 0) break;
        n += w < sz - n ? w : sz - n - 1;
    }
    if (!out[0]) snprintf(out, sz, "nothing noticed (no loading jump in graphics memory, no alt-tab)");
}

// ---------------------------------------------------------------- the game's render settings (since 2.0.0)
// Onno, 20 Nov 2026 ("Yes, write it"), after the check of all crash reports: the game's descriptor page allocator (the
// code with the leak) ran in only one player's sessions, and fast on Onno's PC with path tracing; everywhere else it
// never needed a page. Ray tracing or path tracing is the likely difference, but the logs did not say which settings
// were on. So the mod now logs them: it reads the game's own settings file, Documents\The Witcher 3\dx12user.settings,
// and writes the lines that matter (ray tracing, path tracing, upscaler, frame generation, resolution, screen mode) to
// the log as "game settings:", and into the crash summary. Reading only; the file's path is not logged (it holds the
// Windows user name). It is read at start and again every 30 s when the file changed (the game writes it when the
// player changes a setting), never during a crash.
static char g_gameSettings[512] = "not read yet";
static void game_settings(void) {
    static wchar_t path[MAX_PATH]; static int tried; static FILETIME seen;
    if (!tried) {
        tried = 1;
        typedef HRESULT (WINAPI *SHGFP_t)(HWND, int, HANDLE, DWORD, LPWSTR);
        HMODULE sh = LoadLibraryW(L"shell32.dll");   // on the work thread, never in DllMain
        SHGFP_t gfp = sh ? (SHGFP_t)GetProcAddress(sh, "SHGetFolderPathW") : NULL;
        wchar_t docs[MAX_PATH];
        if (gfp && SUCCEEDED(gfp(NULL, 0x0005 /* CSIDL_PERSONAL: Documents, also when moved to OneDrive */, NULL, 0, docs))
            && lstrlenW(docs) < MAX_PATH - 48) { lstrcpyW(path, docs); lstrcatW(path, L"\\The Witcher 3\\dx12user.settings"); }
    }
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!path[0] || !GetFileAttributesExW(path, GetFileExInfoStandard, &fa)) {
        if (seen.dwLowDateTime != 1) {
            lstrcpyA(g_gameSettings, "not found (no Documents\\The Witcher 3\\dx12user.settings)");
            logf("game settings: %s", g_gameSettings);
            seen.dwLowDateTime = 1; seen.dwHighDateTime = 0;
        }
        return;
    }
    if (!CompareFileTime(&fa.ftLastWriteTime, &seen)) return;    // unchanged since the last look
    int first = !seen.dwLowDateTime && !seen.dwHighDateTime;
    seen = fa.ftLastWriteTime;
    static char buf[65536];
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD got = 0;
    if (!ReadFile(f, buf, sizeof buf - 1, &got, NULL)) got = 0;
    CloseHandle(f);
    buf[got] = 0;
    static const char *const keys[] = { "EnableRT", "PTEnable", "EnableRtRadiance", "RTAOEnabled", "EnableDLSSRR", "DLSSQuality",
        "DLSSGMode", "DLSSGNumFramesToGenerate", "FSR2Quality", "FSRFramegen", "XESSQuality", "XessFrameGeneration",
        "Resolution", "FullScreenMode" };
    char vals[sizeof keys / sizeof keys[0]][40] = {{0}};
    for (char *l = buf; *l; ) {
        char *e = l; while (*e && *e != '\n' && *e != '\r') e++;
        char c = *e; *e = 0;
        char *eq = strchr(l, '=');
        if (eq && *l != '[' && *l != ';')
            for (size_t k = 0; k < sizeof keys / sizeof keys[0]; k++)
                if ((size_t)(eq - l) == strlen(keys[k]) && !strncmp(l, keys[k], eq - l)) {
                    const char *v = eq + 1; if (*v == '"') v++;
                    snprintf(vals[k], sizeof vals[k], "%s", v);
                    char *q = strchr(vals[k], '"'); if (q) *q = 0;
                }
        *e = c; l = e; while (*l == '\n' || *l == '\r') l++;
    }
    // Built in a buffer of its own first: a 2.0.0 log (20 Nov 2026) showed "game settings changed" every 30 s with the
    // same values, so something on that PC rewrites the file without changing it. Only a real change of these values is
    // logged now (Onno, 20 Nov 2026: "game settings fix?").
    static char now[sizeof g_gameSettings];
    int on = !strcmp(vals[0], "true"), pt = !strcmp(vals[1], "true");
    int n = snprintf(now, sizeof now, "ray tracing %s, path tracing %s |",
                     on ? "ON" : vals[0][0] ? "off" : "?", pt ? "ON" : vals[1][0] ? "off" : "?");
    for (size_t k = 0; k < sizeof keys / sizeof keys[0] && n < (int)sizeof now - 60; k++)
        if (vals[k][0]) n += snprintf(now + n, sizeof now - n, " %s=%s", keys[k], vals[k]);
    if (!first && !strcmp(now, g_gameSettings)) return;           // file rewritten, values the same
    lstrcpyA(g_gameSettings, now);
    logf("game settings%s: %s", first ? "" : " changed", g_gameSettings);
}

// ---------------------------------------------------------------- other DLL and ASI files in the game folder (since 2.0.0)
// Onno, 20 Nov 2026: "why would they need to put clean in if we can easily tell by the logs. we need this to work with
// as little steps as possible for them". The log already lists the in-game mods; this lists the rest: every DLL or ASI
// file loaded from the game's own folder (and its subfolders) that is not one of the game's own files, e.g. an ASI
// loader, ReShade, a script extender, ASI mods, DLSS replacements. Logged as "other files:" at start and whenever the
// list grows, and put into the crash summary. A report then shows by itself whether the game was clean. The game's
// own files are taken from the 5.0.16 Steam folder; a file the game adds later would show up here until it is added.
static char g_otherFiles[1024] = "not read yet";
// Mods kept by a mod manager in a folder of its own (Havoc, 12 Dec 2026: "Yes, write both"). A player's reports said
// "In-game mods: none", but the game had loaded CWSO.asi from <mod list>\mods\..., outside the game folder: a mod manager
// that shows its mods to the game only (Mod Organizer 2 works like that). scan_mods sees nothing of those mods. So files
// loaded from a "mods" folder outside the game folder are counted, and the report then says that its list is not complete.
// Only the number is shown: the report promises the names of mods in the game folder, not of files elsewhere.
static int g_managedFiles;
static void mod_version(HMODULE m, char *out, int sz);   // see "the call stack" below
static const char *const g_gameOwn[] = { "witcher3.exe", "amd_ags_x64.dll", "amd_fidelityfx_framegeneration_dx12.dll",
        "amd_fidelityfx_loader_dx12.dll", "amd_fidelityfx_upscaler_dx12.dll", "crashreporter.resources.dll", "cudart64_50_35.dll",
        "d3d12core.dll", "d3d12sdklayers.dll", "d3d12stateobjectcompiler.dll", "d3dcompiler_47.dll", "dxcompiler.dll", "dxil.dll",
        "galaxy64.dll", "gfsdk_aftermath_lib.x64.dll", "gfsdk_hairworks.win64.dll", "gfsdk_ssao.win64.dll", "gfsdk_ssao_d3d12.win32.dll",
        "gfsdk_ssao_d3d12.win64.dll", "glew32.dll", "grb_1_1_api3_x64.dll", "igxess.dll", "libcurl.dll", "libxell.dll", "libxess.dll",
        "libxess_dx11.dll", "libxess_fg.dll", "msvcp110.dll", "normaliz.dll", "nvcamerasdk64.dll", "nvhair_x64.dll", "nvhairext_x64.dll",
        "nvngx_dlss.dll", "nvngx_dlssd.dll", "nvngx_dlssg.dll", "physx3common_x64.dll", "physx3_x64.dll", "physx3cooking_x64.dll",
        "physx3characterkinematic_x64.dll", "redgalaxy64.dll", "redtelemetrylib.dll", "sl.common.dll", "sl.dlss.dll", "sl.dlss_d.dll",
        "sl.dlss_g.dll", "sl.interposer.dll", "sl.pcl.dll", "sl.reflex.dll", "steam_api64.dll", "wldap32.dll", "xaudio2_9redist.dll",
        "xefx.dll", "xefx_loader.dll", "eossdk-win64-shipping.dll" };
static int game_own(const char *file) {
    for (size_t k = 0; k < sizeof g_gameOwn / sizeof g_gameOwn[0]; k++) if (!_stricmp(file, g_gameOwn[k])) return 1;
    return 0;
}
static void other_files(void) {
    typedef BOOL (WINAPI *EPM_t)(HANDLE, HMODULE *, DWORD, DWORD *);
    static EPM_t epm; static int tried, lastCount = -1; int managed = 0;
    if (!tried) { tried = 1; epm = (EPM_t)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "K32EnumProcessModules"); }
    if (!epm) return;
    wchar_t root[MAX_PATH]; DWORD rl = GetModuleFileNameW(NULL, root, MAX_PATH);
    if (!rl || rl >= MAX_PATH) return;
    for (int up = 0; up < 3; up++) { wchar_t *s = wcsrchr(root, L'\\'); if (s) *s = 0; }   // ...\bin\x64_dx12\witcher3.exe -> game folder
    size_t rootLen = wcslen(root);
    HMODULE mods[512], self = NULL; DWORD need = 0;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void *)other_files, &self);
    if (!epm(GetCurrentProcess(), mods, sizeof mods, &need)) return;
    int n = (int)((need < sizeof mods ? need : sizeof mods) / sizeof mods[0]), count = 0, o = 0;
    char out[1024]; out[0] = 0;
    for (int i = 0; i < n; i++) {
        wchar_t p[MAX_PATH]; DWORD pl = GetModuleFileNameW(mods[i], p, MAX_PATH);
        if (!pl || pl >= MAX_PATH) continue;
        if (_wcsnicmp(p, root, rootLen) || p[rootLen] != L'\\') {                 // outside the game folder
            for (const wchar_t *q = p; *q; q++) if (!_wcsnicmp(q, L"\\mods\\", 6)) { managed++; break; }
            continue;
        }
        if (mods[i] == self) continue;
        char rel[MAX_PATH * 3]; WideCharToMultiByte(CP_UTF8, 0, p + rootLen + 1, -1, rel, sizeof rel, NULL, NULL);
        const char *file = rel; for (const char *c = rel; *c; c++) if (*c == '\\' || *c == '/') file = c + 1;
        if (game_own(file) || !_strnicmp(rel, "bin\\ddi\\", 8)) continue;   // bin\ddi holds the game's own store file (Steam.dll, by CD PROJEKT RED)
        char ver[48]; mod_version(mods[i], ver, sizeof ver);
        count++;
        if (o < (int)sizeof out - 120) o += snprintf(out + o, sizeof out - o, "%s%s%s%s", count > 1 ? ", " : "", rel, ver[0] ? " " : "", ver);
    }
    if (managed > g_managedFiles) {                      // only up: a file that was there once is enough to know
        g_managedFiles = managed;
        logf("mods: %d file(s) loaded from a \"mods\" folder outside the game folder: probably a mod manager that keeps the mods there, so the list of in-game mods may not be complete", managed);
    }
    if (count == lastCount) return;
    lastCount = count;
    if (!count) lstrcpyA(g_otherFiles, "none (only the game's own files and W3CrashFix)");
    else snprintf(g_otherFiles, sizeof g_otherFiles, "%d: %s", count, out);
    logf("other files: DLL and ASI files in the game folder that are not the game's own: %s", g_otherFiles);
}

// ---------------------------------------------------------------- hooks
typedef HRESULT (STDMETHODCALLTYPE *CDH_t)(ID3D12Device *, const D3D12_DESCRIPTOR_HEAP_DESC *, REFIID, void **);
typedef ULONG (STDMETHODCALLTYPE *Rel_t)(ID3D12DescriptorHeap *);
static CDH_t o_CreateDescriptorHeap;
static Rel_t o_HeapRelease;

// Names the code that called us as "file.dll+0xOFFSET", so a log shows which DLL created a heap (the game itself,
// the graphics driver, an upscaler, an overlay, ...). Falls back to the raw address if the module can't be found.
static void where(void *addr, char *out, size_t n) {
    HMODULE m = NULL; char path[MAX_PATH];
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)addr, &m) && m) {
        DWORD len = GetModuleFileNameA(m, path, sizeof path);
        if (len > 0 && len < sizeof path) {
            const char *file = path;
            for (const char *c = path; *c; c++) if (*c == '\\' || *c == '/') file = c + 1;
            // NVIDIA's downloaded DLSS files (...\NGX\models\<feature>\versions\<n>\files\160_E658700.bin) have the
            // same file name for every feature, so the feature folder is put in front: "dlssg\160_E658700.bin".
            char name[128]; const char *base = file;
            static const char ngx[] = "\\NGX\\models\\";
            for (const char *c = path; c < file; c++) {
                if (_strnicmp(c, ngx, sizeof ngx - 1)) continue;
                const char *feat = c + sizeof ngx - 1, *end = feat;
                while (*end && *end != '\\' && *end != '/') end++;
                if (end > feat && end < file) { snprintf(name, sizeof name, "%.*s\\%s", (int)(end - feat), feat, file); base = name; }
                break;
            }
            snprintf(out, n, "%s+0x%llX", base, (unsigned long long)((char *)addr - (char *)m));
            // First time a file shows up: log its full path once. NVIDIA's downloaded DLSS files all share one
            // file name (e.g. 160_E658700.bin), so only the folder tells which feature it is. The user's profile
            // folder is replaced by %USERPROFILE% to keep the Windows user name out of the log.
            static PVOID seen[64];
            for (int i = 0; i < 64; i++) {
                PVOID was = InterlockedCompareExchangePointer(&seen[i], m, NULL);
                if (was == (PVOID)m) break;
                if (was == NULL) {
                    char prof[MAX_PATH]; DWORD pl = GetEnvironmentVariableA("USERPROFILE", prof, sizeof prof);
                    if (pl > 0 && pl < sizeof prof && !_strnicmp(path, prof, pl)) logf("module: %s = %%USERPROFILE%%%s", base, path + pl);
                    else logf("module: %s = %s", base, path);
                    break;
                }
            }
            return;
        }
    }
    snprintf(out, n, "%p", addr);
}

static ULONG STDMETHODCALLTYPE h_HeapRelease(ID3D12DescriptorHeap *self) {
    ULONG r = o_HeapRelease(self);
    if (r == 0) {
        Ent e;
        AcquireSRWLockExclusive(&g_lk);
        if (tab_del(self, &e)) { g_live[e.type][e.flags]--; g_liveDesc[e.type][e.flags] -= e.num; }
        ReleaseSRWLockExclusive(&g_lk);
    }
    return r;
}

static HRESULT STDMETHODCALLTYPE h_CreateDescriptorHeap(ID3D12Device *self, const D3D12_DESCRIPTOR_HEAP_DESC *d,
                                                        REFIID riid, void **pp) {
    HRESULT hr = o_CreateDescriptorHeap(self, d, riid, pp);
    int t = (int)d->Type & 3, sv = (d->Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) ? 1 : 0;
    char caller[96]; where(__builtin_return_address(0), caller, sizeof caller);
    if (SUCCEEDED(hr) && pp && *pp) {
        AcquireSRWLockExclusive(&g_lk);
        tab_add(*pp, t, sv, (int)d->NumDescriptors);
        g_live[t][sv]++; g_liveDesc[t][sv] += d->NumDescriptors; g_created[t][sv]++;
        if (sv && t < 2 && g_live[t][sv] > g_peakSv[t]) g_peakSv[t] = g_live[t][sv];
        long long live = g_live[t][sv], desc = g_liveDesc[t][sv], made = g_created[t][sv];
        ReleaseSRWLockExclusive(&g_lk);
        if (sv) logf("create %s n=%u sv -> live %lld heaps / %lld desc (total created %lld) caller=%s",
                     tname(t), d->NumDescriptors, live, desc, made, caller);
    } else {
        g_failed++;
        HRESULT rr = ID3D12Device_GetDeviceRemovedReason(self);
        if (rr != S_OK) g_failedGone++;
        logf("!!!! CreateDescriptorHeap FAILED hr=0x%08lX type=%s n=%u flags=%u caller=%s deviceRemovedReason=0x%08lX",
             (unsigned long)hr, tname(t), d->NumDescriptors, d->Flags, caller, (unsigned long)rr);
        summary("FAILURE");
    }
    return hr;
}

static int patch(void **slot, void *fn, void **orig) {
    DWORD old;
    if (!VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &old)) return 0;
    *orig = *slot;
    InterlockedExchangePointer(slot, fn);
    VirtualProtect(slot, sizeof(void *), old, &old);
    return 1;
}

// ---------------------------------------------------------------- the picture output (swap chain)
// Onno, 8 Dec 2026: "yes, write the swap chain explanation for the next release". A player's report (3.5.0, no mods, 21 s
// after the start) had the game's own stop "Gpu Crash for unknown reasons" while the graphics card was still working.
// The game's code showed why: IDXGIFactory2::CreateSwapChainForHwnd failed (the game tries it with an output, then
// without), and its error check takes some graphics errors for a GPU crash. The error code was not in the report. So
// this one Windows function is watched: the call goes through unchanged, its result is logged and kept for the report
// (known crash 3). Nothing is retried or repaired. The game calls it at its start and rarely after that.
typedef HRESULT (STDMETHODCALLTYPE *CreateSwapChainForHwnd_t)(IDXGIFactory2 *, IUnknown *, HWND, const DXGI_SWAP_CHAIN_DESC1 *,
                                                              const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *, IDXGIOutput *, IDXGISwapChain1 **);
static CreateSwapChainForHwnd_t o_CreateSwapChainForHwnd;
static volatile LONG g_scWatched;                    // the function is being watched
static volatile LONG g_scMade, g_scFailed;           // this session: created / failed
static volatile LONG g_scLast;                       // result of the last call (an HRESULT; below 0 = failed)
static HWND volatile g_gameWnd;                      // the window of the game's last good swap chain (see "on-screen message")
static volatile LONG g_scLastT;                      // when the last call failed (GetTickCount)
static const char *sc_why(HRESULT r) {
    return r == (HRESULT)0x887A0020 ? "DRIVER_INTERNAL_ERROR: an error inside the graphics driver" :
           r == (HRESULT)0x887A0005 ? "DEVICE_REMOVED" :
           r == (HRESULT)0x887A0006 ? "DEVICE_HUNG" :
           r == (HRESULT)0x887A0007 ? "DEVICE_RESET" :
           r == (HRESULT)0x887A0001 ? "INVALID_CALL: Windows did not accept the request" :
           r == (HRESULT)0x887A0022 ? "NOT_CURRENTLY_AVAILABLE" :
           r == (HRESULT)0x80070005 ? "E_ACCESSDENIED: for example, the window already has a picture output" :
           r == (HRESULT)0x8007000E ? "E_OUTOFMEMORY: out of memory" : "another error";
}
static HRESULT STDMETHODCALLTYPE h_CreateSwapChainForHwnd(IDXGIFactory2 *self, IUnknown *queue, HWND w, const DXGI_SWAP_CHAIN_DESC1 *d,
                                                          const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *fs, IDXGIOutput *out, IDXGISwapChain1 **sc) {
    HRESULT hr = o_CreateSwapChainForHwnd(self, queue, w, d, fs, out, sc);
    LONG n;
    if (FAILED(hr)) {
        InterlockedExchange(&g_scLastT, (LONG)GetTickCount());
        n = InterlockedIncrement(&g_scFailed);
    } else { n = InterlockedIncrement(&g_scMade); if (w) g_gameWnd = w; }
    InterlockedExchange(&g_scLast, (LONG)hr);
    if (n <= 10) {                                       // at most ten lines of each kind per session
        char caller[96], what[96] = "no description"; where(__builtin_return_address(0), caller, sizeof caller);
        if (d) snprintf(what, sizeof what, "%ux%u, format %d, %u buffers, flags 0x%X", d->Width, d->Height, (int)d->Format, d->BufferCount, d->Flags);
        if (FAILED(hr)) logf("picture output: creating the swap chain FAILED with 0x%08lX (%s); %s, %s output given, caller=%s",
                             (unsigned long)hr, sc_why(hr), what, out ? "an" : "no", caller);
        else logf("picture output: swap chain created (%s), caller=%s", what, caller);
    }
    return hr;
}
// For the crash report: what is known about the picture output, as one line.
static void sc_state(char *out, size_t n) {
    LONG last = g_scLast, made = g_scMade, failed = g_scFailed;
    if (!g_scWatched) snprintf(out, n, "not watched");
    else if (last < 0) snprintf(out, n, "the last try to create it FAILED with 0x%08lX (%s), %lu s before the crash; created %ld time(s), failed %ld time(s) this session",
                                (unsigned long)last, sc_why((HRESULT)last), (unsigned long)((GetTickCount() - (DWORD)g_scLastT) / 1000), (long)made, (long)failed);
    else if (made) snprintf(out, n, "created %ld time(s), failed %ld time(s) this session", (long)made, (long)failed);
    else snprintf(out, n, "W3CrashFix has not seen the game create it");
}

// ---------------------------------------------------------------- the game version
// Until 2.3.0 this part held THE FIX: a replacement for the game's descriptor page allocator function, the search
// for that code in other game builds, and a diagnostic for builds it did not know. All of it is gone since 3.0.0:
// game patch 5.02 recycles an idle page itself, so the fix is obsolete. (Since 3.2.0 it touches game code again,
// in one place: the game bug guard below, for a different game bug.)
// What is left is one question, answered from the executable's build date: is this game older than patch 5.02?
// Then it still has the leak, and the log and the crash report say so, with what to do (update the game; 2.3.0 is
// the last version that carries the fix). No game code is read for this, only the date in the file's header.
#define W3_PATCH_502_TIMESTAMP 0x6B070671u           // witcher3.exe of patch 5.02 (Steam, 26 Nov 2026)
static unsigned char *g_base;                        // witcher3.exe in memory; NULL when the mod runs in another program
static wchar_t g_dir[MAX_PATH];                      // folder of the mod, with trailing backslash
static int g_oldGame;                                // the game is older than patch 5.02: it still has the leak
// The license dialog (see "license dialog" below) is compiled in with -DW3_LICENSE, which build.ps1 always passes.
// Built without it, g_accepted is always 1 and the mod starts working right away.
static volatile LONG g_accepted = 1;                 // the user accepted the license (now or in an earlier session)
#ifdef W3_CRASHTEST
static volatile LONG g_testCrash;                    // 1 = stack overflow (F1), 2 = no picture output (F2), 3 = plain crash (F7), 4 = GPU device removed (F9), 7 = empty pointer (F12)
#endif
static int readable(const unsigned char *p, size_t n) {
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery(p, &mi, sizeof mi) || mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return 0;
    return (const unsigned char *)mi.BaseAddress + mi.RegionSize >= p + n;
}
static void game_version(void) {
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (!wcsstr(exe, L"witcher3.exe")) { logf("game: this is not witcher3.exe"); return; }
    g_base = (unsigned char *)GetModuleHandleW(NULL);
    IMAGE_NT_HEADERS64 *nt = (IMAGE_NT_HEADERS64 *)(g_base + ((IMAGE_DOS_HEADER *)g_base)->e_lfanew);
    g_oldGame = nt->FileHeader.TimeDateStamp < W3_PATCH_502_TIMESTAMP;
    logf("game: exe timestamp 0x%08lX, image size 0x%lX (%s)", (unsigned long)nt->FileHeader.TimeDateStamp,
         (unsigned long)nt->OptionalHeader.SizeOfImage, g_oldGame ? "older than patch 5.02" : "patch 5.02 or newer");
    if (g_oldGame) {
        logf("game: this game version still has the game's descriptor heap leak, which crashes the game after a while. Patch 5.02 fixes it.");
        logf("game: W3CrashFix no longer contains its own fix for that: update the game, or use W3CrashFix 2.3.0, the last version with the fix.");
    }
}

// ---------------------------------------------------------------- the processor (3.9.0; Onno, 24 Dec 2026)
// Its name goes into the log and the report, and whether it can run AVX instructions. The game is built with them: a
// player's game stopped at its start with "illegal instruction" at 5.0.17 +0x280041F, which is vmovaps, an AVX instruction.
// No report was written then, only the first notice. So without AVX the first illegal instruction inside the game is
// reported right away, from the first notice (see avx_notice): no handler can make the game go on after that.
static char g_cpuName[64] = "not known";
static int g_avx = 1;                                // 0: the processor has no AVX, or it is switched off in Windows or the BIOS
static void cpu_info(void) {
    unsigned a, b, c, d, r[12];
    int os = 0, avx = 0, avx2 = 0;
    if (__get_cpuid(1, &a, &b, &c, &d)) {
        if (c & (1u << 27)) {                        // OSXSAVE: Windows saves the wide registers; which ones is in XCR0
            unsigned lo, hi; __asm__ volatile (".byte 0x0f,0x01,0xd0" : "=a"(lo), "=d"(hi) : "c"(0));
            os = (lo & 6) == 6;
        }
        avx = (c >> 28) & 1;
    }
    if (__get_cpuid_count(7, 0, &a, &b, &c, &d)) avx2 = (b >> 5) & 1;
    if (__get_cpuid(0x80000002, r, r + 1, r + 2, r + 3) && __get_cpuid(0x80000003, r + 4, r + 5, r + 6, r + 7) && __get_cpuid(0x80000004, r + 8, r + 9, r + 10, r + 11)) {
        char n[49]; memcpy(n, r, 48); n[48] = 0;
        const char *p = n; while (*p == ' ') p++;
        size_t l = strlen(p); while (l && p[l - 1] == ' ') l--;
        if (l) snprintf(g_cpuName, sizeof g_cpuName, "%.*s", (int)l, p);
    }
#ifdef W3_CRASHTEST
    char t[4]; if (GetEnvironmentVariableA("W3CF_TEST_NOAVX", t, sizeof t)) { avx = avx2 = 0; logf("TEST: W3CF_TEST_NOAVX - as if this processor had no AVX"); }
#endif
    g_avx = avx && os;
    logf("processor: %s; AVX %s, AVX2 %s", g_cpuName, !avx ? "NO" : !os ? "SWITCHED OFF (in Windows or the BIOS)" : "yes", avx2 && os ? "yes" : "NO");
    if (!g_avx) logf("processor: The Witcher 3: Wild Hunt Remastered uses AVX instructions, and this PC can't run them, so the game will most likely stop at its start. W3CrashFix can't change that");
}
// ---------------------------------------------------------------- game bug guard (3.2.0, code search 3.3.0; Onno, 3 Dec 2026)
// Found in Onno's crash dump of 3 Dec 2026 (witcher3.exe+0x1F1D509, 4 mods) and matching a player's crash log
// (+0x1EFB491, 35 mods): the same call chain, right after loading. Two functions of the game take a slot number that
// counts from 1, with -1 meaning "no slot", and they check only for -1. Handed slot 0, (slot - 1) wraps to 0xFFFFFFFF
// in 32 bits, and the entry address lands 0x1C00021B700 bytes past the table (table at object+0x21B700, entries of
// 0x1C0 bytes): rdx was exactly that in that player's log, and base + that in Onno's dump. A game bug, not a mod's.
// The guard makes slot 0 take the game's own "no slot" path, which in both functions is a plain return:
//   A  witcher3.exe+0x1EFB0A0  cmp r8d,-1 / je ret    (its callee faults at +0x1F1D509)
//   B  witcher3.exe+0x1EFB470  cmp edx,-1 / je ret    (faults at +0x1EFB491)
// The first instructions of each function become a jump to a small stub near the game (within 2 GB, so a 5-byte
// jump reaches it), which checks -1 as before, then 0 (counted, with the caller's address, then return), and else
// jumps back into the function. Patched at mod start, before the game loads anything, and only where the code was
// found and checked (see "finding the two functions" below). GameBugGuard=0 in W3CrashFix.ini leaves the game untouched.
// Finding the two functions (Onno, 3 Dec 2026: "do you also have a way to shift the code so it works in untested
// builds?"): the same bug sat at +0x1EECF10 in game 5.0.16, so a game update moves it. The mod first looks at the
// tested 5.0.17 addresses; if the code is not there, it searches the game's executable sections for the same code,
// skipping the bytes a rebuild changes (jump distances, call targets, the table's layout numbers). It patches only if
// each function is found exactly once, A's call leads to the function that faults, and each function's "no slot"
// jump leads to a plain ret (what the stubs assume). Otherwise it stays off and says why. The search is tested on
// every start on a made-up piece of code with the functions at other places ("search self-test" in the log).
// To tell whether it works (Onno: "just like with the heap leak, we need to be able to tell if this fix works"):
// the log says at start whether it is on, and every skipped read gets a line within 2 seconds ("game bug guard:
// skipped ..."), with the count and the caller, also among the "Before the crash" events. Test builds: F10 / F11.
#define SG_A        0x1EFB0A0u                       // function A: (object, index, slot counted from 1, ...)
#define SG_A_CONT   0x1EFB0AAu                       // A after its "cmp r8d,-1 / je ret"
#define SG_A_FAULT  0x1F1D509u                       // where A's slot-0 call crashes (in the function A calls)
#define SG_B        0x1EFB470u                       // function B: (object, slot counted from 1, index, ...)
#define SG_B_CONT   0x1EFB47Bu                       // B after its "mov r10d,r8d / mov r11d,r9d / cmp edx,-1 / je ret"
#define SG_B_FAULT  0x1EFB491u                       // where B's slot-0 read crashes
static const unsigned char sg_codeA[] = {            // +0x1EFB0A0 .. +0x1EFB0FE, up to the call of +0x1F1D500
    0x41,0x83,0xf8,0xff,0x0f,0x84,0x98,0x00,0x00,0x00,0x57,0x48,0x83,0xec,0x20,0x49,
    0x8b,0xf9,0x4c,0x8b,0xc9,0x83,0xfa,0xff,0x0f,0x84,0x7f,0x00,0x00,0x00,0x8b,0xc2,
    0x48,0x89,0x5c,0x24,0x30,0x48,0x89,0x6c,0x24,0x38,0x48,0x89,0x74,0x24,0x40,0x48,
    0x8d,0x2c,0x80,0x48,0xc1,0xe5,0x07,0x48,0x03,0xe9,0x41,0x8d,0x48,0xff,0x48,0x81,
    0xc1,0x45,0x13,0x00,0x00,0x48,0x69,0xf1,0xc0,0x01,0x00,0x00,0x48,0x8d,0x8d,0x00,
    0xb3,0x21,0x00,0x49,0x03,0xf1,0x48,0x8b,0xd6,0xe8,0x02,0x24,0x02,0x00 };
static const unsigned char sg_codeAf[] = {           // +0x1F1D500 .. +0x1F1D511, the read that faults at +0x1F1D509
    0x8b,0x41,0x5c,0x4c,0x8b,0xda,0x4c,0x8b,0xc9,0x44,0x8b,0x94,0x82,0xb8,0x00,0x00,0x00 };
static const unsigned char sg_codeB[] = {            // +0x1EFB470 .. +0x1EFB49D, including the read at +0x1EFB491
    0x45,0x8b,0xd0,0x45,0x8b,0xd9,0x83,0xfa,0xff,0x74,0x48,0x41,0x83,0xfa,0xff,0x74,
    0x42,0xff,0xca,0x48,0x81,0xc2,0x45,0x13,0x00,0x00,0x48,0x69,0xd2,0xc0,0x01,0x00,
    0x00,0x8b,0x84,0x0a,0x00,0x01,0x00,0x00,0x44,0x3b,0xd0,0x73,0x26 };
// The bytes a rebuild of the game may change, skipped when comparing (offsets into the arrays above)
static const unsigned char sg_wildA[]  = { 6,7,8,9, 26,27,28,29, 65,66,67,68, 72,73,74,75, 79,80,81,82, 90,91,92,93 };
                                                     // je rel32, je rel32, add rcx,0x1345, imul 0x1C0, lea disp, call rel32
static const unsigned char sg_wildAf[] = { 2, 13,14,15,16 };                     // [rcx+0x5C], [rdx+rax*4+0xB8]
static const unsigned char sg_wildB[]  = { 10, 16, 21,22,23,24, 28,29,30,31, 35,36,37,38, 44 };
                                                     // je, je, add rdx,0x1345, imul 0x1C0, [rdx+rcx+0x100], jae
#define SG_A_FAULT_OFS 9                             // the faulting read in A's callee, from the callee's start
#define SG_B_FAULT_OFS 0x21                          // the faulting read in B, from B's start
// The slot limit (3.4.0, EXPERIMENTAL; Onno, 5 Dec 2026: "so we could add an experimental guard for the crashes
// that were reported?" - "Yes, add it"). A player's crash of 3 Dec 2026 hit A's bad read with the guard on and nothing
// skipped: the game had handed A slot 1902126784 (0x716026C0, worked out from rsi/rbp in his report), not 0. Most
// likely the same bug: a slot that was never set, read right after loading - zero if that memory was cleared, leftovers
// if not. In 5.0.17 a slot's entry is 0x1C0 bytes at object + (0x1344 + slot) * 0x1C0, and the object's own fields
// start at +0x6673930 (the slot allocator at +0x1EF5590 keeps its state there), so no real slot is above
// (0x6673930 / 0x1C0) - 0x1345 = 234861 (the whole entry must end before +0x6673930; task 22 review). A slot above that would read memory that is no slot at all, so it is
// skipped like slot 0. Only at the tested 5.0.17 addresses: on a version found by the code search the layout may
// differ, so the limit is off there (only slot 0 is skipped). Skips are counted with slot 0's and logged with the slot.
#define SG_SLOT_MAX 234861u
typedef struct { volatile LONG cntA, cntB; void *volatile lastA, *volatile lastB; volatile LONG slotA, slotB; } SgData;
static unsigned g_sgSlotMax;                         // the limit in use (0: off, only slot 0 is skipped)
static SgData *g_sg;                                 // the stubs' counters (written by the stubs themselves)
static int g_sgKnown;                                // the two functions were found: their crash addresses mean this bug
static int g_sgOn;                                   // the guard is installed
static int g_sgSearched;                             // found by the code search, not at the tested 5.0.17 addresses
static unsigned g_sgA, g_sgAF, g_sgB, g_sgBF;        // where A, A's crash spot, B and B's crash spot are (offsets in witcher3.exe)
static const char *g_sgState = "not checked";        // for the crash log
// Another mod or add-on on the same two functions (3.4.0; Onno, 4 Dec 2026: "can W3PtSlotFix.asi conflict with
// our mod?" - "Yes, add both"). A player's report had W3PtSlotFix.asi in the call stack right between the game and function
// B, so it most likely hooks B's start, as the guard does. Two cases are told apart and logged:
//  - it came first: the 5.0.17 function starts with a jump and the rest is the game's code. The guard then stays off
//    (patching over another mod's hook could break both), but the two crash addresses are still known (g_sgKnown).
//  - it came after the guard: the guard's jump at A or B was replaced. sg_watch compares them every 2 seconds and
//    logs it once; the crash report then says so.
static int g_sgHookedFirst;                          // another mod's jump was already at A or B when the guard looked
static char g_sgChanged[200];                        // "": the guard's jumps are as written; else what replaced them
static unsigned char g_sgJmpA[10], g_sgJmpB[11];     // the guard's jumps as written, to compare with
static unsigned char *g_sgStub;                      // the stub page (the F5 test writes a second jump into it)
static char g_sgStateBuf[240];
static void sg_caller(void *a, char *out, size_t n);
static int sg_match(const unsigned char *p, const unsigned char *pat, size_t n, const unsigned char *wild, size_t nw) {
    for (size_t i = 0; i < n; i++) {
        if (p[i] == pat[i]) continue;
        size_t k = 0; while (k < nw && wild[k] != i) k++;
        if (k == nw) return 0;
    }
    return 1;
}
static const unsigned char *sg_rel_target(const unsigned char *rel32, const unsigned char *next) {
    int v; memcpy(&v, rel32, 4); return next + v;
}
// A at p, within [lo, hi): its code, its "no slot" jump to a ret, and its call to the function that faults.
// Returns the address of the faulting read, or NULL.
static const unsigned char *sg_check_a(const unsigned char *p, const unsigned char *lo, const unsigned char *hi) {
    if (p < lo || p + sizeof sg_codeA > hi || !sg_match(p, sg_codeA, sizeof sg_codeA, sg_wildA, sizeof sg_wildA)) return NULL;
    const unsigned char *r = sg_rel_target(p + 6, p + 10);
    if (r < lo || r >= hi || !readable(r, 1) || *r != 0xC3) return NULL;
    const unsigned char *c = sg_rel_target(p + 90, p + 94);
    if (c < lo || c + sizeof sg_codeAf > hi || !readable(c, sizeof sg_codeAf) || !sg_match(c, sg_codeAf, sizeof sg_codeAf, sg_wildAf, sizeof sg_wildAf)) return NULL;
    return c + SG_A_FAULT_OFS;
}
static int sg_check_b(const unsigned char *p, const unsigned char *lo, const unsigned char *hi) {
    if (p < lo || p + sizeof sg_codeB > hi || !sg_match(p, sg_codeB, sizeof sg_codeB, sg_wildB, sizeof sg_wildB)) return 0;
    const unsigned char *r = p + 11 + (signed char)p[10];
    return r >= lo && r < hi && readable(r, 1) && *r == 0xC3;
}
// A hook at p: a jump of another mod or add-on where a function starts (E9 rel32: 5 bytes; FF 25 00000000 + an
// 8-byte address: 14 bytes). Returns its length, 0 if p does not start with one; *to gets where it jumps.
static int sg_hook_len(const unsigned char *p, const void **to) {
    if (p[0] == 0xE9) { *to = sg_rel_target(p + 1, p + 5); return 5; }
    if (p[0] == 0xFF && p[1] == 0x25 && !p[2] && !p[3] && !p[4] && !p[5]) { memcpy((void *)to, p + 6, 8); return 14; }
    return 0;
}
// p starts with a hook, and behind it is the code of pat: the function was hooked by someone else. Returns the hook's
// length, or 0. The bytes the hook covers are taken from pat before comparing; no other memory is read.
static int sg_hooked(const unsigned char *p, const unsigned char *pat, size_t n, const unsigned char *wild, size_t nw, const void **to) {
    unsigned char t[256];    // must hold the longest pattern: tl_code is 166 bytes, ol_code 132 (a 128-byte buffer made tl_hooked/ol_hooked always say no - Claude, review-7 point 1)
    int len = sg_hook_len(p, to);
    if (!len || n > sizeof t || (size_t)len >= n) return 0;
    memcpy(t, p, n); memcpy(t, pat, len);
    return sg_match(t, pat, n, wild, nw) ? len : 0;
}
// The wild bytes for the "code behind the site" pattern (sg_hooked's pat = the code from the site on): the site's
// fill PLUS the full pattern's wilds at/after the site, re-based. sg_hooked overwrites the site's first 5 bytes
// (the jump) with the 5.0.17 code, so those need no wild; but the REST of the site - re-based 5..site_len-1, the
// int3 a hook like ours writes (sg_jump) - is not overwritten, so it must be wild or it is compared against the
// 5.0.17 code and mismatches (a working mod identical to ours would not be recognised as hooked). The site's length
// is the two instructions a hook replaces (TL_CONT-TL_SITE / OL_CONT-OL_SITE). tl_hooked, ol_hooked and their
// self-tests all build this list the same way now, so the test really tests what the mod does (Claude, review-9
// point 1: "one small function that both call is enough"). Returns the count.
static size_t sg_hook_wilds(const unsigned char *wild, size_t nw, size_t off, size_t site_len,
                            unsigned char *out, size_t out_cap) {
    size_t n = 0;
    for (size_t i = 5; i < site_len && n < out_cap; i++) out[n++] = (unsigned char)i;   // the site's fill (after the 5-byte jump)
    for (size_t i = 0; i < nw && n < out_cap; i++)
        if (wild[i] >= off) out[n++] = (unsigned char)(wild[i] - off);                 // the full-pattern wilds, re-based
    return n;
}
// Searches [lo, hi) (scan only [slo, shi), checks may look anywhere in [lo, hi)); counts the matches, keeps the first.
static void sg_search(const unsigned char *lo, const unsigned char *hi, const unsigned char *slo, const unsigned char *shi,
                      int *nA, const unsigned char **a, const unsigned char **af, int *nB, const unsigned char **b) {
    for (const unsigned char *p = slo; p + 4 <= shi; p++) {
        if (p[0] == 0x41 && p[1] == 0x83 && p[2] == 0xF8 && p[3] == 0xFF) {
            const unsigned char *f = sg_check_a(p, lo, hi);
            if (f && (*nA)++ == 0) { *a = p; *af = f; }
        } else if (p[0] == 0x45 && p[1] == 0x8B && p[2] == 0xD0 && p[3] == 0x45) {
            if (sg_check_b(p, lo, hi) && (*nB)++ == 0) *b = p;
        }
    }
}
// The search self-test: a made-up piece of code with A, A's callee and B at other places than in the game, other
// jump distances and other layout numbers. Case 1 must find them where they were put; case 2 (A twice) and case 3
// (A's "no slot" jump not leading to a ret) must find no usable A. Logged on every start; build.ps1 checks the line.
static int sg_selftest(void) {
    static unsigned char t[4096];
    const unsigned char *lo = t, *hi = t + sizeof t, *a = NULL, *af = NULL, *b = NULL;
    int nA, nB, v, pass = 1;
    memset(t, 0xCC, sizeof t);
    t[0x080] = 0xC3;                                                         // A's "no slot" target
    memcpy(t + 0x100, sg_codeA, sizeof sg_codeA);
    v = 0x080 - (0x100 + 10); memcpy(t + 0x100 + 6, &v, 4);
    v = 0x7FF - (0x100 + 30); memcpy(t + 0x100 + 26, &v, 4);
    v = 0x1400; memcpy(t + 0x100 + 65, &v, 4);                               // other layout numbers
    v = 0x1D0;  memcpy(t + 0x100 + 72, &v, 4);
    v = 0x5000; memcpy(t + 0x100 + 79, &v, 4);
    v = 0x600 - (0x100 + 94); memcpy(t + 0x100 + 90, &v, 4);                 // call A's callee at 0x600
    memcpy(t + 0x600, sg_codeAf, sizeof sg_codeAf); t[0x602] = 0x64;
    memcpy(t + 0x900, sg_codeB, sizeof sg_codeB); t[0x900 + 10] = 0x30; t[0x900 + 11 + 0x30] = 0xC3;
    t[0x900 + 21] = 0x00; t[0x900 + 22] = 0x14;                              // B: other layout number
    nA = nB = 0; sg_search(lo, hi, lo, hi, &nA, &a, &af, &nB, &b);
    if (!(nA == 1 && nB == 1 && a == t + 0x100 && af == t + 0x600 + SG_A_FAULT_OFS && b == t + 0x900)) pass = 0;
    memcpy(t + 0xB00, t + 0x100, sizeof sg_codeA);                           // case 2: A twice
    v = 0x080 - (0xB00 + 10); memcpy(t + 0xB00 + 6, &v, 4);
    v = 0x600 - (0xB00 + 94); memcpy(t + 0xB00 + 90, &v, 4);
    nA = nB = 0; sg_search(lo, hi, lo, hi, &nA, &a, &af, &nB, &b);
    if (nA != 2) pass = 0;
    memset(t + 0xB00, 0xCC, sizeof sg_codeA); t[0x080] = 0x90;               // case 3: "no slot" does not return
    nA = nB = 0; sg_search(lo, hi, lo, hi, &nA, &a, &af, &nB, &b);
    if (nA != 0 || nB != 1) pass = 0;
    // case 4 (3.4.0): B hooked by another mod, with a 5-byte and a 14-byte jump, is recognised as hooked B;
    // B as it is, and a jump in front of other code, are not
    const void *to = NULL;
    if (sg_hooked(t + 0x900, sg_codeB, sizeof sg_codeB, sg_wildB, sizeof sg_wildB, &to)) pass = 0;
    memcpy(t + 0xD00, t + 0x900, sizeof sg_codeB);
    t[0xD00] = 0xE9; v = 0x080 - (0xD00 + 5); memcpy(t + 0xD01, &v, 4);
    if (sg_hooked(t + 0xD00, sg_codeB, sizeof sg_codeB, sg_wildB, sizeof sg_wildB, &to) != 5 || to != t + 0x080) pass = 0;
    memcpy(t + 0xD00, "\xFF\x25\0\0\0\0", 6); { const void *x = t + 0x200; memcpy(t + 0xD06, &x, 8); }
    if (sg_hooked(t + 0xD00, sg_codeB, sizeof sg_codeB, sg_wildB, sizeof sg_wildB, &to) != 14 || to != t + 0x200) pass = 0;
    t[0xD00 + 20] ^= 0xFF;                                                  // byte 20 is not a wildcard: other code
    if (sg_hooked(t + 0xD00, sg_codeB, sizeof sg_codeB, sg_wildB, sizeof sg_wildB, &to)) pass = 0;
    logf("game bug guard: search self-test %s (4 cases: found at other places, found twice, \"no slot\" without ret, hooked by another mod)",
         pass ? "passed" : "FAILED - the code search is not used");
    return pass;
}
static int sg_rel(unsigned char *at, const unsigned char *next, const void *target) {
    long long d = (const unsigned char *)target - next;
    if (d < -0x7FFFFFFFll || d > 0x7FFFFFFFll) return 0;
    int v = (int)d; memcpy(at, &v, 4);
    return 1;
}
static unsigned char *sg_alloc_near(void) {          // two pages within 2 GB of the game: code, then data
    unsigned char *b = g_base;
    IMAGE_NT_HEADERS64 *nt = (IMAGE_NT_HEADERS64 *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew);
    ULONG_PTR lo = (ULONG_PTR)b > 0x70000000u ? (ULONG_PTR)b - 0x70000000u : 0x10000u;
    for (ULONG_PTR a = ((ULONG_PTR)b & ~(ULONG_PTR)0xFFFF) - 0x10000; a > lo; a -= 0x10000) {
        void *p = VirtualAlloc((void *)a, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p) return (unsigned char *)p;
    }
    ULONG_PTR end = ((ULONG_PTR)b + nt->OptionalHeader.SizeOfImage + 0xFFFF) & ~(ULONG_PTR)0xFFFF;
    for (ULONG_PTR a = end; a < end + 0x70000000u; a += 0x10000) {
        void *p = VirtualAlloc((void *)a, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p) return (unsigned char *)p;
    }
    return NULL;
}
static int sg_jump(unsigned char *site, size_t n, unsigned char *stub) {   // site: jmp stub, the rest int3
    unsigned char j[16]; memset(j, 0xCC, sizeof j);
    j[0] = 0xE9;
    if (n > sizeof j || !sg_rel(j + 1, site + 5, stub)) return 0;
    DWORD old;
    if (!VirtualProtect(site, n, PAGE_EXECUTE_READWRITE, &old)) return 0;
    memcpy(site, j, n);
    VirtualProtect(site, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, n);
    return 1;
}
// 1b of sg_install: the 5.0.17 code, but another mod or add-on already put its jump at A's or B's start (see
// g_sgHookedFirst). Returns 1 if so, with the guard's state and log line written.
static int sg_hooked_first(const unsigned char *lo, const unsigned char *hi) {
    if (!readable(g_base + SG_A, sizeof sg_codeA) || !readable(g_base + SG_B, sizeof sg_codeB)
        || !readable(g_base + SG_A_FAULT - SG_A_FAULT_OFS, sizeof sg_codeAf)) return 0;
    const void *toA = NULL, *toB = NULL;
    int hA = sg_hooked(g_base + SG_A, sg_codeA, sizeof sg_codeA, sg_wildA, sizeof sg_wildA, &toA);
    int hB = sg_hooked(g_base + SG_B, sg_codeB, sizeof sg_codeB, sg_wildB, sizeof sg_wildB, &toB);
    int okA = hA ? sg_match(g_base + SG_A_FAULT - SG_A_FAULT_OFS, sg_codeAf, sizeof sg_codeAf, sg_wildAf, sizeof sg_wildAf)
                 : sg_check_a(g_base + SG_A, lo, hi) == g_base + SG_A_FAULT;
    int okB = hB || sg_check_b(g_base + SG_B, lo, hi);
    if ((hA || hB) && okA && okB) {
        char da[96] = "-", db[96] = "-";
        if (hA && readable(toA, 1)) sg_caller((void *)toA, da, sizeof da); else if (hA) snprintf(da, sizeof da, "%p", toA);
        if (hB && readable(toB, 1)) sg_caller((void *)toB, db, sizeof db); else if (hB) snprintf(db, sizeof db, "%p", toB);
        g_sgKnown = 1; g_sgHookedFirst = 1;
        g_sgA = SG_A; g_sgAF = SG_A_FAULT; g_sgB = SG_B; g_sgBF = SG_B + SG_B_FAULT_OFS;
        snprintf(g_sgStateBuf, sizeof g_sgStateBuf, "off (another mod or add-on had already changed the game's function%s: A jumps to %s, B jumps to %s)",
                 hA && hB ? "s" : "", da, db);
        g_sgState = g_sgStateBuf;
        logf("game bug guard: not installed - another mod or add-on changed the game's function%s before W3CrashFix loaded "
             "(A at witcher3.exe+0x%X jumps to %s, B at +0x%X jumps to %s). Patching over its change could break both, so "
             "the guard stays off; a crash at +0x%X or +0x%X is still recognised as this game bug",
             hA && hB ? "s" : "", g_sgA, da, g_sgB, db, g_sgAF, g_sgBF);
        return 1;
    }
    return 0;
}
// The two stubs, in the first page of m (A at 0, B at 64), with their counters in the second page (SgData). ca / cb:
// where a real slot goes on (in the game: right after the instructions the jump replaced). slotMax: the slot limit, 0 = off.
// Leaves the code page executable and read-only. Returns 0 if a counter is out of reach.
static int sg_make_stubs(unsigned char *m, void *ca, void *cb, unsigned slotMax) {
    SgData *d = (SgData *)(m + 0x1000);
    unsigned lim1 = slotMax ? slotMax + 1 : 0xFFFFFFFFu;
    unsigned char *sa = m, *sb = m + 64;
    // A bad slot is 0, or (5.0.17 only) above SG_SLOT_MAX: "cmp slot, limit+1 / jb" lets 1..limit through. With the
    // limit off the compare is against 0xFFFFFFFF, which only -1 reaches, and -1 has left before. No register is used
    // on the way back into the game; rax only on the skip path (as in 3.2.0).
    static const unsigned char stubA[] = {
        0x41,0x83,0xF8,0xFF,            //  0 cmp r8d,-1
        0x74,40,                        //  4 je 46 (the game's own "no slot": return)
        0x45,0x85,0xC0,                 //  6 test r8d,r8d
        0x74,9,                         //  9 je 20 (slot 0: skip)
        0x41,0x81,0xF8,0,0,0,0,         // 11 cmp r8d,limit+1        (the 4 bytes at 14)
        0x72,27,                        // 18 jb 47 (a real slot: back into the game)
        0x44,0x89,0x05,0,0,0,0,         // 20 mov [rip+slotA],r8d    the bad slot
        0x48,0x8B,0x04,0x24,            // 27 mov rax,[rsp]          the caller
        0x48,0x89,0x05,0,0,0,0,         // 31 mov [rip+lastA],rax
        0xF0,0xFF,0x05,0,0,0,0,         // 38 lock inc dword [rip+cntA]
        0xC3,                           // 45 ret                    skipped like "no slot"
        0xC3,                           // 46 ret
        0xFF,0x25,0,0,0,0 };            // 47 jmp [rip+0] -> witcher3.exe+SG_A_CONT (the 8 bytes at 53)
    static const unsigned char stubB[] = {
        0x45,0x8B,0xD0,                 //  0 mov r10d,r8d           (the two instructions the jump replaced)
        0x45,0x8B,0xD9,                 //  3 mov r11d,r9d
        0x83,0xFA,0xFF,                 //  6 cmp edx,-1
        0x74,37,                        //  9 je 48
        0x85,0xD2,                      // 11 test edx,edx
        0x74,8,                         // 13 je 23
        0x81,0xFA,0,0,0,0,              // 15 cmp edx,limit+1        (the 4 bytes at 17)
        0x72,26,                        // 21 jb 49
        0x89,0x15,0,0,0,0,              // 23 mov [rip+slotB],edx
        0x48,0x8B,0x04,0x24,            // 29 mov rax,[rsp]
        0x48,0x89,0x05,0,0,0,0,         // 33 mov [rip+lastB],rax
        0xF0,0xFF,0x05,0,0,0,0,         // 40 lock inc dword [rip+cntB]
        0xC3,                           // 47 ret
        0xC3,                           // 48 ret
        0xFF,0x25,0,0,0,0 };            // 49 jmp [rip+0] -> witcher3.exe+SG_B_CONT (the 8 bytes at 55; stub ends at 63)
    memcpy(sa, stubA, sizeof stubA);
    memcpy(sb, stubB, sizeof stubB);
    memcpy(sa + 14, &lim1, 4); memcpy(sb + 17, &lim1, 4);
    memcpy(sa + 53, &ca, 8); memcpy(sb + 55, &cb, 8);
    int ok = sg_rel(sa + 23, sa + 27, (void *)&d->slotA) && sg_rel(sa + 34, sa + 38, (void *)&d->lastA) && sg_rel(sa + 41, sa + 45, (void *)&d->cntA)
          && sg_rel(sb + 25, sb + 29, (void *)&d->slotB) && sg_rel(sb + 36, sb + 40, (void *)&d->lastB) && sg_rel(sb + 43, sb + 47, (void *)&d->cntB);
    DWORD old;
    ok = ok && VirtualProtect(m, 0x1000, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), m, 0x1000);
    return ok;
}
#ifdef W3_CRASHTEST
// Test builds (3.4.0, with the slot limit): the real stubs, run against a stand-in for the rest of the game's
// function, on slots -1, 0, 1, the limit, the limit + 1 and the reported slot, with the limit on and off. A real slot
// must go on into the "game", a bad one must be skipped, counted and recorded, and -1 must leave untouched, as in
// the game. Logged at every start of a test build; build.ps1 checks "stub test passed".
static volatile int g_sgtReached;
static void sg_t_cont(void) { g_sgtReached = 1; }
static void sg_stubtest(void) {
    static const unsigned slots[] = { 0xFFFFFFFFu, 0, 1, SG_SLOT_MAX, SG_SLOT_MAX + 1, 0x716026C0u };
    char fail[160] = "";
    for (int lim = 1; lim >= 0 && !fail[0]; lim--) {
        unsigned char *m = (unsigned char *)VirtualAlloc(NULL, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!m || !sg_make_stubs(m, (void *)sg_t_cont, (void *)sg_t_cont, lim ? SG_SLOT_MAX : 0)) { lstrcpyA(fail, "the stubs could not be made"); break; }
        SgData *d = (SgData *)(m + 0x1000);
        for (int fb = 0; fb < 2 && !fail[0]; fb++)
            for (size_t i = 0; i < sizeof slots / sizeof slots[0] && !fail[0]; i++) {
                unsigned s = slots[i];
                int bad = s == 0 || (lim && s > SG_SLOT_MAX), none = s == 0xFFFFFFFFu;
                LONG before = fb ? d->cntB : d->cntA;
                g_sgtReached = 0;
                if (!fb) ((void (*)(void *, int, int, void *))(void *)m)(NULL, 0, (int)s, NULL);
                else     ((void (*)(void *, int, int, int, int, void *))(void *)(m + 64))(NULL, (int)s, 0, 0, 0, NULL);
                LONG after = fb ? d->cntB : d->cntA, rec = fb ? d->slotB : d->slotA;
                int ok = none ? (!g_sgtReached && after == before)
                       : bad  ? (!g_sgtReached && after == before + 1 && (unsigned)rec == s)
                              : (g_sgtReached && after == before);
                if (!ok) snprintf(fail, sizeof fail, "function %c, slot %u, limit %s: %s", fb ? 'B' : 'A', s, lim ? "on" : "off",
                                  g_sgtReached ? "went on into the game" : after != before ? "was skipped" : "was neither skipped nor passed on");
            }
        VirtualFree(m, 0, MEM_RELEASE);
    }
    if (fail[0]) logf("game bug guard: stub test FAILED - %s", fail);
    else logf("game bug guard: stub test passed (A and B: slots -1, 0, 1, %u, %u and 1902126784, the slot limit on and off)", SG_SLOT_MAX, SG_SLOT_MAX + 1);
}
#endif
// ---------------------------------------------------------------- the game bug guard, part 2: functions C to L
// (3.7.0; Onno, 11 Dec 2026: "look into the crash inside the guarded function", then "add it, but first consider if
// there could be a D. and an E. etc."). Two players' crashes at +0x1EFB3FD (10 and 11 Dec) were
// not in A but in a sibling, C at +0x1EFB3D0: the game calls B and then C with the same slot (+0x1D33707 and
// +0x1D33745), the guard skips it in B, and C reads the bad slot's entry. One player's crash slot (worked out from r8)
// was exactly the last slot skipped in B; the other's was 0. A, B and C are methods of one object, and its method
// table (5.0.17: witcher3.exe+0x389EFA8) has ten more methods with the same weakness: a slot counted from 1, only
// checked for -1, then the entry at object + (0x1344 + slot) * 0x1C0 is used. The disassembly of the whole table found
// exactly these ten, so the family ends there (letters C to L, "z is ze end"). None of them is called directly from the
// game's code except E's jump into D, so the guard sits in the table: each entry points at a small stub, which for a
// bad slot (0, or above SG_SLOT_MAX) counts and records it, sets the slot to -1 and goes on into the game's own
// function. Every one of them returns at once on -1 (its own "no slot" way out, with its own return value), so the
// game itself decides what "no slot" means; the stub never calls itself, so it cannot loop. Only at the tested 5.0.17
// addresses, and only an entry that still points at the game's own function (another mod's hook is left alone).
typedef struct { volatile LONG cnt, slot; void *volatile last; } TgEnt;
typedef struct { char letter; unsigned short ofs; unsigned fn; unsigned char r8; } TgDef;
static const TgDef tg_defs[] = {                     // r8: the slot is in r8d, else in edx
    { 'C', 0x50, 0x1EFB3D0u, 0 }, { 'D', 0x38, 0x1EFB4D0u, 0 }, { 'E', 0x40, 0x1EFB680u, 0 }, { 'F', 0x30, 0x1EFB6A0u, 0 },
    { 'G', 0x70, 0x1EFB6E0u, 0 }, { 'H', 0x20, 0x1EFB840u, 0 }, { 'I', 0x58, 0x1EFB340u, 0 }, { 'J', 0x60, 0x1EFB290u, 0 },
    { 'K', 0x68, 0x1EFB150u, 0 }, { 'L', 0x90, 0x1EFAFE0u, 1 } };
// Own-code patterns (task 32, stage 2): each letter is found by its OWN byte pattern (own-code-identity),
// not by its place in the table. The 0x1C0 stride is FORCED (it is the marker of our kind of slot, not 0xA0's
// 0x280 list). The 0x1345 base is FREE (a layout number a rebuild may move). Branch/call displacements are free.
static const unsigned char tg_codeC[] = {
    0x45,0x8B,0xD9,0x8B,0xC2,0x45,0x8B,0xD0,0x83,0xFA,0xFF,0x74,0x7E,0x41,0x83,0xFA,
    0xFF,0x74,0x78,0x8B,0x54,0x24,0x30,0x85,0xD2,0x74,0x70,0x44,0x8D,0x40,0xFF,0x49,
    0x81,0xC0,0x45,0x13,0x00,0x00,0x4D,0x69,0xC0,0xC0,0x01,0x00,0x00 };
static const unsigned char tg_wildC[] = { 12, 18, 26, 34, 35, 36, 37 };
static const unsigned char tg_codeD[] = {
    0x83,0xFA,0xFF,0x0F,0x84,0x9F,0x01,0x00,0x00,0x57,0x48,0x83,0xEC,0x30,0x41,0x8B,
    0xF9,0x4C,0x8B,0xD1,0x41,0x83,0xF8,0xFF,0x0F,0x84,0x85,0x01,0x00,0x00,0xFF,0xCA,
    0x48,0x81,0xC2,0x45,0x13,0x00,0x00,0x48,0x69,0xD2,0xC0,0x01,0x00,0x00 };
static const unsigned char tg_wildD[] = { 5, 6, 7, 8, 26, 27, 28, 29, 35, 36, 37, 38 };
static const unsigned char tg_codeE[] = {
    0x83,0xFA,0xFF,0x74,0x13,0x41,0x83,0xF8,0xFF,0x74,0x0D,0x8B,0x44,0x24,0x40,0x89,
    0x44,0x24,0x30,0xE9,0x38,0xFE,0xFF,0xFF };
static const unsigned char tg_wildE[] = { 4, 10, 20, 21, 22, 23 };
static const unsigned char tg_codeF[] = {
    0x4C,0x8B,0xD1,0x83,0xFA,0xFF,0x74,0x25,0x41,0x83,0xF8,0xFF,0x74,0x1F,0xFF,0xCA,
    0x41,0x8B,0xC8,0x48,0x69,0xC2,0xC0,0x01,0x00,0x00 };
static const unsigned char tg_wildF[] = { 7, 13 };
static const unsigned char tg_codeG[] = {
    0x83,0xFA,0xFF,0x0F,0x84,0x47,0x01,0x00,0x00,0x48,0x89,0x6C,0x24,0x20,0x41,0x56,
    0x48,0x83,0xEC,0x30,0x48,0x89,0x5C,0x24,0x40,0x44,0x8D,0x42,0xFF,0x48,0x89,0x74,
    0x24,0x48,0x44,0x8B,0xF2,0x48,0x89,0x7C,0x24,0x50,0x33,0xF6,0x49,0x69,0xF8,0xC0,
    0x01,0x00,0x00 };
static const unsigned char tg_wildG[] = { 5, 6, 7, 8 };
static const unsigned char tg_codeH[] = {
    0x4C,0x89,0x44,0x24,0x18,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,
    0x48,0x83,0xEC,0x70,0x48,0x8D,0x6C,0x24,0x30,0x48,0x89,0x9D,0x80,0x00,0x00,0x00,
    0x4D,0x8B,0xE1,0x4D,0x8B,0xF8,0x48,0x8B,0xF1,0x83,0xFA,0xFF,0x0F,0x84,0xF5,0x02,
    0x00,0x00,0x40,0x32,0xFF,0x33,0xDB,0x41,0x83,0x79,0x0C,0x01,0x75,0x07,0x40,0xB7,
    0x01,0x41,0x89,0x59,0x0C,0x8D,0x4A,0xFF,0x48,0x81,0xC1,0x45,0x13,0x00,0x00,0x4C,
    0x69,0xF1,0xC0,0x01,0x00,0x00 };
static const unsigned char tg_wildH[] = { 46, 47, 48, 49, 61, 75, 76, 77, 78 };
static const unsigned char tg_codeI[] = {
    0x48,0x83,0xEC,0x28,0x41,0x8B,0xC1,0x83,0xFA,0xFF,0x74,0x6A,0x41,0x83,0xF8,0xFF,
    0x74,0x64,0x85,0xC0,0x74,0x60,0x44,0x8B,0x4C,0x24,0x58,0x45,0x85,0xC9,0x74,0x56,
    0xFF,0xCA,0x48,0x89,0x5C,0x24,0x20,0x48,0x81,0xC2,0x45,0x13,0x00,0x00,0x48,0x69,
    0xDA,0xC0,0x01,0x00,0x00 };
static const unsigned char tg_wildI[] = { 11, 17, 21, 31, 42, 43, 44, 45 };
static const unsigned char tg_codeJ[] = {
    0x48,0x83,0xEC,0x38,0x41,0x8B,0xC1,0x83,0xFA,0xFF,0x0F,0x84,0x8C,0x00,0x00,0x00,
    0x41,0x83,0xF8,0xFF,0x0F,0x84,0x82,0x00,0x00,0x00,0x85,0xC0,0x74,0x7E,0x44,0x8B,
    0x4C,0x24,0x68,0x45,0x85,0xC9,0x74,0x74,0xFF,0xCA,0x48,0x89,0x5C,0x24,0x30,0x48,
    0x81,0xC2,0x45,0x13,0x00,0x00,0x48,0x69,0xDA,0xC0,0x01,0x00,0x00 };
static const unsigned char tg_wildJ[] = { 12, 13, 14, 15, 22, 23, 24, 25, 29, 39, 50, 51, 52, 53 };
static const unsigned char tg_codeK[] = {
    0x83,0xFA,0xFF,0x0F,0x84,0x25,0x01,0x00,0x00,0x48,0x89,0x5C,0x24,0x20,0x57,0x48,
    0x83,0xEC,0x20,0x41,0x8B,0xD9,0x48,0x8B,0xF9,0x41,0x83,0xF8,0xFF,0x0F,0x84,0x01,
    0x01,0x00,0x00,0x8D,0x42,0xFF,0x4C,0x89,0x74,0x24,0x40,0x8B,0xC8,0x48,0x05,0x45,
    0x13,0x00,0x00,0x4C,0x69,0xF0,0xC0,0x01,0x00,0x00 };
static const unsigned char tg_wildK[] = { 5, 6, 7, 8, 31, 32, 33, 34, 47, 48, 49, 50 };
static const unsigned char tg_codeL[] = {
    0x41,0x83,0xF8,0xFF,0x0F,0x84,0xAC,0x00,0x00,0x00,0x53,0x48,0x81,0xEC,0xD0,0x00,
    0x00,0x00,0x48,0x8B,0xD9,0x83,0xFA,0xFF,0x0F,0x84,0x90,0x00,0x00,0x00,0xC4,0xC1,
    0x7C,0x10,0x01,0xC4,0xC1,0x78,0x10,0x49,0x20,0x8B,0xC2,0x41,0x8D,0x48,0xFF,0x48,
    0x81,0xC1,0x45,0x13,0x00,0x00,0x48,0x89,0xBC,0x24,0xE0,0x00,0x00,0x00,0x48,0xC7,
    0x44,0x24,0x60,0x00,0x00,0x00,0x00,0x48,0x8D,0x54,0x24,0x20,0xC5,0xFC,0x11,0x44,
    0x24,0x28,0x48,0x8D,0x3C,0x80,0x41,0x8B,0x41,0x30,0x89,0x44,0x24,0x58,0x41,0x8B,
    0x41,0x34,0x89,0x44,0x24,0x5C,0x48,0x69,0xC1,0xC0,0x01,0x00,0x00 };
static const unsigned char tg_wildL[] = { 6, 7, 8, 9, 26, 27, 28, 29, 50, 51, 52, 53 };
#define TG_N   (sizeof tg_defs / sizeof tg_defs[0])
#define TG_VT  0x389EFA8u                            // the method table (5.0.17); +0x48 is B, +0x88 is A
#define TG_C_FAULT 0x1EFB3FDu                        // where C's bad read crashes (both players' crashes)
#define TG_STUB 80                                   // bytes per stub
static TgEnt *g_tg;                                  // the stubs' counters, one per function (NULL: not installed)
static int g_tgOn[TG_N];                             // this entry points at its stub
static const unsigned char *g_tgFound[TG_N];         // where each letter's pattern was found (NULL: not found)
static int g_tgProven[TG_N];                         // each letter proven (searched: tg_presearch; 5.0.17: tg_install)
static void *g_tgTable;                              // the method table (5.0.17: g_base + TG_VT; searched: found); read by tg_install
static int g_tgTblCount;                             // how many tables were found (searched; 1 on 5.0.17); read by tg_install
static unsigned g_tgCFault;                          // C's crash spot on a searched version (RVA; 0: not proven / 5.0.17 uses TG_C_FAULT)
static const unsigned char *const tg_code[TG_N] = { tg_codeC, tg_codeD, tg_codeE, tg_codeF, tg_codeG, tg_codeH, tg_codeI, tg_codeJ, tg_codeK, tg_codeL };
static const unsigned char *const tg_wild[TG_N] = { tg_wildC, tg_wildD, tg_wildE, tg_wildF, tg_wildG, tg_wildH, tg_wildI, tg_wildJ, tg_wildK, tg_wildL };
static const size_t tg_len[TG_N] = { sizeof tg_codeC, sizeof tg_codeD, sizeof tg_codeE, sizeof tg_codeF, sizeof tg_codeG,
                                     sizeof tg_codeH, sizeof tg_codeI, sizeof tg_codeJ, sizeof tg_codeK, sizeof tg_codeL };
static const size_t tg_wild_len[TG_N] = { sizeof tg_wildC, sizeof tg_wildD, sizeof tg_wildE, sizeof tg_wildF, sizeof tg_wildG,
                                          sizeof tg_wildH, sizeof tg_wildI, sizeof tg_wildJ, sizeof tg_wildK, sizeof tg_wildL };
// Does the pattern for letter idx match at p? (p must be within [lo, hi) and readable)
static int tg_match_at(const unsigned char *p, const unsigned char *lo, const unsigned char *hi, size_t idx) {
    if (p < lo || p + tg_len[idx] > hi) return 0;
    if (!readable(p, tg_len[idx])) return 0;
    return sg_match(p, tg_code[idx], tg_len[idx], tg_wild[idx], tg_wild_len[idx]);
}
// Search [slo, shi) for each of the ten patterns, adding to counts[i] and found[i] (the caller initialises them).
// counts[i] = occurrences, found[i] = first match or NULL.
static void tg_search(const unsigned char *lo, const unsigned char *hi, const unsigned char *slo, const unsigned char *shi,
                      int *counts, const unsigned char **found) {
    for (const unsigned char *p = slo; p + 4 <= shi; p++) {
        for (size_t idx = 0; idx < TG_N; idx++) {
            if (p[0] != tg_code[idx][0] || p[1] != tg_code[idx][1] || p[2] != tg_code[idx][2] || p[3] != tg_code[idx][3]) continue;
            if (tg_match_at(p, lo, hi, idx)) { counts[idx]++; if (!found[idx]) found[idx] = p; }
        }
    }
}
// The readable pieces of the image: one per committed, non-guarded VirtualQuery region. The search (tg_find_table)
// and the proof (tg_prove) both read the table, so both go through tg_range_ok, which only reads memory that is
// committed and readable. The image is NOT assumed to be fully committed - another program or copy protection can
// make a page unreadable, and a crash fix may never be the cause of a crash (Claude, review-5 part A).
typedef struct { const unsigned char *s, *e; } TgPiece;
#define TG_PIECES 8192    // one entry per committed region; a real game image has far fewer, this is generous headroom
static TgPiece g_tgPieces[TG_PIECES];
static int g_tgNPieces = 0;
static int g_tgTruncated = 0;   // the build stopped at TG_PIECES: some regions are not in the list
static int g_tgMerged = 0;      // tg_range_ok merged the pieces once since the last build (so the hot loop does not re-merge)
// Build the readable pieces of [lo, hi): one VirtualQuery per region (a start and a size), not one question per
// 8-byte step (the old code asked per step, ~13.2M questions over the 0x6480000-byte image; the new code asks once
// per region). Only runs on a game version we did not test (and in the self-test), never on 5.0.17.
static void tg_build_pieces(const unsigned char *lo, const unsigned char *hi) {
    g_tgNPieces = 0;
    g_tgTruncated = 0;
    g_tgMerged = 0;                           // a fresh list: the next tg_range_ok merges it once
    const unsigned char *p = lo;
    while (p < hi && g_tgNPieces < TG_PIECES) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery(p, &mi, sizeof mi)) break;
        const unsigned char *rs = mi.BaseAddress, *re = (const unsigned char *)rs + mi.RegionSize;
        if (mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
            const unsigned char *s = rs < lo ? lo : rs, *e = re > hi ? hi : re;
            if (s < e) { g_tgPieces[g_tgNPieces].s = s; g_tgPieces[g_tgNPieces].e = e; g_tgNPieces++; }
        }
        if (re <= p) break;                     // no forward progress: stop (defensive)
        p = re;
    }
    if (p < hi) g_tgTruncated = 1;              // stopped at TG_PIECES before reaching hi: the list is incomplete
}
// Coalesce the pieces into sorted, non-overlapping, gap-free ranges (adjacent pieces merge, so the border of two
// readable pieces becomes one range - a table across that border still counts as readable). A gap (a region that is
// not readable) stays a gap and separates two ranges, so a table over a gap does NOT count as readable. O(N log N).
static void tg_merge_pieces(void) {
    g_tgMerged = 1;                          // coalesced (a single piece needs no merge): tg_range_ok need not merge again
    if (g_tgNPieces <= 1) return;
    for (int i = 1; i < g_tgNPieces; i++) {           // insertion sort (N is small)
        TgPiece k = g_tgPieces[i]; int j = i - 1;
        while (j >= 0 && g_tgPieces[j].s > k.s) { g_tgPieces[j + 1] = g_tgPieces[j]; j--; }
        g_tgPieces[j + 1] = k;
    }
    int m = 1;
    for (int i = 1; i < g_tgNPieces; i++) {
        if (g_tgPieces[i].s <= g_tgPieces[m - 1].e) {    // touches or overlaps: merge
            if (g_tgPieces[i].e > g_tgPieces[m - 1].e) g_tgPieces[m - 1].e = g_tgPieces[i].e;
        } else {
            g_tgPieces[m++] = g_tgPieces[i];
        }
    }
    g_tgNPieces = m;
}
// The last coalesced range whose start is at or before p (or 0 if none: p lies before the first range, in a gap).
static int tg_piece_at(const unsigned char *p) {
    int lo = 0, hi = g_tgNPieces;
    while (lo < hi) { int mid = (lo + hi) / 2; if (g_tgPieces[mid].s <= p) lo = mid + 1; else hi = mid; }
    return lo > 0 ? lo - 1 : 0;
}
// Ensure the current piece list is coalesced (adjacent pieces become one range), exactly once per list. A flag
// records whether the merge already ran since the last build, so the hot loops (the table search calls this every
// 8-byte step) do not re-run the O(N^2) merge (Claude, review-7 point 2: the merge must live where it cannot be
// forgotten, and it must run once, not per call). tg_build_pieces and every synthetic setup reset the flag, so the
// next question merges again.
static void tg_ensure_merged(void) { if (!g_tgMerged) tg_merge_pieces(); }
// Is [p, p+n) covered by one coalesced readable range? A table (0x90 bytes) may lie across the border of two
// readable pieces and is still readable (the pieces are merged, so the border is inside one range); a GAP is an
// unreadable region and separates two ranges, so it is not readable. Asking per section with one `readable` would
// lose a table in the latter case: a section can hold pieces with different protections (the same trap as searching
// after the jumps' VirtualProtect split the code region, Claude, review-4 point 3, review-5 part A). The merge is
// done HERE (via tg_ensure_merged), not by the callers, so a section split into adjacent pieces answers "readable"
// for the whole - a border is inside one range. Without it, adjacent pieces are two ranges and a pattern over the
// border fails, so the correction was a no-op exactly where it was needed (Claude, review-7 point 2).
static int tg_range_ok(const unsigned char *p, size_t n) {
    if (!g_tgNPieces) return readable(p, n);         // no pieces built yet (a self-test's raw buffer, or before tg_build_pieces): the plain readability
    tg_ensure_merged();                     // coalesce once (idempotent): the border of two pieces becomes one range
    int i = tg_piece_at(p);
    if (i >= g_tgNPieces) return 0;
    if (g_tgPieces[i].s > p) return 0;                // p lies in a gap before this range
    return (g_tgPieces[i].e >= p + n);
}
// Find the method table using the CURRENT readable pieces (g_tgPieces): A at table+0x88, B at table+0x48. Returns
// the first table and its count. The slot holds the function's address as a value, so the comparison is slot ==
// pointer (not the bytes at that address). The table can be in any section (in 5.0.17 it is in .rdata, not .text),
// so this scans the whole image. It only reads memory covered by readable pieces (tg_range_ok), so it never faults
// on an unreadable page, and it still finds a table that lies across the border of two readable pieces. The anchor
// is compared first (a plain read inside a readable piece); only a matching anchor gets the second slot compared.
// Split from tg_find_table so the self-test can inject a synthetic piece list (the border test). (Claude,
// review-4 point 2, review-5 part A.)
static void *tg_find_table_pieces(const unsigned char *a, const unsigned char *b, const unsigned char *lo, const unsigned char *hi, int *count) {
    void *first = NULL; *count = 0;
    for (const unsigned char *p = lo; p + 0x90 <= hi; p += 8) {
        if (!tg_range_ok(p, 0x90)) continue;          // not readable here (an unreadable page or a gap between pieces)
        void **vt = (void **)p;
        if (vt[0x88 / 8] != (void *)a) continue;      // the anchor first
        if (vt[0x48 / 8] != (void *)b) continue;
        (*count)++; if (!first) first = (void *)p;
    }
    return first;
}
// A pure search over the CURRENT readable pieces (g_tgPieces); it does NOT build a list. Who decides a list is
// new is the one that starts a new image (tg_presearch, tl_install, ol_install all build it before calling), NOT
// the searcher (Claude, review-8 point 2: "who should decide that a list is new: the function that searches, or
// the one that starts a new image?"). With NO list built (a self-test's raw buffer), tg_range_ok falls back to
// readable(), so the search still works there. A truncated piece list (longer than TG_PIECES regions) is NOT
// searched: it could miss a table it cannot read (Claude, review-7 point 5). The truncation check and its log
// live HERE (one place), so they are not duplicated in tg_presearch.
static void *tg_find_table(const unsigned char *a, const unsigned char *b, const unsigned char *lo, const unsigned char *hi, int *count) {
    if (g_tgTruncated) {
        logf("game bug guard: C to L: the readable piece list of the game image is longer than %d entries; the table search is not used (it could not read the whole image)", TG_PIECES);
        *count = 0; return NULL;
    }
    return tg_find_table_pieces(a, b, lo, hi, count);
}
// E's extra proof: its jmp (rel32 at bytes 20-23, the last 4 bytes of E) must target dAddr (D's found address).
// E has no stride of its own - it is short and delegates to D, so the only link that says "E and D are the right pair"
// is this jump. Checked like sg_check_a checks A's call target (Claude, the E fix).
static int tg_e_jmp_ok(const unsigned char *e, const unsigned char *dAddr, const unsigned char *lo, const unsigned char *hi) {
    if (e < lo || e + sizeof tg_codeE > hi || !readable(e + 20, 4)) return 0;
    int v; memcpy(&v, e + 20, 4);
    return (e + sizeof tg_codeE + v) == dAddr;
}
// The letter at index i (tg_defs order); the proofs name letters, not positions, so reordering tg_defs
// cannot attach a proof to the wrong letter (Claude, review-4 small).
static int tg_tgIdx(char letter) {
    for (size_t i = 0; i < TG_N; i++) if (tg_defs[i].letter == letter) return (int)i;
    return -1;
}
// Prove each letter: found exactly once, the table entry points at it, and (if the table is there twice) it
// proves NOTHING. E needs D found exactly once, and its jmp targets D.
// Returns 1 if letter idx is proven, 0 otherwise.
static int tg_prove(int idx, const unsigned char **found, const int *counts,
                    void **tbl, int tcnt, const unsigned char *lo, const unsigned char *hi) {
    if (tcnt != 1) return 0; // the table is found more than once: it is not proven to be THE table
    if (!found[idx] || counts[idx] != 1) return 0;
    if (!tbl || !readable((const unsigned char *)tbl, 0x98)) return 0;
    if (tbl[tg_defs[idx].ofs / 8] != (void *)found[idx]) return 0;
    {   // E's extra proof, by letter (Claude, review-4 small: letters, not positions)
        int iE = tg_tgIdx('E'), iD = tg_tgIdx('D');
        if (idx == iE) {
            if (iD < 0 || !found[iD] || counts[iD] != 1) return 0; // D must be found exactly once
            if (!tg_e_jmp_ok(found[idx], found[iD], lo, hi)) return 0;
        }
    }
    return 1;
}
// The C to L search, in ONE moment (the plan's "one pass"): each of the ten by its own code in the executable
// sections, then the table from A and B over the whole image, then the proofs. It reads the results into
// g_tgFound / g_tgProven / g_tgTable / g_tgTblCount / g_tgCFault; tg_install later reads those, logs, and
// patches the table (the log order is the same as before the search was moved).
// It runs in sg_install BEFORE A and B get their jumps, when the code is still untouched (the plan's "one pass").
// Reading the image again at a later moment is wrong: the search asks for the whole code section in one piece
// (readable(slo, shi-slo)), and the jump's VirtualProtect can split that region, so a later search would lose all
// ten (Claude, review-4 point 3). 5.0.17: not called (its path uses the tested addresses).
static void tg_presearch(void) {
    static int done = 0;
    if (!g_sgSearched || done) return;
    done = 1;
    int counts[TG_N]; const unsigned char *found[TG_N];
    for (size_t i = 0; i < TG_N; i++) { counts[i] = 0; found[i] = NULL; }
    IMAGE_NT_HEADERS64 *nt = (IMAGE_NT_HEADERS64 *)(g_base + ((IMAGE_DOS_HEADER *)g_base)->e_lfanew);
    const unsigned char *lo = g_base, *hi = g_base + nt->OptionalHeader.SizeOfImage;
    // The section check reads through the readable pieces, not one whole-section readable() (the same as the texture
    // and object list; Claude review-7 point 5: tg_presearch asked readable(slo, shi-slo), which loses a section split
    // into pieces). Build the pieces ONCE here, so tg_range_ok (this section check) and tg_find_table (the table
    // search, which used to build its own list) both see the same list. tg_range_ok also protects tg_search's direct
    // reads (it reads the pattern bytes without checking readability). A truncated list still runs the loop on the
    // pieces it has (harmless: it can only miss patterns); the authoritative "cannot read the whole image" decision
    // and its log live in tg_find_table (one place, so they are not duplicated here).
    tg_build_pieces(lo, hi);
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, s++) {
        if (!(s->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        const unsigned char *slo = g_base + s->VirtualAddress, *shi = slo + s->Misc.VirtualSize;
        if (!tg_range_ok(slo, shi - slo)) { logf("game bug guard: C to L: code section %d not readable, not searched", i); continue; }
        tg_search(lo, hi, slo, shi, counts, found);
    }
    for (size_t i = 0; i < TG_N; i++) g_tgFound[i] = found[i];
    int tcnt = 0; g_tgTable = tg_find_table((const unsigned char *)(g_base + g_sgA), (const unsigned char *)(g_base + g_sgB), lo, hi, &tcnt);
    g_tgTblCount = tcnt;
    for (size_t i = 0; i < TG_N; i++) g_tgProven[i] = g_tgTable && tg_prove((int)i, found, counts, g_tgTable, tcnt, lo, hi);
    // C's crash spot, only when C is proven (it is the read right after C's code; offset = sizeof tg_codeC)
    g_tgCFault = g_tgProven[0] && found[0] ? (unsigned)((found[0] + sizeof tg_codeC) - g_base) : 0;
}
// The self-test's synthetic readable pieces: two pieces [lo, mid) and [mid, hi) (a border at mid), or the same with
// a gap [g0, g1) where mid is replaced. It leaves the list UNMERGED (g_tgMerged = 0) so the next tg_range_ok runs the
// merge and coalesces adjacent pieces into one range (that is exactly what the border test is checking); a gap (two
// non-adjacent pieces) stays two ranges. The self-test cannot really make a buffer unreadable - what is under test is
// what tg_range_ok SEES, the piece list (Claude, review-7 point 5: "the self-tests call the proofs with a made-up
// buffer"). It resets g_tgTruncated and g_tgMerged so a case can never leak into the next.
static void tg_inject_pieces(const unsigned char *lo, const unsigned char *hi, const unsigned char *mid,
                             const unsigned char *g0) {
    g_tgNPieces = 2;
    g_tgPieces[0].s = lo; g_tgPieces[0].e = mid;
    g_tgPieces[1].s = g0 ? g0 : mid; g_tgPieces[1].e = hi;
    g_tgTruncated = 0;
    g_tgMerged = 0;                                    // let tg_range_ok run the merge (coalesce adjacent pieces)
}
// Reset counts/found, search [lo, hi) for the ten patterns, and find the table (a at +0x88, b at +0x48).
// Returns the first table (NULL if none); *tc gets the table count. The self-test below re-uses it per case,
// so one case can never leak into the next.
static void *tg_reset_find(const unsigned char *lo, const unsigned char *hi, const unsigned char *a, const unsigned char *b,
                           int *counts, const unsigned char **found, int *tc) {
    for (size_t i = 0; i < TG_N; i++) { counts[i] = 0; found[i] = NULL; }
    tg_search(lo, hi, lo, hi, counts, found);
    int n; void *tb = tg_find_table(a, b, lo, hi, &n);
    if (tc) *tc = n;
    return tb;
}
// The C to L search self-test: a made-up image with the ten functions at known places and a made-up table.
// Cases: good (all proven), a letter there twice, a table there twice, an entry that points at another function,
// and E with the wrong jump (it must target D). Each case resets the image to the clean state, applies only its own
// change, re-searches, and checks the answer - so one case can never leak into the next.
// If the self-test fails, the search is not used (the guard stays off).
static int tg_selftest(void) {
    static _Alignas(8) unsigned char t[0x10000];   // _Alignas(8): the table steps of 8 count from t, so the
                                                   // 8-byte slot reads (vt[0x48/8], vt[0x88/8]) stay aligned (Claude, review-5 part A)
    const unsigned char *lo = t, *hi = t + sizeof t;
    int pass = 1;
    // Build the readable pieces (a global) for this synthetic image, like the real tg_presearch / tl_install /
    // ol_install do before they search: with a list, tg_range_ok is a cheap merged-range check, so tg_find_table's
    // 8-byte table steps (8192 per search, several searches, at EVERY start, also on 5.0.17) do not fall back to
    // readable() -> one VirtualQuery per step (Claude, review-9 point 2: "the self-test asks Windows very often").
    // The one that starts a new image decides the list, not the searcher (Claude, review-8 point 2: the one that
    // starts a new image) - that is why THIS function builds it, and why the search (tg_find_table) stays pure.
    // Case 3b still injects its own synthetic 2-piece list (a border and a gap) on top of it, and the start is
    // built again after case 3b so the next case does not read through 3b's gap list.
    tg_build_pieces(lo, hi);
    // Clean state: the ten functions (0x100 apart, C at 0x100 ... L at 0xA00), E's jmp targets D, and one table
    // at 0x4000 (the ten at their offsets, fake A and B as values at +0x88/+0x48). Everything else is 0xCC, which
    // matches no pattern (none of the ten starts with 0xCC) and forms no table.
    const unsigned char *fakeA = t + 0x9000, *fakeB = t + 0x9100;   // just pointer values the table slots hold
    void **vt = (void **)(t + 0x4000);
    memset(t, 0xCC, sizeof t);
    for (size_t i = 0; i < TG_N; i++) memcpy(t + 0x100 * (i + 1), tg_code[i], tg_len[i]);
    {   // E (at 0x300) ends with jmp D (at 0x200): rel32 at the last 4 bytes of E
        int ej = (int)((t + 0x200) - (t + 0x300 + sizeof tg_codeE));
        memcpy(t + 0x300 + 20, &ej, 4);
    }
    memset(vt, 0, 0xA0);
    for (size_t i = 0; i < TG_N; i++) vt[tg_defs[i].ofs / 8] = (void *)(t + 0x100 * (i + 1));
    vt[0x88 / 8] = (void *)fakeA;
    vt[0x48 / 8] = (void *)fakeB;
    int counts[TG_N]; const unsigned char *found[TG_N];
    // Case 1: good - each letter found once, the table once, and all ten are proven
    int tc = 0; void *tbl = tg_reset_find(lo, hi, fakeA, fakeB, counts, found, &tc);
    if (tc != 1 || tbl != vt) pass = 0;
    for (size_t i = 0; i < TG_N; i++) { if (counts[i] != 1) pass = 0; if (!tg_prove((int)i, found, counts, (void **)tbl, tc, lo, hi)) pass = 0; }
    // Case 2: C is there twice (a second copy at 0x3000) -> C is not proven, but D is
    memcpy(t + 0x3000, tg_codeC, sizeof tg_codeC);
    tg_reset_find(lo, hi, fakeA, fakeB, counts, found, NULL);
    if (counts[0] != 2) pass = 0;
    if (tg_prove(0, found, counts, (void **)vt, 1, lo, hi)) pass = 0;      // C not proven (found twice)
    if (tg_prove(1, found, counts, (void **)vt, 1, lo, hi) != 1) pass = 0; // D still proven
    memset(t + 0x3000, 0xCC, sizeof tg_codeC);
    // Case 3: a second table (at 0x6000) -> two tables: NOTHING is proven (the table is not found exactly once,
    // so it is not proven to be THE table; the checker and the mod agree - Claude, review-4 point 1)
    void **vt2 = (void **)(t + 0x6000);
    memcpy(vt2, vt, 0xA0);
    {
        int tc2 = 0; void *tb2 = tg_find_table(fakeA, fakeB, lo, hi, &tc2);
        if (tc2 != 2 || tb2 != vt) pass = 0;                          // two tables, the first is ours
        if (tg_prove(0, found, counts, (void **)vt, tc2, lo, hi) != 0) pass = 0; // the table is there twice: C not proven
        if (tg_prove(1, found, counts, (void **)vt, tc2, lo, hi) != 0) pass = 0; // ...nor D
    }
    memset(t + 0x6000, 0xCC, 0xA0);
    // Case 3b: a table that lies ACROSS the border of two readable pieces is still found, but a GAP (an unreadable
    // region) inside it is not (Claude, review-5 part A: "a table may lie across the border of two readable pieces.
    // Is it still found?"). The self-test injects a synthetic piece list (tg_inject_pieces resets the merge flag, so
    // the next tg_range_ok runs the merge and coalesces the border), so it tests the border/gap logic of tg_range_ok
    // directly (the real buffer is of course readable; what is under test is what tg_range_ok sees).
    {
        tg_inject_pieces(lo, hi, lo + 0x4040, NULL);          // two pieces, border inside the table (0x4000..0x4090)
        int tbc = 0; void *tbb = tg_find_table_pieces(fakeA, fakeB, lo, hi, &tbc);
        if (tbc != 1 || tbb != vt) pass = 0;               // the border did NOT hide the table
        tg_inject_pieces(lo, hi, lo + 0x4040, lo + 0x4060);  // a 0x20 gap at 0x4040..0x4060, inside the table
        int tgc = 0; void *tgg = tg_find_table_pieces(fakeA, fakeB, lo, hi, &tgc);
        if (tgc != 0 || tgg != NULL) pass = 0;             // a gap (an unreadable region) must NOT count as readable
    }
    // Case 3b left its synthetic 2-piece list (a border, then a gap) in the global; the next case that searches
    // (case 6, "D twice") must NOT read through it (it would not find the table and pass would go to 0). The one
    // that starts a new image decides the list is new, not the searcher (Claude, review-8 point 2), so BUILD it
    // again here for this (unsplit) image - with the list, tg_range_ok is a merged-range check and case 6 sees the
    // whole buffer as readable (Claude, review-9 point 2: build, do not make the list empty).
    tg_build_pieces(lo, hi);
    // Case 4: an entry points at another function -> that letter is not proven, alone
    vt[0x20 / 8] = (void *)(t + 0x5000);   // H's slot (offset 0x20) points at a foreign place
    tg_reset_find(lo, hi, fakeA, fakeB, counts, found, NULL);
    if (tg_prove(5, found, counts, (void **)vt, 1, lo, hi)) pass = 0;      // H not proven (entry points elsewhere)
    if (tg_prove(1, found, counts, (void **)vt, 1, lo, hi) != 1) pass = 0; // D still proven
    vt[0x20 / 8] = (void *)(t + 0x600);   // restore (H's own function)
    // Case 5: E's jump does NOT target D -> E is not proven, but D is
    {
        int ej2 = (int)((t + 0x3000) - (t + 0x300 + sizeof tg_codeE));   // point E at some other place
        memcpy(t + 0x300 + 20, &ej2, 4);
        tg_reset_find(lo, hi, fakeA, fakeB, counts, found, NULL);
        if (tg_prove(2, found, counts, (void **)vt, 1, lo, hi)) pass = 0;   // E not proven (wrong jump)
        if (tg_prove(1, found, counts, (void **)vt, 1, lo, hi) != 1) pass = 0; // D still proven
        int ej3 = (int)((t + 0x200) - (t + 0x300 + sizeof tg_codeE));     // restore: E jumps at D again
        memcpy(t + 0x300 + 20, &ej3, 4);
    }
    // Case 6: D is there twice (a second copy at 0x3000) -> D and E are off, C stays on (Claude, review-4 self-test)
    memcpy(t + 0x3000, tg_codeD, sizeof tg_codeD);
    {
        int tc6 = 1; void *tb6 = tg_find_table(fakeA, fakeB, lo, hi, &tc6);   // still the one table (D twice is not a table)
        tg_reset_find(lo, hi, fakeA, fakeB, counts, found, NULL);
        if (tc6 != 1 || tb6 != vt) pass = 0;
        if (tg_prove(1, found, counts, (void **)vt, tc6, lo, hi) != 0) pass = 0; // D not proven (found twice)
        if (tg_prove(2, found, counts, (void **)vt, tc6, lo, hi) != 0) pass = 0; // E not proven (it needs D found exactly once)
        if (tg_prove(0, found, counts, (void **)vt, tc6, lo, hi) != 1) pass = 0; // C stays proven (found once)
    }
    memset(t + 0x3000, 0xCC, sizeof tg_codeD);
    logf("game bug guard: C to L search self-test %s (7 cases: good, letter twice, table twice, table across a border, entry wrong, E wrong jump, D twice)",
         pass ? "passed" : "FAILED - the C to L search is not used");
    return pass;
}
// One stub at s for the game's function fn, its counters at e. Returns 0 if a counter is out of reach.
static int tg_make_stub(unsigned char *s, const void *fn, TgEnt *e, int r8, unsigned slotMax) {
    unsigned lim1 = slotMax ? slotMax + 1 : 0xFFFFFFFFu;
    static const unsigned char sEdx[] = {
        0x83,0xFA,0xFF,                 //  0 cmp edx,-1
        0x74,41,                        //  3 je 46 (the game's own "no slot")
        0x85,0xD2,                      //  5 test edx,edx
        0x74,8,                         //  7 je 17 (slot 0: bad)
        0x81,0xFA,0,0,0,0,              //  9 cmp edx,limit+1        (the 4 bytes at 11)
        0x72,29,                        // 15 jb 46 (a real slot)
        0x89,0x15,0,0,0,0,              // 17 mov [rip+slot],edx     the bad slot
        0x48,0x8B,0x04,0x24,            // 23 mov rax,[rsp]          the caller
        0x48,0x89,0x05,0,0,0,0,         // 27 mov [rip+last],rax
        0xF0,0xFF,0x05,0,0,0,0,         // 34 lock inc dword [rip+cnt]
        0xBA,0xFF,0xFF,0xFF,0xFF,       // 41 mov edx,-1             "no slot": the game's function returns at once
        0xFF,0x25,0,0,0,0 };            // 46 jmp [rip+0] -> the game's function (the 8 bytes at 52)
    static const unsigned char sR8[] = {
        0x41,0x83,0xF8,0xFF,            //  0 cmp r8d,-1
        0x74,45,                        //  4 je 51
        0x45,0x85,0xC0,                 //  6 test r8d,r8d
        0x74,9,                         //  9 je 20
        0x41,0x81,0xF8,0,0,0,0,         // 11 cmp r8d,limit+1        (the 4 bytes at 14)
        0x72,31,                        // 18 jb 51
        0x44,0x89,0x05,0,0,0,0,         // 20 mov [rip+slot],r8d
        0x48,0x8B,0x04,0x24,            // 27 mov rax,[rsp]
        0x48,0x89,0x05,0,0,0,0,         // 31 mov [rip+last],rax
        0xF0,0xFF,0x05,0,0,0,0,         // 38 lock inc dword [rip+cnt]
        0x41,0xB8,0xFF,0xFF,0xFF,0xFF,  // 45 mov r8d,-1
        0xFF,0x25,0,0,0,0 };            // 51 jmp [rip+0] (the 8 bytes at 57; stub ends at 65)
    if (r8) {
        memcpy(s, sR8, sizeof sR8); memcpy(s + 14, &lim1, 4); memcpy(s + 57, &fn, 8);
        return sg_rel(s + 23, s + 27, (void *)&e->slot) && sg_rel(s + 34, s + 38, (void *)&e->last) && sg_rel(s + 41, s + 45, (void *)&e->cnt);
    }
    memcpy(s, sEdx, sizeof sEdx); memcpy(s + 11, &lim1, 4); memcpy(s + 52, &fn, 8);
    return sg_rel(s + 19, s + 23, (void *)&e->slot) && sg_rel(s + 30, s + 34, (void *)&e->last) && sg_rel(s + 37, s + 41, (void *)&e->cnt);
}
// All stubs in the first page of m, their counters in the second; fns: where each goes on. Leaves the code page
// executable and read-only.
static int tg_make_stubs(unsigned char *m, void *const *fns, unsigned slotMax) {
    TgEnt *e = (TgEnt *)(m + 0x1000);
    int ok = 1;
    for (size_t i = 0; i < TG_N && ok; i++) ok = tg_make_stub(m + i * TG_STUB, fns[i], &e[i], tg_defs[i].r8, slotMax);
    DWORD old;
    ok = ok && VirtualProtect(m, 0x1000, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), m, 0x1000);
    return ok;
}
#ifdef W3_CRASHTEST
// Test builds: every stub, run against a stand-in that records the slot it got, on slots -1, 0, 1, the limit, the
// limit + 1 and the slot of one player's crash, with the limit on and off. A real slot and -1 must reach the stand-in unchanged and
// uncounted; a bad one must reach it as -1, counted and recorded. build.ps1 checks "table stub test passed".
static volatile int g_tgtEdx, g_tgtR8, g_tgtCalls;
static void tg_t_fn(void *o, int edx, int r8) { (void)o; g_tgtEdx = edx; g_tgtR8 = r8; g_tgtCalls++; }
static void tg_stubtest(void) {
    static const unsigned slots[] = { 0xFFFFFFFFu, 0, 1, SG_SLOT_MAX, SG_SLOT_MAX + 1, 561156432u };
    void *fns[TG_N];
    for (size_t i = 0; i < TG_N; i++) fns[i] = (void *)tg_t_fn;
    char fail[240] = "";
    for (int lim = 1; lim >= 0 && !fail[0]; lim--) {
        unsigned char *m = (unsigned char *)VirtualAlloc(NULL, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!m || !tg_make_stubs(m, fns, lim ? SG_SLOT_MAX : 0)) { lstrcpyA(fail, "the stubs could not be made"); break; }
        TgEnt *e = (TgEnt *)(m + 0x1000);
        for (size_t f = 0; f < TG_N && !fail[0]; f++)
            for (size_t i = 0; i < sizeof slots / sizeof slots[0] && !fail[0]; i++) {
                unsigned s = slots[i];
                int bad = s != 0xFFFFFFFFu && (s == 0 || (lim && s > SG_SLOT_MAX));   // -1 is the game's own "no slot": it passes
                LONG before = e[f].cnt, calls = g_tgtCalls;
                int other = 0x1234;                      // the other argument register must pass unchanged
                if (tg_defs[f].r8) ((void (*)(void *, int, int))(void *)(m + f * TG_STUB))(NULL, other, (int)s);
                else               ((void (*)(void *, int, int))(void *)(m + f * TG_STUB))(NULL, (int)s, other);
                unsigned got = (unsigned)(tg_defs[f].r8 ? g_tgtR8 : g_tgtEdx), kept = (unsigned)(tg_defs[f].r8 ? g_tgtEdx : g_tgtR8);
                int ok = g_tgtCalls == calls + 1 && kept == (unsigned)other
                         && (bad ? (got == 0xFFFFFFFFu && e[f].cnt == before + 1 && (unsigned)e[f].slot == s)
                                 : (got == s && e[f].cnt == before));
                if (!ok) snprintf(fail, sizeof fail, "function %c, slot %u, limit %s: the game's function got slot %u, counted %ld, called %d time(s), other register 0x%X",
                                  tg_defs[f].letter, s, lim ? "on" : "off", got, (long)(e[f].cnt - before), (int)(g_tgtCalls - calls), kept);
            }
        VirtualFree(m, 0, MEM_RELEASE);
    }
    if (fail[0]) logf("game bug guard: table stub test FAILED - %s", fail);
    else logf("game bug guard: table stub test passed (C to L: slots -1, 0, 1, %u, %u and 561156432, the slot limit on and off)", SG_SLOT_MAX, SG_SLOT_MAX + 1);
}
#endif
// Called by sg_install once A and B are found (5.0.17, or by the code search on another version).
// On 5.0.17 the addresses and the log lines are exactly as before, and no search happens. On a version found by the
// code search, each of the ten is found by its OWN code (own-code-identity), the table is found from A and B, and each
// entry is patched only if it points at its own letter's function (E only if D is found and E's jump targets D); the
// slot limit is off there (the layout is not the tested one).
static void tg_install(void) {
    int tcnt; void **vt; int proven[TG_N];
    if (!g_sgSearched) {
        vt = (void **)(g_base + TG_VT);
        tcnt = 1;                                  // 5.0.17: the table is at its tested address, taken as the one table
        g_tgTable = vt;
        if (!readable((const unsigned char *)vt, 0x98) || vt[0x48 / 8] != (void *)(g_base + SG_B) || vt[0x88 / 8] != (void *)(g_base + SG_A)) {
            logf("game bug guard: functions C to L not guarded - the game's method table is not where 5.0.17 has it");
            return;
        }
        for (size_t i = 0; i < TG_N; i++) { g_tgFound[i] = g_base + tg_defs[i].fn; proven[i] = 1; }
    } else {
        // Another game version: the search already ran in tg_presearch (in sg_install, BEFORE A and B get their
        // jumps, while the code is still untouched - the plan's "one pass"; a later search would risk the jump's
        // VirtualProtect having split the code section readable(slo, shi-slo) asks about, so the ten would be lost.
        // Claude, review-4 point 3.) Here we only read those results, log, and patch the table.
        vt = (void *)g_tgTable;
        tcnt = g_tgTblCount;
        for (size_t i = 0; i < TG_N; i++) proven[i] = g_tgProven[i];
        char prov[16] = "", fnd[16] = "", notf[16] = "";
        size_t np = 0, nf = 0, nn = 0;
        for (size_t i = 0; i < TG_N; i++) {
            if (!g_tgFound[i]) notf[nn++] = tg_defs[i].letter;
            else if (proven[i]) prov[np++] = tg_defs[i].letter;
            else fnd[nf++] = tg_defs[i].letter;
        }
        if (vt)
            logf("game bug guard: C to L on another game version, table at witcher3.exe+0x%X: proven (on): %s; found but not proven (off): %s; not found (off): %s",
                 (unsigned)((unsigned char *)vt - g_base), np ? prov : "-", nf ? fnd : "-", nn ? notf : "-");
        else
            logf("game bug guard: C to L on another game version, the method table was not found (A at witcher3.exe+0x%X, B at +0x%X): proven (on): %s; found but not proven (off): %s; not found (off): %s",
                 g_sgA, g_sgB, np ? prov : "-", nf ? fnd : "-", nn ? notf : "-");
        if (vt && tcnt != 1) logf("game bug guard: C to L: the method table was found %d times, so none of the ten is proven", tcnt);
        int nProven = 0;
        for (size_t i = 0; i < TG_N; i++) if (proven[i]) nProven++;
        if (!nProven) { logf("game bug guard: C to L not guarded - no function could be proven on this game version"); return; }
    }
    void *fns[TG_N];
    for (size_t i = 0; i < TG_N; i++) fns[i] = (void *)g_tgFound[i];
    unsigned slotMax = g_sgSearched ? 0 : SG_SLOT_MAX;     // the limit is off on a version found by the search
    unsigned char *m = sg_alloc_near();
    if (!m || !tg_make_stubs(m, fns, slotMax)) { logf("game bug guard: functions C to L not guarded - the stubs could not be made"); return; }
    g_tg = (TgEnt *)(m + 0x1000);
    DWORD old;
    if (!VirtualProtect(vt, 0x98, PAGE_READWRITE, &old)) {
        logf("game bug guard: functions C to L not guarded - the method table could not be made writable (error %lu)", GetLastError());
        g_tg = NULL; return;
    }
    char on[16] = "", other[16] = ""; size_t no = 0, nx = 0;
    for (size_t i = 0; i < TG_N; i++) {
        void *volatile *slot = &vt[tg_defs[i].ofs / 8];
        if (proven[i] && *slot == fns[i]) { InterlockedExchangePointer((void *volatile *)slot, m + i * TG_STUB); g_tgOn[i] = 1; on[no++] = tg_defs[i].letter; }
        else other[nx++] = tg_defs[i].letter;               // not proven, or another mod changed this entry first: left alone
    }
    VirtualProtect(vt, 0x98, old, &old);
    if (!g_sgSearched)
        logf("game bug guard: also on for %zu more functions of the same game object (%s), in its method table at witcher3.exe+0x%X "
             "(stubs at %p): a bad slot there is turned into the game's own \"no slot\"; each one is logged%s%s",
             no, on, TG_VT, (void *)m, nx ? ". Left alone, another mod or add-on changed them first: " : "", other);
    else
        logf("game bug guard: C to L on %zu function(s) of the same game object (%s), in its method table at witcher3.exe+0x%X "
             "(stubs at %p): a bad slot there is turned into the game's own \"no slot\" (the slot limit is off on this game version); each one is logged%s%s",
             no, on, (unsigned)((unsigned char *)vt - g_base), (void *)m, nx ? ". Left alone (not proven, or another mod or add-on changed them first): " : "", other);
}
static void sg_install(int wanted) {
    if (!g_base) { g_sgState = "not this program"; return; }
    int selftest = sg_selftest();
    int tgSelftest = tg_selftest();   // the C to L search self-test (a made-up image); the search is not used when it fails
#ifdef W3_CRASHTEST
    sg_stubtest();
    tg_stubtest();
#endif
    IMAGE_NT_HEADERS64 *nt = (IMAGE_NT_HEADERS64 *)(g_base + ((IMAGE_DOS_HEADER *)g_base)->e_lfanew);
    const unsigned char *lo = g_base, *hi = g_base + nt->OptionalHeader.SizeOfImage;
    const unsigned char *a = NULL, *af = NULL, *b = NULL;
    int nA = 0, nB = 0;
    // 1. The tested addresses of game 5.0.17 (patch 5.02)
    if (readable(g_base + SG_A, sizeof sg_codeA) && readable(g_base + SG_B, sizeof sg_codeB)
        && (af = sg_check_a(g_base + SG_A, lo, hi)) != NULL && af == g_base + SG_A_FAULT && sg_check_b(g_base + SG_B, lo, hi)) {
        a = g_base + SG_A; b = g_base + SG_B; nA = nB = 1;
    } else if (sg_hooked_first(lo, hi)) {
        return;                                       // 1b. another mod got there first: off, but the crash spots are known
    } else if (selftest) {
        // 2. Another game version: search the executable sections
        af = NULL;
        IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
        for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, s++) {
            if (!(s->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            const unsigned char *slo = g_base + s->VirtualAddress, *shi = slo + s->Misc.VirtualSize;
            if (!readable(slo, shi - slo)) { logf("game bug guard: code section %d not readable, not searched", i); continue; }
            sg_search(lo, hi, slo, shi, &nA, &a, &af, &nB, &b);
        }
        g_sgSearched = 1;
    }
    g_sgKnown = nA == 1 && nB == 1;
    if (!g_sgKnown) {
        g_sgState = "off (the game's two functions were not found)";
        if (selftest)
            logf("game bug guard: not installed - the game's two functions were not found by the code search (function A %d times, B %d times; it needs each exactly once): this game version's code differs, maybe the bug is fixed in it", nA, nB);
        else
            logf("game bug guard: not installed - the game's code is not that of 5.0.17 (patch 5.02), and the code search is not used (its self-test failed)");
        return;
    }
    g_sgA = (unsigned)(a - g_base); g_sgAF = (unsigned)(af - g_base);
    g_sgB = (unsigned)(b - g_base); g_sgBF = g_sgB + SG_B_FAULT_OFS;
    if (g_sgSearched)
        logf("game bug guard: the game's two functions are not at their 5.0.17 addresses; the code search found them at witcher3.exe+0x%X and +0x%X (crash spots +0x%X and +0x%X) - a game version the guard was not tested on",
             g_sgA, g_sgB, g_sgAF, g_sgBF);
    if (!wanted) { g_sgState = "off (GameBugGuard=0)"; logf("game bug guard: off (GameBugGuard=0 in W3CrashFix.ini) - the game's code is not touched"); return; }
    unsigned char *m = sg_alloc_near();
    if (!m) { g_sgState = "off (no memory near the game)"; logf("game bug guard: not installed - no memory within 2 GB of the game"); return; }
    g_sgSlotMax = g_sgSearched ? 0 : SG_SLOT_MAX;
    if (g_sgSearched) tg_presearch();   // the C to L search, while the code is still untouched (before A and B get their jumps)
    SgData *d = (SgData *)(m + 0x1000);
    int ok = sg_make_stubs(m, g_base + g_sgA + 10, g_base + g_sgB + 11, g_sgSlotMax);   // after the replaced instructions (5.0.17: SG_A_CONT, SG_B_CONT)
    unsigned char *sa = m, *sb = m + 64;
    g_sg = d;
    if (ok) ok = sg_jump(g_base + g_sgA, 10, sa);
    if (ok) ok = sg_jump(g_base + g_sgB, 11, sb);      // if A was patched and B not, A still works on its own
    g_sgOn = ok;
    if (ok) { memcpy(g_sgJmpA, g_base + g_sgA, sizeof g_sgJmpA); memcpy(g_sgJmpB, g_base + g_sgB, sizeof g_sgJmpB); g_sgStub = m; }
    g_sgState = ok ? (g_sgSearched ? "on (found by the code search, untested game version)" : "on") : "off (patching failed)";
    DWORD err = GetLastError();
    if (ok && g_sgSlotMax)
        logf("game bug guard: on - slot 0, and (experimental) any slot above %u, in the game's functions at witcher3.exe+0x%X and +0x%X is skipped like \"no slot\" (stubs at %p); each skip is logged",
             g_sgSlotMax, g_sgA, g_sgB, (void *)m);
    else
        logf(ok ? "game bug guard: on - slot 0 in the game's functions at witcher3.exe+0x%X and +0x%X is skipped like \"no slot\" (stubs at %p; the experimental slot limit is off on this game version); each skip is logged"
                : "game bug guard: could not be installed (functions at witcher3.exe+0x%X and +0x%X, memory at %p, error %lu)",
             g_sgA, g_sgB, (void *)m, err);
    if (ok) {
        if (!g_sgSearched) tg_install();
        else if (tgSelftest) tg_install();
        else logf("game bug guard: C to L not searched on this game version - the C to L search self-test failed");
    }
}
static void sg_caller(void *a, char *out, size_t n) {
    HMODULE h = NULL; wchar_t w[MAX_PATH]; char name[64] = "?";
    if (a && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)a, &h)
        && GetModuleFileNameW(h, w, MAX_PATH)) {
        wchar_t *s = wcsrchr(w, L'\\');
        WideCharToMultiByte(CP_UTF8, 0, s ? s + 1 : w, -1, name, sizeof name, NULL, NULL);
        snprintf(out, n, "%s+0x%llX", name, (unsigned long long)((unsigned char *)a - (unsigned char *)h));
    } else snprintf(out, n, "%p", a);
}
// ---------------------------------------------------------------- texture list guard (3.5.0, EXPERIMENTAL; Onno, 6 Dec 2026: "Yes, write it")
// Found in two crash dumps of one player with more than 270 mods (crashes at 5.0.17 +0x1C9C7AC and +0x1C9BC99, 12 minutes
// apart). The game keeps a list of textures with room for exactly 8,192 (object+0x20, 0x28 bytes each, up to +0x50020).
// Its add function (+0x1C9AD90) reuses a free place if there is one, else it adds a place at the end, and it never checks
// whether the list is full. Place 8,193 lies on top of the list's own data behind it, and the game crashes soon after.
// The guard sits where a place is added at the end (+0x1C9AE00, under the list's lock). With 8,192 places in use it goes
// to the function's own exit (+0x1C9AE45), which releases the lock, and makes it return 0: the game's own "not added"
// answer, which its three callers store as "not in the list". Else the two replaced instructions run as before.
// Seen in the game (7 Dec 2026, test limit 4,500): trees and bushes stay black, no crash. Only on the tested 5.0.17 code (no
// code search). Same setting as the game bug guard: GameBugGuard=0 leaves the game untouched.
// The log shows how large the list gets and every texture left out. Test builds: TextureListTestLimit=N in W3CrashFix.ini
// sets a lower limit, so that an ordinary game reaches it, and the stub is tested at every start.
#define TL_CODE   0x1C9ADDCu                         // the checked code: from "take the list" to the function's ret
#define TL_SITE   0x1C9AE00u                         // lea eax,[rcx+1] / mov r8d,0xFFFF (9 bytes): a place is added at the end
#define TL_CONT   0x1C9AE09u                         // after those two instructions
#define TL_EXIT   0x1C9AE45u                         // releases the lock, returns edi + 1
#define TL_MAX    0x2000u                            // the list's room: (0x50020 - 0x20) / 0x28
#define TL_END1   0x0Au                              // the three list-end displacements (a rebuild may move the list)
#define TL_END2   0x1Eu                              // ...the proof reads these, and they must all agree and give TL_MAX
#define TL_END3   0x4Au
#define TL_LBASE  0x20u                              // the list starts at object+0x20
#define TL_LSTEP  0x28u                              // each texture place is 0x28 bytes
#ifdef W3_CRASHTEST
#define TL_STEP   64                                 // test builds log the list's growth in small steps
#else
#define TL_STEP   1024
#endif
static const unsigned char tl_code[] = {             // +0x1C9ADDC .. +0x1C9AE81
    0x48,0x8b,0x56,0x40,0x8b,0x4a,0x10,0x0f,0xb7,0xba,0x20,0x00,0x05,0x00,0x3b,0xf9,
    0x73,0x12,0x48,0x8d,0x0c,0xbf,0x0f,0xb7,0x44,0xca,0x20,0x66,0x89,0x82,0x20,0x00,
    0x05,0x00,0xeb,0x2a,0x8d,0x41,0x01,0x41,0xb8,0xff,0xff,0x00,0x00,0x89,0x42,0x10,
    0x0f,0xb7,0xf9,0x48,0x8d,0x0c,0x89,0x66,0x44,0x89,0x44,0xca,0x20,0xc6,0x44,0xca,
    0x40,0x01,0x48,0x8b,0x46,0x40,0x66,0x44,0x89,0x80,0x20,0x00,0x05,0x00,0x0f,0xb7,
    0xc7,0x48,0x8b,0xd5,0x48,0x8d,0x0c,0x80,0x48,0x8b,0x46,0x40,0x48,0x8d,0x49,0x04,
    0x48,0x8d,0x0c,0xc8,0xe8,0x3b,0x9c,0x6c,0xfe,0x8b,0x53,0x08,0x33,0xc0,0x83,0xea,
    0x01,0x89,0x53,0x08,0x75,0x02,0x89,0x03,0xb9,0xff,0xff,0xff,0xff,0xf0,0x0f,0xc1,
    0x4b,0x04,0x83,0xe9,0x01,0x7e,0x07,0x85,0xd2,0x75,0x03,0x86,0x43,0x0c,0x48,0x8b,
    0x5c,0x24,0x30,0x8d,0x47,0x01,0x48,0x8b,0x7c,0x24,0x38,0x48,0x8b,0x6c,0x24,0x40,
    0x48,0x83,0xc4,0x20,0x5e,0xc3 };
// The bytes a rebuild of the game may change, skipped when the code is searched for on another version (offsets into
// tl_code). The checker reads this from the source (it no longer keeps its own copy - Claude, task-32 stage 2): the
// three list-end displacements (0x0A-0x0D, 0x1E-0x21, 0x4A-0x4D) and the call's rel32 (0x65-0x68). The site (0x24-0x2C,
// lea/mov) and the two jump targets the guard writes are NOT wild: they are the code the guard sits on, found by the
// pattern and written by the guard. Written in decimal, as sg_wildA (the checker's parse_wild reads decimal offsets).
static const unsigned char tl_wild[] = { 10,11,12,13, 30,31,32,33, 74,75,76,77, 101,102,103,104 };
typedef struct { volatile LONG peak, left; } TlData;  // the most places in use, and the textures left out (written by the stub)
static TlData *g_tl;                                 // NULL: the guard is not installed
static unsigned g_tlMax = TL_MAX;                    // the limit in use
static const char *g_tlState = "not checked";        // for the crash log
// The stub, at the start of m, with its counters in the second page. At the jump: ecx = places in use, edi = the free-list
// head (no free place). eax and r8 are set by the replaced instructions anyway; edi is only changed when the list is full.
static int tl_make_stub(unsigned char *m, void *cont, void *exit, unsigned max) {
    TlData *d = (TlData *)(m + 0x1000);
    static const unsigned char stub[] = {
        0x81,0xF9,0,0,0,0,              //  0 cmp ecx,max            (the 4 bytes at 2)
        0x73,37,                        //  6 jae 45 (full)
        0x8D,0x41,0x01,                 //  8 lea eax,[rcx+1]        (the two instructions the jump replaced)
        0x41,0xB8,0xFF,0xFF,0,0,        // 11 mov r8d,0xFFFF
        0x3B,0x05,0,0,0,0,              // 17 cmp eax,[rip+peak]
        0x76,6,                         // 23 jbe 31
        0x89,0x05,0,0,0,0,              // 25 mov [rip+peak],eax
        0xFF,0x25,0,0,0,0,              // 31 jmp [rip+0] -> TL_CONT (the 8 bytes at 37)
        0,0,0,0,0,0,0,0,
        0xF0,0xFF,0x05,0,0,0,0,         // 45 lock inc dword [rip+left]
        0x83,0xCF,0xFF,                 // 52 or edi,-1              so the function returns 0: "not added"
        0xFF,0x25,0,0,0,0,              // 55 jmp [rip+0] -> TL_EXIT (the 8 bytes at 61; stub ends at 69)
        0,0,0,0,0,0,0,0 };
    memcpy(m, stub, sizeof stub);
    memcpy(m + 2, &max, 4); memcpy(m + 37, &cont, 8); memcpy(m + 61, &exit, 8);
    int ok = sg_rel(m + 19, m + 23, (void *)&d->peak) && sg_rel(m + 27, m + 31, (void *)&d->peak) && sg_rel(m + 48, m + 52, (void *)&d->left);
    DWORD old;
    ok = ok && VirtualProtect(m, 0x1000, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), m, 0x1000);
    return ok;
}
#ifdef W3_CRASHTEST
// Test builds: the real stub, called through a few bytes that stand in for the game's code around it. With room, both
// replaced instructions must have run (count + 1 + 0xFFFF comes back); when full, 0 must come back and be counted.
static void tl_stubtest(void) {
    static const unsigned counts[] = { 0, 1, TL_MAX - 1, TL_MAX, TL_MAX + 1 };
    static const unsigned char around[] = {
        0x57, 0xBF,0xFF,0xFF,0,0, 0xE9,0,0,0,0,         //  0 push rdi / mov edi,0xFFFF / jmp stub
        0x44,0x01,0xC0, 0x5F, 0xC3,                     // 11 room: add eax,r8d / pop rdi / ret
        0x8D,0x47,0x01, 0x5F, 0xC3 };                   // 16 full: lea eax,[rdi+1] / pop rdi / ret (as the game's exit)
    char fail[120] = "";
    unsigned char *m = (unsigned char *)VirtualAlloc(NULL, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (m) { memcpy(m + 128, around, sizeof around); sg_rel(m + 128 + 7, m + 128 + 11, m); }
    if (!m || !tl_make_stub(m, m + 128 + 11, m + 128 + 16, TL_MAX)) lstrcpyA(fail, "the stub could not be made");
    for (size_t i = 0; i < sizeof counts / sizeof counts[0] && !fail[0]; i++) {
        TlData *d = (TlData *)(m + 0x1000);
        LONG before = d->left;
        unsigned c = counts[i], got = ((unsigned (*)(unsigned))(void *)(m + 128))(c);
        int ok = c < TL_MAX ? (got == c + 1 + 0xFFFF && d->left == before && (unsigned)d->peak == c + 1)
                            : (got == 0 && d->left == before + 1 && (unsigned)d->peak == TL_MAX);
        if (!ok) snprintf(fail, sizeof fail, "%u places in use: returned %u, largest %ld, left out %ld", c, got, d->peak, d->left - before);
    }
    if (m) VirtualFree(m, 0, MEM_RELEASE);
    if (fail[0]) logf("texture list guard: stub test FAILED - %s", fail);
    else logf("texture list guard: stub test passed (0, 1, %u, %u and %u places in use)", TL_MAX - 1, TL_MAX, TL_MAX + 1);
}
#endif
// A code-pattern search, reused by the texture list now and the object list next (Claude, task-32 stage 2: "the
// search helper should be reusable for the object list, no third copy"): it is the one copy of the scan. It scans
// [slo, shi) for `pat` (skipping the `wild` offsets), adding matches to *count and keeping the first in *found; the
// caller sets both to 0 / NULL first and may call it once per section (as sg_install does), so the matches across
// sections add up. The first 4 bytes of `pat` (all non-wild) are a cheap pre-filter, like sg_search, so the full
// comparison runs only at candidates. The caller checks the section is readable before calling (the established
// pattern), so the reads here are safe; the scan is bounded to [slo, shi - n].
static void code_search(const unsigned char *slo, const unsigned char *shi,
                        const unsigned char *pat, size_t n, const unsigned char *wild, size_t nw,
                        int *count, const unsigned char **found) {
    if (shi - slo < n) return;
    for (const unsigned char *p = slo; p + n <= shi; p++) {
        if (p[0] != pat[0] || p[1] != pat[1] || p[2] != pat[2] || p[3] != pat[3]) continue;
        if (sg_match(p, pat, n, wild, nw)) { (*count)++; if (!*found) *found = p; }
    }
}
// The texture list search: a thin wrapper over code_search for the tl_code pattern (the object list gets an
// equivalent wrapper later, so there is no third copy of the scan).
static void tl_search(const unsigned char *slo, const unsigned char *shi, int *count, const unsigned char **found) {
    code_search(slo, shi, tl_code, sizeof tl_code, tl_wild, sizeof tl_wild, count, found);
}
// Prove a found place: the pattern is inside the image and readable, the three list-end displacements agree, and the
// limit is exactly TL_MAX (8,192). The proof reads ONLY the three ends (found+0x0A, found+0x1E, found+0x4A, each 4
// bytes, all inside the 166-byte pattern) - the limit is computed from the end value, so it never reads outside the
// pattern (Claude, task-32 stage 2: "what does your proof read, and can it read outside the image?"). Matches the
// checker's guard_tl (found once is checked by the caller; the ends agree; the limit is 8,192).
static int tl_prove(const unsigned char *found, const unsigned char *lo, const unsigned char *hi) {
    if (found < lo || found + sizeof tl_code > hi) return 0;        // the pattern must be inside the image
    if (!tg_range_ok(found, sizeof tl_code)) return 0;             // the pattern (and the three ends) must be readable (piece by piece: the proof is not used when the pieces were not built)
    unsigned e1, e2, e3;
    memcpy(&e1, found + TL_END1, 4); memcpy(&e2, found + TL_END2, 4); memcpy(&e3, found + TL_END3, 4);
    if (e1 != e2 || e2 != e3) return 0;                             // the three list ends must agree
    unsigned end = e1;
    if (end <= TL_LBASE) return 0;                                  // the end must be past the list start
    if ((end - TL_LBASE) % TL_LSTEP) return 0;                      // the list size must be a whole number of places
    return ((end - TL_LBASE) / TL_LSTEP) == TL_MAX;                 // and exactly 8,192 places
}
// The texture list search self-test (a made-up image; the search and the proof are not used when it fails -
// Claude, task-32 stage 2). Four cases: good at another place (found once, proven); the code twice (found twice, not
// proven); one end different (found, but the ends disagree, not proven); all three ends different (found, the ends
// disagree, not proven). Each case resets the image and applies only its own change, so one case can never leak into
// the next.
static int tl_selftest(void) {
    static _Alignas(8) unsigned char t[0x20000];   // _Alignas(8): the 4-byte end reads stay aligned (Claude, task-32 stage 2)
    const unsigned char *lo = t, *hi = t + sizeof t;
    int pass = 1;
    int count, proven;
    const unsigned char *found;
    unsigned good = 0x50020;   // the ends that give the 5.0.17 limit (8,192)
    // Reset the readable pieces (a global): the proofs read through tg_range_ok, which uses the pieces if any were
    // built (a real install builds them; an earlier self-test's pieces case left two). With NONE, tg_range_ok falls
    // back to readable() (a raw buffer), so the non-pieces cases below test the proof, not the pieces. Only the
    // pieces case (last) injects a synthetic list (Claude, review-7 point 5: the self-tests call the proofs with a
    // made-up buffer).
    g_tgNPieces = 0; g_tgTruncated = 0; g_tgMerged = 0;
    // The end displacements are wild in the search (the proof reads them), so they can hold the good value, a wrong
    // value, or a mix - that is exactly what the four cases set. "Proven" = found exactly once AND the three ends
    // agree AND the limit is 8,192 (tl_prove is the last two, the count is the first). count/found are reset before
    // every case: tl_search adds to them, so they must start clean.
    // Case 1: good at another place - found once (at the made-up place, not at TL_CODE) and proven
    memset(t, 0xCC, sizeof t);
    unsigned char *c1 = t + 0x8000;
    memcpy(c1, tl_code, sizeof tl_code);
    memcpy(c1 + TL_END1, &good, 4); memcpy(c1 + TL_END2, &good, 4); memcpy(c1 + TL_END3, &good, 4);
    count = 0; found = NULL; tl_search(lo, hi, &count, &found);
    proven = (count == 1) && tl_prove(found, lo, hi);
    if (count != 1 || found != c1 || !proven) pass = 0;
    // Case 2: the code at two places - found twice: NOT proven (proven needs it found exactly once)
    memset(t, 0xCC, sizeof t);
    { unsigned char *a = t + 0x8000, *b = t + 0xA000;
      memcpy(a, tl_code, sizeof tl_code); memcpy(b, tl_code, sizeof tl_code);
      memcpy(a + TL_END1, &good, 4); memcpy(a + TL_END2, &good, 4); memcpy(a + TL_END3, &good, 4);
      memcpy(b + TL_END1, &good, 4); memcpy(b + TL_END2, &good, 4); memcpy(b + TL_END3, &good, 4); }
    count = 0; found = NULL; tl_search(lo, hi, &count, &found);
    proven = (count == 1) && tl_prove(found, lo, hi);
    if (count != 2 || proven) pass = 0;
    // Case 3: one end different - found (the ends are wild), but the ends disagree: NOT proven
    memset(t, 0xCC, sizeof t);
    unsigned char *c3 = t + 0x8000;
    memcpy(c3, tl_code, sizeof tl_code);
    memcpy(c3 + TL_END1, &good, 4); memcpy(c3 + TL_END2, &good, 4); memcpy(c3 + TL_END3, &good, 4);
    c3[TL_END2] = 0x30;   // one end different
    count = 0; found = NULL; tl_search(lo, hi, &count, &found);
    proven = (count == 1) && tl_prove(found, lo, hi);
    if (count != 1 || found != c3 || proven) pass = 0;
    // Case 4: all three ends different - found, but the ends disagree: NOT proven
    memset(t, 0xCC, sizeof t);
    unsigned char *c4 = t + 0x8000;
    memcpy(c4, tl_code, sizeof tl_code);
    memcpy(c4 + TL_END1, &good, 4); memcpy(c4 + TL_END2, &good, 4); memcpy(c4 + TL_END3, &good, 4);
    c4[TL_END1] = 0x11; c4[TL_END2] = 0x22; c4[TL_END3] = 0x33;   // all three ends different
    count = 0; found = NULL; tl_search(lo, hi, &count, &found);
    proven = (count == 1) && tl_prove(found, lo, hi);
    if (count != 1 || found != c4 || proven) pass = 0;
    // Case 5: all three ends agree, but on HALF the size (4,096 places, not 8,192) - found once and the ends
    // agree, so this case is the one that FAILS if `== TL_MAX` is taken out of tl_prove (Claude, review-6
    // part A.2: "which case fails if somebody takes == TL_MAX out?"). The ends are wild to find, so a resized
    // list still matches: it is FOUND but NOT proven, and the log says the size it found.
    memset(t, 0xCC, sizeof t);
    unsigned char *c5 = t + 0x8000;
    memcpy(c5, tl_code, sizeof tl_code);
    unsigned half = TL_LBASE + (TL_MAX / 2) * TL_LSTEP;   // the end that gives half the size (4,096)
    memcpy(c5 + TL_END1, &half, 4); memcpy(c5 + TL_END2, &half, 4); memcpy(c5 + TL_END3, &half, 4);
    count = 0; found = NULL; tl_search(lo, hi, &count, &found);
    proven = (count == 1) && tl_prove(found, lo, hi);
    if (count != 1 || found != c5 || proven) pass = 0;
    // Case 6: a site that another mod hooked - the guard must say "hooked" (tl_hooked = 1), not "not hooked". The 5.0.17
    // code is at s, and a 5-byte rel32 jump sits at TL_SITE (s + 0x24): the code WAS there, it is just hooked at the site
    // (Claude, review-7 cases: "a case for a site that another mod hooked (point 1)"). The pattern is the code behind the
    // hook (tl_code from 0x24), and only the wild bytes BEHIND the site are re-based into it (0x4A-0x4D and 0x65-0x68
    // become 0x26-0x29 and 0x41-0x44); the ones before the site (0x0A-0x0D, 0x1E-0x21) are part of the hook's own bytes.
    memset(t, 0xCC, sizeof t);
    { unsigned char *s = t + 0x8000;
      size_t off = TL_SITE - TL_CODE;                              // 0x24 = 36: the site's offset into tl_code
      unsigned char hw[32];
      size_t hn = sg_hook_wilds(tl_wild, sizeof tl_wild, off, TL_CONT - TL_SITE, hw, sizeof hw);
      memcpy(s, tl_code, sizeof tl_code);                          // the 5.0.17 code at s
      memcpy(s + TL_END1, &good, 4); memcpy(s + TL_END2, &good, 4); memcpy(s + TL_END3, &good, 4);
      s[off] = 0xE9; memcpy(s + off + 1, (void *)s, 4);           // a rel32 jump at TL_SITE (s+36); the target value does not matter
      const void *to = NULL;
      if (!sg_hooked(s + off, tl_code + off, sizeof tl_code - off, hw, hn, &to)) pass = 0;   // the hooked site is recognised
      if (sg_hooked(s, tl_code, sizeof tl_code, tl_wild, sizeof tl_wild, &to)) pass = 0;     // ...but not as the whole code (no hook at the start)
    }
    // Case 7: a mod like ours that wrote the 5-byte jump AND filled the rest of the site with int3 (0xCC) - that is
    // exactly what sg_jump does. sg_hooked must still say "hooked": it overwrites the first 5 bytes (the jump) with
    // the 5.0.17 code and matches the rest, so the 0xCC fill must be in the wild list - it is not overwritten and is
    // not the 5.0.17 code, so without that it would mismatch (sg_hook_wilds marks it). The 9 bytes of the site
    // (TL_SITE .. TL_SITE+9) become 0xE9 rel32 + 4 bytes of 0xCC. If the fill were not wild, a working mod identical
    // to ours would not be recognised (Claude, review-8 point 3: "add a case with the fill. Don't change the answer
    // for A and B."; review-9 point 1: "repair the code, not the test ... one small function that both call is enough").
    memset(t, 0xCC, sizeof t);
    { unsigned char *s = t + 0x8000;
      size_t off = TL_SITE - TL_CODE;
      unsigned char hw[32];
      size_t hn = sg_hook_wilds(tl_wild, sizeof tl_wild, off, TL_CONT - TL_SITE, hw, sizeof hw);
      memcpy(s, tl_code, sizeof tl_code);                          // the 5.0.17 code at s
      memcpy(s + TL_END1, &good, 4); memcpy(s + TL_END2, &good, 4); memcpy(s + TL_END3, &good, 4);
      s[off] = 0xE9; memcpy(s + off + 1, (void *)s, 4);           // a rel32 jump at TL_SITE (s+36)
      memset(s + off + 5, 0xCC, 4);                                 // ...and the rest of the site filled with int3
      const void *to = NULL;
      if (sg_hooked(s + off, tl_code + off, sizeof tl_code - off, hw, hn, &to) != 5) pass = 0; // the 5-byte jump is still recognised (its length, not 0)
      if (sg_hooked(s, tl_code, sizeof tl_code, tl_wild, sizeof tl_wild, &to)) pass = 0; }    // ...but not as the whole code (the 0xCC fill is not the 5.0.17 code)
    // Case 8: a code section split into two readable pieces - the search must still find a pattern across the border
    // (point 2, as in the C to L case 3b). The proof uses tg_range_ok (piece by piece), and the search is read-only
    // over readable memory, so a section split at its middle is still searchable and the pattern across the border is
    // still proven (a gap would not be: it is an unreadable region and the merge does not close it).
    memset(t, 0xCC, sizeof t);
    { unsigned char *c8 = t + 0x8000;
      memcpy(c8, tl_code, sizeof tl_code);
      memcpy(c8 + TL_END1, &good, 4); memcpy(c8 + TL_END2, &good, 4); memcpy(c8 + TL_END3, &good, 4);
      count = 0; found = NULL; tl_search(lo, hi, &count, &found);   // the scan reads the raw (readable) buffer
      proven = (count == 1) && tl_prove(found, lo, hi);             // the proof reads it piece by piece
      if (count != 1 || found != c8 || !proven) pass = 0;
      // the border falls INSIDE the pattern (the first end, at 0x0A, is on one side, the pattern's start on the other)
      tg_inject_pieces(lo, hi, c8 + 0x08, NULL);
      if (!tg_range_ok(c8, sizeof tl_code)) pass = 0;               // the whole pattern is still readable across the border
      proven = (count == 1) && tl_prove(found, lo, hi);             // ...and still proven
      if (proven != 1) pass = 0;
      // a GAP inside the pattern: the border case that MUST NOT count as readable
      tg_inject_pieces(lo, hi, c8 + 0x08, c8 + 0x18);
      if (tg_range_ok(c8, sizeof tl_code)) pass = 0;                // a gap (an unreadable region) must not be read across
      if (tl_prove(found, lo, hi)) pass = 0; }                      // ...so the proof must fail over a gap
    logf("texture list guard: search self-test %s (8 cases: good at another place, the code twice, one end different, all three ends different, all three ends half-size, a site another mod hooked, a mod like ours that filled the site, a code section in two pieces)",
         pass ? "passed" : "FAILED - the code search is not used");
    return pass;
}
// The one copy of the installing (limit, memory, stub, jump, state): the 5.0.17 path and the searched path differ
// only in WHERE the place is (site/cont/exit) and one log line. Keeping it once means a correction in the limit,
// the memory, the stub, the jump or the state cannot be forgotten in the other path (Claude, review-6 part A.5).
static void tl_setup(int wanted, unsigned testLimit, unsigned site, unsigned cont, unsigned exit, int searched) {
    if (!wanted) { g_tlState = "off (GameBugGuard=0)"; logf("texture list guard: off (GameBugGuard=0 in W3CrashFix.ini)"); return; }
    if (testLimit && testLimit < TL_MAX) { g_tlMax = testLimit; logf("TEST: TextureListTestLimit=%u in W3CrashFix.ini - the texture list counts as full at %u instead of %u", testLimit, testLimit, TL_MAX); }
    unsigned char *m = sg_alloc_near();
    if (!m) { g_tlState = "off (no memory near the game)"; logf("texture list guard: not installed - no memory within 2 GB of the game"); return; }
    if (!tl_make_stub(m, g_base + cont, g_base + exit, g_tlMax) || !sg_jump(g_base + site, cont - site, m)) {
        g_tlState = "off (patching failed)";
        logf("texture list guard: could not be installed (witcher3.exe+0x%X, memory at %p, error %lu)", site, (void *)m, GetLastError());
        return;
    }
    g_tl = (TlData *)(m + 0x1000);
    g_tlState = searched ? "on (found by the code search, untested game version)" : "on";
    if (searched)
        logf("texture list guard: on (experimental) - the game's texture list at witcher3.exe+0x%X stops at %u textures (stub at %p); found by the code search at witcher3.exe+0x%X (an untested game version); textures left out are logged", site, g_tlMax, (void *)m, site - (TL_SITE - TL_CODE));
    else
        logf("texture list guard: on (experimental) - the game's texture list at witcher3.exe+0x%X stops at %u textures (stub at %p); textures left out are logged", site, g_tlMax, (void *)m);
}
// At TL_SITE a jump of another mod or add-on sits, and behind it is the 5.0.17 code (the site bytes are the two
// instructions a hook replaces: lea eax,[rcx+1] / mov r8d,0xFFFF, at tl_code+0x24). The code WAS there; it is just
// hooked. Returning 1 means "the guard stays off, but the log says the truth" - the guard does not patch over another
// mod's change (the same stance as A/B's sg_hooked_first). We check AT TL_SITE (not TL_CODE): that is where a mod
// like ours puts its jump, so a hook there shows a jump at TL_SITE with the rest of the 5.0.17 code behind it
// (Claude, review-7 point 1: "at which address does it look for a jump, and where do we (and a mod like ours) put
// one?"). The pattern is the code BEHIND the site, so it is tl_code from (TL_SITE-TL_CODE) for the rest of the 166
// bytes (142 of them) - a 128-byte buffer in sg_hooked could not hold it, so that was enlarged to 256. The wild bytes
// (built by sg_hook_wilds, the one list tl_hooked and the self-test share) are the list-end displacements and the
// call's rel32 - only the ones BEHIND the site (offset >= 0x24) re-based into the smaller pattern, the ones before
// it part of the hook's own bytes - PLUS the site's fill (re-based 5..8), the int3 a hook like ours writes: it is not
// overwritten by sg_hooked and is not the 5.0.17 code, so it must be wild or a mod like ours is not recognised as
// hooked (review-9 point 1).
static int tl_hooked(void) {
    const unsigned char *site = g_base + TL_SITE;
    if (!readable(site, sizeof tl_code)) return 0;
    const void *to = NULL;
    size_t off = TL_SITE - TL_CODE;                       // the site's offset into tl_code (0x24 = 36)
    unsigned char hw[32];                                 // the site's fill + the wild bytes behind the site, re-based
    size_t hn = sg_hook_wilds(tl_wild, sizeof tl_wild, off, TL_CONT - TL_SITE, hw, sizeof hw);
    int h = sg_hooked(site, tl_code + off, sizeof tl_code - off, hw, hn, &to);
    if (!h) return 0;
    g_tlState = "off (another mod or add-on had already changed the game's texture list function)";
    logf("texture list guard: not installed - another mod or add-on changed the game's texture list function before W3CrashFix loaded (witcher3.exe+0x%X jumps to %p, the rest is the 5.0.17 code). Patching over its change could break both, so the guard stays off", TL_SITE, to);
    return 1;
}
// The texture list guard. The tested address of 5.0.17 (patch 5.02) is looked at first: if the code is there, it is
// used as is - the same log lines, no search (Claude, task-32 stage 2: "5.0.17 stays the same"). On another version
// the code is searched for, and there is exactly ONE of the three answers in the log (Claude, review-6 part A.3):
// proven and on; found but not proven and off; not found and off. A line BEFORE the search says the code at the
// tested place is not that of 5.0.17, so it is searched for - WITHOUT "not installed" (that would be a second
// answer, review-7 point 4). Every address the stub and the log use comes from the place that was found
// (site = found+0x24, cont = found+0x2D, exit = found+0x69, all inside the 166-byte pattern). GameBugGuard=0 leaves
// the game untouched. The installing is shared via tl_setup (Claude, review-6 part A.5).
static void tl_install(int wanted, unsigned testLimit) {     // testLimit: 0, or a lower limit (test builds only)
    if (!g_base) { g_tlState = "not this program"; return; }
#ifdef W3_CRASHTEST
    tl_stubtest();
#endif
    // 1. The tested address of game 5.0.17 (patch 5.02) first: if the code is there, it is used as is - the same
    //    log lines, no search.
    if (readable(g_base + TL_CODE, sizeof tl_code) && memcmp(g_base + TL_CODE, tl_code, sizeof tl_code) == 0) {
        tl_setup(wanted, testLimit, TL_SITE, TL_CONT, TL_EXIT, 0);
        return;
    }
    // 2. At TL_CODE a jump of another mod or add-on, with the 5.0.17 code behind it: the code was there, it is
    //    hooked. Off, and the log says so (not "not found"). (Claude, review-6 part A.4.)
    if (tl_hooked()) return;
    // 3. GameBugGuard=0: the guard is off and NOTHING is searched - so this question must come BEFORE the
    //    "so it is searched for" line (Claude, review-8 point 4: "the log now says 'so it is searched for', and
    //    the next line says the guard is off and nothing is searched. Which question must come first?").
    if (!wanted) { g_tlState = "off (GameBugGuard=0)"; logf("texture list guard: off (GameBugGuard=0 in W3CrashFix.ini) - the game's code is not touched"); return; }
    // 4. Not 5.0.17: the code at the tested address is not that of 5.0.17. Say what is true at this moment - the
    //    code is not at the tested place, so it is searched for - WITHOUT "not installed": that reads as a final
    //    answer, and the real answer (not found / found but not proven / proven and on) still comes (Claude,
    //    review-7 point 4: two answers in one log). Compare A and B's single "not found" line.
    logf("texture list guard: the game's code at witcher3.exe+0x%X is not that of 5.0.17 (patch 5.02), so it is searched for", TL_CODE);
    int tlSelftest = tl_selftest();   // the texture list search self-test (a made-up image); the search is not used when it fails
    if (!tlSelftest) { g_tlState = "off (the code search self-test failed)"; logf("texture list guard: not installed - the code search is not used (its self-test failed)"); return; }
    int count = 0; const unsigned char *found = NULL;
    IMAGE_NT_HEADERS64 *nt = (IMAGE_NT_HEADERS64 *)(g_base + ((IMAGE_DOS_HEADER *)g_base)->e_lfanew);
    const unsigned char *lo = g_base, *hi = g_base + nt->OptionalHeader.SizeOfImage;
    // The search and the proof read through the readable pieces (tg_build_pieces / tg_range_ok), not one whole-section
    // readable() (Claude, review-6 part A.1): A and B's jumps have already run by the time this runs, and a jump's
    // VirtualProtect can split the code region, so a section-level readable() could say no where the code is still
    // readable piece by piece. A pattern across the border of two pieces is still readable (the pieces are merged).
    tg_build_pieces(lo, hi);
    if (g_tgTruncated) { g_tlState = "off (the readable piece list is too long)"; logf("texture list guard: not installed - the readable piece list of the game image is longer than %d entries; the search is not used (it could not read the whole image)", TG_PIECES); return; }
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, s++) {
        if (!(s->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        const unsigned char *slo = g_base + s->VirtualAddress, *shi = slo + s->Misc.VirtualSize;
        if (!tg_range_ok(slo, shi - slo)) { logf("texture list guard: code section %d not readable, not searched", i); continue; }
        tl_search(slo, shi, &count, &found);
    }
    if (count == 0) {
        g_tlState = "off (the texture list code was not found)";
        logf("texture list guard: not found (off) - the texture list code was not found on this game version (0 matches; the 5.0.17 pattern, wild tl_wild[]); the list is not guarded");
        return;
    }
    // Proven needs all of: found exactly once, the three list ends agree, the limit is 8,192. If any is missing,
    // it is "found but not proven" (off) - the same answer as "found twice", since proven needs it found once.
    // The log says the size it DID find (a new game version may have a different one; it helps when we see it).
    if (count != 1 || !tl_prove(found, lo, hi)) {
        g_tlState = "off (found, not proven)";
        unsigned end = 0; if (found) memcpy(&end, found + TL_END1, 4);
        unsigned derived = (end > TL_LBASE && !((end - TL_LBASE) % TL_LSTEP)) ? (end - TL_LBASE) / TL_LSTEP : 0;
        logf("texture list guard: found but not proven (off) - the texture list code was found %d time(s), first at witcher3.exe+0x%X; to be proven it must be found once, the three list ends must agree, and the limit must be %u (8,192). The first match's three ends gave a limit of %u (the 5.0.17 limit is %u)", count, (unsigned)(found - g_base), TL_MAX, derived, TL_MAX);
        return;
    }
    // Proven: found once, the ends agree, the limit is 8,192. Install, with every address from the place that was
    // found (site = found+0x24, cont = found+0x2D, exit = found+0x69 - all inside the 166-byte pattern).
    unsigned found_offs = (unsigned)(found - g_base);
    unsigned site = found_offs + (TL_SITE - TL_CODE);   // the place a place is added (found+0x24)
    unsigned cont = site + 9;                           // after the two replaced instructions (found+0x2D)
    unsigned exit = found_offs + (TL_EXIT - TL_CODE);   // the function's exit (found+0x69)
    tl_setup(wanted, testLimit, site, cont, exit, 1);
}
static void tl_watch(void) {                         // called by sg_watch: every 2 seconds and on the crash path
    static LONG seenPeak, seenLeft; static DWORD at;
    if (!g_tl) return;
    LONG p = g_tl->peak, l = g_tl->left;
    if (p / TL_STEP != seenPeak / TL_STEP) { logf("texture list guard: the game's texture list has grown to %ld of %u places", p, g_tlMax); seenPeak = p; }
    if (l != seenLeft && (!seenLeft || GetTickCount() - at >= 60000)) {      // at most one line a minute: it can go on for long
        logf("texture list guard: the game's texture list is full (%u); left out %ld time(s) since the last such line (%ld this session) - without the guard the game would have written past the end of the list%s. Black trees or bushes can come from this; fewer mods that add textures may help",
             g_tlMax, l - seenLeft, l, g_tlMax < TL_MAX ? " (not really: this is the lower test limit)" : "");
        if (!seenLeft) event_add("texture list full, the guard started leaving textures out");
        seenLeft = l; at = GetTickCount();
    }
}
// ---------------------------------------------------------------- object list guard (3.5.0, EXPERIMENTAL; Onno, 7 Dec 2026: "Yes, write it")
// Found in a player's crash dump, a game without mods (crash at 5.0.17 +0x2686D7E). The game keeps a list of the objects
// in the world around a position, with room for 102,400 (count at object+0x16500, 16 bytes each from +0x16510 up to
// +0x1A6510, where a bit map "is in the list" begins). Each update (+0x2686830) first adds the newly wanted objects and only
// then removes the old ones, so for a moment the list holds both. It checks the limit after adding, and only for
// a developer with a debugger. In that dump the list held 42 too many: the game read the bit map as an entry and crashed.
// The guard sits in the adding loop (+0x2686AD0), before the object is made and before its bit is set. With the list full
// it goes where the loop goes for objects it skips (+0x2686B12). Nothing is marked as added, so a later update, after
// the old objects are gone, can still add it. Seen in the game (7 Dec 2026, test limit 12,000): no crash, nothing visibly missing. Only on the tested 5.0.17 code;
// same setting as the game bug guard. Test builds: ObjectListTestLimit=N in W3CrashFix.ini sets a lower limit (objects can
// then be missing for good, the ground maybe too: test with a save that does not matter), and the stub is tested at every start.
#define OL_CODE   0x2686AA0u                         // the checked code: the adding loop and the start of the late check
#define OL_SITE   0x2686AD0u                         // mov rcx,[rdi+0x68] / mov edx,r12d (7 bytes): the object is about to be made
#define OL_CONT   0x2686AD7u                         // after those two instructions
#define OL_SKIP   0x2686B12u                         // the loop's next object
#define OL_MAX    0x19000u                           // the list's room: (0x1A6510 - 0x16510) / 16
#ifdef W3_CRASHTEST
#define OL_STEP   1024
#else
#define OL_STEP   16384
#endif
static const unsigned char ol_code[] = {             // +0x2686AA0 .. +0x2686B23
    0x48,0x8b,0x44,0x24,0x70,0x4d,0x8b,0xf5,0x41,0x8b,0xcf,0x44,0x8b,0x24,0xc8,0x41,
    0x8b,0xdc,0x41,0x8b,0xcc,0x48,0xc1,0xeb,0x06,0x49,0xd3,0xee,0x4c,0x85,0xb4,0xdf,
    0x10,0x65,0x1a,0x00,0x75,0x4c,0x4c,0x85,0xb4,0xdf,0x20,0x0f,0x00,0x00,0x74,0x42,
    0x48,0x8b,0x4f,0x68,0x41,0x8b,0xd4,0xe8,0x04,0x4c,0x02,0x00,0x4c,0x09,0xb4,0xdf,
    0x10,0x65,0x1a,0x00,0x48,0x89,0x44,0x24,0x38,0x8b,0x87,0x00,0x65,0x01,0x00,0x48,
    0x05,0x51,0x16,0x00,0x00,0x44,0x89,0x64,0x24,0x30,0xc5,0xf8,0x10,0x44,0x24,0x30,
    0x48,0x03,0xc0,0xc5,0xf8,0x11,0x04,0xc7,0xff,0x87,0x00,0x65,0x01,0x00,0x8b,0x54,
    0x24,0x78,0x41,0xff,0xc7,0x44,0x3b,0xfa,0x72,0x86,0x45,0x33,0xe4,0x48,0x8d,0x87,
    0x00,0x65,0x01,0x00 };
// The bytes a rebuild of the game may change, skipped when the code is searched for on another version (offsets into
// ol_code). The checker reads this from the source (it no longer keeps its own copy - Claude, task-32 stage 2): the
// two bit-map displacements (0x20-0x23, 0x40-0x43 = the bit map's start 0x1A6510) and the call's rel32 (0x38-0x3B).
// The entry base (0x51, add rax,0x1651 -> 0x16510) and the count (0x4B, 0x16500, what the stub reads first) are NOT
// wild: they keep the stub's count place and entry base true. Written in decimal, as tl_wild (the checker's parse_wild
// reads decimal offsets).
static const unsigned char ol_wild[] = { 32,33,34,35, 56,57,58,59, 64,65,66,67 };
static TlData *g_ol;                                 // NULL: the guard is not installed
static unsigned g_olMax = OL_MAX;                    // the limit in use
static const char *g_olState = "not checked";        // for the crash log
static unsigned long long g_olSkips;                 // all skips this session (the stub's own counter is 32 bits and can run over)
// The stub, at the start of m, with its counters in the second page. At the jump: rdi = the list's object, r12d = the id.
// rax and rcx are free there; edx (the number of wanted objects) must stay as it is when the object is skipped.
static int ol_make_stub(unsigned char *m, void *cont, void *skip, unsigned max) {
    TlData *d = (TlData *)(m + 0x1000);
    static const unsigned char stub[] = {
        0x8B,0x87,0x00,0x65,0x01,0x00,  //  0 mov eax,[rdi+0x16500]  the count
        0x3D,0,0,0,0,                   //  6 cmp eax,max            (the 4 bytes at 7)
        0x73,37,                        // 11 jae 50 (full)
        0xFF,0xC0,                      // 13 inc eax
        0x3B,0x05,0,0,0,0,              // 15 cmp eax,[rip+peak]
        0x76,6,                         // 21 jbe 29
        0x89,0x05,0,0,0,0,              // 23 mov [rip+peak],eax
        0x48,0x8B,0x4F,0x68,            // 29 mov rcx,[rdi+0x68]     (the two instructions the jump replaced)
        0x41,0x8B,0xD4,                 // 33 mov edx,r12d
        0xFF,0x25,0,0,0,0,              // 36 jmp [rip+0] -> OL_CONT (the 8 bytes at 42)
        0,0,0,0,0,0,0,0,
        0xF0,0xFF,0x05,0,0,0,0,         // 50 lock inc dword [rip+left]
        0xFF,0x25,0,0,0,0,              // 57 jmp [rip+0] -> OL_SKIP (the 8 bytes at 63; stub ends at 71)
        0,0,0,0,0,0,0,0 };
    memcpy(m, stub, sizeof stub);
    memcpy(m + 7, &max, 4); memcpy(m + 42, &cont, 8); memcpy(m + 63, &skip, 8);
    int ok = sg_rel(m + 17, m + 21, (void *)&d->peak) && sg_rel(m + 25, m + 29, (void *)&d->peak) && sg_rel(m + 53, m + 57, (void *)&d->left);
    DWORD old;
    ok = ok && VirtualProtect(m, 0x1000, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), m, 0x1000);
    return ok;
}
#ifdef W3_CRASHTEST
// Test builds: the real stub, called through a few bytes that stand in for the game's loop, on a made-up list object. With
// room, both replaced instructions must have run ([object+0x68] + id comes back); when full, edx must come back untouched.
static void ol_stubtest(void) {
    static const unsigned counts[] = { 0, 1, OL_MAX - 1, OL_MAX, OL_MAX + 1 };
    static const unsigned char around[] = {
        0x57, 0x41,0x54, 0x48,0x8B,0xF9, 0x44,0x8B,0xE2,    //  0 push rdi / push r12 / mov rdi,rcx / mov r12d,edx
        0xBA,0x77,0x07,0,0, 0xE9,0,0,0,0,                   //  9 mov edx,0x777 / jmp stub
        0x48,0x8D,0x04,0x11, 0x41,0x5C, 0x5F, 0xC3,         // 19 room: lea rax,[rcx+rdx] / pop r12 / pop rdi / ret
        0x8B,0xC2, 0x41,0x5C, 0x5F, 0xC3 };                 // 27 full: mov eax,edx / pop r12 / pop rdi / ret
    static ULONG_PTR obj[0x16510 / sizeof(ULONG_PTR)];
    char fail[120] = "";
    unsigned char *m = (unsigned char *)VirtualAlloc(NULL, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (m) { memcpy(m + 128, around, sizeof around); sg_rel(m + 128 + 15, m + 128 + 19, m); }
    if (!m || !ol_make_stub(m, m + 128 + 19, m + 128 + 27, OL_MAX)) lstrcpyA(fail, "the stub could not be made");
    obj[0x68 / sizeof obj[0]] = 0x100000;
    for (size_t i = 0; i < sizeof counts / sizeof counts[0] && !fail[0]; i++) {
        TlData *d = (TlData *)(m + 0x1000);
        LONG before = d->left;
        unsigned c = counts[i];
        obj[0x16500 / sizeof obj[0]] = c;
        ULONG_PTR got = ((ULONG_PTR (*)(void *, unsigned))(void *)(m + 128))(obj, 5);
        int ok = c < OL_MAX ? (got == 0x100005 && d->left == before && (unsigned)d->peak == c + 1)
                            : (got == 0x777 && d->left == before + 1 && (unsigned)d->peak == OL_MAX);
        if (!ok || obj[0x16500 / sizeof obj[0]] != c) snprintf(fail, sizeof fail, "%u objects in the list: returned 0x%llX, largest %ld, left out %ld", c, (unsigned long long)got, d->peak, d->left - before);
    }
    if (m) VirtualFree(m, 0, MEM_RELEASE);
    if (fail[0]) logf("object list guard: stub test FAILED - %s", fail);
    else logf("object list guard: stub test passed (0, 1, %u, %u and %u objects in the list)", OL_MAX - 1, OL_MAX, OL_MAX + 1);
}
#endif
// The object list search: a thin wrapper over code_search for the ol_code pattern (the one copy of the scan is
// shared with the texture list; the object list is the second user, Claude, task-32 stage 2).
static void ol_search(const unsigned char *slo, const unsigned char *shi, int *count, const unsigned char **found) {
    code_search(slo, shi, ol_code, sizeof ol_code, ol_wild, sizeof ol_wild, count, found);
}
// Prove a found place. The pattern states the list's size in four ways, and all of them must agree on OL_MAX
// (102,400): (1) found exactly once (the count, checked by the caller); (2) the two bit-map displacements (0x20,
// 0x40) agree; (3) the entry base (0x51, 'add rax,0x1651' -> 0x16510, NOT wild) is a whole number of entries
// below the bit map; (4) the 'cmp [rax],imm32' right AFTER the 132-byte pattern. For (4) the limit is the one
// number that stands after the pattern: before reading its 4-byte value, the 2-byte instruction itself must be
// there (0x81 0x38) - a bare number is not a limit (Claude, task-32 part B: "is it only the number, or must the
// instruction itself be there too?"). Matches the checker's guard_ol (found once is checked by the caller).
static int ol_prove(const unsigned char *found, const unsigned char *lo, const unsigned char *hi) {
    if (found < lo || found + sizeof ol_code > hi) return 0;        // the pattern must be inside the image
    if (!tg_range_ok(found, sizeof ol_code + 6)) return 0;         // the pattern AND the 6 bytes after it (the cmp [rax],imm32 + its limit) must be readable (piece by piece)
    unsigned entrybase; memcpy(&entrybase, found + 0x51, 4); entrybase *= 16;   // 'add rax,0x1651' -> 0x16510
    unsigned bm1, bm2; memcpy(&bm1, found + 0x20, 4); memcpy(&bm2, found + 0x40, 4);
    if (bm1 != bm2) return 0;                                       // the two bit maps must agree
    if (bm1 <= entrybase) return 0;                                 // the bit map must be past the entries
    if ((bm1 - entrybase) % 16) return 0;                           // a whole number of 16-byte entries
    unsigned derived = (bm1 - entrybase) / 16;                       // the number of entries the bit maps give
    if (found[sizeof ol_code] != 0x81 || found[sizeof ol_code + 1] != 0x38) return 0;   // the 'cmp [rax],imm32' must be there
    unsigned cmpval; memcpy(&cmpval, found + sizeof ol_code + 2, 4); // its limit
    if (derived != cmpval) return 0;                                 // the bit maps and the limit must agree
    return cmpval == OL_MAX;                                         // and exactly 102,400 objects
}
// The object list search self-test (a made-up image; the search and the proof are not used when it fails). Five
// cases, one that fails when each step of the proof is taken out (the table is in the report): good at another
// place (found once, proven); the code twice (found twice, not proven); the limit after the code changed (the bit
// maps give 102,400 but the 'cmp' says otherwise, not proven); the two bit maps differ (not proven); the list
// resized (bit maps moved out consistently, the limit doubled: the size they agree on is not 102,400, not proven).
static int ol_selftest(void) {
    static _Alignas(8) unsigned char t[0x20000];   // _Alignas(8): the 4-byte reads stay aligned (as tl_selftest)
    const unsigned char *lo = t, *hi = t + sizeof t;
    int pass = 1;
    int count, proven;
    const unsigned char *found;
    unsigned bm_good = 0x1A6510u;   // the two bit maps that give the 5.0.17 limit (102,400): (0x1A6510 - 0x16510) / 16
    // Reset the readable pieces (a global) so the non-pieces cases use tg_range_ok's readable() fallback; only the
    // last case injects a synthetic list (as tl_selftest, so one case can never leak into the next).
    g_tgNPieces = 0; g_tgTruncated = 0; g_tgMerged = 0;
    // place ol_code at c, with the two bit maps = bm (at 0x20 and 0x40) and the 'cmp [rax],imm32' = cv after the
    // pattern. The entry base (0x51) and the count (0x4B) are NOT wild, so they stay ol_code's values.
    #define place_ol(c, bm, cv) do { \
        unsigned _bm = (bm), _cv = (cv); unsigned char *_cmp = (c) + sizeof ol_code; \
        memcpy((c), ol_code, sizeof ol_code); memcpy((c) + 0x20, &_bm, 4); memcpy((c) + 0x40, &_bm, 4); \
        _cmp[0] = 0x81; _cmp[1] = 0x38; memcpy(_cmp + 2, &_cv, 4); \
    } while (0)
    // Case 1: good at another place - found once (at the made-up place, not at OL_CODE) and proven
    memset(t, 0xCC, sizeof t);
    unsigned char *c1 = t + 0x8000;
    place_ol(c1, bm_good, OL_MAX);
    count = 0; found = NULL; ol_search(lo, hi, &count, &found);
    proven = (count == 1) && ol_prove(found, lo, hi);
    if (count != 1 || found != c1 || !proven) pass = 0;
    // Case 2: the code at two places - found twice: NOT proven (proven needs it found exactly once)
    memset(t, 0xCC, sizeof t);
    { unsigned char *a = t + 0x8000, *b = t + 0xA000; place_ol(a, bm_good, OL_MAX); place_ol(b, bm_good, OL_MAX); }
    count = 0; found = NULL; ol_search(lo, hi, &count, &found);
    proven = (count == 1) && ol_prove(found, lo, hi);
    if (count != 2 || proven) pass = 0;
    // Case 3: the 'cmp' limit after the pattern changed - found once and the bit maps give 102,400, but the limit
    // disagrees: NOT proven (this is the case that fails if 'derived == cmpval' is taken out of ol_prove)
    memset(t, 0xCC, sizeof t);
    unsigned char *c3 = t + 0x8000;
    place_ol(c3, bm_good, OL_MAX + 1);
    count = 0; found = NULL; ol_search(lo, hi, &count, &found);
    proven = (count == 1) && ol_prove(found, lo, hi);
    if (count != 1 || found != c3 || proven) pass = 0;
    // Case 4: the two bit maps differ - found (the bit maps are wild to find), but they disagree: NOT proven
    memset(t, 0xCC, sizeof t);
    unsigned char *c4 = t + 0x8000;
    place_ol(c4, bm_good, OL_MAX);
    c4[0x40] = 0x99;   // one bit map different
    count = 0; found = NULL; ol_search(lo, hi, &count, &found);
    proven = (count == 1) && ol_prove(found, lo, hi);
    if (count != 1 || found != c4 || proven) pass = 0;
    // Case 5: the list RESIZED - the two bit maps move out consistently (to a bigger list) and the 'cmp' limit
    // doubles with them: the size they agree on is not 102,400: NOT proven (this is the case that fails if
    // 'cmpval == OL_MAX' is taken out of ol_prove; a new game version with a bigger list would look like this)
    memset(t, 0xCC, sizeof t);
    unsigned char *c5 = t + 0x8000;
    place_ol(c5, 0x16510u + (2 * OL_MAX) * 16, 2 * OL_MAX);
    count = 0; found = NULL; ol_search(lo, hi, &count, &found);
    proven = (count == 1) && ol_prove(found, lo, hi);
    if (count != 1 || found != c5 || proven) pass = 0;
    // Case 6 (step 3): the entry base (0x51) is NOT a whole number of entries below the bit maps - the two bit maps
    // agree (both wild) and the 'cmp' limit agrees with them, but (bm - entrybase) % 16 != 0: NOT proven. This is the
    // case that fails if the '(bm1 - entrybase) % 16' check is taken out of ol_prove (Claude, review-7 cases: "step 3:
    // give both bit maps the same value that isn't a whole number of entries, and choose the cmp so that only step 3
    // can catch it"). entrybase is ol_code's 0x1651*16 = 0x16510 (NOT wild).
    memset(t, 0xCC, sizeof t);
    { unsigned char *c6 = t + 0x8000; unsigned bad = 0x1A6511u; place_ol(c6, bad, (bad - 0x16510u) / 16);
      count = 0; found = NULL; ol_search(lo, hi, &count, &found);
      proven = (count == 1) && ol_prove(found, lo, hi);
      if (count != 1 || found != c6 || proven) pass = 0; }
    // Case 7 (step 4a): the 'cmp [rax],imm32' after the pattern is ABSENT (the two instruction bytes 0x81 0x38 are not
    // there) - the bit maps give 102,400 but the limit is not there: NOT proven. This is the case that fails if the
    // "cmp must be there" check is taken out of ol_prove (Claude, review-7 cases: "step 4a: change the first or second
    // byte of the cmp after place_ol").
    memset(t, 0xCC, sizeof t);
    { unsigned char *c7 = t + 0x8000; place_ol(c7, bm_good, OL_MAX);
      c7[sizeof ol_code] = 0x81; c7[sizeof ol_code + 1] = 0x99;   // the second byte of the cmp is not 0x38
      count = 0; found = NULL; ol_search(lo, hi, &count, &found);
      proven = (count == 1) && ol_prove(found, lo, hi);
      if (count != 1 || found != c7 || proven) pass = 0; }
    // Case 8: a site that another mod hooked - the guard must say "hooked" (ol_hooked = 1), not "not hooked". The 5.0.17
    // code is at s, and a 5-byte rel32 jump sits at OL_SITE (s + 0x30): the code WAS there, it is just hooked at the site
    // (Claude, review-7 cases: "a case for a site that another mod hooked (point 1)"). The pattern is the code behind the
    // hook (ol_code from 0x30), and only the wild bytes BEHIND the site are re-based into it (0x38-0x3B and 0x40-0x43
    // become 0x8-0x0B and 0x10-0x13); the one before the site (0x20-0x23) is part of the hook's own bytes.
    memset(t, 0xCC, sizeof t);
    { unsigned char *s = t + 0x8000;
      size_t off = OL_SITE - OL_CODE;                              // 0x30 = 48: the site's offset into ol_code
      unsigned char hw[32];
      size_t hn = sg_hook_wilds(ol_wild, sizeof ol_wild, off, OL_CONT - OL_SITE, hw, sizeof hw);
      memcpy(s, ol_code, sizeof ol_code);                          // the 5.0.17 code at s
      memcpy(s + 0x20, &bm_good, 4); memcpy(s + 0x40, &bm_good, 4);
      s[off] = 0xE9; memcpy(s + off + 1, (void *)s, 4);           // a rel32 jump at OL_SITE (s+48); the target value does not matter
      const void *to = NULL;
      if (!sg_hooked(s + off, ol_code + off, sizeof ol_code - off, hw, hn, &to)) pass = 0;   // the hooked site is recognised
      if (sg_hooked(s, ol_code, sizeof ol_code, ol_wild, sizeof ol_wild, &to)) pass = 0; }    // ...but not as the whole code (no hook at the start)
    // Case 9: a mod like ours that wrote the 5-byte jump AND filled the rest of the site with int3 (0xCC) - that is
    // exactly what sg_jump does. sg_hooked must still say "hooked": it overwrites the first 5 bytes (the jump) with
    // the 5.0.17 code and matches the rest, so the 0xCC fill must be in the wild list - it is not overwritten and is
    // not the 5.0.17 code, so without that it would mismatch (sg_hook_wilds marks it). The 7 bytes of the site
    // (OL_SITE .. OL_SITE+7) become 0xE9 rel32 + 2 bytes of 0xCC. If the fill were not wild, a working mod identical
    // to ours would not be recognised (Claude, review-8 point 3: "add a case with the fill. Don't change the answer
    // for A and B."; review-9 point 1: "repair the code, not the test ... one small function that both call is enough").
    memset(t, 0xCC, sizeof t);
    { unsigned char *s = t + 0x8000;
      size_t off = OL_SITE - OL_CODE;
      unsigned char hw[32];
      size_t hn = sg_hook_wilds(ol_wild, sizeof ol_wild, off, OL_CONT - OL_SITE, hw, sizeof hw);
      memcpy(s, ol_code, sizeof ol_code);                          // the 5.0.17 code at s
      memcpy(s + 0x20, &bm_good, 4); memcpy(s + 0x40, &bm_good, 4);
      s[off] = 0xE9; memcpy(s + off + 1, (void *)s, 4);           // a rel32 jump at OL_SITE (s+48)
      memset(s + off + 5, 0xCC, 2);                                 // ...and the rest of the site filled with int3
      const void *to = NULL;
      if (sg_hooked(s + off, ol_code + off, sizeof ol_code - off, hw, hn, &to) != 5) pass = 0; // the 5-byte jump is still recognised (its length, not 0)
      if (sg_hooked(s, ol_code, sizeof ol_code, ol_wild, sizeof ol_wild, &to)) pass = 0; }    // ...but not as the whole code (the 0xCC fill is not the 5.0.17 code)
    // Case 10: a code section split into two readable pieces - a pattern across the border is still readable and
    // proven, a GAP inside it is not (point 2, as in the C to L case 3b; Claude, review-7 cases: "one for a section
    // in pieces"). The proof reads through tg_range_ok (piece by piece); the search is read-only over readable memory.
    memset(t, 0xCC, sizeof t);
    { unsigned char *c10 = t + 0x8000; place_ol(c10, bm_good, OL_MAX);
      count = 0; found = NULL; ol_search(lo, hi, &count, &found);
      proven = (count == 1) && ol_prove(found, lo, hi);   // no pieces yet: readable fallback, so proven
      if (count != 1 || found != c10 || !proven) pass = 0;
      tg_inject_pieces(lo, hi, c10 + 0x10, NULL);    // the border falls INSIDE the pattern (at 0x10)
      if (!tg_range_ok(c10, sizeof ol_code + 6)) pass = 0; // the whole pattern (+cmp) is still readable across the border
      if (ol_prove(found, lo, hi) != 1) pass = 0;         // ...and still proven
      tg_inject_pieces(lo, hi, c10 + 0x10, c10 + 0x18);   // a GAP inside the pattern
      if (tg_range_ok(c10, sizeof ol_code + 6)) pass = 0;           // a gap (an unreadable region) must not be read across
      if (ol_prove(found, lo, hi)) pass = 0; }                     // ...so the proof must fail over a gap
    logf("object list guard: search self-test %s (10 cases: good at another place, the code twice, the limit after the code changed, the two bit maps differ, the list resized, the entry base not a whole number, the cmp after the code absent, a site another mod hooked, a mod like ours that filled the site, a code section in two pieces)",
         pass ? "passed" : "FAILED - the code search is not used");
    return pass;
}
// The one copy of the installing (limit, memory, stub, jump, state): the 5.0.17 path and the searched path differ
// only in WHERE the place is (site/cont/skip) and one log line (the same as the texture list, tl_setup - a
// correction in one is not forgotten in the other).
static void ol_setup(int wanted, unsigned testLimit, unsigned site, unsigned cont, unsigned skip, int searched) {
    if (!wanted) { g_olState = "off (GameBugGuard=0)"; logf("object list guard: off (GameBugGuard=0 in W3CrashFix.ini)"); return; }
    if (testLimit && testLimit < OL_MAX) { g_olMax = testLimit; logf("TEST: ObjectListTestLimit=%u in W3CrashFix.ini - the object list counts as full at %u instead of %u", testLimit, testLimit, OL_MAX); }
    unsigned char *m = sg_alloc_near();
    if (!m) { g_olState = "off (no memory near the game)"; logf("object list guard: not installed - no memory within 2 GB of the game"); return; }
    if (!ol_make_stub(m, g_base + cont, g_base + skip, g_olMax) || !sg_jump(g_base + site, cont - site, m)) {
        g_olState = "off (patching failed)";
        logf("object list guard: could not be installed (witcher3.exe+0x%X, memory at %p, error %lu)", site, (void *)m, GetLastError());
        return;
    }
    g_ol = (TlData *)(m + 0x1000);
    g_olState = searched ? "on (found by the code search, untested game version)" : "on";
    if (searched)
        logf("object list guard: on (experimental) - the game's list of world objects at witcher3.exe+0x%X stops at %u objects (stub at %p); found by the code search at witcher3.exe+0x%X (an untested game version); objects left out are logged", site, g_olMax, (void *)m, site - (OL_SITE - OL_CODE));
    else
        logf("object list guard: on (experimental) - the game's list of world objects at witcher3.exe+0x%X stops at %u objects (stub at %p); objects left out are logged", site, g_olMax, (void *)m);
}
// At OL_SITE a jump of another mod or add-on sits, and behind it is the 5.0.17 code (the site bytes are the two
// instructions a hook replaces: mov rcx,[rdi+0x68] / mov edx,r12d, at ol_code+0x30). Same stance as tl_hooked and
// A/B's sg_hooked_first: the guard stays off, but the log says the truth. Checked AT OL_SITE (not OL_CODE), the place
// a mod like ours hooks (Claude, review-7 point 1). The pattern is the code behind the site, ol_code from 0x30 for
// the rest (84 bytes); the wild bytes (sg_hook_wilds, shared with the self-test) are re-based into it (the entry base
// and count are NOT wild, so they stay checked) PLUS the site's fill (re-based 5..6), the int3 a hook like ours
// writes: not overwritten and not the 5.0.17 code, so it must be wild or a mod like ours is not recognised as hooked
// (review-9 point 1).
static int ol_hooked(void) {
    const unsigned char *site = g_base + OL_SITE;
    if (!readable(site, sizeof ol_code)) return 0;
    const void *to = NULL;
    size_t off = OL_SITE - OL_CODE;                       // the site's offset into ol_code (0x30 = 48)
    unsigned char hw[32];                                 // the site's fill + the wild bytes behind the site, re-based
    size_t hn = sg_hook_wilds(ol_wild, sizeof ol_wild, off, OL_CONT - OL_SITE, hw, sizeof hw);
    int h = sg_hooked(site, ol_code + off, sizeof ol_code - off, hw, hn, &to);
    if (!h) return 0;
    g_olState = "off (another mod or add-on had already changed the game's object list function)";
    logf("object list guard: not installed - another mod or add-on changed the game's object list function before W3CrashFix loaded (witcher3.exe+0x%X jumps to %p, the rest is the 5.0.17 code). Patching over its change could break both, so the guard stays off", OL_SITE, to);
    return 1;
}
// The object list guard. The tested address of 5.0.17 (patch 5.02) is looked at first: if the code is there, it is
// used as is - the same log lines, no search. On another version the code is searched for (the one shared code_search),
// and there is exactly ONE of the three answers in the log (as the texture list, review-6 part A.3): proven and on;
// found but not proven and off; not found and off. Every address the stub and the log use comes from the place that
// was found (site = found+0x30, cont = found+0x37, skip = found+0x72, all inside the 132-byte pattern). GameBugGuard=0
// leaves the game untouched. The installing is shared via ol_setup; the search runs through the readable pieces
// (the same as the texture list, review-6 part A.1).
static void ol_install(int wanted, unsigned testLimit) {     // testLimit: 0, or a lower limit (test builds only)
    if (!g_base) { g_olState = "not this program"; return; }
#ifdef W3_CRASHTEST
    ol_stubtest();
#endif
    // 1. The tested address of game 5.0.17 (patch 5.02) first: if the code is there, it is used as is - the same
    //    log lines, no search.
    if (readable(g_base + OL_CODE, sizeof ol_code) && memcmp(g_base + OL_CODE, ol_code, sizeof ol_code) == 0) {
        ol_setup(wanted, testLimit, OL_SITE, OL_CONT, OL_SKIP, 0);
        return;
    }
    // 2. At OL_CODE a jump of another mod or add-on, with the 5.0.17 code behind it: the code was there, it is
    //    hooked. Off, and the log says so (not "not found").
    if (ol_hooked()) return;
    // 3. GameBugGuard=0: the guard is off and NOTHING is searched - so this question must come BEFORE the
    //    "so it is searched for" line (Claude, review-8 point 4: "the log now says 'so it is searched for', and
    //    the next line says the guard is off and nothing is searched. Which question must come first?").
    if (!wanted) { g_olState = "off (GameBugGuard=0)"; logf("object list guard: off (GameBugGuard=0 in W3CrashFix.ini) - the game's code is not touched"); return; }
    // 4. Not 5.0.17: the code at the tested address is not that of 5.0.17. Say what is true at this moment - the
    //    code is not at the tested place, so it is searched for - WITHOUT "not installed": that reads as a final
    //    answer, and the real answer (not found / found but not proven / proven and on) still comes (Claude,
    //    review-7 point 4). Compare A and B's single "not found" line.
    logf("object list guard: the game's code at witcher3.exe+0x%X is not that of 5.0.17 (patch 5.02), so it is searched for", OL_CODE);
    int olSelftest = ol_selftest();   // the object list search self-test (a made-up image); the search is not used when it fails
    if (!olSelftest) { g_olState = "off (the code search self-test failed)"; logf("object list guard: not installed - the code search is not used (its self-test failed)"); return; }
    int count = 0; const unsigned char *found = NULL;
    IMAGE_NT_HEADERS64 *nt = (IMAGE_NT_HEADERS64 *)(g_base + ((IMAGE_DOS_HEADER *)g_base)->e_lfanew);
    const unsigned char *lo = g_base, *hi = g_base + nt->OptionalHeader.SizeOfImage;
    tg_build_pieces(lo, hi);
    if (g_tgTruncated) { g_olState = "off (the readable piece list is too long)"; logf("object list guard: not installed - the readable piece list of the game image is longer than %d entries; the search is not used (it could not read the whole image)", TG_PIECES); return; }
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, s++) {
        if (!(s->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        const unsigned char *slo = g_base + s->VirtualAddress, *shi = slo + s->Misc.VirtualSize;
        if (!tg_range_ok(slo, shi - slo)) { logf("object list guard: code section %d not readable, not searched", i); continue; }
        ol_search(slo, shi, &count, &found);
    }
    if (count == 0) {
        g_olState = "off (the object list code was not found)";
        logf("object list guard: not found (off) - the object list code was not found on this game version (0 matches; the 5.0.17 pattern, wild ol_wild[]); the list is not guarded");
        return;
    }
    // Proven needs all of: found exactly once, the two bit maps agree, the entry base is a whole number of entries
    // below them, the 'cmp [rax],imm32' is there, and the limit is 102,400. If any is missing, it is "found but not
    // proven" (off) - the log says the size the first bit map implies (it helps when a new game version comes).
    if (count != 1 || !ol_prove(found, lo, hi)) {
        g_olState = "off (found, not proven)";
        unsigned entrybase = 0, bm1 = 0;
        if (found) { unsigned eb; memcpy(&eb, found + 0x51, 4); entrybase = eb * 16; memcpy(&bm1, found + 0x20, 4); }
        unsigned derived = (entrybase && bm1 > entrybase && !((bm1 - entrybase) % 16)) ? (bm1 - entrybase) / 16 : 0;
        logf("object list guard: found but not proven (off) - the object list code was found %d time(s), first at witcher3.exe+0x%X; to be proven it must be found once, the two bit maps must agree, the entry base must be a whole number of entries below them, and the limit must be %u (102,400). The first match's bit map gave a limit of %u (the 5.0.17 limit is %u)", count, (unsigned)(found - g_base), OL_MAX, derived, OL_MAX);
        return;
    }
    // Proven: found once, the bit maps agree, the entry base is whole, the limit is 102,400. Install, with every
    // address from the place that was found (site = found+0x30, cont = found+0x37, skip = found+0x72).
    unsigned found_offs = (unsigned)(found - g_base);
    unsigned site = found_offs + (OL_SITE - OL_CODE);   // the place the guard sits on (found+0x30)
    unsigned cont = site + 7;                            // after the two replaced instructions (found+0x37)
    unsigned skip = found_offs + (OL_SKIP - OL_CODE);   // the loop's next object (found+0x72)
    ol_setup(wanted, testLimit, site, cont, skip, 1);
}
static void ol_watch(void) {                         // called by sg_watch: every 2 seconds and on the crash path
    static LONG seenPeak, last; static unsigned long long seenSkips; static DWORD at;
    if (!g_ol) return;
    LONG p = g_ol->peak, l = g_ol->left;
    g_olSkips += (ULONG)l - (ULONG)last; last = l;   // right across an overflow too: seen every 2 s, and the test made 77 million a minute
    if (p / OL_STEP != seenPeak / OL_STEP) { logf("object list guard: the game's list of world objects has grown to %ld of %u places", p, g_olMax); seenPeak = p; }
    if (g_olSkips != seenSkips && (!seenSkips || GetTickCount() - at >= 60000)) {      // at most one line a minute
        logf("object list guard: the game's list of world objects is full (%u); skipped %llu time(s) since the last such line (%llu this session; the game tries the same objects again at every update, so this is not a number of objects) - without the guard the game would have written past the end of the list%s",
             g_olMax, g_olSkips - seenSkips, g_olSkips, g_olMax < OL_MAX ? " (not really: this is the lower test limit)" : "");
        if (!seenSkips) event_add("list of world objects full, the guard started skipping objects");
        seenSkips = g_olSkips; at = GetTickCount();
    }
}
// ---------------------------------------------------------------- item lookup guard (EXPERIMENTAL; Onno, 16 Dec 2026: "Start both")
// Three players crashed at 5.0.17 +0x1FA9A95, reading [r8+0x54] with r8 = 0 (task 34, read by Qwen, checked by Claude).
// The caller (+0x2066C6D .. +0x206769B) goes through a list of item numbers and looks each one up in a list of 0x98-byte
// entries (the number at +0x60). When the number is not found, r8 = 0 and it still calls +0x1FA9A60, which reads r8
// without a check. A missing check in the game; what puts an unknown number in the list is not known. Our reading, not
// proven: the preview figure in a menu ("PreviewEntity", "hair", "mask" in this code), most likely Geralt in the inventory.
// The guard changes the call at +0x20672EF: it now goes to a stub. With an entry (r8 != 0) the stub jumps on to
// +0x1FA9A60 and nothing changes. Without one it drops the return address and goes on at +0x20675E8, the game's own end
// of the loop round: it reloads ecx and r10, clears the result slot ([rbp-0x19], [rbp-0x21]) and takes the next number,
// so that one item is passed over. Why the call and not +0x20672CC (Qwen's place): +0x20672CF, three bytes further,
// is where the "found" path jumps in (+0x206746B), so a 5-byte jump at +0x20672CC would cut that instruction in two. At
// the call everything between the two has run, as on the normal path, and only the call's own 4 bytes change.
// Not tested in a game yet. The figure may miss that one item; whether the game also wants it in its list of failed
// ones (+0x20675B9) is open. Only on the tested 5.0.17 code (no code search yet); same setting as the game bug guard.
// Test builds: Ctrl+Alt+Shift+Home makes the stub pass over EVERY item while it is on (press again for off), so the
// skip path runs with the game's real state: open the inventory, the figure should lose items, the game must not crash.
#define IL_CODE   0x2067282u                         // the checked code: the lookup and the call
#define IL_SITE   0x20672EFu                         // call +0x1FA9A60 (5 bytes)
#define IL_RET    0x20672F4u                         // the call's return address
#define IL_CALLEE 0x1FA9A60u                         // the function that reads r8 unchecked
#define IL_FAULT  0x1FA9A95u                         // mov edi,[r8+0x54]: the players' crash
#define IL_SKIP   0x20675E8u                         // the game's own end of the loop round
static const unsigned char il_code[] = {             // +0x2067282 .. +0x20672F4 (ends with the call)
    0x48,0x8b,0x07,0x49,0x63,0xcf,0x48,0x89,0x55,0x9f,0x44,0x8b,0x14,0x88,0x84,0xdb,
    0x75,0x38,0x44,0x8b,0x82,0x48,0x01,0x00,0x00,0x33,0xc9,0x45,0x85,0xc0,0x74,0x2a,
    0x4d,0x8b,0x4d,0x00,0x48,0x8b,0xda,0x48,0x89,0x55,0x9f,0x0f,0x1f,0x00,0x48,0x63,
    0xc1,0x48,0x69,0xd0,0x98,0x00,0x00,0x00,0x46,0x39,0x54,0x0a,0x60,0x0f,0x84,0x8e,
    0x01,0x00,0x00,0xff,0xc1,0x41,0x3b,0xc8,0x72,0xe4,0x45,0x33,0xc0,0x48,0x8b,0x5d,
    0xaf,0x4c,0x8d,0x4d,0xbf,0x80,0x65,0xc3,0xf0,0x48,0x8d,0x55,0xdf,0xb8,0x01,0x00,
    0x00,0x00,0xc6,0x44,0x24,0x20,0x00,0x48,0x8b,0xcb,0x89,0x45,0xbf,0xe8,0x6c,0x27,
    0xf4,0xff };
static const unsigned char il_skipcode[] = {         // +0x20675E8 .. +0x2067612: reload ecx, r10, rdi, clear the slot, next round
    0x8b,0x0d,0xba,0x8e,0xc1,0x03,0x4c,0x8b,0x55,0x9f,0x48,0x8b,0x7d,0x67,0xc7,0x45,
    0xe7,0x00,0x00,0x00,0x00,0x48,0xc7,0x45,0xdf,0x00,0x00,0x00,0x00,0x41,0xff,0xc7,
    0x44,0x3b,0x7f,0x08,0x0f,0x82,0xde,0xfb,0xff,0xff };
static const unsigned char il_callee[] = {           // +0x1FA9A60 .. +0x1FA9A99, up to and with the bad read (the first 5 bytes are not compared: another mod may hook there)
    0x4c,0x89,0x4c,0x24,0x20,0x4c,0x89,0x44,0x24,0x18,0x55,0x53,0x56,0x57,0x41,0x54,
    0x41,0x55,0x41,0x56,0x41,0x57,0x48,0x8d,0x6c,0x24,0xe8,0x48,0x81,0xec,0x18,0x01,
    0x00,0x00,0x45,0x33,0xff,0x49,0x8b,0xf1,0x4c,0x89,0x3a,0x49,0x8b,0xd8,0x44,0x89,
    0x7a,0x08,0x4c,0x8b,0xf2,0x41,0x8b,0x78,0x54 };
typedef struct { volatile LONG cnt, id, all; } IlData;   // skips, the last number not found (r10d), test: pass over all
static IlData *g_il;                                 // NULL: the guard is not installed
static const char *g_ilState = "not checked";        // for the crash log
static unsigned char g_ilCall[5];                    // the call as the guard wrote it, to see if another mod changes it
// The stub, at the start of m, with its data in the second page. At the call: r8 = the entry or 0, r10d = the number
// looked up (set at +0x206728C, not changed after), [rsp] = +0x20672F4. Only flags change on the pass-on path.
static int il_make_stub(unsigned char *m, void *callee, void *skip) {
    IlData *d = (IlData *)(m + 0x1000);
    static const unsigned char stub[] = {
        0x80,0x3D,0,0,0,0,0x00,         //  0 cmp byte [rip+all],0   (test builds only ever set it)
        0x75,0x13,                      //  7 jne 28
        0x4D,0x85,0xC0,                 //  9 test r8,r8
        0x74,0x0E,                      // 12 je 28
        0xFF,0x25,0,0,0,0,              // 14 jmp [rip+0] -> the game's function (the 8 bytes at 20)
        0,0,0,0,0,0,0,0,
        0xF0,0xFF,0x05,0,0,0,0,         // 28 lock inc dword [rip+cnt]
        0x44,0x89,0x15,0,0,0,0,         // 35 mov [rip+id],r10d
        0x48,0x83,0xC4,0x08,            // 42 add rsp,8              (the return address: the game's call is not finished)
        0xFF,0x25,0,0,0,0,              // 46 jmp [rip+0] -> the end of the loop round (the 8 bytes at 52; stub ends at 60)
        0,0,0,0,0,0,0,0 };
    memcpy(m, stub, sizeof stub);
    memcpy(m + 20, &callee, 8); memcpy(m + 52, &skip, 8);
    int ok = sg_rel(m + 2, m + 7, (void *)&d->all) && sg_rel(m + 31, m + 35, (void *)&d->cnt) && sg_rel(m + 38, m + 42, (void *)&d->id);
    DWORD old;
    ok = ok && VirtualProtect(m, 0x1000, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), m, 0x1000);
    return ok;
}
#ifdef W3_CRASHTEST
// Test builds: the real stub, called the way the game calls it, from a few bytes that stand in for the game's loop. With
// an entry, the stand-in function must run and its answer come back; without one (or with "pass over all"), the
// stand-in end of the round must be reached, with the stack as it was and the number counted.
static void il_stubtest(void) {
    static const unsigned char around[] = {
        0x48,0x83,0xEC,0x28,            //  0 sub rsp,0x28
        0x4D,0x8B,0xD1,                 //  4 mov r10,r9             (the number)
        0xE8,0,0,0,0,                   //  7 call stub              (the 4 bytes at 8)
        0x48,0x83,0xC4,0x28, 0xC3,      // 12 add rsp,0x28 / ret     (the function answered: rax)
        0xB8,0x22,0x22,0,0,             // 17 the end of the round: mov eax,0x2222
        0x48,0x83,0xC4,0x28, 0xC3,      // 22 add rsp,0x28 / ret
        0xB8,0x11,0x11,0,0, 0xC3 };     // 27 the stand-in function: mov eax,0x1111 / ret
    char fail[120] = "";
    unsigned char *m = (unsigned char *)VirtualAlloc(NULL, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (m) { memcpy(m + 128, around, sizeof around); sg_rel(m + 128 + 8, m + 128 + 12, m); }
    if (!m || !il_make_stub(m, m + 128 + 27, m + 128 + 17)) lstrcpyA(fail, "the stub could not be made");
    IlData *d = m ? (IlData *)(m + 0x1000) : NULL;
    static const struct { int entry, all; } cases[] = { { 1, 0 }, { 0, 0 }, { 1, 1 }, { 0, 1 } };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0] && !fail[0]; i++) {
        LONG before = d->cnt; d->all = cases[i].all; d->id = 0;
        static unsigned char entry[0x98];
        unsigned got = ((unsigned (*)(void *, void *, void *, ULONG_PTR))(void *)(m + 128))(NULL, NULL, cases[i].entry ? entry : NULL, 0xE3C);
        int skip = !cases[i].entry || cases[i].all;
        int ok = skip ? (got == 0x2222 && d->cnt == before + 1 && d->id == 0xE3C) : (got == 0x1111 && d->cnt == before && d->id == 0);
        if (!ok) snprintf(fail, sizeof fail, "entry %s, pass over all %s: returned 0x%X, skips %ld, number 0x%lX",
                          cases[i].entry ? "found" : "not found", cases[i].all ? "on" : "off", got, d->cnt - before, (unsigned long)d->id);
    }
    if (m) VirtualFree(m, 0, MEM_RELEASE);
    if (fail[0]) logf("item lookup guard: stub test FAILED - %s", fail);
    else logf("item lookup guard: stub test passed (entry found and not found, pass over all on and off)");
}
#endif
static void il_install(int wanted) {
    if (!g_base) { g_ilState = "not this program"; return; }
#ifdef W3_CRASHTEST
    il_stubtest();
#endif
    unsigned char *site = g_base + IL_SITE;
    int codeOk = readable(g_base + IL_CODE, sizeof il_code) && readable(g_base + IL_SKIP, sizeof il_skipcode)
              && readable(g_base + IL_CALLEE, sizeof il_callee);
    if (codeOk && memcmp(g_base + IL_CODE, il_code, sizeof il_code - 4)) codeOk = 0;               // all but the call's 4 bytes
    if (codeOk && (memcmp(g_base + IL_SKIP, il_skipcode, sizeof il_skipcode)
                   || memcmp(g_base + IL_CALLEE + 5, il_callee + 5, sizeof il_callee - 5))) codeOk = 0;
    if (!codeOk) {
        g_ilState = "off (not the tested 5.0.17 code)";
        logf("item lookup guard: not installed - the game's code at witcher3.exe+0x%X is not that of 5.0.17 (patch 5.02); this guard has no code search yet", IL_CODE);
        return;
    }
    int rel; memcpy(&rel, site + 1, 4);
    const unsigned char *to = site + 5 + rel;
    if (to != g_base + IL_CALLEE) {                  // the call was pointed elsewhere by another mod or add-on
        g_ilState = "off (another mod or add-on had already changed the game's call)";
        logf("item lookup guard: not installed - another mod or add-on changed the game's call at witcher3.exe+0x%X before W3CrashFix loaded (it now goes to %p). Patching over its change could break both, so the guard stays off", IL_SITE, (void *)to);
        return;
    }
    if (!wanted) { g_ilState = "off (GameBugGuard=0)"; logf("item lookup guard: off (GameBugGuard=0 in W3CrashFix.ini) - the game's code is not touched"); return; }
    unsigned char *m = sg_alloc_near();
    if (!m) { g_ilState = "off (no memory near the game)"; logf("item lookup guard: not installed - no memory within 2 GB of the game"); return; }
    unsigned char call[5] = { 0xE8 };
    DWORD old;
    if (!il_make_stub(m, g_base + IL_CALLEE, g_base + IL_SKIP) || !sg_rel(call + 1, site + 5, m)
        || !VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) {
        g_ilState = "off (patching failed)";
        logf("item lookup guard: could not be installed (witcher3.exe+0x%X, memory at %p, error %lu)", IL_SITE, (void *)m, GetLastError());
        return;
    }
    memcpy(site + 1, call + 1, 4);                   // only the call's target changes; the 0xE8 stays
    VirtualProtect(site, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    memcpy(g_ilCall, site, 5);
    g_il = (IlData *)(m + 0x1000);
    g_ilState = "on";
    logf("item lookup guard: on (experimental) - when the game looks up an item number that is not in the list, the call at witcher3.exe+0x%X is passed over instead of crashing at +0x%X (stub at %p); each skip is logged", IL_SITE, IL_FAULT, (void *)m);
}
static void il_watch(void) {                         // called by sg_watch: every 2 seconds and on the crash path
    static LONG seen; static int changed;
    if (!g_il) return;
    if (!changed && memcmp(g_base + IL_SITE, g_ilCall, 5)) {
        const unsigned char *p = g_base + IL_SITE;
        changed = 1;
        g_ilState = "changed by another mod or add-on after it was installed";
        logf("item lookup guard: another mod or add-on changed the guard's call at witcher3.exe+0x%X after W3CrashFix installed it (bytes now %02X %02X %02X %02X %02X)",
             IL_SITE, p[0], p[1], p[2], p[3], p[4]);
        event_add("item lookup guard changed by another mod or add-on");
    }
    LONG n = g_il->cnt;
    if (n == seen) return;
    logf("item lookup guard: passed over an item number that was not in the list %ld time(s) since the last check (%ld this session), the last one %lu (0x%lX)%s - without the guard the game would most likely have crashed at witcher3.exe+0x%X",
         n - seen, n, (unsigned long)(ULONG)g_il->id, (unsigned long)(ULONG)g_il->id, g_il->all ? " (TEST: every item is passed over)" : "", IL_FAULT);
    if (!seen) event_add("item lookup guard passed over an unknown item number (%lu)", (unsigned long)(ULONG)g_il->id);
    seen = n;
}
// ---------------------------------------------------------------- save text guard and frame guard (3.9.0, EXPERIMENTAL; Onno, 24 Dec 2026: "yes and build the test version")
// SAVE TEXT GUARD. Eight players crashed while loading a save, three of them without mods: a stack overflow at +0x1A5BE77,
// called from +0x26C978E. The game's text reader +0x26C96D0 reads a length, and for a text of one byte per letter (a
// negative length) it puts all letters on the stack. The save's list of installed mods (read by +0x1F85DAA, through the
// value reader +0x255AB30) held a name of 50,331,678 letters; in one report 33,554,452. The stack is 32 MB, so that never
// fits. Read in two crash dumps: the save really holds that length, so the game wrote it that way; why is not known.
// The guard sits at +0x26C970B, right after the length is read. Only when the stream is the save reader (its method table
// is +0x3A1EEC8) and the length is -32 MB or beyond (it can only crash), the length becomes 0: the game then takes its own way
// out for an empty text. The value reader jumps to the end of the value by itself (+0x255AD71), so what follows is read
// from the right place. Lost: one name in the list used for the "missing mods" warning.
// FRAME GUARD. Two players (one without mods) crashed at +0x32FBC8, writing address 0x8, and a third (without mods) at +0x32FBB3. A worker job (+0x32FBA0) follows a
// frame through its steps and at the end marks the frame's progress object as finished: it reads the pointer
// [frame+0x53D8] again and stores 3 at +8. When the game cleans up the frame (+0x1C007F0) it does that same step itself
// (+0x1C00838: stores 3), then releases the object and sets the pointer to 0. If that comes just before the job's last
// step, the job writes through 0. The game's own other uses all test for 0 first. The guard sits at +0x32FBC3: with a
// pointer it goes on as before, with 0 it passes over the one store, which the clean-up has already done.
// FRAME GUARD, FIRST CHECK (Onno, 25 Dec 2026: "yes"). The third player's crash is the same bug a moment earlier: the clean-up
// was over before the job began, so the job's FIRST read of the pointer (+0x32FBAC) gave 0 and the call through it crashed at
// +0x32FBB3. A second small guard at +0x32FBAC does that read itself; with 0 it goes to the end of the function, because
// there is no object left to call or to mark. The caller (+0x1D5FFD4) does not use what the function returns.
// Both only on the tested 5.0.17 code (no code search yet); same setting as the game bug guard. Neither stub touches the
// stack, so call stacks through these functions stay readable.
// Test builds: Ctrl+Alt+Shift+1, +2 and +3 (the first check) call the game's own functions with exactly these situations.
#define SV_CODE  0x26C96FCu
#define SV_SITE  0x26C970Bu                          // mov ecx,[rbp+0x38] / test ecx,ecx (5 bytes)
#define SV_FN    0x26C96D0u                          // the text reader
#define SV_VT    0x3A1EEC8u                          // the save reader's method table
#define SV_FAULT 0x1A5BE77u                          // the compiler's stack check: any stack overflow can end here
#define FR_FN    0x32FBA0u
#define FR_SITE  0x32FBC3u                           // mov eax,3 (5 bytes)
#define FR_SKIP  0x32FBCBu                           // after the store
#define FR_FAULT 0x32FBC8u                           // xchg [rcx+8],eax: the players' crash
#define FR_SITE1 0x32FBACu                           // mov rcx,[rax+0x53D8] (7 bytes), the first read
#define FR_FAULT1 0x32FBB3u                          // mov rax,[rcx]: the third player's crash
#define FR_HALF  25                                  // +0x32FBA0 .. +0x32FBB8 for the first check, the rest for the second
static const unsigned char sv_code[] = {             // +0x26C96FC .. +0x26C971B
    0x48,0x8d,0x55,0x38,0x89,0x5d,0x38,0x48,0x8b,0xce,0xe8,0x15,0x0c,0x04,0x00,0x8b,0x4d,0x38,0x85,0xc9,0x0f,0x84,0xfd,0x02,0x00,0x00,0x8b,0xc1,0x79,0x02,0xf7,0xd8 };
static const unsigned char fr_code[] = {             // +0x32FBA0 .. +0x32FBD0, the whole function
    0x40,0x53,0x48,0x83,0xec,0x20,0x48,0x8b,0x01,0x48,0x8b,0xd9,0x48,0x8b,0x88,0xd8,0x53,0x00,0x00,0x48,0x8b,0x01,0xff,0x50,0x18,
    0x48,0x8b,0x03,0x48,0x8b,0x88,0xd8,0x53,0x00,0x00,0xb8,0x03,0x00,0x00,0x00,0x87,0x41,0x08,0x48,0x83,0xc4,0x20,0x5b,0xc3 };
typedef struct { void *volatile vt; volatile LONG cnt, val; } XgData;   // the save reader's table; steps in; the last length
typedef struct {
    const char *name, *state; unsigned code, site; const unsigned char *bytes; size_t n, len;   // len: bytes replaced at the site
    XgData *d; unsigned char jmp[5]; LONG seen; int changed;
} XGuard;
static XGuard g_sv = { "save text guard", "not checked", SV_CODE, SV_SITE, sv_code, sizeof sv_code, 5, NULL, {0}, 0, 0 };
// The frame guard's two sites are in one function. Each checks its own half of it, so neither sees the other's jump.
static XGuard g_f1 = { "frame guard, first check", "not checked", FR_FN, FR_SITE1, fr_code, FR_HALF, 7, NULL, {0}, 0, 0 };
static XGuard g_fr = { "frame guard", "not checked", FR_FN + FR_HALF, FR_SITE, fr_code + FR_HALF, sizeof fr_code - FR_HALF, 5, NULL, {0}, 0, 0 };
static int xg_seal(unsigned char *m, int ok) {
    DWORD old;
    ok = ok && VirtualProtect(m, 0x1000, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), m, 0x1000);
    return ok;
}
// At the site: [rbp+0x38] = the length just read, rsi = the stream; rax, rcx, rdx and r8 to r11 are free (a call just returned).
static int sv_make_stub(unsigned char *m, void *cont, void *vt) {
    XgData *d = (XgData *)(m + 0x1000);
    static const unsigned char stub[] = {
        0x8B,0x4D,0x38,                 //  0 mov ecx,[rbp+0x38]
        0x81,0xF9,0x00,0x00,0x00,0xFE,  //  3 cmp ecx,-0x2000000    (32 MB, one byte per letter)
        0x7F,0x1E,                      //  9 jg 41
        0x48,0x8B,0x05,0,0,0,0,         // 11 mov rax,[rip+vt]
        0x48,0x39,0x06,                 // 18 cmp [rsi],rax         (the save reader?)
        0x75,0x12,                      // 21 jne 41
        0xF0,0xFF,0x05,0,0,0,0,         // 23 lock inc dword [rip+cnt]
        0x89,0x0D,0,0,0,0,              // 30 mov [rip+val],ecx
        0x31,0xC9,                      // 36 xor ecx,ecx
        0x89,0x4D,0x38,                 // 38 mov [rbp+0x38],ecx
        0x85,0xC9,                      // 41 test ecx,ecx          (the game's own test, for the je that follows)
        0xE9,0,0,0,0 };                 // 43 jmp cont
    memcpy(m, stub, sizeof stub);
    d->vt = vt;
    return xg_seal(m, sg_rel(m + 14, m + 18, (void *)&d->vt) && sg_rel(m + 26, m + 30, (void *)&d->cnt)
                      && sg_rel(m + 32, m + 36, (void *)&d->val) && sg_rel(m + 44, m + 48, cont));
}
static int fr_make_stub(unsigned char *m, void *cont, void *skip) {
    XgData *d = (XgData *)(m + 0x1000);
    static const unsigned char stub[] = {
        0x48,0x85,0xC9,                 //  0 test rcx,rcx
        0x74,0x0A,                      //  3 je 15
        0xB8,0x03,0x00,0x00,0x00,       //  5 mov eax,3
        0xE9,0,0,0,0,                   // 10 jmp cont              (the game's own store)
        0xF0,0xFF,0x05,0,0,0,0,         // 15 lock inc dword [rip+cnt]
        0xE9,0,0,0,0 };                 // 22 jmp skip
    memcpy(m, stub, sizeof stub);
    return xg_seal(m, sg_rel(m + 11, m + 15, cont) && sg_rel(m + 18, m + 22, (void *)&d->cnt) && sg_rel(m + 23, m + 27, skip));
}
// The first check: rax = the frame. The game's own read, then its call (cont) or the end of the function (skip).
static int f1_make_stub(unsigned char *m, void *cont, void *skip) {
    XgData *d = (XgData *)(m + 0x1000);
    static const unsigned char stub[] = {
        0x48,0x8B,0x88,0xD8,0x53,0,0,   //  0 mov rcx,[rax+0x53D8]
        0x48,0x85,0xC9,                 //  7 test rcx,rcx
        0x74,0x05,                      // 10 je 17
        0xE9,0,0,0,0,                   // 12 jmp cont
        0xF0,0xFF,0x05,0,0,0,0,         // 17 lock inc dword [rip+cnt]
        0xE9,0,0,0,0 };                 // 24 jmp skip
    memcpy(m, stub, sizeof stub);
    return xg_seal(m, sg_rel(m + 13, m + 17, cont) && sg_rel(m + 20, m + 24, (void *)&d->cnt) && sg_rel(m + 25, m + 29, skip));
}
#ifdef W3_CRASHTEST
// Test builds: the real stubs, run from a few bytes that stand in for the game's code around them.
static void xg_stubtest(void) {
    static const unsigned char svAround[] = {
        0x56, 0x55, 0x48,0x89,0xCE, 0x48,0x89,0xD5,     //  0 push rsi / push rbp / mov rsi,rcx / mov rbp,rdx
        0xE9,0,0,0,0,                                   //  8 jmp stub
        0x8B,0xC1, 0x75,0x05, 0xB8,0x55,0x55,0,0,       // 13 mov eax,ecx / jne 22 / mov eax,0x5555   (0x5555: the "empty" way out)
        0x5D, 0x5E, 0xC3 };                             // 22 pop rbp / pop rsi / ret
    static const unsigned char frAround[] = { 0xE9,0,0,0,0, 0x87,0x41,0x08, 0xC3 };   // jmp stub / xchg [rcx+8],eax / ret
    static const struct { int len, own, want, hit; } sv[] = {
        { -30, 1, -30, 0 }, { 0, 1, 0x5555, 0 }, { 50000000, 1, 50000000, 0 }, { -0x1FFFFFF, 1, -0x1FFFFFF, 0 },
        { -0x300001E, 1, 0x5555, 1 }, { -0x2000014, 1, 0x5555, 1 }, { INT_MIN, 1, 0x5555, 1 }, { -0x300001E, 0, -0x300001E, 0 } };
    char fail[140] = "";
    static int vtA, vtB;
    unsigned char *m = (unsigned char *)VirtualAlloc(NULL, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (m) { memcpy(m + 128, svAround, sizeof svAround); sg_rel(m + 128 + 9, m + 128 + 13, m); }
    if (!m || !sv_make_stub(m, m + 128 + 13, &vtA)) lstrcpyA(fail, "the stub could not be made");
    XgData *d = (XgData *)(m + 0x1000);
    for (size_t i = 0; i < sizeof sv / sizeof sv[0] && !fail[0]; i++) {
        void *stream[2] = { sv[i].own ? (void *)&vtA : (void *)&vtB, NULL };
        int frame[32] = { 0 }; LONG before = d->cnt;
        frame[14] = sv[i].len;                           // [rbp+0x38]
        int got = ((int (*)(void *, void *))(void *)(m + 128))(stream, frame);
        if (got != sv[i].want || d->cnt - before != sv[i].hit || frame[14] != (sv[i].hit ? 0 : sv[i].len) || (sv[i].hit && d->val != sv[i].len))
            snprintf(fail, sizeof fail, "length %d, %s: returned %d, stepped in %ld, length after %d", sv[i].len, sv[i].own ? "save reader" : "another reader", got, d->cnt - before, frame[14]);
    }
    if (m) VirtualFree(m, 0, MEM_RELEASE);
    if (fail[0]) logf("save text guard: stub test FAILED - %s", fail); else logf("save text guard: stub test passed (8 lengths and readers)");
    fail[0] = 0;
    m = (unsigned char *)VirtualAlloc(NULL, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (m) { memcpy(m + 128, frAround, sizeof frAround); sg_rel(m + 128 + 1, m + 128 + 5, m); }
    if (!m || !fr_make_stub(m, m + 128 + 5, m + 128 + 8)) lstrcpyA(fail, "the stub could not be made");
    else {
        d = (XgData *)(m + 0x1000);
        int obj[4] = { 7, 7, 1, 7 };
        ((void (*)(void *))(void *)(m + 128))(obj);
        if (obj[2] != 3 || obj[1] != 7 || obj[3] != 7 || d->cnt) snprintf(fail, sizeof fail, "with an object: mark %d, stepped in %ld", obj[2], d->cnt);
        else { ((void (*)(void *))(void *)(m + 128))(NULL); if (d->cnt != 1) snprintf(fail, sizeof fail, "without an object: stepped in %ld", d->cnt); }
    }
    if (m) VirtualFree(m, 0, MEM_RELEASE);
    if (fail[0]) logf("frame guard: stub test FAILED - %s", fail); else logf("frame guard: stub test passed (with and without the object)");
    fail[0] = 0;
    // mov rax,rcx / jmp stub / cont: mov eax,1 / ret / skip: mov eax,2 / ret
    static const unsigned char f1Around[] = { 0x48,0x89,0xC8, 0xE9,0,0,0,0, 0xB8,1,0,0,0, 0xC3, 0xB8,2,0,0,0, 0xC3 };
    m = (unsigned char *)VirtualAlloc(NULL, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (m) { memcpy(m + 128, f1Around, sizeof f1Around); sg_rel(m + 128 + 4, m + 128 + 8, m); }
    if (!m || !f1_make_stub(m, m + 128 + 8, m + 128 + 14)) lstrcpyA(fail, "the stub could not be made");
    else {
        d = (XgData *)(m + 0x1000);
        static unsigned char frame[0x53E0];
        *(void **)(void *)(frame + 0x53D8) = frame;
        int with = ((int (*)(void *))(void *)(m + 128))(frame); LONG c1 = d->cnt;
        *(void **)(void *)(frame + 0x53D8) = NULL;
        int without = ((int (*)(void *))(void *)(m + 128))(frame);
        if (with != 1 || c1 || without != 2 || d->cnt != 1) snprintf(fail, sizeof fail, "with an object: way %d, stepped in %ld; without: way %d, stepped in %ld", with, c1, without, d->cnt);
    }
    if (m) VirtualFree(m, 0, MEM_RELEASE);
    if (fail[0]) logf("frame guard, first check: stub test FAILED - %s", fail); else logf("frame guard, first check: stub test passed (with and without the object)");
}
#endif
static void xg_install(XGuard *g, int wanted) {
    if (!g_base) { g->state = "not this program"; return; }
    unsigned char *site = g_base + g->site; const unsigned char *code = g_base + g->code;
    size_t at = g->site - g->code;
    if (!readable(code, g->n) || memcmp(code, g->bytes, at) || memcmp(code + at + g->len, g->bytes + at + g->len, g->n - at - g->len)) {
        g->state = "off (not the tested 5.0.17 code)";
        logf("%s: not installed - the game's code at witcher3.exe+0x%X is not that of 5.0.17 (patch 5.02); this guard has no code search yet", g->name, g->code);
        return;
    }
    if (memcmp(site, g->bytes + at, g->len)) {
        g->state = "off (another mod or add-on had already changed the game's code)";
        logf("%s: not installed - another mod or add-on changed the game's code at witcher3.exe+0x%X before W3CrashFix loaded. Patching over its change could break both, so the guard stays off", g->name, g->site);
        return;
    }
    if (!wanted) { g->state = "off (GameBugGuard=0)"; logf("%s: off (GameBugGuard=0 in W3CrashFix.ini) - the game's code is not touched", g->name); return; }
    unsigned char *m = sg_alloc_near();
    if (!m) { g->state = "off (no memory near the game)"; logf("%s: not installed - no memory within 2 GB of the game", g->name); return; }
    int ok = g == &g_sv ? sv_make_stub(m, site + g->len, g_base + SV_VT)
           : (g == &g_f1 ? f1_make_stub : fr_make_stub)(m, site + g->len, g_base + FR_SKIP);
    if (!ok || !sg_jump(site, g->len, m)) {
        g->state = "off (patching failed)";
        logf("%s: could not be installed (witcher3.exe+0x%X, memory at %p, error %lu)", g->name, g->site, (void *)m, GetLastError());
        return;
    }
    memcpy(g->jmp, site, 5);
    g->d = (XgData *)(m + 0x1000);
    g->state = "on";
    if (g == &g_sv) logf("save text guard: on (experimental) - a text in a save with an impossible length (32 MB or more) is read as an empty one instead of crashing the game (witcher3.exe+0x%X, stub at %p); each time is logged", g->site, (void *)m);
    else if (g == &g_f1) logf("frame guard, first check: on (experimental) - when the game has cleaned up a frame before its last job begins, that job is passed over instead of crashing at witcher3.exe+0x%X (stub at %p); each time is logged", FR_FAULT1, (void *)m);
    else logf("frame guard: on (experimental) - when the game has already cleaned up a frame, the job that would still mark it as finished passes over that instead of crashing at witcher3.exe+0x%X (stub at %p); each time is logged", FR_FAULT, (void *)m);
}
static void xg_watch(XGuard *g) {                    // called by sg_watch: every 2 seconds and on the crash path
    if (!g->d) return;
    const unsigned char *p = g_base + g->site;
    if (!g->changed && memcmp(p, g->jmp, 5)) {
        g->changed = 1;
        g->state = "changed by another mod or add-on after it was installed";
        logf("%s: another mod or add-on changed the guard's jump at witcher3.exe+0x%X after W3CrashFix installed it (bytes now %02X %02X %02X %02X %02X)", g->name, g->site, p[0], p[1], p[2], p[3], p[4]);
        event_add("%s changed by another mod or add-on", g->name);
    }
    LONG n = g->d->cnt;
    if (n == g->seen) return;
    if (g == &g_sv) logf("save text guard: read %ld text(s) with an impossible length in a save as empty since the last check (%ld this session), the last length %lld - without the guard the game would have crashed with a stack overflow at witcher3.exe+0x%X", n - g->seen, n, -(long long)g->d->val, SV_FAULT);
    else if (g == &g_f1) logf("frame guard, first check: passed over the last job of a frame that was already cleaned up %ld time(s) since the last check (%ld this session) - without the guard the game would have crashed at witcher3.exe+0x%X", n - g->seen, n, FR_FAULT1);
    else logf("frame guard: passed over the last step of a frame that was already cleaned up %ld time(s) since the last check (%ld this session) - without the guard the game would have crashed at witcher3.exe+0x%X", n - g->seen, n, FR_FAULT);
    if (!g->seen) event_add("%s stepped in", g->name);
    g->seen = n;
}
// Called every 2 seconds (watch_events) and on the crash path: one line per function that skipped since the last look.
static void sg_watch(void) {
    static LONG seenA, seenB;
    tl_watch(); ol_watch(); il_watch(); xg_watch(&g_sv); xg_watch(&g_f1); xg_watch(&g_fr);
    if (!g_sg) return;
    // The guard's own jumps still in place? Another mod or add-on that hooks A or B after W3CrashFix replaces them
    // (see g_sgHookedFirst). Logged once; the guard may then not be called any more, or called by that mod's code.
    if (g_sgOn && !g_sgChanged[0]) {
        int cA = memcmp(g_base + g_sgA, g_sgJmpA, sizeof g_sgJmpA) != 0, cB = memcmp(g_base + g_sgB, g_sgJmpB, sizeof g_sgJmpB) != 0;
        if (cA || cB) {
            const unsigned char *p = g_base + (cB ? g_sgB : g_sgA);
            const void *to = NULL; char d[96] = "code that is not a jump";
            if (sg_hook_len(p, &to)) { if (readable(to, 1)) sg_caller((void *)to, d, sizeof d); else snprintf(d, sizeof d, "%p", to); }
            snprintf(g_sgChanged, sizeof g_sgChanged, "function %s%s at witcher3.exe+0x%X now jumps to %s",
                     cA ? "A" : "B", cA && cB ? " (and B)" : "", cA ? g_sgA : g_sgB, d);
            snprintf(g_sgStateBuf, sizeof g_sgStateBuf, "changed by another mod or add-on after it was installed (%s)", g_sgChanged);
            g_sgState = g_sgStateBuf;
            logf("game bug guard: another mod or add-on changed the guard's jump after W3CrashFix installed it: %s "
                 "(first bytes now %02X %02X %02X %02X %02X %02X). The two hook the same game function and may get in each other's way",
                 g_sgChanged, p[0], p[1], p[2], p[3], p[4], p[5]);
            event_add("game bug guard changed by another mod or add-on");
        }
    }
    LONG a = g_sg->cntA, b = g_sg->cntB;
    char c[96];
    // The full line in the log; a short one among the events (their text holds 120 characters)
    if (a != seenA) {
        sg_caller(g_sg->lastA, c, sizeof c);
        logf("game bug guard: skipped a bad slot in witcher3.exe+0x%X %ld time(s) since the last check (%ld this session), the last one slot %lu%s, called from %s - without the guard the game would most likely have crashed at +0x%X",
             g_sgA, a - seenA, a, (unsigned long)(ULONG)g_sg->slotA, g_sg->slotA ? " (too large: the experimental slot limit)" : "", c, g_sgAF);
        event_add("game bug guard skipped a bad slot (A, %ld this session, last slot %lu)", a, (unsigned long)(ULONG)g_sg->slotA);
        seenA = a;
    }
    if (b != seenB) {
        sg_caller(g_sg->lastB, c, sizeof c);
        logf("game bug guard: skipped a bad slot in witcher3.exe+0x%X %ld time(s) since the last check (%ld this session), the last one slot %lu%s, called from %s - without the guard the game would most likely have crashed at +0x%X",
             g_sgB, b - seenB, b, (unsigned long)(ULONG)g_sg->slotB, g_sg->slotB ? " (too large: the experimental slot limit)" : "", c, g_sgBF);
        event_add("game bug guard skipped a bad slot (B, %ld this session, last slot %lu)", b, (unsigned long)(ULONG)g_sg->slotB);
        seenB = b;
    }
    static LONG seenT[TG_N];
    for (size_t i = 0; g_tg && i < TG_N; i++) {
        LONG n = g_tg[i].cnt;
        if (n == seenT[i]) continue;
        sg_caller(g_tg[i].last, c, sizeof c);
        logf("game bug guard: function %c (witcher3.exe+0x%X) got a bad slot %ld time(s) since the last check (%ld this session), the last one slot %lu%s, called from %s - turned into the game's own \"no slot\"",
             tg_defs[i].letter, (unsigned)(g_tgFound[i] - g_base), n - seenT[i], n, (unsigned long)(ULONG)g_tg[i].slot, g_tg[i].slot ? " (too large: the experimental slot limit)" : "", c);
        event_add("game bug guard skipped a bad slot (%c, %ld this session, last slot %lu)", tg_defs[i].letter, n, (unsigned long)(ULONG)g_tg[i].slot);
        seenT[i] = n;
    }
}
static LONG tg_total(void) {
    LONG n = 0;
    for (size_t i = 0; g_tg && i < TG_N; i++) n += g_tg[i].cnt;
    return n;
}

// ---------------------------------------------------------------- crash report
// When the game crashes, the mod writes what crashed into the log, saves the session as W3CrashFix.crash.log with a
// short summary on top, and writes W3CrashFix-report.html next to it and opens that page. The page shows the summary
// and two ways to report it (a pre-filled GitHub issue, or copy the summary and open the Nexus page). Nothing is
// sent by the mod itself. OpenReportPage=0 in W3CrashFix.ini stops the page from opening.
// OpenLogFolder=1 also opens the crash log's folder (off by default).
// <mod version>-<game version it was tested with> (Onno, 26 Nov 2026: "5.0.16 meant tested with and i want to keep it
// in for the new version we test with"). 5.0.17 is the file version of game patch 5.02 (the menu says 5.02).
#define W3CF_VERSION "3.9.0-5.0.17"
static const char *g_flavor = "";
static char g_adapterName[192] = "unknown";
static LPTOP_LEVEL_EXCEPTION_FILTER g_prevFilter;
static volatile LONG g_crashed, g_noticed;
static __thread int g_inPrevThis;   // task 33 r3: 1 while THIS thread is inside the hand-off to the game's handler (see crash_filter). Per-thread on purpose: round 2's process-wide g_inPrev flag knew THAT some thread was inside, not WHICH, so it wrongly answered a different thread's crash (case d) as if it were (a), and it could even be cleared by that other thread before our own re-entry (the loop in case a). __thread, not __declspec(thread): the toolchain (zig cc -> clang, x86_64-windows-gnu) ignores the MSVC form and silently makes it a plain global
static volatile LONG g_guardCount;    // task 33: how often we put our filter back over a foreign one (the log counts it after a few lines)
// The processor error retry (3.5.0, experimental; Onno, 5 Dec 2026: "a guard against this crash? possible?" - "if
// there's a risk, it should obviously be off by default and the user should know ... the ini should have the info as
// well as the readme" - "another entry in the ini for this, don't put it under the gamebugguard"). Known crash 2 is an
// execute fault at an address that is not where the processor was, on ordinary game code; the instruction pointer
// Windows hands over is still the right one. With CpuErrorRetry=1 the first notice (crash_notice) answers "carry on at
// the same instruction" instead of letting the game crash, at most W3CF_CPU_RETRY_MAX times per session, each one
// logged. It prevents nothing: the cause (processor, its settings, or a program outside the game) stays, which is the
// risk the ini note and the README spell out. Off by default; nothing asks the user to switch it on.
#define W3CF_CPU_RETRY_MAX 3
static int g_cpuRetry;                               // CpuErrorRetry=1 in W3CrashFix.ini
static volatile LONG g_cpuRetries;                   // retries answered this session
static HANDLE g_msgEvent;                            // set by the retry: show the on-screen message (see there)
static volatile LONG g_msgAsked, g_msgAskedT;        // the retry asked for the message, and when (debug, see msg_watchdog)
static char g_crSum[12288 + 65536], g_crEsc[6144], g_crBuf[65536];   // the summary holds the call stack (g_crStack)

static const char *exc_name(DWORD c) {
    switch (c) {
    case EXCEPTION_ACCESS_VIOLATION:      return "access violation";
    case EXCEPTION_IN_PAGE_ERROR:         return "in-page error";
    case EXCEPTION_ILLEGAL_INSTRUCTION:   return "illegal instruction";
    case EXCEPTION_PRIV_INSTRUCTION:      return "privileged instruction";
    case EXCEPTION_INT_DIVIDE_BY_ZERO:    return "division by zero";
    case EXCEPTION_STACK_OVERFLOW:        return "stack overflow";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "array bounds exceeded";
    case 0xC0000409:                      return "fail-fast / stack buffer overrun";
    case 0xC0000374:                      return "heap corruption";
    case 0xE06D7363:                      return "unhandled C++ exception";
    default:                              return "other";
    }
}
static int fatal_looking(DWORD c) { return c != 0xE06D7363 && strcmp(exc_name(c), "other") != 0; }

static void html_esc(const char *s, char *out, int max) {
    int n = 0;
    for (; *s && n < max - 7; s++) {
        if (*s == '&') n += sprintf(out + n, "&amp;");
        else if (*s == '<') n += sprintf(out + n, "&lt;");
        else if (*s == '>') n += sprintf(out + n, "&gt;");
        else if (*s == '"') n += sprintf(out + n, "&quot;");
        else out[n++] = *s;
    }
    out[n] = 0;
}
static void put(HANDLE f, const char *s) { DWORD w; WriteFile(f, s, (DWORD)strlen(s), &w, NULL); }
static HANDLE create_in_dir(const wchar_t *name, wchar_t *path) {
    lstrcpyW(path, g_dir); lstrcatW(path, name);
    return CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}

// The processor's registers at the moment of the crash, as Windows hands them to the exception handler. A value
// that points into the game's executable is written as w3+0x... (the same on every PC); everything else as a
// plain number. Together with the crash address this shows, for example, which pointer was empty.
static char g_crRegs[700];
static void fmt_regs(const CONTEXT *c) {
    static const char *nm[16] = {"rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "rsp", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
    const DWORD64 v[16] = {c->Rax, c->Rbx, c->Rcx, c->Rdx, c->Rsi, c->Rdi, c->Rbp, c->Rsp, c->R8, c->R9, c->R10, c->R11, c->R12, c->R13, c->R14, c->R15};
    DWORD64 lo = (DWORD64)(ULONG_PTR)g_base, hi = lo;
    if (g_base) hi = lo + ((IMAGE_NT_HEADERS64 *)(g_base + ((IMAGE_DOS_HEADER *)g_base)->e_lfanew))->OptionalHeader.SizeOfImage;
    int n = 0;
    g_crRegs[0] = 0;
    for (int i = 0; i < 16 && n < (int)sizeof g_crRegs - 40; i++) {
        if (i == 8) n += snprintf(g_crRegs + n, sizeof g_crRegs - n, "\r\n           ");
        if (v[i] >= lo && v[i] < hi) n += snprintf(g_crRegs + n, sizeof g_crRegs - n, "%s=w3+0x%llX ", nm[i], (unsigned long long)(v[i] - lo));
        else n += snprintf(g_crRegs + n, sizeof g_crRegs - n, "%s=0x%llX ", nm[i], (unsigned long long)v[i]);
    }
}

// The call stack (since 1.6.2): how the game got to the crash. The first entry is the crash address itself, every next
// one the place that called the one before (a return address), as file+0xOFFSET. It is found by unwinding from the
// registers of the crash with the unwind data every 64-bit Windows program carries; nothing is loaded and nothing is
// written but this text. Many crashes stop in a small helper that many places use (for example the game's own "stop
// here" when a check fails), and only the callers show which of those places it was. Safety on the crash path: no
// heap, no waiting, and the stack pointer must stay inside this thread's own stack and move up at every step; on any
// doubt the walk stops and the summary shows what was found so far.
// No limit on the number of steps (Onno, 19 Nov 2026: "make this unlimited"; 1.6.2 to 1.7.0 stopped after 16, which cut
// off the stacks of the GPU crash at witcher3.exe+0x1F103A3). The walk still always ends: every step must move the
// stack pointer up by at least 8 bytes and stay below the top of the stack, so it ends at the top at the latest. The
// text has room for some 500 entries; on a stack deeper than that, the rest is still counted and the last entry says
// how many more there were.
// Since 2.0.0 (Onno, 19 Nov 2026, "all of them", ideas 4 and 6):
//  - A crash at address 0 (the game called through an empty pointer) used to give no call stack at all, because the
//    walk started at address 0 and stopped there. Such a call leaves its return address on top of the stack, so the
//    walk now goes on from there like for any function without unwind data: the second entry names the caller.
//  - Every file that shows up in the call stack is listed once with its version ("Files in the call stack:"), read
//    from the version resource of the file as it is loaded in memory (no file is opened). Then reports of one crash
//    can show whether all players had the same, perhaps old, version of a script extender or other DLL.
static char g_crStack[65536], g_crFiles[1024];
// Files in the call stack that are not the game's own, not Windows' and not W3CrashFix: a script extender, an ASI mod,
// an overlay, ReShade and so on. Onno, 20 Nov 2026, about crash reports with a script extender in every call stack:
// "we should note the script extender (not just for this person) because we see it as a possible culprit". The verdict
// names them as possibly involved; worded as a possibility, not a cause.
static char g_crOthers[320];
static int g_crOurs;            // W3CrashFix's own code is at the crash address or anywhere in the call stack (see the verdict)
static DWORD64 g_crFrames[16]; static int g_crNFrames;   // the first addresses as numbers, for the verdict (it needs 4)
// 3.5.0: is the first call-stack entry (the crash address) inside W3PtSlotFix.asi, under any name prefix such as
// "00_W3PtSlotFix.asi+0x1418"? See "a crash INSIDE W3PtSlotFix.asi" at the verdict.
static int crash_in_ptslot(void) {
    const char *end = strstr(g_crStack, " < ");
    size_t len = end ? (size_t)(end - g_crStack) : strlen(g_crStack);
    for (size_t i = 0; i + 16 <= len; i++)
        if (!_strnicmp(g_crStack + i, "W3PtSlotFix.asi+", 16)) return 1;
    return 0;
}

// Add-on hints (3.1.0): when a known file version shows up in a call stack, the verdict says so and points the player
// to the add-on's author. The table exists so the report is more useful than a general "ask the author" sentence.
// Keep it current: remove or update an entry when the add-on's author releases a fix for the version listed here.
// Match is by file name (case-insensitive) and exact version string; no other version gets a hint.
static const struct { const char *file; const char *ver; const char *hint; } add_on_hints[] = {
    { "tw3se.dll", "1.4.4.0",
      // Evidence for this entry (30 Nov 2026): four of the five crash reports from W3CrashFix 3.0.1 on game 5.02 had
      // this exact tw3se.dll version in the call stack, all reading address 0xFFFFFFFFFFFFFFFF - but from two players
      // only (one sent three), so it is a pattern, not proof: the hint only suggests checking for a newer version. Player
      // names are not repeated in the player-facing hint (privacy: no real player data in public texts).
      "The script extender tw3se.dll 1.4.4.0 is in the call stack. This version of the script extender shows up in "
      "more than one crash report on game version 5.02. Check whether there is a newer version of the script extender "
      "for patch 5.02." },
};
static void mod_version(HMODULE m, char *out, int sz) {
    out[0] = 0;
    HRSRC r = FindResourceW(m, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(16));   // 16 = RT_VERSION
    HGLOBAL g = r ? LoadResource(m, r) : NULL;
    const unsigned char *p = g ? (const unsigned char *)LockResource(g) : NULL;
    DWORD len = r ? SizeofResource(m, r) : 0;
    if (!p || len < 64) return;
    for (DWORD o = 0; o + sizeof(VS_FIXEDFILEINFO) <= len && o < 256; o += 4) {
        const VS_FIXEDFILEINFO *f = (const VS_FIXEDFILEINFO *)(p + o);
        if (f->dwSignature != 0xFEEF04BD) continue;
        snprintf(out, sz, "%u.%u.%u.%u", (unsigned)HIWORD(f->dwFileVersionMS), (unsigned)LOWORD(f->dwFileVersionMS),
                 (unsigned)HIWORD(f->dwFileVersionLS), (unsigned)LOWORD(f->dwFileVersionLS));
        return;
    }
}
// The graphics driver's own file at the crash address (3.5.0; Onno, 7 Dec 2026: "Yes, write both"). A player's game crashed
// 6 seconds after its start inside AMD's amdxc64.dll, and the verdict called it an unknown crash without a word about the
// driver. Filled by fmt_stack as "file version", only for a file in the Windows folder (drivers are in its DriverStore): a
// file with such a name in the game folder was put there by the player and counts as an add-on.
static char g_crDriver[160];
static int gfx_driver_file(const char *file) {
    static const char *const start[] = { "nvwgf2", "nvgpucomp", "nvd3d", "nvldumd", "nvrtum", "nvppe", "amdxc", "amdxx", "atidxx", "igd10", "igd12", "igc64" };
    for (size_t i = 0; i < sizeof start / sizeof start[0]; i++) if (!_strnicmp(file, start[i], strlen(start[i]))) return 1;
    return 0;
}
// After a stack overflow the report is written by another thread than the one that crashed (see "stack overflow" below).
// Then these two say which thread crashed; 0 / NULL = the crashed thread writes the report itself, as for every other crash.
// Such a call stack is thousands of entries long, mostly the same few functions over and over. The report shows the first
// W3CF_SO_FIRST (the crash and the functions that keep calling each other) and the last W3CF_SO_LAST (how it began).
static NT_TIB *g_crTib;
static DWORD g_crTid;
#define W3CF_SO_FIRST 60
#define W3CF_SO_LAST 24
static void fmt_stack(const CONTEXT *start) {
    CONTEXT c = *start;
    NT_TIB *tib = g_crTib ? g_crTib : (NT_TIB *)NtCurrentTeb();
    DWORD64 lo = (DWORD64)(ULONG_PTR)tib->StackLimit, hi = (DWORD64)(ULONG_PTR)tib->StackBase;
    static DWORD64 tail[W3CF_SO_LAST]; int tn = 0;       // stack overflow: the latest entries after the first ones
    if (g_crTid) {
        // At the very end of a stack its recorded limit may not be up to date, so ask Windows whether the memory the walk
        // starts at can be read. The walk only goes up from there. If it cannot be read, only the crash address is shown.
        MEMORY_BASIC_INFORMATION mi;
        lo = ~0ULL;
        if (VirtualQuery((void *)(ULONG_PTR)c.Rsp, &mi, sizeof mi) && mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)))
            lo = (DWORD64)(ULONG_PTR)mi.BaseAddress;
    }
    int n = 0, i = 0, more = 0, fn = 0;
    HMODULE files[24]; int nfiles = 0;
    HMODULE self = NULL;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void *)fmt_stack, &self);
    g_crStack[0] = 0; g_crFiles[0] = 0; g_crOthers[0] = 0; g_crDriver[0] = 0;
    g_crNFrames = 0; g_crOurs = 0;
    int on = 0;
    char win[MAX_PATH]; UINT wl = GetWindowsDirectoryA(win, sizeof win);
    if (!wl || wl >= sizeof win) wl = 0;
    for (; c.Rip || i == 0; i++) {
        if (g_crNFrames < (int)(sizeof g_crFrames / sizeof g_crFrames[0])) g_crFrames[g_crNFrames++] = c.Rip;
        if (g_crTid && i >= W3CF_SO_FIRST) tail[tn++ % W3CF_SO_LAST] = c.Rip;
        else if (n < (int)sizeof g_crStack - 300) {
            char at[192];
            if (!c.Rip) lstrcpyA(at, "0x0 (an empty address: the game called through an empty pointer)");
            else where((void *)(ULONG_PTR)c.Rip, at, sizeof at);
            n += snprintf(g_crStack + n, sizeof g_crStack - n, "%s%s", i ? " < " : "", at);
        } else more++;
        HMODULE m = NULL;
        if (c.Rip && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                        (LPCWSTR)(ULONG_PTR)c.Rip, &m) && m && self && m == self) g_crOurs = 1;
        if (c.Rip && nfiles < 24 && m) {
            int known = 0;
            for (int k = 0; k < nfiles; k++) if (files[k] == m) known = 1;
            if (!known) {
                files[nfiles++] = m;
                char path[MAX_PATH], ver[48]; DWORD pl = GetModuleFileNameA(m, path, sizeof path);
                const char *file = path;
                if (pl > 0 && pl < sizeof path) { for (const char *q = path; *q; q++) if (*q == '\\' || *q == '/') file = q + 1; }
                else lstrcpyA(path, "?");
                mod_version(m, ver, sizeof ver);
                if (fn < (int)sizeof g_crFiles - 100)
                    fn += snprintf(g_crFiles + fn, sizeof g_crFiles - fn, "%s%s %s", nfiles > 1 ? ", " : "", file, ver[0] ? ver : "(no version)");
                int windows = wl && pl > wl && !_strnicmp(path, win, wl) && (path[wl] == '\\' || path[wl] == '/');
#ifdef W3_CRASHTEST
                // Test hook for build.ps1: W3CF_TEST_DRIVER=1 lets a driver's file name count as being in the Windows folder.
                if (gfx_driver_file(file) && GetEnvironmentVariableA("W3CF_TEST_DRIVER", NULL, 0)) windows = 1;
#endif
                if (i == 0 && windows && gfx_driver_file(file)) snprintf(g_crDriver, sizeof g_crDriver, "%.100s %s", file, ver[0] ? ver : "(no version)");
                int ddi = 0;                                                     // the game's own store file in bin\ddi
                for (const char *q = path; *q && !ddi; q++) ddi = !_strnicmp(q, "\\bin\\ddi\\", 9);
                if (m != self && m != (HMODULE)g_base && !windows && !ddi && !game_own(file) && on < (int)sizeof g_crOthers - 80)
                    on += snprintf(g_crOthers + on, sizeof g_crOthers - on, "%s%s", on ? ", " : "", file);
            }
        }
        if (c.Rsp < lo || c.Rsp + 8 > hi || (c.Rsp & 7)) break;
        DWORD64 prevRsp = c.Rsp, imageBase = 0;
        PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(c.Rip, &imageBase, NULL);
        if (rf) { PVOID hd; DWORD64 est; RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, c.Rip, rf, &c, &hd, &est, NULL); }
        else { c.Rip = *(DWORD64 *)(ULONG_PTR)c.Rsp; c.Rsp += 8; }   // no unwind data (a leaf function): the return address is on top
        if (c.Rsp < prevRsp + 8 || c.Rsp > hi) break;              // must move up, and stay on this thread's stack
    }
    if (more) n += snprintf(g_crStack + n, sizeof g_crStack - n, " < ... and %d more (too many to list)", more);
    if (tn > W3CF_SO_LAST) n += snprintf(g_crStack + n, sizeof g_crStack - n, " < ... %d entries left out here ...", tn - W3CF_SO_LAST);
    for (int k = tn > W3CF_SO_LAST ? tn - W3CF_SO_LAST : 0; k < tn && n < (int)sizeof g_crStack - 300; k++) {
        char at[192]; where((void *)(ULONG_PTR)tail[k % W3CF_SO_LAST], at, sizeof at);
        n += snprintf(g_crStack + n, sizeof g_crStack - n, " < %s", at);
    }
    if (!g_crStack[0]) lstrcpyA(g_crStack, "not available");
    if (!g_crFiles[0]) lstrcpyA(g_crFiles, "none found");
}

// Stack overflow by one request that is too big (Havoc, 12 Dec 2026: "Yes, write both"). A player's 3.7.0 report: a
// function of the game asked for 48 MB of stack at once, for a copy of a text whose length was wrong, while the whole
// stack is 32 MB. The verdict blamed functions that keep calling each other, which was not true there. Such a request
// goes through the compiler's stack check (__chkstk: the size is in rax), which touches the stack page by page:
//     lea r10,[rsp+18h] / sub r10,rax / and r10w,0F000h ... mov byte ptr [r11],0    <- crashes here
// It only counts when the code at the crash address is that last instruction, r10 is exactly what the sum gives, and the
// size is larger than the thread's whole stack. Returns the size asked for (0 = not this case) and the size of the stack.
static unsigned long long so_big_request(const CONTEXT *c, unsigned long long *total) {
    static const unsigned char touch[4] = {0x41, 0xC6, 0x03, 0x00};
    unsigned char code[4]; SIZE_T got = 0; MEMORY_BASIC_INFORMATION mi;
    if (!g_crTib || !ReadProcessMemory(GetCurrentProcess(), (void *)(ULONG_PTR)c->Rip, code, sizeof code, &got) || got != sizeof code) return 0;
    if (memcmp(code, touch, sizeof touch)) return 0;
    DWORD64 top = c->Rsp + 0x18, want = c->Rax > top ? 0 : top - c->Rax;
    if (c->R10 != (want & ~0xFFFULL)) return 0;
    if (!VirtualQuery((void *)(ULONG_PTR)c->Rsp, &mi, sizeof mi) || (ULONG_PTR)g_crTib->StackBase <= (ULONG_PTR)mi.AllocationBase) return 0;
    *total = (ULONG_PTR)g_crTib->StackBase - (ULONG_PTR)mi.AllocationBase;
    return c->Rax > *total ? c->Rax : 0;
}

// ---------------------------------------------------------------- settings: W3CrashFix.ini
// One readable file next to the mod instead of several small ones:
//   [W3CrashFix]
//   LicenseAccepted=GPL-3      the license text the user accepted (W3CF_LICENSE_ID); written by the mod or the installer
//   ReportId=0123456789ABCDEF  the random report id (see below)
//   OpenReportPage=1           0 = after a crash the report page does not open; the crash log is still saved
//   OpenLogFolder=0            1 = after a crash an Explorer window opens on the crash log's folder (for dragging the file)
//   GpuCrashDetails=1          1 = switch on D3D12's DRED, so a GPU crash report says which GPU work was unfinished
//                              (since 2.0.0; on by default since 2.3.0; no measurable frame-rate
//                              cost in Onno's test; see "GPU state")
//   DefaultsSet=3              which defaults this file has been given (see load_settings); not a setting for users
//   GameBugGuard=1             0 = the game bug guard is not installed (3.2.0; see "game bug guard"), and neither are the
//                              texture list guard and the object list guard (3.5.0; see there), and the item lookup
//                              guard (16 Dec 2026; see there)
//   CrashDump=0                1 = a crash also writes W3CrashFix.crash.dmp, a Windows minidump (since 2.0.0; off by
//                              default because it can hold bits of the game's memory; see "crash dump")
//   CpuErrorRetry=0            1 = the processor error (known crash 2) is retried instead of crashing the game
//                              (3.5.0, experimental, off by default because of its risk; see "processor error retry")
// Files of earlier versions are taken over once and then removed, so nobody is asked again because of this change:
// W3CrashFix.accepted (1.5.0), W3CrashFix.noreport (an empty file users could make), W3CrashFix.id (test builds).
static wchar_t g_ini[MAX_PATH];
static int g_openPage = 1;
static int g_openFolder = 0;                         // OpenLogFolder=1: also open the crash log's folder after a crash
static void ini_get(const wchar_t *key, char *out, int n) {
    wchar_t w[128]; w[0] = 0;
    GetPrivateProfileStringW(L"W3CrashFix", key, L"", w, 128, g_ini);
    if (!WideCharToMultiByte(CP_ACP, 0, w, -1, out, n, NULL, NULL)) out[0] = 0;
    out[n - 1] = 0;
}
static int ini_set(const wchar_t *key, const char *val) {
    wchar_t w[128];
    MultiByteToWideChar(CP_ACP, 0, val, -1, w, 128); w[127] = 0;
    return WritePrivateProfileStringW(L"W3CrashFix", key, w, g_ini);
}
// Reads a small file of an earlier version (trimmed) and removes it. Returns 1 if the file was there.
static int take_old_file(const wchar_t *name, char *out, int n) {
    wchar_t path[MAX_PATH]; lstrcpyW(path, g_dir); lstrcatW(path, name);
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    DWORD got = 0;
    if (!ReadFile(f, out, (DWORD)n - 1, &got, NULL)) got = 0;
    CloseHandle(f);
    while (got && (out[got - 1] == '\r' || out[got - 1] == '\n' || out[got - 1] == ' ')) got--;
    out[got] = 0;
    DeleteFileW(path);
    return 1;
}
static void load_settings(void) {
    lstrcpyW(g_ini, g_dir); lstrcatW(g_ini, L"W3CrashFix.ini");
    char v[64], cur[64];
    if (take_old_file(L"W3CrashFix.accepted", v, sizeof v)) {
        ini_get(L"LicenseAccepted", cur, sizeof cur);
        if (v[0] && !cur[0]) ini_set(L"LicenseAccepted", v);
        logf("settings: W3CrashFix.accepted of an earlier version was taken over into W3CrashFix.ini and removed");
    }
    if (take_old_file(L"W3CrashFix.id", v, sizeof v)) {
        ini_get(L"ReportId", cur, sizeof cur);
        if (v[0] && !cur[0]) ini_set(L"ReportId", v);
        logf("settings: W3CrashFix.id of an earlier test build was taken over into W3CrashFix.ini and removed");
    }
    if (take_old_file(L"W3CrashFix.noreport", v, sizeof v)) {
        ini_set(L"OpenReportPage", "0");
        logf("settings: W3CrashFix.noreport was taken over into W3CrashFix.ini as OpenReportPage=0 and removed");
    }
    ini_get(L"OpenReportPage", v, sizeof v);
    g_openPage = strcmp(v, "0") != 0;
    ini_get(L"OpenLogFolder", v, sizeof v);
    g_openFolder = !strcmp(v, "1");
    // GpuCrashDetails is ON by default since 2.3.0 (Onno, 26 Nov 2026: "yes switch it on"; all six GPU
    // crash reports so far came without the details). Earlier versions wrote "GpuCrashDetails=0" into the file themselves
    // as the visible default, so a 0 there is not the user's choice: it is switched on once, and DefaultsSet=2 records
    // that this was done. A 0 the user sets after that stays.
    // OFF by default again since 3.0.0 (Onno, 26 Nov 2026: "agreed on all"): the details were switched on to look into
    // the GPU crash; that crash is a driver or hardware matter no mod can fix, so it is no longer looked into, the
    // details do nothing for a player, and they were only ever tested on one NVIDIA card. DefaultsSet=3 records it:
    //   DefaultsSet=2 and GpuCrashDetails=1: 2.3.0 put that 1 there (or the user did; it cannot be told apart) ->
    //     switched off once, and the log says how to switch it on again;
    //   no DefaultsSet: a file of 2.2.0 or older, or a new one -> the value stays as it is (0 if there is none).
    // A 1 the user sets after that stays.
    ini_get(L"DefaultsSet", cur, sizeof cur);
    ini_get(L"GpuCrashDetails", v, sizeof v);
    if (atoi(cur) < 3) {
        if (atoi(cur) == 2 && !strcmp(v, "1")) {
            ini_set(L"GpuCrashDetails", "0"); lstrcpyA(v, "0");
            logf("settings: GpuCrashDetails is off by default again from this version and was switched off once (set it to 1 in W3CrashFix.ini to switch it on)");
        } else if (!v[0]) { ini_set(L"GpuCrashDetails", "0"); lstrcpyA(v, "0"); }
        ini_set(L"DefaultsSet", "3");
    }
    g_dredWanted = strcmp(v, "1") == 0;
    ini_get(L"CrashDump", v, sizeof v);
    g_dumpWanted = strcmp(v, "1") == 0;
    ini_get(L"CpuErrorRetry", v, sizeof v);
    g_cpuRetry = strcmp(v, "1") == 0;                    // off unless it is exactly 1 (see "processor error retry")
#ifdef W3_CRASHTEST
    char gt[24] = ""; ini_get(L"GpuReasonTest", gt, sizeof gt);          // see gpu_query
    if (!gt[0]) GetEnvironmentVariableA("W3CF_TEST_GPU", gt, sizeof gt);  // the same, for build.ps1
    g_testGpu = (HRESULT)strtoul(gt, NULL, 0);
    ini_get(L"UnknownCrashTest", v, sizeof v);
    g_unknownTest = strcmp(v, "1") == 0;
#endif
}

// ---------------------------------------------------------------- in-game mods and the report id
// Where the report page's one button leads: an upload page ("file request") of the author's pCloud storage. The
// user's browser opens it and the user picks the file there; the mod itself sends nothing.
#define W3CF_UPLOAD_URL "https://u.pcloud.com/#/puplink?code=zWdXZzLODaU9OrXB0jfUNWFnvj0Tnuz3V"
// The crash log's own folder, next to the mod (see crash_report).
#define W3CF_REPORT_DIR   "W3CrashFix crash report"
#define W3CF_REPORT_DIR_W L"W3CrashFix crash report"

// In-game mods are the ones the game itself loads: folders named mod... in <game>\Mods, and add-on folders in
// <game>\DLC that are not the game's own. DLL and ASI mods next to the exe are not looked at. The mod only names
// them: one line in the activity log, and the line "In-game mods:" in the crash summary, so that whoever reads a
// crash report can see which in-game mods were enabled and can rule them in or out. Nothing is switched off
// because of a mod, and no mod is treated differently from another.
// Since 1.6.2 the crash summary lists ALL of them, with their number (Onno, 18 Nov 2026, after a report with a
// long mod list was cut off at 600 characters: "we need to list them all"). 64 KB holds thousands of folder names;
// only beyond that the summary says how many more there were. The activity log line stays short.
static char g_modNames[65536] = "none";
static size_t g_modLen;
static int g_modsFound, g_modsLeftOut;
static char g_notMods[400];               // folders in Mods / DLC without a "content" folder (not counted as mods)
static size_t g_notModsLen;

static int own_dlc(const char *n) {      // the game's own add-on folders, if a copy of the game keeps them there
    if (!lstrcmpiA(n, "bob") || !lstrcmpiA(n, "ep1")) return 1;
    if ((n[0] | 32) != 'd' || (n[1] | 32) != 'l' || (n[2] | 32) != 'c' || !n[3]) return 0;
    for (n += 3; *n; n++) if (*n < '0' || *n > '9') return 0;
    return 1;                            // "dlc" followed by digits only
}
static void scan_mod_folder(const wchar_t *root, const wchar_t *sub, const wchar_t *mask, int dlc) {
    wchar_t pat[MAX_PATH + 32]; WIN32_FIND_DATAW fd;
    if (lstrlenW(root) + lstrlenW(sub) + lstrlenW(mask) + 2 >= MAX_PATH) return;
    lstrcpyW(pat, root); lstrcatW(pat, sub); lstrcatW(pat, L"\\"); lstrcatW(pat, mask);
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        char n8[200];
        if (!WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, n8, sizeof n8, NULL, NULL)) lstrcpyA(n8, "(long name)");
        if (dlc && own_dlc(n8)) continue;
        // 3.4.0 (a player's report, 4 Dec 2026: the folders "bin" and "W3CrashFix-docs" from our own zip, unpacked
        // into the wrong folder, were counted as 2 mods, and the verdict then blamed "another mod"): a mod or DLC folder
        // the game can load has a "content" folder inside. Folders without one are not counted; they are named once in
        // the log line "mods: not counted ...".
        {
            wchar_t c[MAX_PATH + 64];
            if (lstrlenW(root) + lstrlenW(sub) + lstrlenW(fd.cFileName) + 12 < (int)(sizeof c / sizeof c[0])) {
                lstrcpyW(c, root); lstrcatW(c, sub); lstrcatW(c, L"\\"); lstrcatW(c, fd.cFileName); lstrcatW(c, L"\\content");
                DWORD a = GetFileAttributesW(c);
                if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) {
                    if (g_notModsLen + strlen(n8) + 3 < sizeof g_notMods) {
                        snprintf(g_notMods + g_notModsLen, sizeof g_notMods - g_notModsLen, "%s%s\\%s", g_notModsLen ? ", " : "", dlc ? "DLC" : "Mods", n8);
                        g_notModsLen += strlen(g_notMods + g_notModsLen);
                    }
                    continue;
                }
            }
        }
        if (g_modLen + strlen(n8) + 3 < sizeof g_modNames) {
            snprintf(g_modNames + g_modLen, sizeof g_modNames - g_modLen, "%s%s", g_modLen ? ", " : "", n8);
            g_modLen += strlen(g_modNames + g_modLen);
        } else g_modsLeftOut++;
        g_modsFound++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}
// Looked at once, when the mod starts working: the game reads its mods at start as well.
static void scan_mods(void) {
    wchar_t root[MAX_PATH]; lstrcpyW(root, g_dir);          // <game>\bin\x64_dx12\  ->  <game>\ .
    for (int up = 0; up < 3; up++) { wchar_t *s = wcsrchr(root, L'\\'); if (!s) return; *s = 0; }
    lstrcatW(root, L"\\");
    scan_mod_folder(root, L"Mods", L"mod*", 0);
    scan_mod_folder(root, L"DLC", L"*", 1);
    if (g_notModsLen) logf("mods: not counted (no \"content\" folder inside, so the game does not load them as mods): %s", g_notMods);
    if (!g_modsFound) { logf("mods: no in-game mods found"); return; }
    // The log line shows at most about 600 characters of the list, cut after a whole name.
    char shortList[640]; size_t n = g_modLen; int cut = g_modsLeftOut > 0;
    if (n > 600) { n = 600; while (n && (g_modNames[n] != ',' || g_modNames[n + 1] != ' ')) n--; cut = 1; }
    memcpy(shortList, g_modNames, n); shortList[n] = 0;
    logf("mods: in-game mods found (%d): %s%s", g_modsFound, shortList,
         cut ? ", ... (shortened here; a crash report lists all of them)" : "");
}

// The report id: a random number made on this PC the first time the mod works, kept as ReportId in W3CrashFix.ini
// and shown in the crash summary. Its only use: several crash reports from the same machine/installation can be recognised
// as such. It is not derived from the hardware, Windows or the user's name; removing the line gives a new one, and
// Uninstall and a declined license remove the whole file.
// Since 1.7.0 users may personalise it (Onno, 18 Nov 2026): their own text before or after the 16 characters of the
// id ("Havoc_0123456789ABCDEF", "0123456789ABCDEFhavoc"), so the original id stays intact and new logs can still be
// matched with logs sent before the change. The id is kept as written in W3CrashFix.ini if it is at most 60 letters,
// digits, '_' and '-' with 16 hex digits in a row among them (40 up to 3.3.0).
// 3.4.0 (Onno, 5 Dec 2026: "for the report id in the ini: if they want to be recognised by their nexus name,
// they should add: nxs_", in any order: nxs_Name_<id>, nxs_<id>_Name, <id>_Name_nxs): uploaders are anonymous, as promised; only an id with
// "nxs" as a part of its own (between '_' or '-', or at either end, any case) says the player wants to be named, and
// the rest besides the 16 characters is their Nexus Mods name. Same day: "same, but with -git_ instead of _nxs- for
// github users": "git" the same way means their GitHub name (at most 39 characters, so it fits in 60 too). The mod itself does nothing with it: the note below
// tells players, and the author's side reads it. The limit went up to 60 so a long Nexus name fits. A completely own id is shelved for now. Anything else
// is replaced by a new random id; the log says only that it was not usable, and a line in the ini says so too.
static char g_reportId[80] = "none";      // 60 characters + "_1337testlulz" in test builds
// The only place that tells users they may personalise the id (Onno, 18 Nov 2026: "it should not be mentioned in the
// mod itself, including the installer. but it should be mentioned in the ini file"): a note of comment lines right
// above the ReportId line in W3CrashFix.ini. Windows' own ini functions skip lines that begin with ';' and keep them
// when they change a value. Added once, at game start (never on the crash path); a file in another encoding than
// the plain one Windows writes is left alone.
// Since 2.0.0 (Onno, 20 Nov 2026: "it should be known in the ini that the custom report id can be useful for a user with
// multiple installations of the game. they can make themselves known this way, the 16 digit hex number will distinguish
// their installations"): one more line. Every installation has its own W3CrashFix.ini and so its own random id; the
// same own text in each shows the reports come from one person. Added to notes written by earlier versions too
// (right above their "; Allowed:" line), see ini_note_report_id.
// Line length and how notes of earlier versions are replaced: see g_notes and ini_shorten_notes.
#define G_ID_MULTI "; More than one installation of the game? Use the same text in each, for example\r\n" \
                   "; MyName_ before each id: your text shows the reports are yours, and the 16 characters\r\n" \
                   "; tell your installations apart.\r\n"
// 3.4.0: how to be named (see above).
#define G_ID_NXS   "; Crash reports stay anonymous. Want to be named, for example when we thank you for a report? Add\r\n" \
                   "; nxs and your Nexus Mods name, or git and your GitHub name: nxs_MyName_0123456789ABCDEF (any\r\n" \
                   "; order works, like 0123456789ABCDEF_MyName_git). Without nxs or git, no name is used.\r\n"
static const char g_idNote[] =
    "; ReportId: lets the mod's author recognise several crash reports from this machine/installation.\r\n"
    "; You may personalise it: add your own text before or after the id, for\r\n"
    "; example MyName_0123456789ABCDEF.\r\n"
    "; Keep the 16 characters of the id itself, then your new crash logs can still be matched with\r\n"
    "; the ones you sent before.\r\n"
    G_ID_MULTI
    G_ID_NXS
    "; Allowed: letters, digits, _ and -, 60 characters at most.\r\n"
    "; Anything else is replaced by a new random id.\r\n";
// A one-line notice right above the ReportId line when the id the user wrote there could not be used (Onno, 18 Nov
// 2026: "the user should be notified that their id is invalid ... without revealing the reason"). It names the id
// that was refused, never the reason. An older notice is removed first; with notice NULL only that happens (used
// when the id is fine again). Same rules as the note: game start only, plain encoding only.
static const char g_idNoticePrefix[] = "; The ReportId you entered";
static void ini_set_id_notice(const char *refused) {
    static char buf[16384], out[16384 + 256];
    HANDLE f = CreateFileW(g_ini, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD got = 0;
    BOOL ok = ReadFile(f, buf, sizeof buf - 1, &got, NULL);
    CloseHandle(f);
    if (!ok || got >= sizeof buf - 1 || (got >= 2 && (unsigned char)buf[0] == 0xFF && (unsigned char)buf[1] == 0xFE)) return;
    buf[got] = 0;
    char *old = strstr(buf, g_idNoticePrefix);
    if (!refused && !old) return;                                    // nothing to remove
    if (!refused) {                                                  // keep it while the id is still the one made then
        char *eol = strchr(old, '\n'); size_t ol = eol ? (size_t)(eol - old) : strlen(old);
        char tmp[256]; if (ol >= sizeof tmp) ol = sizeof tmp - 1; memcpy(tmp, old, ol); tmp[ol] = 0;
        if (strstr(tmp, g_reportId)) return;
    }
    size_t o = 0; int placed = 0;
    for (char *line = buf; *line; ) {
        char *end = strchr(line, '\n'); size_t len = end ? (size_t)(end - line + 1) : strlen(line);
        if (!strncmp(line, g_idNoticePrefix, sizeof g_idNoticePrefix - 1)) { line += len; continue; }   // drop the old notice
        if (refused && !placed && !strncmp(line, "ReportId=", 9)) {
            char clean[96]; int k = 0;                               // the refused id, printable characters only
            for (const char *c = refused; *c && k < 90; c++) if ((unsigned char)*c >= 32 && *c != 127) clean[k++] = *c;
            clean[k] = 0;
            o += snprintf(out + o, sizeof out - o, "%s (%s) can't be used, so a new random id was made: %s\r\n", g_idNoticePrefix, clean, g_reportId);
            placed = 1;
        }
        if (o + len >= sizeof out) return;
        memcpy(out + o, line, len); o += len;
        line += len;
    }
    f = CreateFileW(g_ini, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD w; WriteFile(f, out, (DWORD)o, &w, NULL);
    CloseHandle(f);
}
// The explanations in W3CrashFix.ini. At most 98 characters per line (Havoc, 12 Dec 2026: "the lines in the ini could be a
// bit longer", "more spread out, not with extra text added"; it was 80 since 2.1.0, after lines of 100 to 200 were "too
// long without word wrap").
static const struct { const char *key, *note; } g_notes[] = {
    { "LicenseAccepted",
      "; LicenseAccepted: the license you accepted in the license window. Leave it as it is:\r\n"
      "; without this line the license window comes back at the next game start, and the mod\r\n"
      "; stays off until you accept.\r\n" },
    { "GpuCrashDetails",
      "; GpuCrashDetails: extra details in the crash log after a graphics card crash (\"Gpu Crash for\r\n"
      "; unknown reasons\"): which work the graphics card had not finished. 0 = off (default), 1 = on. It\r\n"
      "; may cost a little frame rate on some PCs. Takes effect at the next game start.\r\n" },
    { "CrashDump",
      "; CrashDump: 1 = a crash also saves a crash dump, W3CrashFix.crash.dmp, next to the\r\n"
      "; crash log. 0 = off (default).\r\n"
      "; A dump shows much more than the log, but it can contain bits of the game's memory, such as file\r\n"
      "; paths with your Windows user name.\r\n"
      "; You choose whether to send it. Takes effect at the next game start.\r\n" },
    { "GameBugGuard",
      // 3.8.0: a new first line ("blocks"), so the 3.7.0 note that called the list guards "tested game version only" is replaced.
      "; GameBugGuard: 1 = W3CrashFix blocks six known game bugs that can crash the game (default).\r\n"
      "; 0 = off: the game's code is not touched. W3CrashFix.activity.log says whether the guards are\r\n"
      "; on, and when they step in.\r\n"
      "; One bug crashes the game right after loading. On the tested game version its guard also skips\r\n"
      "; slot numbers far too large for the game (experimental). If another mod has already changed the\r\n"
      "; same game code, this guard stays off, even with 1: the log says so.\r\n"
      "; Two more (experimental): the game can overfill its list of textures (seen with very many\r\n"
      "; mods) and its list of objects in the world (seen without mods).\r\n"
      "; What does not fit is left out; left-out textures can show as black trees or bushes.\r\n"
      "; The fourth (experimental, tested game version only): the inventory screen can look up an item\r\n"
      "; that is not in the game's list. That one item is then left out of Geralt's figure.\r\n"
      "; The fifth and sixth (the same): a mod name with an impossible length in a save is read as empty,\r\n"
      "; and a frame that was already cleaned up is not marked as finished a second time.\r\n"
      "; Takes effect at the next game start.\r\n" },
    { "CpuErrorRetry",
      // Shorter, with an example of when it helps (Onno, 10 Dec 2026: "you might be able to finish your boss
      // fight and then save the game in a new slot before restarting it").
      "; CpuErrorRetry: experimental. 1 = after the \"processor error\" crash (an error the game's\r\n"
      "; code cannot cause) the game carries on instead of crashing, at most 3 times per game\r\n"
      "; session. 0 = off (default).\r\n"
      "; Each time, a short message shows on screen and W3CrashFix.activity.log gets a line.\r\n"
      "; Useful in a tight spot: you may be able to finish a boss fight, save in a new slot\r\n"
      "; and then restart the game.\r\n"
      "; RISK: the cause stays (the processor or its settings: overclock, undervolt, memory speed, heat;\r\n"
      "; or another program), and it can make errors nobody notices, save games included. Use it at your\r\n"
      "; own risk and look for the cause first: the README has tips.\r\n"
      "; Tested with a simulated error only. Takes effect at the next game start.\r\n" },
    { "OpenReportPage",
      "; OpenReportPage: 1 = after a crash the report page opens (default). 0 = it does not open.\r\n"
      "; The crash log is saved either way.\r\n" },
    { "OpenLogFolder",
      "; OpenLogFolder: 1 = after a crash a folder window opens with the crash log selected, handy if\r\n"
      "; you like to drag the file onto the upload page. 0 = off (default).\r\n" },
    { "DefaultsSet",
      "; DefaultsSet: the mod notes here which default settings it has already applied, so it never\r\n"
      "; undoes your own choices. Leave it as it is.\r\n" },
    { "LastCrashes",
      "; LastCrashes: where the last crashes of a game without other mods were. After three different\r\n"
      "; places the report page has a tip about it. The mod keeps this up to date. Leave it as it is.\r\n" },
    { "UnknownCrashPending",
      "; UnknownCrashPending: 1 = the last crash was one the mod does not know yet, and the next game\r\n"
      "; start asks whether to switch on crash dumps. The mod sets it back to 0. Leave it as it is.\r\n" },
};
// Notes of earlier versions are taken out here, whole, so that the current ones are written in their place right after
// (ini_note_report_id, ini_note_settings). Since 3.7.0 one rule instead of one per change: a note begins with
// "; <Setting>: ", and if that first line is not the current one, the note is an old one. SO: a new text for a note needs
// another first line, or existing files keep the old text. A note runs until the next line that is not a comment, which
// is the setting itself. The line about a refused report id stays. Settings and their values are never touched. Game
// start only, plain encoding only, like the notes themselves.
static int ini_old_note(const char *line, size_t text) {
    for (size_t k = 0; k <= sizeof g_notes / sizeof g_notes[0]; k++) {
        int id = k == sizeof g_notes / sizeof g_notes[0];               // the last round: ReportId, which has its own text
        char mark[40]; snprintf(mark, sizeof mark, "; %s: ", id ? "ReportId" : g_notes[k].key);
        if (strncmp(line, mark, strlen(mark))) continue;
        const char *now = id ? g_idNote : g_notes[k].note;
        size_t nl = (size_t)(strchr(now, '\r') - now);
        return text != nl || strncmp(line, now, nl) != 0;
    }
    return 0;
}
static void ini_shorten_notes(void) {
    static char buf[16384], out[16384];
    HANDLE f = CreateFileW(g_ini, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD got = 0;
    BOOL ok = ReadFile(f, buf, sizeof buf - 1, &got, NULL);
    CloseHandle(f);
    if (!ok || got >= sizeof buf - 1 || (got >= 2 && (unsigned char)buf[0] == 0xFF && (unsigned char)buf[1] == 0xFE)) return;
    buf[got] = 0;
    size_t o = 0; int dropped = 0, inNote = 0;
    for (char *line = buf; *line; ) {
        char *end = strchr(line, '\n'); size_t len = end ? (size_t)(end - line + 1) : strlen(line);
        size_t text = len; while (text && (line[text - 1] == '\n' || line[text - 1] == '\r')) text--;
        if (inNote && line[0] != ';') inNote = 0;                               // the setting's own line ends the note
        if (!inNote) inNote = ini_old_note(line, text);
        if (inNote && strncmp(line, g_idNoticePrefix, sizeof g_idNoticePrefix - 1)) { dropped++; line += len; continue; }
        memcpy(out + o, line, len); o += len;
        line += len;
    }
    if (!dropped) return;
    f = CreateFileW(g_ini, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD w; WriteFile(f, out, (DWORD)o, &w, NULL);
    CloseHandle(f);
    logf("settings: %d note line(s) of an earlier version taken out of W3CrashFix.ini; the current ones follow", dropped);
}
static void ini_note_report_id(void) {
    static char buf[16384];
    HANDLE f = CreateFileW(g_ini, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD got = 0;
    BOOL ok = ReadFile(f, buf, sizeof buf - 1, &got, NULL);
    CloseHandle(f);
    if (!ok || got >= sizeof buf - 1 || (got >= 2 && (unsigned char)buf[0] == 0xFF && (unsigned char)buf[1] == 0xFE)) return;
    buf[got] = 0;
    // Since 1.8.0 the note's example id is 0123456789ABCDEF; an ini written by 1.7.0 gets the new example (same length,
    // in that comment line only). Nothing else in the file changes.
    // The old example is recognised by its form (16 hex digits after "MyName_" in the note line), so no id is
    // written out here.
    static const char exHead[] = "; You may personalise it: add your own text before or after the id, for example MyName_";
    static const char newId[] = "0123456789ABCDEF";
    char *ex = strstr(buf, exHead);
    if (ex) ex += sizeof exHead - 1;
    int hex = ex != NULL;
    for (int k = 0; hex && k < 16; k++) hex = isxdigit((unsigned char)ex[k]) != 0;
    if (hex && ex[16] == '.' && memcmp(ex, newId, 16) != 0) {
        memcpy(ex, newId, 16);
        f = CreateFileW(g_ini, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f != INVALID_HANDLE_VALUE) { DWORD w; WriteFile(f, buf, got, &w, NULL); CloseHandle(f); }
    }
    if (strstr(buf, "; ReportId: ")) {                              // the note is there already
        // A note of an earlier version: add what it lacks above its "; Allowed:" line - the 2.0.0 lines about several
        // installations, 3.4.0's lines about nxs - and its "40 characters at most" becomes 60.
        char *al = strstr(buf, "\n; Allowed: ");
        int multi = strstr(buf, "; More than one installation") == NULL, nxs = strstr(buf, "; Crash reports stay anonymous.") == NULL;
        if (!al || (!multi && !nxs)) return;
        al++;
        char *forty = strstr(al, "40 characters at most");
        char *eol = strchr(al, '\n');
        if (forty && eol && forty < eol) forty[0] = '6';
        f = CreateFileW(g_ini, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f == INVALID_HANDLE_VALUE) return;
        DWORD w;
        WriteFile(f, buf, (DWORD)(al - buf), &w, NULL);
        if (multi) WriteFile(f, G_ID_MULTI, sizeof G_ID_MULTI - 1, &w, NULL);
        if (nxs) WriteFile(f, G_ID_NXS, sizeof G_ID_NXS - 1, &w, NULL);
        WriteFile(f, al, (DWORD)strlen(al), &w, NULL);
        CloseHandle(f);
        return;
    }
    char *at = strstr(buf, "\nReportId=");
    if (at) at++; else if (!strncmp(buf, "ReportId=", 9)) at = buf; else return;
    f = CreateFileW(g_ini, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD w;
    WriteFile(f, buf, (DWORD)(at - buf), &w, NULL);
    WriteFile(f, g_idNote, sizeof g_idNote - 1, &w, NULL);
    WriteFile(f, at, (DWORD)strlen(at), &w, NULL);
    CloseHandle(f);
}
// Every setting in W3CrashFix.ini gets a short explanation above its line (Onno, 21 Nov 2026: "all .ini settings should
// have explanations in the next (test) build"); ReportId already had one, see g_idNote. A note is added once: it is
// recognised by its first words ("; Key: "), so a note the user removed comes back, but one that is there is never
// written twice or changed. Same rules as the ReportId note: game start only, plain encoding only, the setting lines
// themselves are not touched.
static void ini_note_settings(void) {
    static char buf[16384], out[16384 + 2048];
    HANDLE f = CreateFileW(g_ini, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD got = 0;
    BOOL ok = ReadFile(f, buf, sizeof buf - 1, &got, NULL);
    CloseHandle(f);
    if (!ok || got >= sizeof buf - 1 || (got >= 2 && (unsigned char)buf[0] == 0xFF && (unsigned char)buf[1] == 0xFE)) return;
    buf[got] = 0;
    size_t o = 0; int added = 0;
    for (char *line = buf; *line; ) {
        char *end = strchr(line, '\n'); size_t len = end ? (size_t)(end - line + 1) : strlen(line);
        for (size_t k = 0; k < sizeof g_notes / sizeof g_notes[0]; k++) {
            size_t kl = strlen(g_notes[k].key);
            char mark[40]; snprintf(mark, sizeof mark, "; %s: ", g_notes[k].key);
            if (!strncmp(line, g_notes[k].key, kl) && line[kl] == '=' && !strstr(buf, mark)) {
                size_t nl = strlen(g_notes[k].note);
                if (o + nl >= sizeof out) return;
                memcpy(out + o, g_notes[k].note, nl); o += nl; added++;
            }
        }
        if (o + len >= sizeof out) return;
        memcpy(out + o, line, len); o += len;
        line += len;
    }
    if (!added) return;
    f = CreateFileW(g_ini, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD w; WriteFile(f, out, (DWORD)o, &w, NULL);
    CloseHandle(f);
    logf("settings: explanations added to W3CrashFix.ini for %d setting(s)", added);
}
// A blank line after each setting (3.7.0; Havoc, 12 Dec 2026: "the ini should have a blank line after each setting"), so
// that each setting stands apart with its explanation. Only where one is missing between a setting and what follows, so
// nothing piles up and blank lines of the user's own stay. Same rules as the notes: plain encoding only, never on the
// crash path (a setting first written there gets its blank line at the next game start).
static void ini_space_settings(void) {
    static char buf[16384], out[16384 + 256];
    HANDLE f = CreateFileW(g_ini, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD got = 0;
    BOOL ok = ReadFile(f, buf, sizeof buf - 1, &got, NULL);
    CloseHandle(f);
    if (!ok || got >= sizeof buf - 1 || (got >= 2 && (unsigned char)buf[0] == 0xFF && (unsigned char)buf[1] == 0xFE)) return;
    buf[got] = 0;
    size_t o = 0; int added = 0;
    for (char *line = buf; *line; ) {
        char *end = strchr(line, '\n'); size_t len = end ? (size_t)(end - line + 1) : strlen(line);
        if (o + len + 2 >= sizeof out) return;
        memcpy(out + o, line, len); o += len;
        int setting = line[0] != ';' && line[0] != '[' && memchr(line, '=', len) != NULL;
        line += len;
        if (setting && *line && *line != '\r' && *line != '\n') { out[o++] = '\r'; out[o++] = '\n'; added++; }
    }
    if (!added) return;
    f = CreateFileW(g_ini, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD w; WriteFile(f, out, (DWORD)o, &w, NULL);
    CloseHandle(f);
}
static int report_id_ok(const char *s, int *hex16) {
    // 1.7.0: own text only before or after the 16 characters of the id, which must stay unbroken (16 hex digits in a
    // row). A completely own id is shelved (Onno, 18 Nov 2026: "don't include this option in 1.7.0").
    size_t n = strlen(s); int hex = n == 16, run = 0, longest = 0;
    if (n < 16 || n > 60) return 0;                       // 40 up to 3.3.0 (room for nxs_ and a Nexus name)
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '-')) return 0;
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F')) { if (++run > longest) longest = run; }
        else { run = 0; hex = 0; }
    }
    if (longest < 16) return 0;
    *hex16 = hex;
    // The test builds' id is reserved (Onno, 18 Nov 2026: "another user can never use 1337testlulz in their custom
    // id"), in any mix of capitals and small letters, so a player's report can never be taken for a test build's.
    static const char reserved[] = "1337testlulz";
    for (size_t i = 0; i + sizeof reserved - 1 <= n; i++)
        if (!_strnicmp(s + i, reserved, sizeof reserved - 1)) return 0;
    return 1;
}
static void load_report_id(void) {
#ifdef W3_CRASHTEST
    // Test builds always use the same id (Onno, 18 Nov 2026: "in test builds, my report id should always be:
    // 1337testlulz"), so a crash report from a test build can never be taken for one of a released version. It is
    // also written to W3CrashFix.ini, with the note above it (Onno: "my ini doesn't show my test id"). That is safe:
    // with its 12 characters it is too short for a released version (16 at least), which therefore replaces it
    // with a new random id of its own.
    // 3.4.0 (Onno, 5 Dec 2026: "this is my id in the .ini now and i also want to use it in test builds"): a usable id of the user's own in W3CrashFix.ini
    // is kept there, and the test build uses it with "_1337testlulz" added, in memory only. The report then shows
    // whose it is and that it came from a test build; released versions refuse any id containing 1337testlulz, so
    // nobody can fake that. Without a usable id the test build uses and writes plain 1337testlulz, as before.
    {
        char own[96]; int h16 = 0;
        ini_get(L"ReportId", own, sizeof own);
        if (report_id_ok(own, &h16)) {
            snprintf(g_reportId, sizeof g_reportId, "%s_1337testlulz", own);
            ini_note_report_id();
            logf("report id: %s (TEST BUILD: the id from W3CrashFix.ini with _1337testlulz added; the ini keeps %s)", g_reportId, own);
            return;
        }
    }
    lstrcpyA(g_reportId, "1337testlulz");
    ini_set(L"ReportId", g_reportId);
    ini_note_report_id();
    logf("report id: %s (fixed in TEST BUILDS, written to W3CrashFix.ini)", g_reportId);
    return;
#endif
    char buf[96]; ini_get(L"ReportId", buf, sizeof buf);
    int hex16 = 0, ok = report_id_ok(buf, &hex16);
    if (ok) {
        lstrcpyA(g_reportId, buf);
        // The mod itself (its log, the report page, the installer) never mentions that the id can be personalised
        // (Onno, 18 Nov 2026); only the note in W3CrashFix.ini does, see ini_note_report_id().
        (void)hex16;
        logf("report id: %s (from W3CrashFix.ini)", g_reportId);
        ini_note_report_id();
        ini_set_id_notice(NULL);       // an old "can't be used" notice goes once the user has set an id of their own
        return;
    }
    if (buf[0]) logf("report id: the ReportId in W3CrashFix.ini is not usable, so a new random one is made");
    LARGE_INTEGER q; FILETIME ft; QueryPerformanceCounter(&q); GetSystemTimeAsFileTime(&ft);
    unsigned long long x = (unsigned long long)q.QuadPart ^ (((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime);
    x ^= ((unsigned long long)GetCurrentProcessId() << 32) ^ ((unsigned long long)GetCurrentThreadId() << 13) ^ (unsigned long long)(ULONG_PTR)&x;
    for (int i = 0; i < 2; i++) {                            // mix the bits (splitmix64)
        x += 0x9E3779B97F4A7C15ULL; x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL; x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL; x ^= x >> 31;
    }
    snprintf(g_reportId, sizeof g_reportId, "%016llX", x);
    if (ini_set(L"ReportId", g_reportId)) {
        logf("report id: %s (random, newly made and saved in W3CrashFix.ini; remove the ReportId line there to get a new one)", g_reportId);
        ini_note_report_id();
        if (buf[0]) ini_set_id_notice(buf);   // tell the user in the ini that their id was refused (no reason given)
    }
    else logf("report id: %s (random; W3CrashFix.ini could not be written, error %lu, so the next session gets another one)", g_reportId, GetLastError());
}

// RULES FOR EVERYTHING THAT TOUCHES WINDOWS AFTER A CRASH (learned the hard way: a test build once hung the
// crashed game for good, and the PC had to be reset):
//   1. Never ask a window of the game's own process for anything. Asking for its title means waiting for the
//      game's window thread to answer, and after a crash that thread may never answer. other_process() below
//      is the first check in the search.
//   2. Never make a call that waits for another program. The browser window is only read (its class, its title,
//      its state: none of these wait) and changed with the non-waiting call ShowWindowAsync.
//   3. All of it runs on a thread of its own, and crash_report() waits for that thread for a limited time only.
//      Whatever happens there, the crash path ends and the game's own crash reporter gets its turn.
static int other_process(HWND h) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    return pid && pid != GetCurrentProcessId();
}
// Finds the browser window that shows the report page: its title begins with the page's title (browsers put the
// title of the tab in front). A folder window is never taken for it, although the folder's name is the same:
// lstrcmpW is 0 when the names are equal, so !lstrcmpW below skips exactly the CabinetWClass (Explorer) windows.
static BOOL CALLBACK find_report_page(HWND h, LPARAM out) {
    static const wchar_t pageTitle[] = L"W3CrashFix crash report";
    wchar_t cls[64], title[2 * MAX_PATH];
    if (!other_process(h)) return TRUE;
    if (!IsWindowVisible(h) || !GetClassNameW(h, cls, 64) || !lstrcmpW(cls, L"CabinetWClass")) return TRUE;
    if (!GetWindowTextW(h, title, 2 * MAX_PATH) || wcsncmp(title, pageTitle, sizeof pageTitle / sizeof pageTitle[0] - 1)) return TRUE;
    *(HWND *)out = h;
    return FALSE;
}

// OpenLogFolder=1 (Onno, 24 Dec 2026: "to me the intrusive part was the resizing, not necessarily the opening",
// "ini default 0"): an Explorer window on the crash log's folder, with the log selected, for players who like to drag
// the file. The mod never moves, resizes or raises it: Explorer remembers a window's last size, and the small window of
// 1.6.0 to 3.6.0 made the player's next Explorer window small too. It opens BEFORE the report page, because the window
// that opens last ends up in front, and the page has the instructions. The wait (at most 1.5 s) only reads which
// window is in front and its class; neither waits for another program (rules 1 and 2 above).
static void open_log_folder(void) {
    wchar_t log[MAX_PATH + 64], cmd[MAX_PATH + 96];
    wsprintfW(log, L"%s" W3CF_REPORT_DIR_W L"\\W3CrashFix.crash.log", g_dir);
    if (GetFileAttributesW(log) == INVALID_FILE_ATTRIBUTES) { logf("crash report: the log folder was not opened, there is no crash log in it"); return; }
    wsprintfW(cmd, L"explorer.exe /select,\"%s\"", log);
    STARTUPINFOW si = { sizeof si }; PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) { logf("crash report: the log folder could not be opened (%lu)", GetLastError()); return; }
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    int front = 0;
    for (int i = 0; g_openPage && i < 15 && !front; i++) {
        Sleep(100);
        wchar_t cls[64]; HWND h = GetForegroundWindow();
        front = h && other_process(h) && GetClassNameW(h, cls, 64) && !lstrcmpW(cls, L"CabinetWClass");
    }
    logf("crash report: opened the crash log's folder (OpenLogFolder=1)");
}

// Opens the report page, and before it the log folder if asked for. Runs on its own thread (rule 3 above).
static wchar_t g_crPage[MAX_PATH];                   // full path of W3CrashFix-report.html
static DWORD WINAPI report_windows(LPVOID unused) {
    (void)unused;
    DWORD t0 = GetTickCount();                           // the log lines below give times in ms from here
    if (g_openFolder) open_log_folder();
    if (!g_openPage) return 0;
    // The report page opens in the user's default browser. By default the page is the only thing the mod
    // opens after a crash: its Send button copies the crash log folder's path, so the player pastes it into the upload page's
    // file window and picks the file there. (Earlier versions also opened a small Explorer window on the crash
    // log's folder; Onno, 10 Dec 2026: "i'm thinking of getting rid of it altogether".)
    HWND bw = NULL;
    wchar_t cmd[MAX_PATH + 32]; wsprintfW(cmd, L"explorer.exe \"%s\"", g_crPage);
    STARTUPINFOW si = { sizeof si }; PROCESS_INFORMATION pi;
    if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        // A browser that is already running puts the page in a new tab; if its window is minimized it would stay
        // so. The mod waits up to three seconds for the window that shows the page and restores it if needed.
        for (int i = 0; i < 30 && !bw; i++) { Sleep(100); EnumWindows(find_report_page, (LPARAM)&bw); }
        if (bw) {
            int wasMin = IsIconic(bw);
            if (wasMin) ShowWindowAsync(bw, SW_RESTORE);
            DWORD ta = GetTickCount();                   // until the browser really is the active window, at most 2 s
            while (GetForegroundWindow() != bw && GetTickCount() - ta < 2000) Sleep(50);
            wchar_t bcls[64] = L"?"; char bcls8[100];
            GetClassNameW(bw, bcls, 64);
            WideCharToMultiByte(CP_UTF8, 0, bcls, -1, bcls8, sizeof bcls8, NULL, NULL);
            logf("crash report: saved and opened W3CrashFix-report.html (browser window found after %lu ms, window class %s; it %s; %s)",
                 GetTickCount() - t0, bcls8, wasMin ? "was minimized and has been restored" : "was not minimized",
                 GetForegroundWindow() == bw ? "it is the active window" : "it had not become the active window within 2 s");
            logf("crash report: page opened; the folder path is copied by its Send button");
        } else logf("crash report: saved and opened W3CrashFix-report.html (its browser window was not found within 3 seconds)");
    } else logf("crash report: saved, but the page could not be opened (%lu)", GetLastError());
    return 0;
}

// ---------------------------------------------------------------- GPU state (since 2.0.0)
// Onno, 19 Nov 2026: "yes write it", after the analysis of the crash at witcher3.exe+0x1F103A3: there the graphics
// driver drops the device and the game stops itself with "Gpu Crash for unknown reasons". Five players had it. To tell
// the possible causes apart (a timeout, a page fault, a driver error), a crash report now also says:
//  1. whether the GPU device is still working, and if not, why Windows removed it (ID3D12Device::GetDeviceRemovedReason);
//  2. with GpuCrashDetails=1 in W3CrashFix.ini (off by default; it may cost a little performance, none measurable in Onno's test of 20 Nov 2026): D3D12's own
//     "Device Removed Extended Data" (DRED), which records which GPU work was unfinished and, for a page fault, the
//     GPU address and the resources around it. DRED must be switched on before the game creates its device.
// Crash path safety (see "test28" in next-release.md): the questions to D3D12 run on a thread of their own and the
// crash report waits for them at most 1.5 s; if they don't answer, the report says so and goes on.
static void dred_name(const char *a, const WCHAR *w, char *out, int n) {
    out[0] = 0;
    if (a && readable((const unsigned char *)a, 1)) { snprintf(out, n, "%.60s", a); return; }
    if (w && readable((const unsigned char *)w, 2)) WideCharToMultiByte(CP_UTF8, 0, w, -1, out, n, NULL, NULL);
    out[n - 1] = 0;
}
static const char *dred_op(unsigned op) {
    static const char *n[] = { "SetMarker", "BeginEvent", "EndEvent", "DrawInstanced", "DrawIndexedInstanced", "ExecuteIndirect",
        "Dispatch", "CopyBufferRegion", "CopyTextureRegion", "CopyResource", "CopyTiles", "ResolveSubresource",
        "ClearRenderTargetView", "ClearUnorderedAccessView", "ClearDepthStencilView", "ResourceBarrier", "ExecuteBundle",
        "Present", "ResolveQueryData", "BeginSubmission", "EndSubmission", "DecodeFrame", "ProcessFrames",
        "AtomicCopyBufferUint", "AtomicCopyBufferUint64", "ResolveSubresourceRegion", "WriteBufferImmediate", "DecodeFrame1",
        "SetProtectedResourceSession", "DecodeFrame2", "ProcessFrames1", "BuildRaytracingAccelerationStructure",
        "EmitRaytracingAccelerationStructurePostbuildInfo", "CopyRaytracingAccelerationStructure", "DispatchRays",
        "InitializeMetaCommand", "ExecuteMetaCommand", "EstimateMotion", "ResolveMotionVectorHeap", "SetPipelineState1",
        "InitializeExtensionCommand", "ExecuteExtensionCommand", "DispatchMesh", "EncodeFrame", "ResolveEncoderOutputMetadata" };
    return op < sizeof n / sizeof n[0] ? n[op] : "?";
}
static char g_gpuState[1536] = "not checked";
static int g_gpuLen;
// appends to g_gpuState; never writes past its end, however long the text
static void gpu_add(const char *fmt, ...) {
    int room = (int)sizeof g_gpuState - g_gpuLen;
    if (room <= 1) return;
    va_list a; va_start(a, fmt);
    int w = vsnprintf(g_gpuState + g_gpuLen, room, fmt, a);
    va_end(a);
    if (w > 0) g_gpuLen += w < room ? w : room - 1;
}
// Why Windows took the graphics card away, in plain words. 3.7.0 adds INVALID_CALL and ACCESS_DENIED, each seen in one
// player's report as "another reason". The words follow Microsoft's list of DXGI errors; who sent the request is not known.
static const char *gpu_why(HRESULT r) {
    return r == (HRESULT)0x887A0006 ? "DEVICE_HUNG: the GPU took too long on a task and Windows reset the driver" :
           r == (HRESULT)0x887A0005 ? "DEVICE_REMOVED: the graphics card stopped (driver crash or update, overclock, power or heat)" :
           r == (HRESULT)0x887A0007 ? "DEVICE_RESET: the GPU was reset after a bad command" :
           r == (HRESULT)0x887A0020 ? "DRIVER_INTERNAL_ERROR: an error inside the graphics driver" :
           r == (HRESULT)0x887A0001 ? "INVALID_CALL: the game or an add-on sent a request that isn't allowed" :
           r == (HRESULT)0x887A002B ? "ACCESS_DENIED: something used graphics data it had no access to" :
           r == (HRESULT)0x8007000E ? "E_OUTOFMEMORY: out of memory" : "another reason";
}
static DWORD WINAPI gpu_query(LPVOID unused) {
    (void)unused;
    g_gpuLen = 0; g_gpuState[0] = 0;
#ifdef W3_CRASHTEST
    // Test hook for the texts of a drop-out: GpuReasonTest=0x887A0001 in W3CrashFix.ini (any code) makes the next crash
    // report say that the card dropped out with that code, with 3 failed heap creations, 2 of them after it.
    if (g_testGpu) {
        g_failed = 3; g_failedGone = 2;
        gpu_add("REMOVED, reason 0x%08lX (%s); TEST, not a real drop-out", (unsigned long)g_testGpu, gpu_why(g_testGpu));
        return 0;
    }
#endif
    ID3D12Device *d = g_dev;
    if (!d || !readable((const unsigned char *)d, sizeof(void *)) || !readable(*(const unsigned char **)d, 0x140)) {
        gpu_add("not known (no D3D12 device seen)");
        return 0;
    }
    HRESULT r = ID3D12Device_GetDeviceRemovedReason(d);
    if (r == S_OK) { gpu_add("working (the graphics card did not drop out)"); return 0; }
    gpu_add("REMOVED, reason 0x%08lX (%s)", (unsigned long)r, gpu_why(r));
    if (!g_dredOn) {
        gpu_add("; more details: set GpuCrashDetails=1 in W3CrashFix.ini");
        return 0;
    }
    ID3D12DeviceRemovedExtendedData *dred = NULL;
    if (FAILED(ID3D12Device_QueryInterface(d, &IID_ID3D12DeviceRemovedExtendedData, (void **)&dred)) || !dred) {
        gpu_add("; DRED: not available");
        return 0;
    }
    D3D12_DRED_PAGE_FAULT_OUTPUT pf = {0};
    if (SUCCEEDED(ID3D12DeviceRemovedExtendedData_GetPageFaultAllocationOutput(dred, &pf))) {
        if (pf.PageFaultVA) {
            gpu_add("; page fault at GPU address 0x%llX", (unsigned long long)pf.PageFaultVA);
            const D3D12_DRED_ALLOCATION_NODE *lists[2] = { pf.pHeadExistingAllocationNode, pf.pHeadRecentFreedAllocationNode };
            for (int l = 0; l < 2; l++) {
                int k = 0;
                for (const D3D12_DRED_ALLOCATION_NODE *a = lists[l]; a && k < 3 && readable((const unsigned char *)a, sizeof *a);
                     a = a->pNext, k++) {
                    char nm[64]; dred_name(a->ObjectNameA, a->ObjectNameW, nm, sizeof nm);
                    gpu_add("%s type %d '%s'", k ? "," : (l ? "; recently freed there:" : "; in use there:"), (int)a->AllocationType, nm);
                }
            }
        } else gpu_add("; no page fault");
    }
    D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT bc = {0};
    if (SUCCEEDED(ID3D12DeviceRemovedExtendedData_GetAutoBreadcrumbsOutput(dred, &bc))) {
        int shown = 0, nodes = 0;
        for (const D3D12_AUTO_BREADCRUMB_NODE *b = bc.pHeadAutoBreadcrumbNode; b && nodes < 500 && shown < 3 &&
             readable((const unsigned char *)b, sizeof *b); b = b->pNext, nodes++) {
            if (!b->pLastBreadcrumbValue || !readable((const unsigned char *)b->pLastBreadcrumbValue, 4)) continue;
            UINT32 done = *b->pLastBreadcrumbValue;
            if (done >= b->BreadcrumbCount) continue;                 // this command list finished
            unsigned op = 0xFFFF;
            if (b->pCommandHistory && readable((const unsigned char *)(b->pCommandHistory + done), sizeof *b->pCommandHistory))
                op = (unsigned)b->pCommandHistory[done];
            char cl[64], q[64];
            dred_name(b->pCommandListDebugNameA, b->pCommandListDebugNameW, cl, sizeof cl);
            dred_name(b->pCommandQueueDebugNameA, b->pCommandQueueDebugNameW, q, sizeof q);
            gpu_add("%s command list '%s' on queue '%s' stopped at step %u of %u (%s)",
                    shown ? "," : "; unfinished:", cl, q, (unsigned)done + 1, (unsigned)b->BreadcrumbCount,
                    op == 0xFFFF ? "?" : dred_op(op));
            shown++;
        }
        if (!shown) gpu_add("; no unfinished GPU work recorded");
    }
    ID3D12DeviceRemovedExtendedData_Release(dred);
    return 0;
}
// ---------------------------------------------------------------- crash dump (since 2.0.0)
// Onno, 19 Nov 2026 ("all of them", idea 2): with CrashDump=1 in W3CrashFix.ini (off by default) a crash also writes
// W3CrashFix.crash.dmp next to the crash log: a Windows minidump with the crashed game's threads, their stacks, the
// loaded files and the memory the stacks and registers point to. That shows the values the game was working with,
// which a call stack can't; the descriptor heap leak itself was found in such dumps. It can hold bits of the game's
// memory (for example file paths with the Windows user name), which is why it is opt-in and the docs say so.
// dbghelp.dll (Windows' own, from System32) is loaded at game start when the setting is on, never during a crash. The
// dump is written by a thread of its own; the crash report waits for it at most 20 s and then goes on without it.
typedef BOOL (WINAPI *MDWD_t)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                              PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
static MDWD_t g_mdwd;                          // MiniDumpWriteDump, loaded at start
static struct { HANDLE f; MINIDUMP_EXCEPTION_INFORMATION x; BOOL ok; } g_dumpJob;
static DWORD WINAPI dump_load(LPVOID unused) {
    (void)unused;
    wchar_t p[MAX_PATH]; UINT n = GetSystemDirectoryW(p, MAX_PATH);
    if (n && n < MAX_PATH - 16) { lstrcatW(p, L"\\dbghelp.dll"); HMODULE h = LoadLibraryW(p); if (h) g_mdwd = (MDWD_t)GetProcAddress(h, "MiniDumpWriteDump"); }
    logf(g_mdwd ? "crash dump: on (CrashDump=1): a crash also writes W3CrashFix.crash.dmp"
                : "crash dump: CrashDump=1, but Windows' dbghelp.dll could not be loaded; no dump will be written");
    return 0;
}
static DWORD WINAPI dump_write(LPVOID unused) {
    (void)unused;
    g_dumpJob.ok = g_mdwd(GetCurrentProcess(), GetCurrentProcessId(), g_dumpJob.f,
                          (MINIDUMP_TYPE)(MiniDumpWithIndirectlyReferencedMemory | MiniDumpScanMemory | MiniDumpWithThreadInfo),
                          &g_dumpJob.x, NULL, NULL);
    return 0;
}
static void crash_dump(EXCEPTION_POINTERS *ep, const wchar_t *dir) {
    wchar_t p[MAX_PATH]; lstrcpyW(p, dir); lstrcatW(p, L"\\W3CrashFix.crash.dmp");
    DeleteFileW(p);                            // never leave the dump of an older crash next to this crash's log
    g_dumpDone = 0;
    if (!g_dumpWanted || !g_mdwd) return;
    g_dumpJob.f = CreateFileW(p, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_dumpJob.f == INVALID_HANDLE_VALUE) { logf("crash dump: could not create the file (%lu)", GetLastError()); return; }
    g_dumpJob.x.ThreadId = g_crTid ? g_crTid : GetCurrentThreadId(); g_dumpJob.x.ExceptionPointers = ep; g_dumpJob.x.ClientPointers = FALSE;
    g_dumpJob.ok = FALSE;
    HANDLE t = CreateThread(NULL, 0, dump_write, NULL, 0, NULL);
    if (!t) { CloseHandle(g_dumpJob.f); DeleteFileW(p); logf("crash dump: could not start the writer"); return; }
    if (WaitForSingleObject(t, 20000) != WAIT_OBJECT_0) {
        // still writing: leave the thread and its file alone (closing the file under it could crash it), go on
        logf("crash dump: not finished within 20 s; the crash report goes on without it");
        CloseHandle(t); return;
    }
    CloseHandle(t);
    LARGE_INTEGER sz = {0}; GetFileSizeEx(g_dumpJob.f, &sz);
    CloseHandle(g_dumpJob.f);
    if (!g_dumpJob.ok) { DeleteFileW(p); logf("crash dump: Windows could not write it"); return; }
    g_dumpDone = 1;
    logf("crash dump: written, W3CrashFix.crash.dmp, %lld KB", (long long)(sz.QuadPart >> 10));
}

// Switched on from a thread of its own at game start, before the game creates its device (LoadLibrary must not run
// inside DllMain). If the device already exists, it only takes effect at the next start, and the log says so.
// The first session after an install (Onno, 26 Nov 2026, after the first start of 2.3.0 on a clean install logged "it
// takes effect at the next start"; "yeah worth it"): the license window is open while the game starts, and by the time
// the user accepts, D3D12Core.dll is loaded, so the check below gave up. But the game is still held before its window
// then (hold_game), and its real device comes after the window (the hooks see it about 2 s after the game continues).
// So right after "accepted", while the game is still held, DRED is switched on without that check (held = 1). Nothing
// is done before the user accepts. Whether it took effect when D3D12 was already loaded shows in a GPU crash report.
static int g_dredTried;
static DWORD WINAPI dred_switch_on(LPVOID held) {
    if (g_dredTried) return 0;                           // start_work asks again after the license path did it
    g_dredTried = 1;
    int loaded = GetModuleHandleW(L"D3D12Core.dll") != NULL;
    if (loaded && !held) { logf("gpu details: GpuCrashDetails=1, but the game's graphics device already exists; it takes effect at the next start"); return 0; }
    HMODULE d3d12 = LoadLibraryW(L"d3d12.dll");
    typedef HRESULT (WINAPI *GDI_t)(REFIID, void **);
    GDI_t gdi = d3d12 ? (GDI_t)GetProcAddress(d3d12, "D3D12GetDebugInterface") : NULL;
    ID3D12DeviceRemovedExtendedDataSettings *s = NULL;
    if (!gdi || FAILED(gdi(&IID_ID3D12DeviceRemovedExtendedDataSettings, (void **)&s)) || !s) {
        logf("gpu details: GpuCrashDetails=1, but this Windows does not offer DRED (needs Windows 10 version 1903 or newer)");
        return 0;
    }
    ID3D12DeviceRemovedExtendedDataSettings_SetAutoBreadcrumbsEnablement(s, D3D12_DRED_ENABLEMENT_FORCED_ON);
    ID3D12DeviceRemovedExtendedDataSettings_SetPageFaultEnablement(s, D3D12_DRED_ENABLEMENT_FORCED_ON);
    ID3D12DeviceRemovedExtendedDataSettings_Release(s);
    g_dredOn = 1;
    if (held && loaded) logf("gpu details: DRED switched on (GpuCrashDetails=1) right after the license was accepted, before the game made its window; the game had already loaded D3D12, so a GPU crash report will show whether the details are there");
    else logf("gpu details: DRED switched on (GpuCrashDetails=1): a GPU crash report will name the unfinished GPU work and any page fault");
    return 0;
}

// The instruction at the crash address, does it touch memory? (task 31, the second form of the processor error)
// A read/write access violation on an instruction that CANNOT touch memory is the same processor error as the
// "executing" form, only a different way for Windows to say it. We check with a short list of certain opcodes, not
// with a decoder: every instruction not on the list counts as "may use memory" (the report stays as it is today).
// Wrongly naming the processor is worse than missing a case, so the list only has what is certain.
// Opcodes (all register<->memory ALU / test / mov): add 01 03, or 09 0B, and 21 23, sub 29 2B, xor 31 33,
// cmp 39 3B, test 85, mov 89 8B. With a ModRM byte of C0 or higher both sides are registers (Mod = 11), so the
// instruction cannot touch memory. Below C0 (Mod = 00, 01 or 10) one side is a memory operand and it CAN touch
// memory -> not listed.
// Optional REX prefix 40 to 4F first. A single-byte opcode (not here) has no ModRM and is never counted.
// Reading goes through ReadProcessMemory, the same safe way as so_big_request, so it never faults on the crash path.
// 3.9.0, from two players' reports: also 81 and 83 (the same operations with a fixed number; +0x1CFADA9 is 49 83 C0 40 =
// add r8,0x40) and lea (8D: it works out an address but never goes there). And A0 to A3 (mov between rax and one fixed
// 8-byte address in the instruction): it does use memory, but only there, so another reported address is just as
// impossible (+0x1CFAB44, in the middle of another instruction, reported 0x1011). Windows reports -1 when the processor
// gives no address, so that one is never counted for A0 to A3.
static int cpu_bytes_no_memory(const unsigned char *b, size_t got, ULONG_PTR reported) {
    size_t op = 0;
    if (!got) return 0;
    if (b[0] >= 0x40 && b[0] <= 0x4F) { if (got < 2) return 0; op = 1; }   // REX prefix first, then the opcode
    unsigned o = b[op];
    if (o >= 0xA0 && o <= 0xA3) {
        ULONG_PTR to; if (got < op + 9 || reported == ~(ULONG_PTR)0) return 0;
        memcpy(&to, b + op + 1, 8);
        return reported + 8 < to || reported > to + 8;
    }
    static const unsigned char ok[17] = {0x31, 0x33, 0x01, 0x03, 0x29, 0x2B, 0x21, 0x23, 0x09, 0x0B, 0x39, 0x3B, 0x85, 0x89, 0x8B, 0x81, 0x83};
    if (got < op + 2) return 0;          // need the ModRM byte that follows the opcode
    if (o == 0x8D) return b[op + 1] < 0xC0;
    for (unsigned i = 0; i < sizeof ok; i++) if (o == ok[i]) return b[op + 1] >= 0xC0;   // both sides registers (Mod = 11): the instruction cannot touch memory
    return 0;
}
static int cpu_no_memory(const void *ip, ULONG_PTR reported) {
    unsigned char b[10] = {0};
    SIZE_T got = 0;
    if (!ip) return 0;                                                     // can't read it: may use memory
    if (!ReadProcessMemory(GetCurrentProcess(), ip, b, sizeof b, &got) && (!ReadProcessMemory(GetCurrentProcess(), ip, b, 3, &got))) return 0;
    return cpu_bytes_no_memory(b, got, reported);
}
#ifdef W3_CRASHTEST
static void cpu_selftest(void) {
    static const struct { unsigned char b[10]; ULONG_PTR at; int want; } t[] = {
        { {0x49,0x83,0xC0,0x40}, ~(ULONG_PTR)0, 1 },                                  // a player's: add r8,0x40
        { {0xA3,0xC6,0x0F,0x83,0x5D,0x02,0x00,0x00,0x41,0xF6}, 0x1011, 1 },           // a player's: the middle of an instruction
        { {0xA3,0x11,0x10,0,0,0,0,0,0}, 0x1011, 0 }, { {0xA3,0xC6,0x0F,0x83,0x5D,0x02,0x00,0x00,0x41}, ~(ULONG_PTR)0, 0 },
        { {0x33,0xD2}, 1, 1 }, { {0x48,0x8D,0x4C,0x24,0x20}, 1, 1 }, { {0x83,0x00,0x40}, 1, 0 }, { {0x49,0x83,0x40,0x08,0x01}, 9, 0 },
        { {0x89,0x01}, 1, 0 }, { {0xC5,0xF8,0x29,0x74,0x24,0x50}, 1, 0 } };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (cpu_bytes_no_memory(t[i].b, sizeof t[i].b, t[i].at) != t[i].want) { logf("processor error check: self-test FAILED (case %d)", (int)i); return; }
    logf("processor error check: self-test passed (%d cases)", (int)(sizeof t / sizeof t[0]));
}
#endif

// Never inlined: its large stack frame must not become part of crash_filter, which also runs on a thread without stack.
static __attribute__((noinline)) void crash_report(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    DWORD code = er->ExceptionCode;
    char at[192]; where(er->ExceptionAddress, at, sizeof at);
    char detail[96] = "";
    if ((code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR) && er->NumberParameters >= 2)
        snprintf(detail, sizeof detail, ", %s address 0x%llX",
                 er->ExceptionInformation[0] == 1 ? "writing" : er->ExceptionInformation[0] == 8 ? "executing" : "reading",
                 (unsigned long long)er->ExceptionInformation[1]);
    logf("!!!! CRASH: exception 0x%08lX (%s%s) at %s", (unsigned long)code, exc_name(code), detail, at);
    if (code == EXCEPTION_STACK_OVERFLOW && !g_crTid) return;   // no report thread: almost no stack left, this line is all we can do
    summary("CRASH");
    if (ep->ContextRecord) {
        fmt_regs(ep->ContextRecord); logf("[CRASH] registers: %s", g_crRegs);
        fmt_stack(ep->ContextRecord);
        // not with logf: its line ends after 1024 characters, and the call stack can be much longer
        if (g_log != INVALID_HANDLE_VALUE) {
            char pre[64]; SYSTEMTIME st; GetLocalTime(&st);
            snprintf(pre, sizeof pre, "%02d:%02d:%02d +%5lus  [CRASH] call stack: ", st.wHour, st.wMinute, st.wSecond,
                     (unsigned long)((GetTickCount() - g_t0) / 1000));
            DWORD w; WriteFile(g_log, pre, (DWORD)strlen(pre), &w, NULL);
            WriteFile(g_log, g_crStack, (DWORD)strlen(g_crStack), &w, NULL); WriteFile(g_log, "\r\n", 2, &w, NULL);
        }
    } else { lstrcpyA(g_crRegs, "not available"); lstrcpyA(g_crStack, "not available"); lstrcpyA(g_crFiles, "not available"); }
    static char evs[EV_N * 140]; fmt_events(evs, sizeof evs);
    logf("[CRASH] files in the call stack: %s", g_crFiles);

    // GPU state (since 2.0.0): asked on a thread of its own, waited for at most 1.5 s (see gpu_query)
    {
        HANDLE gq = CreateThread(NULL, 0, gpu_query, NULL, 0, NULL);
        if (!gq) lstrcpyA(g_gpuState, "not checked (could not start the check)");
        else {
            if (WaitForSingleObject(gq, 1500) != WAIT_OBJECT_0)
                lstrcpyA(g_gpuState, "not known (D3D12 did not answer within 1.5 s)");
            CloseHandle(gq);
        }
        logf("[CRASH] GPU state: %s", g_gpuState);
    }
    static char scState[320]; sc_state(scState, sizeof scState);
    logf("[CRASH] picture output: %s", scState);
    sg_watch();                                          // a skip in the last 2 s is logged before the lines below
    if (g_sg) logf("[CRASH] game bug guard: %s, skipped %ld + %ld time(s) this session%s", g_sgState, g_sg->cntA, g_sg->cntB,
                   g_tg ? "" : " (functions C to L: not guarded)");
    if (g_tg) logf("[CRASH] game bug guard, functions C to L: %ld bad slot(s) turned into \"no slot\" this session", tg_total());
    else logf("[CRASH] game bug guard: %s", g_sgState);
    if (g_tl) logf("[CRASH] texture list guard: %s, largest %ld of %u places, left out %ld time(s) this session", g_tlState, g_tl->peak, g_tlMax, g_tl->left);
    else logf("[CRASH] texture list guard: %s", g_tlState);
    if (g_ol) logf("[CRASH] object list guard: %s, largest %ld of %u places, skipped %llu time(s) this session (the same objects can count many times)", g_olState, g_ol->peak, g_olMax, g_olSkips);
    else logf("[CRASH] object list guard: %s", g_olState);
    if (g_il) logf("[CRASH] item lookup guard: %s, passed over %ld unknown item number(s) this session%s", g_ilState, g_il->cnt, g_il->all ? " (TEST: every item was being passed over)" : "");
    else logf("[CRASH] item lookup guard: %s", g_ilState);
    for (int i = 0; i < 3; i++) {
        XGuard *g = i == 0 ? &g_sv : i == 1 ? &g_f1 : &g_fr;
        if (g->d) logf("[CRASH] %s: %s, stepped in %ld time(s) this session", g->name, g->state, g->d->cnt); else logf("[CRASH] %s: %s", g->name, g->state);
    }
    if (g_cpuRetry) { LONG r = g_cpuRetries; logf("[CRASH] processor error retry: on (CpuErrorRetry=1), retried %ld time(s) this session", (long)(r > W3CF_CPU_RETRY_MAX ? W3CF_CPU_RETRY_MAX : r)); }

    long long rva = g_base ? (long long)((unsigned char *)er->ExceptionAddress - g_base) : -1;
    // Known crash 0: the graphics card dropped out. Known crash 1 (3.2.0): the game bug of the game bug guard,
    // recognised by its two crash addresses, only on the game version whose code was checked at start (g_sgKnown).
    // Known crash 2 (3.4.0; Onno, 4 Dec 2026: "Yes, add it"): Windows says the processor tried to RUN code at an
    // address (ExceptionInformation[0] == 8, address in [1]), but that address is not where the processor was. A real
    // jump to a bad address stops AT that address, so the two are equal; here they differ, and the code at the crash
    // address is ordinary game code (seen 4 times on 3 PCs, a clean game among them, in the game's visibility test, its
    // heaviest AVX loop at 5.0.17 +0x1CFADA9 / +0x1CFAE7B). Ordinary code cannot cause this error, so it points to the
    // processor or to something outside the game, not to a mod. Recognised by what happened, inside witcher3.exe only
    // (a crash in a mod's file keeps the add-on verdict), so it works on every game version.
    ULONG_PTR imgSize = g_base ? ((IMAGE_NT_HEADERS64 *)(g_base + ((IMAGE_DOS_HEADER *)g_base)->e_lfanew))->OptionalHeader.SizeOfImage : 0;
    // Known crash 2, the processor error, has two forms (task 31, the second from a player's log, 12 Dec 2026: "writing address
    // 0x1 at witcher3.exe+0x1CFAE82, the bytes there 33 D2 = xor edx,edx"). cpuForm says which one, so the texts shown
    // are true for both (see the known-crash text and retryTip below):
    //   1 = the "executing" form: Windows says the processor tried to RUN code at another address. The retry applies.
    //   2 = the read/write form: Windows says the processor READ or WROTE an address the instruction at the crash
    //       address cannot touch. Named only when cpu_no_memory(crash address) is true, so an ordinary read/write
    //       fault in game code (an instruction that DOES touch memory) keeps the add-on verdict. The retry does not
    //       apply: crash_notice only retries form 1, and nobody knows whether retrying form 2 is safe.
    int cpuForm = 0;
    if (code == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2 && rva >= 0 && (ULONG_PTR)rva < imgSize) {
        if (er->ExceptionInformation[0] == 8 && er->ExceptionInformation[1] != (ULONG_PTR)er->ExceptionAddress)
            cpuForm = 1;
        else if ((er->ExceptionInformation[0] == 0 || er->ExceptionInformation[0] == 1) && cpu_no_memory(er->ExceptionAddress, er->ExceptionInformation[1]))
            cpuForm = 2;
    }
#ifdef W3_CRASHTEST
    if (g_testCrash == 6) cpuForm = code == EXCEPTION_ACCESS_VIOLATION ? 1 : 0;   // Ctrl+Alt+Shift+F6: form 1, raised outside witcher3.exe
#endif
    int cpuOdd = cpuForm != 0;
    // Known crash 3: the game could not create its picture output and stopped itself (see "the picture output" above).
    // Recognised by what happened, on every game version: a breakpoint inside witcher3.exe within 10 s after creating
    // the swap chain failed, with no success since. If the watch came too late to see it, the player's report that
    // showed this crash is recognised by its addresses, on that same game version (5.0.17) only: the game's GPU crash
    // stop, reached from the error check right after the swap chain call. With the device gone it is known crash 0.
    int scBad = code == EXCEPTION_BREAKPOINT && rva >= 0 && (ULONG_PTR)rva < imgSize && strncmp(g_gpuState, "REMOVED", 7)
             && ((g_scLast < 0 && GetTickCount() - (DWORD)g_scLastT <= 10000)
                 || (rva == 0x1F1EA43 && strstr(g_crStack, "witcher3.exe+0x1ED3C47 ")
                     && ((IMAGE_NT_HEADERS64 *)(g_base + ((IMAGE_DOS_HEADER *)g_base)->e_lfanew))->FileHeader.TimeDateStamp == W3_PATCH_502_TIMESTAMP));
#ifdef W3_CRASHTEST
    if (g_testCrash == 2) scBad = code == EXCEPTION_BREAKPOINT;          // Ctrl+Alt+Shift+F2: raised outside witcher3.exe
#endif
    int ki = (rva >= 0 && code == EXCEPTION_BREAKPOINT && !strncmp(g_gpuState, "REMOVED", 7)) ? 0
           : (g_sgKnown && code == EXCEPTION_ACCESS_VIOLATION && (rva == g_sgAF || rva == g_sgBF || (!g_sgSearched && rva == TG_C_FAULT) || (g_sgSearched && g_tgCFault && rva == g_tgCFault))) ? 1
           : cpuOdd ? 2 : scBad ? 3 : -1;
    // Known crashes 4 and 5 (Onno, 16 Dec 2026: "write the known-crash texts for both crashes"): two game bugs found in
    // players' reports and read in the game's code (task 34; the study of +0x26D1B2A). Recognised by their addresses,
    // on the game version they were read on (5.0.17, patch 5.02) only.
    if (ki < 0 && g_base && code == EXCEPTION_ACCESS_VIOLATION
        && ((IMAGE_NT_HEADERS64 *)(g_base + ((IMAGE_DOS_HEADER *)g_base)->e_lfanew))->FileHeader.TimeDateStamp == W3_PATCH_502_TIMESTAMP) {
        if (rva == IL_FAULT) ki = 4;                     // the inventory figure, an item not in the list
        else if (rva == 0x26D1B2A) ki = 5;               // the saved state of a place, a value the reader can't read
        else if (rva == FR_FAULT || rva == FR_FAULT1) ki = 7;   // a frame already cleaned up (see the frame guard)
    }
    // Known crash 6 (3.9.0): the save's list of mods, a name of an impossible length (see the save text guard). The address is
    // the compiler's stack check, where any stack overflow can end, so the two callers must be in the call stack too.
    if (ki < 0 && g_base && code == EXCEPTION_STACK_OVERFLOW && rva == SV_FAULT && strstr(g_crStack, "witcher3.exe+0x26C978E ")
        && ((IMAGE_NT_HEADERS64 *)(g_base + ((IMAGE_DOS_HEADER *)g_base)->e_lfanew))->FileHeader.TimeDateStamp == W3_PATCH_502_TIMESTAMP) {
        if (strstr(g_crStack, "witcher3.exe+0x1F85DAA ")) ki = 6;
#ifdef W3_CRASHTEST
        if (g_testCrash == 13) ki = 6;                   // Ctrl+Alt+Shift+1 calls the text reader directly
#endif
    }
    // Known crash 8 (3.9.0): an illegal instruction in the game on a PC that can't run AVX (see cpu_info).
    if (ki < 0 && code == EXCEPTION_ILLEGAL_INSTRUCTION && !g_avx && rva >= 0 && (ULONG_PTR)rva < imgSize) ki = 8;
    // The verdict. Since 3.0.0 W3CrashFix no longer has the descriptor heap fix (game patch 5.02 has it), so the verdict
    // no longer says whether this is "the crash W3CrashFix fixes"; the one bug it guards against since 3.2.0 (the game
    // bug guard) is told by known crash 1 below. It says three things:
    //  - whether W3CrashFix's own code took part (since 2.0.0; Onno, 20 Nov 2026: "it should be made clearer that
    //    w3crashfix does not cause this crash"). It is checked, not assumed: the crash address and every entry of the
    //    call stack are looked up. Worded as what was checked ("no sign"), not as a certainty.
    //  - whether another mod is a likely cause (Onno, 26 Nov 2026: "no chasing, but we could still tell them their
    //    crash is most likely mod related (other mods)" - "in the crash page"), graded by what the report shows:
    //      an add-on in the call stack            -> "most likely caused by another mod or add-on" (and it is named)
    //      a modded game, no add-on in the stack  -> "another mod or add-on is a likely cause", with the numbers
    //      a clean game, or the graphics card dropped out (known crash 0 explains that) -> nothing added
    //    "Modded" here: at least one in-game mod, or more than one DLL/ASI file besides the game's own and this mod
    //    (one such file is usually just the ASI loader this mod itself needs).
    //  - on a game older than patch 5.02: that the game should be updated first.
    static char verdictBuf[3600], others[1100], drv[600];   // others: up to 320 for the files + the known-crash-1 advice
    others[0] = 0;
    int nOtherFiles = atoi(g_otherFiles);                        // "N: file, file" or "none (...)" / "not read yet" -> 0
#ifdef W3_CRASHTEST
    // Test hook for build.ps1 (the stand-in game has none of the game's code, so known crash 1 cannot happen there):
    // W3CF_TEST_KNOWN1=guardoff / changed / first makes this crash count as known crash 1 with that guard state.
    {
        char tk[16] = "";
        if (GetEnvironmentVariableA("W3CF_TEST_KNOWN1", tk, sizeof tk) && tk[0]) {
            ki = 1;
            if (!strcmp(tk, "guardoff")) g_sgState = "off (GameBugGuard=0)";
            else if (!strcmp(tk, "changed")) { lstrcpyA(g_sgChanged, "function B at witcher3.exe+0x1EFB470 now jumps to W3PtSlotFix.asi+0x1000 (test)"); g_sgState = "changed by another mod or add-on after it was installed (test)"; }
            else if (!strcmp(tk, "first")) { g_sgHookedFirst = 1; g_sgState = "off (another mod or add-on had already changed the game's function: test)"; }
            logf("TEST: W3CF_TEST_KNOWN1=%s - this crash counts as known crash 1, game bug guard: %s", tk, g_sgState);
        }
    }
    // The same for known crashes 4 and 5 (16 Dec 2026; Onno: "Add hook and build"): W3CF_TEST_KNOWN=4off / 4on / 4broken
    // makes this crash count as known crash 4 with the item lookup guard off (GameBugGuard=0), on, or not working;
    // W3CF_TEST_KNOWN=5 makes it known crash 5.
    {
        char tk[16] = "";
        if (GetEnvironmentVariableA("W3CF_TEST_KNOWN", tk, sizeof tk) && tk[0]) {
            static IlData fakeIl;
            if (!strcmp(tk, "5")) ki = 5;
            else if (tk[0] == '6' || tk[0] == '7') {     // 6off / 6on / 6broken, 7off / 7on / 7broken (3.9.0)
                static XgData fake;
                XGuard *g = tk[0] == '6' ? &g_sv : &g_fr;
                ki = tk[0] - '0';
                g->d = !strcmp(tk + 1, "on") ? &fake : NULL;
                g->state = g->d ? "on (test)" : !strcmp(tk + 1, "broken") ? "off (patching failed: test)" : "off (GameBugGuard=0)";
            } else {
                ki = 4;
                if (!strcmp(tk, "4on")) { g_il = &fakeIl; g_ilState = "on (test)"; }
                else if (!strcmp(tk, "4broken")) { g_il = NULL; g_ilState = "off (patching failed: test)"; }
                else { g_il = NULL; g_ilState = "off (GameBugGuard=0)"; }
            }
            logf("TEST: W3CF_TEST_KNOWN=%s - this crash counts as known crash %d, item lookup guard: %s", tk, ki, g_ilState);
        }
    }
#endif
    // Known crash 1 with an add-on in the call stack (3.4.0; Onno, 4 Dec 2026: "if W3PtSlotFix.asi is in the
    // call stack it should be named. Not necessarily as a culprit, but it doesn't guard against this crash and our game
    // bug guard is the one to try next"): the file is named, not blamed, since the crash is a bug in the game itself.
    // W3PtSlotFix.asi (seen in a player's report, 4 Dec 2026, right between the game and function B). 3.5.0 correction
    // (6 Dec 2026, its Nexus page, mod 14641 by oscarface): it is NOT meant for this bug. It fixes a violet glow on some
    // clothing under path tracing, by wrapping one entry of the game's ray-tracing function table (the texture bind),
    // which is the game's way into function B. 3.4.0 said "seems to be meant to prevent this same game bug": wrong.
    // The advice depends on what the guard was doing.
    if (g_crOthers[0] && ki == 1) {
        int n = snprintf(others, sizeof others, " Also in the call stack: %s, which %s not part of the game or Windows (a mod, script extender, "
                 "overlay or other add-on). %s named here, not blamed: this crash is a known bug in the game itself.", g_crOthers,
                 strchr(g_crOthers, ',') ? "are" : "is", strchr(g_crOthers, ',') ? "They are" : "It is");
        int slot = 0;                                    // W3PtSlotFix.asi among the files (any case)
        for (const char *p = g_crOthers; *p && !slot; p++) slot = !_strnicmp(p, "W3PtSlotFix.asi", 15);
        const char *who = slot ? "W3PtSlotFix.asi" : "another mod or add-on";
        if (slot && n < (int)sizeof others)
            n += snprintf(others + n, sizeof others - n, " W3PtSlotFix.asi fixes a different path tracing bug (a violet glow on some clothing), but it sits on the game's way into the same game function.");
        if (n < (int)sizeof others) {
            if (g_sgChanged[0] || g_sgHookedFirst)
                snprintf(others + n, sizeof others - n, " W3CrashFix's game bug guard could not do its work: %s changed the same game function "
                         "(see the \"game bug guard\" lines in the log). Try with only one of the two: W3CrashFix's guard (GameBugGuard=1) or %s.",
                         who, slot ? "W3PtSlotFix.asi" : "that mod");
            else if (!strncmp(g_sgState, "off (GameBugGuard=0)", 20))
                snprintf(others + n, sizeof others - n, " W3CrashFix's game bug guard was off (GameBugGuard=0 in W3CrashFix.ini): turning it on "
                         "(GameBugGuard=1) is the next thing to try%s.", slot ? ", if it happens again also without W3PtSlotFix.asi for a test, since it sits on the way into the same game function" : "");
        }
    } else if (g_crOthers[0] && ki >= 2)
        // 3.4.0 (pre-release check, 5 Dec 2026): known crash 2 points to the processor, so an add-on in the stack is
        // named without blaming it (the old sentence below said "most likely caused by another mod" next to "not a mod").
        // Known crash 3 the same: why the picture output failed is not known, and its tips name add-ons as one thing to try.
        snprintf(others, sizeof others, " Also in the call stack: %s, which %s not part of the game or Windows (a mod, script extender, "
                 "overlay or other add-on). %s named here, not blamed: see the known crash below.", g_crOthers,
                 strchr(g_crOthers, ',') ? "are" : "is", strchr(g_crOthers, ',') ? "They are" : "It is");
    // A crash INSIDE W3PtSlotFix.asi (3.5.0; Onno, 5 Dec 2026: "yes, add it"). A player's second report had the guard on
    // and W3PtSlotFix.asi renamed 00_W3PtSlotFix.asi; it crashed at 00_W3PtSlotFix.asi+0x1418 reading object + slot *
    // 0x1C0 with a slot of 1,051,837,434: most likely the guard's game bug, read by W3PtSlotFix.asi in the caller before
    // functions A/B (where the guard works) were reached. Matched on the first call-stack entry, any name prefix.
    else if (g_crOthers[0] && code == EXCEPTION_ACCESS_VIOLATION && crash_in_ptslot())
        snprintf(others, sizeof others, " Also in the call stack: %s, which %s not part of the game or Windows (a mod, script extender, "
                 "overlay or other add-on). The crash happened inside W3PtSlotFix.asi itself. That file fixes a different path tracing "
                 "bug (a violet glow on some clothing), but it checks the game's data on the way into the game function that "
                 "W3CrashFix's game bug guard protects. This crash probably comes from the guard's game bug: W3PtSlotFix.asi read "
                 "the broken data before the guard could skip it. Try without W3PtSlotFix.asi (you lose its violet glow fix while you "
                 "test), with W3CrashFix's game bug guard on (GameBugGuard=1, the default).",
                 g_crOthers, strchr(g_crOthers, ',') ? "are" : "is");
    else if (g_crOthers[0])
        snprintf(others, sizeof others, " Also in the call stack: %s, which %s not part of the game or Windows (a mod, script extender, "
                 "overlay or other add-on). This crash is most likely caused by another mod or add-on, not by the game itself: "
                 "the place to ask is the author of %s.", g_crOthers, strchr(g_crOthers, ',') ? "are" : "is",
                 strchr(g_crOthers, ',') ? "those files" : "that file");
    else if (!g_crOurs && strncmp(g_gpuState, "REMOVED", 7) && (ki < 0 || ki == 0 || ki == 4) && (g_modsFound > 0 || nOtherFiles > 1 || g_managedFiles))
        snprintf(others, sizeof others, " This game runs %d in-game mod(s) and %d other DLL or ASI file(s)%s, so another mod or add-on is a likely "
                 "cause. W3CrashFix cannot tell which one. Does the crash also happen without them? If not, the authors of those mods are the ones to ask.%s",
                 g_modsFound, nOtherFiles,
                 g_managedFiles ? " that W3CrashFix can see, and probably more from a mod manager's own folder" : "",
                 // 3.7.0: how to find it. Only with two or more in-game mods: there is nothing to halve otherwise.
                 g_modsFound < 2 && !g_managedFiles ? "" : " To find out which one: switch off half of your mods and play. If the crash stays away, the cause "
                 "is probably in the half you switched off. Repeat with that half.");
    // A crash inside the graphics driver's file (3.5.0, see g_crDriver). Where it crashed is certain, why is not: a driver
    // also crashes on bad data from the game or a mod, so this names no culprit. It stands next to the sentences above and
    // does not change whether the crash counts as unknown. Not with a known crash, which has its own explanation.
    drv[0] = 0;
    if (g_crDriver[0] && ki < 0)
        snprintf(drv, sizeof drv, " The crash happened inside the graphics driver (%s), not in the game's own code. The cause can be the "
                 "driver itself, or something the game or a mod asked it to do. What may help: update the graphics driver, or, if the "
                 "crashes began after a driver update, go back to the version before it. Remove any overclock or undervolt of the graphics card.", g_crDriver);
    int stackKnown = ep->ContextRecord && strcmp(g_crStack, "not available");
    // Stack overflow: what it is, in plain words. Which functions did it is in the call stack; why they did is not known.
    const char *so = code != EXCEPTION_STACK_OVERFLOW ? "" :
        " This was a stack overflow: a part of the game ran out of the memory it uses to keep track of which function called which. "
        "That usually happens when functions keep calling each other without end. It has nothing to do with how much memory the PC has.";
    // One request larger than the whole stack: then it is certain that it was not functions calling each other.
    static char soBig[640];
    unsigned long long soTotal = 0, soAsked = code == EXCEPTION_STACK_OVERFLOW && ep->ContextRecord ? so_big_request(ep->ContextRecord, &soTotal) : 0;
    if (soAsked) {
        snprintf(soBig, sizeof soBig, " This was a stack overflow: one function asked for %llu KB (%llu MB) of stack memory at once, while this part of the "
                 "game has %llu KB (%llu MB) of it in total. That can never fit, so the amount was probably wrong, for example because it came from damaged "
                 "data. It has nothing to do with how much memory the PC has. If it happens while a save is loading, try another save. "
                 "It can also help to let Steam, GOG or Epic check the game's files.",
                 soAsked >> 10, soAsked >> 20, soTotal >> 10, soTotal >> 20);
        so = soBig;
    }
    snprintf(verdictBuf, sizeof verdictBuf, "%s%s%s%s%s",
             g_crOurs ? "W3CrashFix's own code is in the call stack of this crash, so it may be involved: please send this crash log."
             : stackKnown ? "There is no sign that W3CrashFix caused it: its own code is not at the crash address or in the call stack. "
                            "W3CrashFix only noticed the crash and saved this report."
             : "W3CrashFix only noticed the crash and saved this report.",
             so, others, drv,
             g_oldGame ? " This game is older than patch 5.02. That patch fixes a crash in the game itself (the descriptor heap leak), "
                         "so please update the game first: we only look at crash reports from game version 5.02 or newer. "
                         "This report is still yours to use; only sending it to us is of no use: it is deleted without being analysed." : "");
    const char *verdict = verdictBuf;
    // Unknown crash (3.1.0; Onno, 29 Nov 2026: "we need to encourage users to upload their log and dump if they get a
    // crash we don't know"): not the known GPU crash, no sign of our own code, no other mod or add-on in the call
    // stack, and a game of patch 5.02 or newer (older games' reports are not looked at). The verdict above stays as it
    // is; this only adds a request for the log, and for the dump when there is one. With crash dumps off, the next
    // game start offers to switch them on (see "ask about crash dumps" below); the crash path itself shows no window.
    // The marker UnknownCrashPending=1 in W3CrashFix.ini carries this across the restart: the ini is the mod's one
    // settings file, it survives the restart, and one small key write here is cheap. (Drafted by Qwen, reviewed and
    // corrected by Claude: appended instead of replacing the verdict, old games left out.)
    // Not on a modded game either (same test as the "another mod is a likely cause" sentence above): in-game mods never
    // show up in the call stack, so without this a crash on a game with 80 mods counted as unknown (a player's report,
    // 29 Nov 2026). Mod-related crashes are noted, not chased; a clean game is where an unknown crash matters.
    int unknown = ki < 0 && !g_crOurs && g_crOthers[0] == 0 && !g_oldGame && !(g_modsFound > 0 || nOtherFiles > 1 || g_managedFiles);
    int dumpOn = g_dumpWanted;
#ifdef W3_CRASHTEST
    // Test hook (Onno, 30 Nov 2026: "is there a button to simulate an unknown crash?"): with UnknownCrashTest=1 in
    // W3CrashFix.ini, a crash from a test key counts as unknown even on a modded game, and crash dumps count as off
    // for this decision, so the whole path (report text, marker, offer at the next start) can be seen in a real game.
    // The other-mods sentence above still stands in the verdict; that is expected in this test.
    if (g_unknownTest && g_testCrash) {
        unknown = 1; dumpOn = 0;
        logf("TEST: UnknownCrashTest=1 - this test-key crash is treated as an unknown crash, with crash dumps taken as off");
    }
#endif
    if (unknown) {
        size_t n = strlen(verdictBuf);
        if (dumpOn)
            snprintf(verdictBuf + n, sizeof verdictBuf - n, " This crash is one we do not know yet. Please send the crash log, and the crash "
                     "dump saved with it (W3CrashFix.crash.dmp), with the Send button on the report page: they help to find out what happened.");
        else {
            snprintf(verdictBuf + n, sizeof verdictBuf - n, " This crash is one we do not know yet. Please send the crash log with the Send "
                     "button on the report page: it helps to find out what happened. The next time you start the game, W3CrashFix "
                     "will offer to switch on crash dumps, so that if this crash happens again, it comes with more to look at.");
            if (ini_set(L"UnknownCrashPending", "1")) logf("crash dumps: unknown crash - the next game start will offer to switch on CrashDump");
            else logf("crash dumps: unknown crash, but W3CrashFix.ini could not be written (error %lu); no offer at the next start", GetLastError());
        }
    }
    // Add-on hint (3.1.0): each file in the call stack is checked against the add_on_hints table, by file name
    // (case-insensitive) and exact version. g_crFiles holds those files as "name version" pairs (built by fmt_stack),
    // e.g. "witcher3.exe 1.0.0, tw3se.dll 1.4.4.0". A match appends a concrete sentence to the verdict: the generic
    // sentence above already says "the place to ask is the author of that file"; this adds that this exact version is
    // the one seen in several reports on game 5.02, so the player can check for a newer one. Appended, never
    // replacing. A version not in the table (e.g. tw3se 1.4.5) gets no hint, so the hint never reaches a player who
    // already updated.
    {
        int hintAdded = 0;
        for (size_t h = 0; h < sizeof add_on_hints / sizeof add_on_hints[0] && !hintAdded; h++) {
            const char *p = g_crFiles;
            while (p && *p && !hintAdded) {
                const char *comma = strchr(p, ',');
                char entry[256];
                int n = comma ? (int)(comma - p) : (int)strlen(p);
                if (n >= (int)sizeof entry) n = (int)sizeof entry - 1;
                memcpy(entry, p, n); entry[n] = 0;
                // entry is "name version" (or "name (no version)"); name is up to the first space, version the rest
                const char *sp = strchr(entry, ' ');
                if (sp
                    && (int)(sp - entry) == (int)strlen(add_on_hints[h].file)
                    && _strnicmp(entry, add_on_hints[h].file, strlen(add_on_hints[h].file)) == 0
                    && strcmp(sp + 1, add_on_hints[h].ver) == 0) {
                    size_t len = strlen(verdictBuf);
                    snprintf(verdictBuf + len, sizeof verdictBuf - len, " %s", add_on_hints[h].hint);
                    logf("[CRASH] add-on hint matched: %s %s", add_on_hints[h].file, add_on_hints[h].ver);
                    hintAdded = 1;
                }
                if (!comma) break;
                p = comma + 1;
                while (*p == ' ') p++;
            }
        }
    }
    // Known crashes (since 2.0.0; Onno, 19 Nov 2026): a crash that several players' reports share, with what is known
    // and what may help, shown on the report page (a block of its own below the summary) and in the summary.
    // Since 3.0.0 the list holds one entry, the graphics card dropping out. It is recognised by what happened, not by
    // an address (Onno, 26 Nov 2026: "agreed on all"), so it works on every game version: the game stopped itself with
    // a breakpoint and the graphics device is gone. It is explained, not investigated: no request to switch anything
    // on or to send more. The address-based entries of 2.x (5.0.16 addresses) are gone with the 5.0.16 support.
    static const struct { const char *what; const char *tips[4]; } known_crashes[] = {
        { "The graphics card dropped out, and the game stopped itself with \"Gpu Crash for unknown reasons\". "
          "That is a matter of the graphics driver or the hardware, on games with and without mods. A mod cannot prevent it.",
          { "Update the graphics driver.", "Remove any overclock or undervolt of the graphics card.",
            "On a card with 8 GB of memory or less, lower texture quality and ray tracing.",
            // Onno, 26 Nov 2026: "is there a way for them to see that report natively" - Windows' own record of the drop-out
            "Windows keeps its own record of such a drop-out: press Win+R, run \"perfmon /rel\" and look for a \"Hardware error\" at the time of the crash." } },
        // 3.2.0 (Onno, 3 Dec 2026: "known crash and guard"): the game bug of the game bug guard (see there). Seen
        // on a game with 4 mods and on one with 35, with the same call chain, so it is not put down to mods. Its second
        // tip depends on what the guard was doing (kTips below); this one is for GameBugGuard=0.
        { "The game read far outside one of its own tables. Two of its functions count slots from 1 and take -1 as "
          "\"no slot\", but sometimes, right after loading, they are handed slot 0 or a slot number far too large. That is a bug in the game itself: "
          "it has been seen on games with few mods and with many, and no mod is known to cause it.",
          { "Load your last save again.",
            "Turn the guard on with GameBugGuard=1 in W3CrashFix.ini (the default): W3CrashFix then makes the game skip this read the way it skips \"no slot\", and writes a line in its log each time it does.",
            "Please send this crash log with the Send button: it shows whether the guard was on." } },
        // 3.4.0 (Onno, 4 Dec 2026: "Yes, add it"): the processor error, see cpuOdd above. Explained, with what
        // may help; the log is asked for to see how often it happens.
        { "The processor reported an error that the game's code at the crash address cannot cause: Windows says the "
          "processor tried to run code at another address than the one it was at. Players' crash reports showed this on several PCs, on "
          "games with and without mods, in a part of the game that does heavy calculations every frame. It points to the "
          "processor (an overclock, an undervolt, memory settings or heat) or to a program outside the game, not to a mod.",
          { "Remove any overclock or undervolt of the processor, and try once with the memory at its standard speed (XMP or EXPO off).",
            "Update the BIOS of the motherboard.",
            "Check the processor's temperature while playing.",
            "Please send this crash log with the Send button: it helps to see how often this happens." } },
        // Known crash 3 (Onno, 8 Dec 2026), see scBad above. What failed is known, why is not, and the text says so.
        { "The game could not create its picture output (the \"swap chain\", which brings the game's picture to its window), so it "
          "stopped itself. The game calls this a GPU crash, but W3CrashFix saw no sign that the graphics card dropped out. What failed is known, "
          "why it failed is not: it can be the graphics driver, or another program or add-on that works on the game's picture.",
          { "Restart the PC and start the game again.",
            "Update the graphics driver, or, if this began after a driver update, go back to the version before it.",
            "Try once without overlays, recording programs and add-ons such as ReShade.",
            "Please send this crash log with the Send button: its \"Picture output\" line can show the error code." } },
        // Known crash 4 (16 Dec 2026): +0x1FA9A95, task 34; the item lookup guard is the answer. Tested in the game: the
        // figure is Geralt's in the inventory. Its first tip depends on the guard (kTips below); this one is for it off.
        { "The game crashed while it built Geralt's figure for the inventory screen. It looked up one of the items he wears, did not find "
          "that item in its own list, and went on without checking. That is a bug in the game's own code. What puts the unknown item "
          "there is not known: a mod that adds or changes items is possible, but the game should not crash on it.",
          { "Turn on W3CrashFix's item lookup guard with GameBugGuard=1 in W3CrashFix.ini (the default): the game then leaves that one item out of the figure instead of crashing, and W3CrashFix writes a line in its log each time.",
            "Load your last save again.",
            "If you use mods that add or change items, try once without them.",
            "Please send this crash log with the Send button: it helps to find out what puts the unknown item there." } },
        // Known crash 5 (16 Dec 2026): +0x26D1B2A, studied in the game's code with a player's crash dump. No guard: there
        // is no safe way past it, and the text says so.
        { "The game crashed while it restored the saved state of a place, for example when you arrive after a fast travel. It read a value "
          "that was stored in a form its save reader cannot handle, and went on without checking. That is a bug in the game itself: it has "
          "been seen on games without mods. W3CrashFix cannot guard against it, because passing over that value would leave the rest of "
          "the loading out of step.",
          { "Load your last save again.",
            "If it happens every time at the same place, try an older save.",
            "Please send this crash log with the Send button: it helps to see when and where this happens." } },
        // Known crash 6 (3.9.0): the save text guard is the answer; its first tip depends on the guard (kTips below).
        { "The game crashed while it loaded a save. A save holds a list of the mods that were installed, and one name in this save's list has "
          "an impossible length, so the game asked for more working memory than it can ever have. That is a bug in the game itself: it "
          "has been seen on games with and without mods.",
          { "Turn on W3CrashFix's save text guard with GameBugGuard=1 in W3CrashFix.ini (the default): the game then reads that one name as empty and can go on loading.",
            "Load an older save, or another one.",
            "Please send this crash log with the Send button: it shows whether the guard was on." } },
        // Known crash 7 (3.9.0): the frame guard is the answer.
        { "The game crashed at the end of drawing a frame. One part of the game had already cleaned up that frame when another part still wanted "
          "to mark it as finished, and it didn't check. That is a bug in the game itself: it has been seen on games with and without mods.",
          { "Turn on W3CrashFix's frame guard with GameBugGuard=1 in W3CrashFix.ini (the default): the game then passes over that one step, which was already done.",
            "Please send this crash log with the Send button: it shows whether the guard was on." } },
        // Known crash 8 (3.9.0): no AVX.
        { "The game uses AVX instructions, and this PC can't run them, so the game stopped at the first one. Either the processor has no AVX, or "
          "AVX is switched off in Windows or the BIOS. No mod causes this, and W3CrashFix can't work around it.",
          { "Look up your processor on its maker's website: the specifications say whether it has AVX. Its name is in the crash log, in the line \"Processor\".",
            "If it has AVX: check in the BIOS that AVX is not switched off, and update the BIOS.",
            "AVX can also be switched off in Windows, with the boot setting \"xsavedisable\". If you or a program changed that, change it back and restart the PC.",
            "If it has no AVX, this version of the game can't run on it." } },
    };
    // Known crash 1's second tip by what the guard was doing (3.4.0, pre-release check of 5 Dec 2026: the fixed
    // "Keep GameBugGuard=1 ... W3CrashFix then makes the game skip this read" was wrong when the guard was on, when
    // another mod had changed the same function, and on a version found by the code search, where the slot limit is off).
    const char *kTips[4] = { 0 };
    if (ki >= 0) for (int t = 0; t < 4; t++) kTips[t] = known_crashes[ki].tips[t];
    if (ki == 1) {
        if (g_sgChanged[0] || g_sgHookedFirst)
            kTips[1] = "Another mod or add-on changed the same game function as W3CrashFix's game bug guard, so the guard could not do its work. Try with only one of the two.";
        else if (!strncmp(g_sgState, "on (found by the code search", 28))
            kTips[1] = "W3CrashFix's game bug guard was on. On this game version it only skips slot 0, so a slot number far too large still gets through.";
        else if (!strncmp(g_sgState, "on", 2))
            kTips[1] = "W3CrashFix's game bug guard was on, but this time the game was handed a slot number the guard does not recognise as wrong.";
        else if (strncmp(g_sgState, "off (GameBugGuard=0)", 20))
            kTips[1] = "W3CrashFix's game bug guard was not working in this session: the \"game bug guard\" lines in the log say why.";
    }
    if (ki == 4 && g_il)                                 // the guard was on, so the game got there another way
        kTips[0] = "W3CrashFix's item lookup guard was on, but this crash reached the same game function by another way, which the guard does not watch.";
    else if (ki == 4 && strncmp(g_ilState, "off (GameBugGuard=0)", 20))
        kTips[0] = "W3CrashFix's item lookup guard was not working in this session: the \"item lookup guard\" lines in the log say why.";
    if (ki == 6 || ki == 7) {
        const XGuard *g = ki == 6 ? &g_sv : rva == FR_FAULT1 ? &g_f1 : &g_fr;
        if (g->d && !g->changed)
            kTips[0] = ki == 6 ? "W3CrashFix's save text guard was on, but this crash reached the same place in a way the guard does not recognise."
                               : "W3CrashFix's frame guard was on, but this crash reached the same place in a way the guard does not recognise.";
        else if (strncmp(g->state, "off (GameBugGuard=0)", 20))
            kTips[0] = ki == 6 ? "W3CrashFix's save text guard was not working in this session: the \"save text guard\" lines in the log say why."
                               : "W3CrashFix's frame guard was not working in this session: the \"frame guard\" lines in the log say why.";
    }
    // Known crash 0 with INVALID_CALL or ACCESS_DENIED (3.7.0; Havoc, 12 Dec 2026: "Yes, correct it"): Windows then says that a
    // request to the graphics card was not allowed, so "a matter of the driver or the hardware, a mod cannot prevent it"
    // would contradict the GPU state line. Who sent the request is not known, and the text says so.
    const char *kWhat = ki >= 0 ? known_crashes[ki].what : "";
    if (ki == 0 && (!strncmp(g_gpuState, "REMOVED, reason 0x887A0001", 26) || !strncmp(g_gpuState, "REMOVED, reason 0x887A002B", 26))) {
        kWhat = "The graphics card dropped out, and the game stopped itself with \"Gpu Crash for unknown reasons\". "
                "The reason Windows gave is that a request to the graphics card was not allowed. The game itself, a mod or an add-on can have "
                "sent that request: W3CrashFix cannot tell which.";
        int t = 0;
        kTips[t++] = "Play once without mods and without add-ons such as ReShade, overlays and recording programs. If the crash stays away, one of them is the likely cause.";
        if (g_modsFound > 1 || g_managedFiles)
            kTips[t++] = "To find out which mod: switch off half of your mods and play. If the crash stays away, the cause is probably in the half you switched off. Repeat with that half.";
        kTips[t++] = "Update the graphics driver.";
        while (t < 4) kTips[t++] = NULL;
    }
    // Known crash 2, the read/write form (task 31, a player's log, 12 Dec 2026): Windows says the processor READ or WROTE an
    // address (0x1 in that report) that the instruction at the crash address cannot touch, so the table text above
    // ("tried to run code at another address") is not what was reported here. Same known crash, same verdict, same
    // tips: only the "what Windows said" sentence is true in one form or the other, so it is swapped here. The old
    // form's table text is left unchanged.
    if (ki == 2 && cpuForm == 2) {
        kWhat = (er->ExceptionInformation[0] == 1)
              ? "The processor reported an error that the game's code at the crash address cannot cause: Windows says the "
                "processor tried to write to an address the instruction at the crash address cannot touch (that instruction "
                "uses no memory, or a different address). It points to the processor (an overclock, an undervolt, memory settings or heat) or "
                "to a program outside the game, not to a mod."
              : "The processor reported an error that the game's code at the crash address cannot cause: Windows says the "
                "processor tried to read from an address the instruction at the crash address cannot touch (that instruction "
                "uses no memory, or a different address). It points to the processor (an overclock, an undervolt, memory settings or heat) or "
                "to a program outside the game, not to a mod.";
    }
    const char *gpuTip = ki != 0 ? NULL
        : g_dredOn ? "The \"GPU state\" line of the crash log says why Windows stopped the graphics card and which work it had not finished."
        : "The \"GPU state\" line of the crash log says why Windows stopped the graphics card.";
    // Known crash 2 and the processor error retry (3.5.0; Onno, 5 Dec 2026: "add the tip to the report page too"):
    // the report names the experimental setting, off by default, with its risk in the same sentence; it never asks
    // to switch it on. With the retry on, it says how often it stepped in before this crash.
    // The retry is for the "executing" form (cpuForm == 1) only (task 31): crash_notice retries that form alone, and
    // nobody knows whether letting the game carry on after the read/write form is safe. So the tip is not shown for it.
    static char retryTip[400];
    retryTip[0] = 0;
    if (ki == 2 && cpuForm == 1) {
        LONG rn = g_cpuRetries; if (rn > W3CF_CPU_RETRY_MAX) rn = W3CF_CPU_RETRY_MAX;
        if (!g_cpuRetry)
            snprintf(retryTip, sizeof retryTip, "Experimental, off by default: with CpuErrorRetry=1 in W3CrashFix.ini, W3CrashFix lets the game carry on after this "
                     "error instead of crashing, at most %d times per game session. It does not remove the cause and it has a risk: read the note above "
                     "that setting first.", W3CF_CPU_RETRY_MAX);
        else
            snprintf(retryTip, sizeof retryTip, "The experimental retry was on (CpuErrorRetry=1 in W3CrashFix.ini): it let the game carry on %ld time(s) "
                     "this session before this crash. The cause is still there.", (long)rn);
    }
    // Crashes in different places (3.9.0; Onno, 24 Dec 2026, about a player whose game crashes somewhere else each time: "maybe we
    // should help [them] a bit"). A bug in the game usually crashes in the same place; a PC that isn't fully stable crashes
    // anywhere. W3CrashFix.ini remembers where the last crashes were (LastCrashes: the game's build, then at most six addresses),
    // only for a game without other mods, only inside the game's own code, and not for crashes that are explained in another way.
    static char placesHint[640];
    placesHint[0] = 0;
    int places = (ki < 0 || ki == 2) && rva >= 0 && (ULONG_PTR)rva < imgSize && !g_crOurs && !g_crOthers[0] && !g_oldGame
              && g_modsFound == 0 && nOtherFiles <= 1 && !g_managedFiles;
#ifdef W3_CRASHTEST
    if (g_testCrash) places = 0;
#endif
    if (places) {
        char old[128], now[128], me[20], build[12]; int n, cnt = 1;
        snprintf(build, sizeof build, "%08lX", (unsigned long)((IMAGE_NT_HEADERS64 *)(g_base + ((IMAGE_DOS_HEADER *)g_base)->e_lfanew))->FileHeader.TimeDateStamp);
        snprintf(me, sizeof me, "%llX", (unsigned long long)rva);
        n = snprintf(now, sizeof now, "%s,%s", build, me);
        ini_get(L"LastCrashes", old, sizeof old);
        if (!strncmp(old, build, 8) && old[8] == ',')    // another build of the game has other addresses: start again
            for (char *p = strtok(old + 9, ","); p && cnt < 6 && n < (int)sizeof now - 20; p = strtok(NULL, ","))
                if (strcmp(p, me)) { n += snprintf(now + n, sizeof now - n, ",%s", p); cnt++; }
        ini_set(L"LastCrashes", now);
        if (cnt >= 3) {
            snprintf(placesHint, sizeof placesHint, "The last crashes of this game were in %d different places, without other mods. A bug in the game usually "
                     "crashes in the same place, so this PC is probably not fully stable. We can't fix that from our side. What may help: remove any overclock or undervolt "
                     "of the processor, the memory and the graphics card; try once with XMP or EXPO off; test the memory, for example with MemTest86; "
                     "and check the temperatures while playing.", cnt);
            logf("[CRASH] different places: %s", placesHint);
        }
    }
    static char knownLine[1536];
    knownLine[0] = 0;
    if (ki >= 0) {
        int n = snprintf(knownLine, sizeof knownLine, "Known crash: %s%s", kWhat, kTips[0] ? " Things that may help:" : "");
        for (int t = 0; t < 4 && kTips[t] && n < (int)sizeof knownLine - 160; t++)
            n += snprintf(knownLine + n, sizeof knownLine - n, " %s", kTips[t]);
        if (gpuTip && n < (int)sizeof knownLine - 160) n += snprintf(knownLine + n, sizeof knownLine - n, " %s", gpuTip);
        if (retryTip[0] && n < (int)sizeof knownLine - 420) n += snprintf(knownLine + n, sizeof knownLine - n, " %s", retryTip);
        snprintf(knownLine + n, sizeof knownLine - n, "\r\n");
        logf("[CRASH] %.*s", n, knownLine);
    }
    const char *test = "";
#ifdef W3_CRASHTEST
    if (g_testCrash) test = "Note: this crash was triggered on purpose with a test key of this TEST BUILD.\r\n";
#endif
    // The summary has to be useful on its own: many reports arrive without the log file attached.
    char mem[256]; vram(mem, sizeof mem);
    // Creations that failed with the card already gone look like a cause in the summary, but come after it (3.7.0).
    char gone[128] = "";
    if (g_failedGone) snprintf(gone, sizeof gone, " (%lld after the graphics card dropped out: these can be a result of the drop-out)", g_failedGone);
    // The summary is written in three parts: the lines above the mods, the mods list (which can be long, see
    // g_modNames), and the lines below it.
    char head[448], mods[96], managed[200] = "";
    // Date and time of the crash (Onno, 18 Nov 2026). The log lines only carry the time of day, so without this an old
    // crash log could not be told from a new one (a player sent the same log twice; a later crash the mod did not catch
    // leaves the old file in place). The report page uses the same moment for its "older crash" notice.
    static const char *const mon[12] = { "Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec" };
    SYSTEMTIME ct; GetLocalTime(&ct);
    char when[48];
    snprintf(when, sizeof when, "%d %s %04d, %02d:%02d", ct.wDay, mon[(ct.wMonth >= 1 && ct.wMonth <= 12) ? ct.wMonth - 1 : 0], ct.wYear, ct.wHour, ct.wMinute);
    FILETIME cft; GetSystemTimeAsFileTime(&cft);
    unsigned long long crashMs = ((((unsigned long long)cft.dwHighDateTime << 32) | cft.dwLowDateTime) - 116444736000000000ULL) / 10000ULL;
    snprintf(head, sizeof head, "W3CrashFix crash report\r\nCrashed at: %s (this PC's time)\r\nMod: %s (%s)\r\nReport id: %s\r\n",
             when, "W3CrashFix " W3CF_VERSION, g_flavor, g_reportId);
    if (g_modsFound) snprintf(mods, sizeof mods, "In-game mods (%d): ", g_modsFound); else lstrcpyA(mods, g_managedFiles ? "In-game mods in the game folder: " : "In-game mods: ");
    if (g_managedFiles) snprintf(managed, sizeof managed, "Mod manager: %d file(s) loaded from a \"mods\" folder outside the game folder, so the list of in-game mods may not be complete\r\n", g_managedFiles);
    snprintf(g_crSum, sizeof g_crSum,
             "Game: %s\r\n"
             "Crash: exception 0x%08lX (%s%s) at %s\r\n"
             "Registers: %s\r\n"
             "Call stack: %s\r\n"
             "Files in the call stack: %s\r\n"
             "Session length: %lu min\r\n"
             "Before the crash: %s\r\n"
             "Processor: %s%s\r\n"
             "Graphics card: %s\r\n"
             "GPU state: %s\r\n"
             "Picture output: %s\r\n"
             "Game settings: %s\r\n"
             "Other DLL and ASI files: %s\r\n"
             "%s"
             "Descriptor heaps: %lld live + %lld sampler (peak %lld + %lld), %lld failed creations%s\r\n"
             "Memory: %s\r\n"
             "Verdict: %s\r\n%s%s%s%s",
             g_oldGame ? "older than patch 5.02 (please update the game)" : "patch 5.02 or newer",
             (unsigned long)code, exc_name(code), detail, at, g_crRegs, g_crStack, g_crFiles,
             (unsigned long)((GetTickCount() - g_t0) / 60000), evs, g_cpuName, g_avx ? "" : " (no AVX, or AVX switched off)", g_adapterName, g_gpuState, scState, g_gameSettings, g_otherFiles, managed,
             g_live[0][1], g_live[1][1], g_peakSv[0], g_peakSv[1], g_failed, gone,
             mem, verdict, knownLine, placesHint, placesHint[0] ? "\r\n" : "", test);

    // W3CrashFix.crash.log = the summary + this session's whole log. Only a newer crash overwrites it. It gets a
    // folder of its own next to the mod, holding nothing else: the report page's Send button copies the path of
    // that folder, so the player pastes it into the upload page's file window and picks the crash log there,
    // with nothing to scroll to and nothing to mix up with the activity log.
    wchar_t path[MAX_PATH], src[MAX_PATH];
    lstrcpyW(path, g_dir); lstrcatW(path, W3CF_REPORT_DIR_W);
    CreateDirectoryW(path, NULL);                                   // fine if it is there already
    lstrcpyW(src, g_dir); lstrcatW(src, L"W3CrashFix.crash.log");
    DeleteFileW(src);                                               // a crash log of an earlier version, in the old place
    HANDLE f = create_in_dir(W3CF_REPORT_DIR_W L"\\W3CrashFix.crash.log", path);
    if (f != INVALID_HANDLE_VALUE) {
        put(f, head); put(f, mods); put(f, g_modNames);
        if (g_modsLeftOut) { char more[96]; snprintf(more, sizeof more, ", and %d more (too many to list)", g_modsLeftOut); put(f, more); }
        put(f, "\r\n"); put(f, g_crSum); put(f, "\r\n---------------- full log of the crashed session ----------------\r\n");
        // This session's log (task 31): a second game start renames this file, so the NAME points at the other
        // game's log while a HANDLE still points at THIS game's file - so read through the handle, not a name.
        // Each read carries its own offset (OVERLAPPED), so a line another thread appends in the meantime cannot
        // yank the copy forward. (A positioned read on this synchronous handle DOES update g_log's file pointer -
        // the ReadFile docs: "the system updates the OVERLAPPED offset and the file pointer before ReadFile returns" -
        // but that is harmless: the handle is FILE_APPEND_DATA, so every write goes to the END of the file no matter
        // where the pointer is, and a seek back is unnecessary.)
        // Fallback: if the handle is not usable (missing, or the first read through it fails and copies nothing),
        // open the file by name - the only lead left.
        SIZE_T total = 0;
        if (g_log != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER off; off.QuadPart = 0;
            for (;;) {
                OVERLAPPED ov; memset(&ov, 0, sizeof ov);
                ov.Offset = (DWORD)off.QuadPart; ov.OffsetHigh = (DWORD)(off.QuadPart >> 32);
                DWORD got = 0;
                if (!ReadFile(g_log, g_crBuf, sizeof g_crBuf, &got, &ov) || !got) break;
                DWORD w; WriteFile(f, g_crBuf, got, &w, NULL);
                total += got;
                off.QuadPart += got;
            }
        }
        if (!total) {
            lstrcpyW(src, g_dir); lstrcatW(src, L"W3CrashFix.activity.log");
            HANDLE in = CreateFileW(src, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
            if (in != INVALID_HANDLE_VALUE) {
                DWORD got, w;
                while (ReadFile(in, g_crBuf, sizeof g_crBuf, &got, NULL) && got) WriteFile(f, g_crBuf, got, &w, NULL);
                CloseHandle(in);
            }
        }
        CloseHandle(f);
    }
    {   // CrashDump=1: the dump goes into the same folder, after the log (the log is the part that must be there)
        wchar_t dd[MAX_PATH]; lstrcpyW(dd, g_dir); lstrcatW(dd, W3CF_REPORT_DIR_W);
        crash_dump(ep, dd);
    }

    // W3CrashFix-report.html
    // One button: it opens the author's upload page in the user's browser, and it copies the path of the crash
    // log's own folder at the same time, so the user pastes it into the upload page's file window and picks the
    // crash log there. A page in a browser is not allowed to open Explorer itself; copying the folder's path is
    // what used to be done with a small folder window, which is gone now.
    char dir8[3 * MAX_PATH], dirEsc[4 * MAX_PATH];
    f = create_in_dir(L"W3CrashFix-report.html", path);
    if (f == INVALID_HANDLE_VALUE) { logf("crash report: could not write the report page (%lu)", GetLastError()); return; }
    WideCharToMultiByte(CP_UTF8, 0, g_dir, -1, dir8, sizeof dir8, NULL, NULL);
    html_esc(dir8, dirEsc, sizeof dirEsc);
    put(f, "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\"><title>W3CrashFix crash report</title><style>"
           // the text keeps to the left: it reads better in a column than across the whole window
           "body{font:16px/1.5 Segoe UI,Arial,sans-serif;width:min(860px,max(420px,60vw));margin:32px 0 32px 40px;padding:0 16px;box-sizing:border-box;background:#16181c;color:#e8e6e3}"
           "h1{font-size:26px;margin:0 0 4px}pre{background:#0d0e11;border:1px solid #333;border-radius:6px;padding:14px;white-space:pre-wrap;word-break:break-word}"
           "a{color:#8ab4f8}.b{display:inline-block;margin:6px 10px 6px 0;padding:10px 18px;border-radius:6px;border:0;background:#c8102e;color:#fff;font:inherit;font-weight:600;text-decoration:none;cursor:pointer}"
           ".g{background:#30363d;padding:6px 12px;font-weight:400}code{background:#0d0e11;padding:2px 5px;border-radius:4px}.s{color:#9aa0a6;font-size:14px}li{margin:4px 0}"
           ".o{background:#3a2a00;border:1px solid #b8860b;border-radius:6px;padding:10px 14px}"
           // Send button always in view (Onno, 20 Nov 2026: "the send button should always be visible. i had to scroll down"): its line sticks to the bottom of the window until the page is scrolled past it
           ".sb{position:sticky;bottom:0;margin:0;padding:10px 0;background:#16181c;border-top:1px solid #2c3036;z-index:1}"
           ".k{background:#10263a;border:1px solid #2f6da3;border-radius:6px;padding:10px 14px;margin:12px 0}.k ul{margin:6px 0}"
           // 3.1.0 (Onno, 30 Nov 2026, "are users encouraged enough to upload their logs and/or dumps when they encounter
           // an unknown crash"): an unknown crash gets a box of its own, like a known crash, but in its own colour - a soft
           // purple, not the known-crash blue and not alarming red.
           ".u{background:#2a1e3d;border:1px solid #7a5cb0;border-radius:6px;padding:10px 14px;margin:12px 0}"
           "</style></head><body><h1>The Witcher 3 crashed</h1>");
    // When the crash happened, and a notice if the page is opened again later (Onno, 18 Nov 2026): the page and the
    // crash log stay until the next crash the mod catches, so an old page must not look like a new crash.
    {
        char t[640], tEsc[800];
        snprintf(t, sizeof t, "%s (your PC's time)", when);
        html_esc(t, tEsc, sizeof tEsc);
        put(f, "<p class=\"s\" id=\"w\" data-t=\"");
        snprintf(t, sizeof t, "%llu", crashMs); put(f, t);
        put(f, "\">Crash of "); put(f, tEsc); put(f, ".</p>"
               "<p class=\"o\" id=\"o\" hidden><b>This page belongs to an older crash</b>, the one above. "
               "If the game crashed again since then and no new page opened, W3CrashFix did not catch that crash "
               "(for example the game froze instead of crashing). Its crash log is then not on your PC, and the file below "
               "is still the one from the older crash: if you sent it before, there is no need to send it again.</p>");
    }
    put(f, "<p>W3CrashFix noticed the crash and saved a report on your PC. <b>Nothing has been sent anywhere.</b> "
           "If you would like to help, you can send the crash log to the mod's author with the button below.</p>"
           "<p class=\"s\">This page is a file on your own PC, not a website: look at the address bar, it starts with <code>file:</code>. "
           "The mod itself never connects to the internet. Only your browser does, and only when you click the button.</p><pre id=\"s\">");
    // The page shows only the verdict (Onno, 17 Nov 2026: "the less clutter the better");
    // the full summary stays at the top of the crash log, which is what gets sent.
    {
        static char page[3200];                  // verdictBuf (3000) and the test line
        snprintf(page, sizeof page, "Verdict: %s\r\n%s", verdict, test);
        html_esc(page, g_crEsc, sizeof g_crEsc); put(f, g_crEsc);
    }
    if (ki >= 0) {   // a known crash: what is known and the tips, in a block of its own below the summary
        char e[1024];
        put(f, "</pre><div class=\"k\"><b>This crash is known.</b> ");
        html_esc(kWhat, e, sizeof e); put(f, e);
        if (kTips[0]) {
            put(f, "<br>Things that may help:<ul>");
            for (int t = 0; t < 4 && kTips[t]; t++) { put(f, "<li>"); html_esc(kTips[t], e, sizeof e); put(f, e); put(f, "</li>"); }
            put(f, "</ul>");
        } else put(f, "<br>");
        if (gpuTip) { html_esc(gpuTip, e, sizeof e); put(f, e); }
        if (retryTip[0]) { html_esc(retryTip, e, sizeof e); put(f, e); }
        put(f, "</div><pre hidden>");   // keeps the "</pre>" below balanced
    }
    if (placesHint[0]) {                                 // crashes in different places (see there)
        char e[1024]; html_esc(placesHint, e, sizeof e);
        put(f, "</pre><div class=\"k\"><b>Is this PC stable?</b> "); put(f, e); put(f, "</div><pre hidden>");
    }
    // Unknown crash (3.1.0; Onno, 30 Nov 2026: "are users encouraged enough to upload their logs and/or dumps when they
    // encounter an unknown crash?"). The crash we want most used to sit only as a sentence at the end of the grey
    // verdict; it gets a box of its own now, like a known crash, after the verdict and before "The file(s) to send".
    // The verdict sentence stays exactly as it is (it is also in the crash log's summary, which is what gets sent);
    // this box is added, not a replacement (drafted by Qwen). "new to us", not a promise of a fix.
    if (unknown) {
        put(f, "</pre><div class=\"u\"><b>This crash is new to us.</b> ");
        if (g_dumpDone)
            put(f, "Your crash log and the crash dump are the most useful things you can send. With them, we can look at what happened.</div><pre hidden>");
        else
            put(f, "Your crash log is the most useful thing you can send. With it, we can look at what happened.</div><pre hidden>");
    }
    // With a crash dump (CrashDump=1, since 2.0.0) both files are listed under the heading (Onno, 20 Nov 2026, looking at
    // the page: "we don't need the crashdump here?" - "yes"); the button still copies only the crash log's path (a file
    // window takes one pasted path). For an unknown crash the dump is listed as the part that helps most, not "optional"
    // (see the 3.1.0 note below the dmp line); any other crash keeps "optional".
    // On a game older than patch 5.02 the Send button stays (by design: uploading is still possible), but a box right
    // above the files says that it is of no use (Onno, 30 Nov 2026: "remind them that doing so is useless, their files
    // will be deleted without analysing them"). The verdict says it too; the box makes sure it is not missed.
    if (g_oldGame)
        // Onno, same night: "that doesn't mean the mod is useless on older versions" - so the box says first that the
        // report is still the player's to use, and only then that sending it does not help.
        put(f, "</pre><p class=\"o\"><b>This game is older than patch 5.02.</b> W3CrashFix works on it as on any version: this report and "
               "the crash log are yours to read and to share when you ask for help. Only sending them to us is of no use: crash logs and "
               "crash dumps from older game versions are deleted without being analysed. Updating the game is the best step.</p><pre hidden>");
    put(f, g_dumpDone ? "</pre><p><b>The files to send:</b><br><code>" : "</pre><p><b>The file to send:</b><br><code>");
    put(f, dirEsc);
    if (g_dumpDone) {
        put(f, W3CF_REPORT_DIR "\\W3CrashFix.crash.log</code><br><code>");
        put(f, dirEsc);
        // 3.1.0 (Onno, 30 Nov 2026): for an unknown crash the dump is not "optional" - it is the part that helps most,
        // and the page must say so. The privacy part stays word for word; any other crash keeps the old text exactly.
        // (Claude, review: a ?: between string literals does not compile - C only joins literals that stand next to
        // each other - so the sentence is written in three parts.)
        put(f, W3CF_REPORT_DIR "\\W3CrashFix.crash.dmp</code> <span class=\"s\">(");
        put(f, unknown ? "the crash dump, because you switched on CrashDump=1. It helps most for this crash, "
                       : "optional: the crash dump, because you switched on CrashDump=1. It helps to find the cause, ");
        put(f, "and it may contain bits of the game's memory, such as file paths with your Windows user name.)</span><br>"
               "<span class=\"s\">The folder stays on your PC until the game crashes again. To send both, paste the folder path in the upload page file window, "
               "press Enter, and pick both files.</span></p>");
    } else
        put(f, W3CF_REPORT_DIR "\\W3CrashFix.crash.log</code><br><span class=\"s\">The folder stays on your PC until the game crashes again. "
               "The button below copies the folder's path, so you can paste it in the upload page and pick the file there.</span></p>");
    put(f, "<p class=\"sb\"><a class=\"b\" target=\"_blank\" rel=\"noopener\" href=\"" W3CF_UPLOAD_URL "\" data-p=\"");
    put(f, dirEsc);
    // With a crash dump listed under "The files to send", the button says "files" too (noticed on Onno's screenshots of
    // 21 Nov 2026; Onno: "anything that needs a build must be written"). It copies the folder's path, so the player
    // pastes it and picks the file (or both files, with CrashDump=1) in the upload page.
    put(f, W3CF_REPORT_DIR "\" onclick=\"cp(this)\">");
    put(f, g_dumpDone ? "Send the crash files" : "Send the crash log");
    put(f, "</a> <span class=\"s\" id=\"c\"></span></p>"
           "<p><b>How it works</b></p><ol>"
           "<li>Click the button. A pCloud page opens, and the folder path is copied. If the page shows a cookie notice, answer it first; it can cover the buttons.</li>"
           "<li>On that page, click <b>Click Here to Add Files</b>. In the window that opens, press Ctrl+V and then Enter.</li>"
           "<li>Pick the file (with a crash dump: pick both files). Type any name you like. A made-up one is fine.</li>"
           "<li>Click Upload. When you see &quot;Files are uploaded!&quot;, you are done and can close that tab.</li></ol>"
           "<p class=\"s\">pCloud then offers you an account. You don't need one.</p>"
           // Onno, 20 Nov 2026: "inform the user that accidentally uploading a wrong file is not a big problem"
           "<p class=\"s\">Sent the wrong file by mistake? No problem: anything that isn't a W3CrashFix log or crash dump is deleted. You can just send the right file afterwards.</p>"
           "<p class=\"s\">Ctrl+V pasted nothing? <button class=\"b g\" data-p=\"");
    put(f, dirEsc);
    put(f, W3CF_REPORT_DIR "\" onclick=\"cp(this)\">Copy the folder's path</button> and paste it again into the &quot;File name&quot; box.</p>"
           // Onno, 19 Nov 2026: reports are always welcome, but a test on a clean game tells whether a mod plays a part
           "<p class=\"s\"><b>Every crash log is welcome, also without a test.</b> It helps even more if you also check whether the crash "
           "happens on a clean game: move your other mods (in-game mods, ASI and DLL mods, ReShade) out of the game folder for a while, "
           // 2.0.0 (Onno, 20 Nov 2026: "why would they need to put clean in if we can easily tell by the logs. we need this
           // to work with as little steps as possible for them"): no naming request; the log lists the mods itself
           "keep W3CrashFix, and play the same part again. If it still crashes, send that crash log too. Logs of both, with and "
           "without mods, from the same PC are especially helpful; the log shows by itself which mods were there.</p>"
           "<p>Thanks for sending your crash log. It shows which crashes players run into.</p>"
           "<p class=\"s\">What is sent: only the file you pick, and the name you type on the upload page. The file holds a summary "
           "and the mod's log of the crashed session: technical data, which can include the folder the game is installed in, "
           "the folder names of your in-game mods and the file names of other DLL and ASI mods in the game folder. "
           "Only the mod's author can see uploaded files. The &quot;Report id&quot; in the file is a random number made on your PC, so that several "
           "reports from the same machine/installation can be recognised. W3CrashFix puts nothing about you in it; remove the <code>ReportId</code> line from "
           "<code>W3CrashFix.ini</code> (next to the mod, in the game's <code>bin\\x64_dx12</code> folder) to get a new one.</p>"
           "<p class=\"s\">A report sent this way can't be answered. For questions, use the "
           "<a target=\"_blank\" rel=\"noopener\" href=\"https://www.nexusmods.com/witcher3/mods/15624?tab=posts\">posts on Nexus Mods</a> or the "
           "<a target=\"_blank\" rel=\"noopener\" href=\"https://github.com/Havoc104/W3CrashFix/issues\">issues on GitHub</a>.</p>"
           "<p class=\"s\">The game's own crash reporter may also appear. That one reports to the game's developers; this page is only about the W3CrashFix mod. You can use both.</p>"
           "<p class=\"s\">Don't want this page to open after a crash? Open <code>W3CrashFix.ini</code> (next to the mod, in the game's <code>bin\\x64_dx12</code> folder) with Notepad and "
           "change <code>OpenReportPage=1</code> to <code>OpenReportPage=0</code>. The crash log is still saved.</p>"
           "<p class=\"s\">Would you rather drag the file onto the upload page? Set <code>OpenLogFolder=1</code> in the same file: after a "
           "crash, a folder window with the crash log then opens too.</p>"
           // footnote: why the report is shown in the browser (the other ways that were considered, and why not those).
           // Never call it a "web page": it is a local file and not on the web.
           "<hr style=\"border:0;border-top:1px solid #333;margin:22px 0 10px\">"
           "<p class=\"s\"><b>Why use my browser?</b> It is on purpose. A window inside the crashed game could freeze, or hide behind "
           "the game. A separate helper program would put a second executable in your game folder. Asking at the next game start would "
           "come too late for anyone who had removed the mod by then. Your browser is a program that is working right after the crash, ");
    // The footnote names the page's own size (Onno, 17 Nov 2026). The size includes the number itself, so it is worked
    // out from what is written so far plus the rest of the page, a second time if the number's length changed it.
    static const char sizeHead[] = "and showing this file in it adds nothing to your game folder but the file itself (";
    static const char sizeTail[] = " KB), and the installer's Uninstall removes it.</p>"
           // the only script on the page: shows the "older crash" notice when the page is opened more than an hour after
           // the crash, and puts the folder's path on the clipboard when the Send button or the small button is clicked.
           // The Send link still opens the upload page as usual (nothing is stopped or redirected).
           "<script>(function(){var w=document.getElementById('w'),t=+w.getAttribute('data-t');"
           "if(t&&Date.now()-t>3600000){document.getElementById('o').hidden=false}})();"
           "function cp(b){var t=b.getAttribute('data-p'),a=document.createElement('textarea');"
           "a.value=t;document.body.appendChild(a);a.select();try{document.execCommand('copy')}catch(e){}document.body.removeChild(a);"
           "if(navigator.clipboard&&navigator.clipboard.writeText){navigator.clipboard.writeText(t).catch(function(){})}"
           "if(b.tagName=='A'){document.getElementById('c').textContent='The folder path is copied: paste it in the upload page file window, press Enter, and pick the file.'}"
           "else{b.textContent='Folder path copied'}}</script></body></html>";
    DWORD sofar = SetFilePointer(f, 0, NULL, FILE_CURRENT);          // bytes written up to here
    char kb[24] = "";
    for (int pass = 0; pass < 3; pass++) {                            // settles after one or two passes
        unsigned long total = sofar + (unsigned long)(sizeof sizeHead - 1 + strlen(kb) + sizeof sizeTail - 1);
        unsigned long tenths = (total * 10 + 512) / 1024;               // KB with one decimal, rounded
        char next[24]; snprintf(next, sizeof next, "%lu.%lu", tenths / 10, tenths % 10);
        if (!strcmp(next, kb)) break;
        lstrcpyA(kb, next);
    }
    put(f, sizeHead); put(f, kb); put(f, sizeTail);
    CloseHandle(f);

    if (!g_openPage) { logf("crash report: saved; the page was not opened because OpenReportPage=0 in W3CrashFix.ini"); if (!g_openFolder) return; }
    // The report page is opened on a thread of its own, and this thread waits for it for at most twelve seconds
    // (see the rules above find_report_page). If that thread should ever get stuck, the crash path still ends here
    // and the game's own crash reporter gets its turn.
    lstrcpyW(g_crPage, path);
    HANDLE wt = CreateThread(NULL, 0, report_windows, NULL, 0, NULL);
    if (!wt) { logf("crash report: saved, but the windows could not be opened (%lu)", GetLastError()); return; }
    if (WaitForSingleObject(wt, 12000) != WAIT_OBJECT_0) logf("crash report: opening the windows took longer than 12 seconds - not waited for any longer");
    CloseHandle(wt);
}
// Stack overflow (Onno, 9 Dec 2026: "Yes, write it"). Up to 3.5.0 such a crash left one line in the activity log and no
// report: the crashed thread has almost no stack left, and writing the report needs a lot of it. A player's game crashed
// this way 23 s after its start, and nothing showed which functions were involved. Now a thread made at game start
// (starting one needs stack too) sleeps until this happens, and writes the normal report while the crashed thread waits.
// Safety on the crash path:
//  - the crashed thread only fills in three variables, wakes the other one and waits; no text, no buffers.
//  - it waits for a limited time. It may hold a lock the report needs (a stack overflow inside a memory allocation, for
//    example); the report thread then gets stuck, and the game must still be able to end. A report takes at most about
//    34 s (graphics card 1.5 s, crash dump 20 s, windows 12 s), so after 40 s it is not waited for any longer.
static HANDLE g_soGo, g_soDone;
static volatile LONG g_soReady;
static EXCEPTION_POINTERS *volatile g_soEp;
// The crash address, written before anything that can get stuck. In the test with the heap locked by the crashed thread,
// the normal crash line never came: looking up the file's name (and the C runtime's printf on a new thread) can use the
// heap. So this line is put together by hand: only the address, compared with where witcher3.exe is.
static void so_first_line(void *address) {
    static const char hex[] = "0123456789ABCDEF", tail[] = " - the crash report is written by another thread\r\n";
    char b[160] = "stack overflow: at "; int n = 19;
    ULONG_PTR a = (ULONG_PTR)address, base = (ULONG_PTR)g_base;
    if (base && a >= base && a - base < ((IMAGE_NT_HEADERS64 *)(g_base + ((IMAGE_DOS_HEADER *)g_base)->e_lfanew))->OptionalHeader.SizeOfImage) {
        a -= base;
        for (const char *p = "witcher3.exe+"; *p; p++) b[n++] = *p;
    }
    b[n++] = '0'; b[n++] = 'x';
    int s = 60; while (s > 0 && !((a >> s) & 15)) s -= 4;
    for (; s >= 0; s -= 4) b[n++] = hex[(a >> s) & 15];
    for (const char *p = tail; *p; p++) b[n++] = *p;
    if (g_log != INVALID_HANDLE_VALUE) { DWORD w; WriteFile(g_log, b, (DWORD)n, &w, NULL); }
}
static DWORD WINAPI so_thread(LPVOID unused) {
    (void)unused;
    if (WaitForSingleObject(g_soGo, INFINITE) != WAIT_OBJECT_0) return 0;
    so_first_line(g_soEp->ExceptionRecord->ExceptionAddress);
    crash_report(g_soEp);
    SetEvent(g_soDone);
    return 0;
}
static void so_prepare(void) {
    g_soGo = CreateEventW(NULL, FALSE, FALSE, NULL); g_soDone = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE t = g_soGo && g_soDone ? CreateThread(NULL, 0, so_thread, NULL, 0, NULL) : NULL;
    if (!t) { logf("crash handler: the report thread for a stack overflow could not be started (%lu); such a crash will only leave a line in this log", GetLastError()); return; }
    CloseHandle(t);
    InterlockedExchange(&g_soReady, 1);
}
static __attribute__((noinline)) void so_hand_over(EXCEPTION_POINTERS *ep) {
    static const char late[] = "!!!! CRASH: the report of this stack overflow was not finished within 40 s - not waited for any longer\r\n";
    g_crTib = (NT_TIB *)NtCurrentTeb();
    g_crTid = GetCurrentThreadId();
    g_soEp = ep;
    SetEvent(g_soGo);
    if (WaitForSingleObject(g_soDone, 40000) != WAIT_OBJECT_0 && g_log != INVALID_HANDLE_VALUE) {
        DWORD w; WriteFile(g_log, late, sizeof late - 1, &w, NULL);   // not with logf, which needs more stack
    }
}
// Top-level filter: runs when nothing else handled the exception, i.e. the game is really crashing.
// First entry (g_crashed 0 -> 1): report, then hand over to the game's own crash reporter (if one was saved) once.
// A second entry (g_crashed already 1) is a re-entry through the chain - never a second report (g_crashed stops
// that). The old code ended every entry, re-entry included, in "return g_prevFilter(ep)", so a handler that saved
// ours and calls us back could go round in circles (in Onno's real game the crashes came through without that, but
// the structure allowed it). Round 3: the re-entry is recognised per-thread (g_inPrevThis, a __thread flag), not
// process-wide. Every hand-off sets THIS thread's flag to 1 before calling the game's handler and clears
// it to 0 after, so a re-entry knows not only that we are inside a call of the game's handler but that it is OUR
// own thread that is inside: a re-entry on that same thread comes from inside the hand-off (case a) and answers
// "I have nothing to add" (EXCEPTION_CONTINUE_SEARCH, the same as when no other handler was saved) without calling
// it again - that ends the chain. A re-entry on a different thread is a new crash of its own (cases b/c/d) and still
// gets the game's reporter's turn. Round 2's process-wide flag knew THAT some thread was inside, not WHICH, so it
// answered a different thread's crash (d) as (a), and could even be cleared by that thread before our own re-entry.
// The four ways to get here:
//   (a) the game's handler calls ours back after our hand-off -> this thread's flag is 1 (we are inside our own
//       hand-off): nothing to add, do not call the game's handler again (this is what ends the chain);
//   (b) our own report crashed, same thread, before the hand-off -> this thread's flag is 0: hand over to the
//       game's handler as on the first entry, so the player still gets the game's own reporter (the old code's
//       behaviour in this case; if the game's handler calls us back, (a) ends the chain);
//   (c) another thread of the game crashes while the first is still writing (for a stack overflow that can be our
//       own report thread) -> this thread's flag is 0: the game's handler gets its turn; the half-written report is
//       left on disk and the process ends when the game's handler ends it;
//   (d) the first thread has finished the report and is inside the game's handler (busy writing its own dump) when a
//       second thread crashes -> round 2's process-wide flag was 1, so the second thread was answered as (a)
//       ("nothing to add") and lost the game's reporter's turn; now the flag is per-thread, so the second thread's
//       flag is 0 and its crash is handed over as (b)/(c), and the first thread's flag is still 1, so if its own
//       handler calls it back it is still answered as (a) (no loop).
static LONG WINAPI crash_filter(EXCEPTION_POINTERS *ep) {
    if (InterlockedExchange(&g_crashed, 1) == 0) {
        if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_STACK_OVERFLOW && g_soReady) so_hand_over(ep);
        else crash_report(ep);
        if (g_prevFilter) { g_inPrevThis = 1; LONG r = g_prevFilter(ep); g_inPrevThis = 0; return r; }   // let the game's own crash reporter run too (once)
        return EXCEPTION_CONTINUE_SEARCH;   // nothing else was saved: end here
    }
    if (g_inPrevThis) return EXCEPTION_CONTINUE_SEARCH;   // (a): THIS thread is inside its own hand-off and the game's handler called us back - nothing to add, do not run it again
    if (g_prevFilter) { g_inPrevThis = 1; LONG r = g_prevFilter(ep); g_inPrevThis = 0; return r; }   // (b)/(c)/(d): the report crashed, or another thread crashed while the first is still in the handler - the game's reporter still gets its turn
    return EXCEPTION_CONTINUE_SEARCH;
}
// Without AVX only (see cpu_info; registered in DllMain): the first illegal instruction inside the game gets its report here. At
// the first start the license window may still be open: the game's thread then waits for the answer, as it does at its window.
static HANDLE g_licDone;                             // see hold_game
static LONG CALLBACK avx_notice(EXCEPTION_POINTERS *ep) {
    static volatile LONG once;
    ULONG_PTR ad = (ULONG_PTR)ep->ExceptionRecord->ExceptionAddress, b = (ULONG_PTR)g_base;
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION || !b || ad < b
        || ad - b >= ((IMAGE_NT_HEADERS64 *)(g_base + ((IMAGE_DOS_HEADER *)g_base)->e_lfanew))->OptionalHeader.SizeOfImage
        || InterlockedExchange(&once, 1)) return EXCEPTION_CONTINUE_SEARCH;
    if (g_licDone) { WaitForSingleObject(g_licDone, INFINITE); Sleep(500); }   // 500 ms: after the crash-dump offer the mod starts right behind it
    if (g_accepted && InterlockedExchange(&g_crashed, 1) == 0) crash_report(ep);
    return EXCEPTION_CONTINUE_SEARCH;
}
// First notice of a serious-looking exception, before anyone had a chance to handle it. Only logs a line (at most
// five per session): if the game's crash reporter ends the process itself, this line is what remains.
static LONG CALLBACK crash_notice(EXCEPTION_POINTERS *ep) {
    DWORD c = ep->ExceptionRecord->ExceptionCode;
    // The processor error retry (see there): the same test as known crash 2 in crash_report, plus one more: the
    // instruction pointer in the context must be the crash address, so "carry on" means "run that instruction again".
    if (g_cpuRetry && c == EXCEPTION_ACCESS_VIOLATION && g_base && !g_crashed) {
        EXCEPTION_RECORD *er = ep->ExceptionRecord;
        ULONG_PTR ad = (ULONG_PTR)er->ExceptionAddress;
        ULONG_PTR size = ((IMAGE_NT_HEADERS64 *)(g_base + ((IMAGE_DOS_HEADER *)g_base)->e_lfanew))->OptionalHeader.SizeOfImage;
        int odd = er->NumberParameters >= 2 && er->ExceptionInformation[0] == 8 && er->ExceptionInformation[1] != ad
               && ad >= (ULONG_PTR)g_base && ad - (ULONG_PTR)g_base < size
               && ep->ContextRecord && ep->ContextRecord->Rip == ad;
#ifdef W3_CRASHTEST
        if (g_testCrash == 6) odd = er->NumberParameters >= 2 && er->ExceptionInformation[0] == 8;   // Ctrl+Alt+Shift+F6: raised outside witcher3.exe
#endif
        if (odd) {
            LONG nth = InterlockedIncrement(&g_cpuRetries);
            char at[192]; where(er->ExceptionAddress, at, sizeof at);
            if (nth <= W3CF_CPU_RETRY_MAX) {
                logf("processor error retry: the processor reported an error at %s (executing address 0x%llX) - retried, %ld of %d this session (CpuErrorRetry=1). The cause is still there: see the tips in the README",
                     at, (unsigned long long)er->ExceptionInformation[1], (long)nth, W3CF_CPU_RETRY_MAX);
                if (g_msgEvent) { g_msgAskedT = (LONG)GetTickCount(); g_msgAsked = 1; SetEvent(g_msgEvent); }   // the on-screen message: only a signal here, its thread does the rest
                return EXCEPTION_CONTINUE_EXECUTION;
            }
            if (nth == W3CF_CPU_RETRY_MAX + 1)
                logf("processor error retry: the processor reported an error at %s again - not retried, the limit of %d per session is reached", at, W3CF_CPU_RETRY_MAX);
        }
    }
    if (fatal_looking(c) && c != EXCEPTION_STACK_OVERFLOW && InterlockedIncrement(&g_noticed) <= 5) {
        char at[192]; where(ep->ExceptionRecord->ExceptionAddress, at, sizeof at);
        logf("exception: 0x%08lX (%s) at %s - first notice, the game may still handle it", (unsigned long)c, exc_name(c), at);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
// The game installs its own top-level filter at some point; make sure ours stays first and theirs is still called.
// The same for the first notice (crash_notice, a vectored handler). Found 11 Dec 2026 (3.7.0 test4, Onno: "same as
// before, had to kill the game through task manager and cdpr's crash reporter was open"): the game adds a vectored
// handler of its own about 30 s after the start, also "first in line", so it sat in front of ours. On the processor
// error it wrote its crash dump and started CDPR's crash reporter BEFORE our retry said "carry on" (REDEngine
// ReportQueue: dump at 21:26:13.75, our retry line 21:26:14), and the game froze. So the processor error retry never
// worked once the game's handler was in place; the on-screen message was not the cause (it never got to step 1).
// Every check now puts ours in front again: a new registration first, then the old one removed, so there is no moment
// without it. Ours only decides for the processor error with CpuErrorRetry=1; every other exception still goes on to
// the game's handler unchanged (crash_notice returns "go on searching").
// Task 33: the game's handler came back over ours between the checks, so a crash in that gap (Onno's 15 Dec 2026, the
// 22nd second of the game) reached the game's handler only - crash_notice logged the first notice but crash_filter never
// ran, and there was no report. It is checked now on every 2 s check from the mod's start (guard_watch), not once per
// 30 s. A check must never put our filter back while a crash is being handled, so this is guarded here (g_crashed), not
// left to the caller. A handler that keeps coming back is logged a few times and then only counted, so the log does not
// fill up. The vectored handler is added before the old one is removed, so there is never a moment without it.
// Task 33 r2: guard_watch and init can call this at once, so the re-assert is done under a lock that a second thread
// skips (it is doing the same work), not a lock it waits on (see the lock, below).
static PVOID g_vehH;
static SRWLOCK g_guardLk = SRWLOCK_INIT;   // task 33 r2: one re-assert at a time (see guard_filter)
static void guard_filter(int quiet) {
    if (g_crashed) return;   // a crash is being handled: do not put either handler in front again
    // Two threads call this now (the 2 s check and init). Without a lock both can be in the VEH re-registration at
    // once, and the interleaving "A adds, B adds, A removes the old, B removes A" leaves crash_notice registered
    // twice - so it runs twice per exception, doubling the processor-error retry count (the limit of 3 is reached
    // after ~1.5 errors, with two "retried" lines per error) and the first-notice count. The other thread is doing
    // this exact re-assert, so a thread that finds the lock held skips it instead of waiting: nothing is missed, and
    // it can never hang (we never wait on it, and the crash thread never holds it - it is in crash_filter, not here).
    if (!TryAcquireSRWLockExclusive(&g_guardLk)) return;
    if (g_crashed) { ReleaseSRWLockExclusive(&g_guardLk); return; }   // a crash started while we were skipping
    LPTOP_LEVEL_EXCEPTION_FILTER p = SetUnhandledExceptionFilter(crash_filter);
    if (p != crash_filter) {
        g_prevFilter = p;
        if (!quiet) {
            LONG n = InterlockedIncrement(&g_guardCount);
            if (n <= 3)
                logf("crash handler: installed again in front of another handler (%p)", (void *)p);
            else if (n == 4)
                logf("crash handler: the other handler keeps coming back (3 times logged so far) - not written for each time now, only the count");
            else if (n % 30 == 4)
                logf("crash handler: still in front of the other handler (%ld times so far)", (long)n);
        }
    }
    // crash_notice first in line: ours only decides for the processor error with CpuErrorRetry=1; every other
    // exception goes on to the game's handler unchanged (it returns "go on searching"). Added before the old one is
    // removed, so there is never a moment without it.
    PVOID h = AddVectoredExceptionHandler(1, crash_notice);
    if (h) { if (g_vehH) RemoveVectoredExceptionHandler(g_vehH); g_vehH = h; }
    ReleaseSRWLockExclusive(&g_guardLk);
}
// Task 33: the game's handler came back over ours between the 30 s checks, so the top-level filter was the game's at
// crash time and no report was made (Onno, 15 Dec 2026, the 22nd second of the game). Re-assert ours on a short clock
// from the mod's start, also while init is still waiting for D3D12. guard_filter does the re-assert (and is a no-op
// once a crash is being handled), so this thread only paces it. After a crash it keeps running but does nothing (one
// Sleep and one early return per tick); it ends with the process.
static DWORD WINAPI guard_watch(LPVOID unused) {
    (void)unused;
    for (;;) { Sleep(2000); guard_filter(0); }
    return 0;
}

#ifdef W3_CRASHTEST
// TEST BUILDS ONLY - never part of a release. Three key combinations crash the game on purpose, while the game window
// is in front:  Ctrl+Alt+Shift+F1 = a stack overflow,  Ctrl+Alt+Shift+F2 = no picture output (known crash 3),  Ctrl+Alt+Shift+F5 = no crash: another mod's hook on the game bug guard (see there),
// Ctrl+Alt+Shift+F6 = the processor error (known crash 2),  Ctrl+Alt+Shift+F7 = plain crash inside the mod,  Ctrl+Alt+Shift+F9 = the GPU crash (the game's
// graphics device removed, see below),  Ctrl+Alt+Shift+F12 = a call through an empty function pointer (see below).
// Gone since 3.0.0, with the fix and the 5.0.16 addresses: F8 (the descriptor heap crash) and F10 / F11 (the two
// renderer crashes at 5.0.16 addresses).
static volatile int g_deepStop;                         // never set: so_deep calls itself until the stack is full
static __attribute__((noinline)) int so_deep(unsigned n) {
    volatile char b[200];
    b[n % sizeof b] = (char)n;
    return g_deepStop ? 0 : so_deep(n + 1) + b[n % sizeof b];
}
// PageDown (known crash 5): the game's reader of saved state that "reads" a flag byte with bit 4 (see kc5_read).
static void kc5_read(void *file, void *buf, unsigned n) { (void)file; if (n) *(unsigned char *)buf = 4; }
// 1 (save text guard): a save reader that hands out the length bytes of a player's save, then letters. 2 (frame guard): the
// job's own work, during which the frame's pointer is cleared, as the game's clean-up does.
static unsigned g_xtPos;
static void xt_read(void *file, unsigned char *buf, unsigned n) {
    static const unsigned char len[4] = { 0xDE, 0x80, 0x80, 0x30 };
    (void)file;
    for (unsigned i = 0; i < n; i++, g_xtPos++) buf[i] = g_xtPos < 4 ? len[g_xtPos] : 'A';
}
static void **g_xtSlot;
static void xt_job(void *task) { (void)task; *g_xtSlot = NULL; }
static DWORD WINAPI crash_keys(LPVOID unused) {
    (void)unused;
    for (;;) {
        Sleep(50);
        HWND fg = GetForegroundWindow(); DWORD pid = 0;
        if (fg) GetWindowThreadProcessId(fg, &pid);
        if (pid != GetCurrentProcessId()) continue;
        if (!(GetAsyncKeyState(VK_CONTROL) & 0x8000) || !(GetAsyncKeyState(VK_MENU) & 0x8000) || !(GetAsyncKeyState(VK_SHIFT) & 0x8000)) continue;
        // F1 (stack overflow): a real one, on this thread. The verdict names W3CrashFix's own code (expected in this test).
        if ((GetAsyncKeyState(VK_F1) & 0x8000) && InterlockedCompareExchange(&g_testCrash, 1, 0) == 0) {
            logf("TEST: Ctrl+Alt+Shift+F1 - a stack overflow inside the mod");
            so_deep(0);
        }
        // F2 (known crash 3): the state a failed swap chain leaves behind is filled in, then a breakpoint is raised. The
        // real one fails at game start, before any key works, so this key only shows the report. Raised from here, so the
        // verdict names W3CrashFix's own code (expected in this test). build.ps1 tests the real watch with "crashswap".
        if ((GetAsyncKeyState(VK_F2) & 0x8000) && InterlockedCompareExchange(&g_testCrash, 2, 0) == 0) {
            logf("TEST: Ctrl+Alt+Shift+F2 - as if creating the swap chain had just failed with 0x887A0020");
            InterlockedExchange(&g_scLastT, (LONG)GetTickCount());
            InterlockedIncrement(&g_scFailed);
            InterlockedExchange(&g_scLast, (LONG)0x887A0020);
            RaiseException(EXCEPTION_BREAKPOINT, 0, 0, NULL);
        }
        if (GetAsyncKeyState(VK_F7) & 0x8000) {
            logf("TEST: Ctrl+Alt+Shift+F7 - plain crash inside the mod");
            g_testCrash = 3;
            *(volatile int *)0 = 1;
        }
        // F8 (3.0.0, after Onno's F7 test of 27 Nov 2026): F7 and F12 crash inside this mod's own code, so their
        // verdict rightly says "W3CrashFix's own code is in the call stack". The verdict a player gets ("no sign that
        // W3CrashFix caused it", plus the other-mod sentence on a modded game) needs a crash WITHOUT the mod in the
        // call stack: a new thread whose start function is the C runtime's strlen, given the address 1. It faults
        // inside that Windows file; the call stack is that file, KERNEL32 and ntdll.
        if ((GetAsyncKeyState(VK_F8) & 0x8000) && InterlockedCompareExchange(&g_testCrash, 8, 0) == 0) {
            HMODULE crt = GetModuleHandleW(L"ucrtbase.dll");
            if (!crt) crt = GetModuleHandleW(L"msvcrt.dll");
            LPTHREAD_START_ROUTINE fn = crt ? (LPTHREAD_START_ROUTINE)(void *)GetProcAddress(crt, "strlen") : NULL;
            if (!fn) { logf("TEST: Ctrl+Alt+Shift+F8 - no C runtime found in this process; nothing done"); g_testCrash = 0; continue; }
            logf("TEST: Ctrl+Alt+Shift+F8 - a crash outside the mod: a new thread runs the C runtime's strlen on a bad address");
            HANDLE t = CreateThread(NULL, 0, fn, (LPVOID)1, 0, NULL);
            if (t) CloseHandle(t);
            Sleep(5000);
            logf("TEST: 5 s after starting that thread the game has not crashed; nothing else done");
            g_testCrash = 0;
        }
        // F9 (since test47, Onno, 20 Nov 2026: "are you able to add a key combo to simulate the gpu crash?" - "yes"):
        // D3D12's own test function ID3D12Device5::RemoveDevice puts the game's device in the "removed" state in
        // software, as if the graphics card had dropped out; the driver and the card are not touched. The game then
        // runs into it the way players do: its next GPU check fails and its own handler stops it ("Gpu Crash for
        // unknown reasons", witcher3.exe+0x1F103A3), and the crash report shows the GPU state (and DRED with
        // GpuCrashDetails=1). If the game hangs instead, the log says so after 20 s.
        if ((GetAsyncKeyState(VK_F9) & 0x8000) && InterlockedCompareExchange(&g_testCrash, 4, 0) == 0) {
            ID3D12Device5 *d5 = NULL;
            if (!g_dev || FAILED(ID3D12Device_QueryInterface(g_dev, &IID_ID3D12Device5, (void **)&d5)) || !d5) {
                logf("TEST: Ctrl+Alt+Shift+F9 - GPU crash requested, but %s; nothing done",
                     g_dev ? "this Windows or driver offers no ID3D12Device5" : "no D3D12 device seen yet");
                g_testCrash = 0;
                continue;
            }
            logf("TEST: Ctrl+Alt+Shift+F9 - removing the game's graphics device (ID3D12Device5::RemoveDevice), as if the graphics card dropped out");
            ID3D12Device5_RemoveDevice(d5);
            ID3D12Device5_Release(d5);
            for (int s = 0; s < 20; s++) Sleep(1000);
            logf("TEST: 20 s after the device removal the game has not crashed (it may hang): end it in Task Manager if needed");
        }
        // F12 (since the test build after test58): a call through an empty function pointer, the kind of crash one
        // player's report showed (crash address 0). The call stack must then start with "0x0 (an empty address ...)"
        // and go on with the caller taken from the top of the stack (here this function), instead of "not available".
        // F10 / F11 (3.2.0; the game bug guard, see there): the game's own function A (F10) or B (F11) is
        // called with slot 0 on a zeroed buffer, through its real entry, so the test goes the way the bug does. With
        // the guard on, the stub skips it and the log shows "game bug guard: skipped ..." within 2 s, and the game goes
        // on. With GameBugGuard=0 the game crashes at +0x1F1D509 (F10) or +0x1EFB491 (F11), and the report must show
        // the known crash. Where the functions were not found nothing is called. On a game version where the code
        // search found them, F10 / F11 call them there (the fake buffer fits 5.0.17's layout; another layout may crash).
        // F3 / F4 (3.4.0, the experimental part): the same with a slot far too large, the value of a player's
        // crash with the guard on (1902126784): A (F3) or B (F4). With the guard's slot limit (5.0.17) it is skipped;
        // on a game version found by the code search the limit is off, so the game crashes there (a known crash).
        int kA = (GetAsyncKeyState(VK_F10) & 0x8000) != 0, kB = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
        int kA2 = (GetAsyncKeyState(VK_F3) & 0x8000) != 0, kB2 = (GetAsyncKeyState(VK_F4) & 0x8000) != 0;
        if ((kA || kB || kA2 || kB2) && InterlockedCompareExchange(&g_testCrash, 10, 0) == 0) {
            int fa = kA || kA2, big = kA2 || kB2;
            const char *key = kA ? "F10" : kB ? "F11" : kA2 ? "F3" : "F4";
            int slot = big ? 0x716026C0 : 0;
            if (!g_sgKnown) { logf("TEST: Ctrl+Alt+Shift+%s - the guard's two game functions were not found in this game version; nothing done", key); g_testCrash = 0; continue; }
            static unsigned char fake[0x21B400];             // A reads object+0x21B35C before the bad read
            logf("TEST: Ctrl+Alt+Shift+%s - calling the game's function at witcher3.exe+0x%X with slot %u (guard %s, slot limit %s: %s)",
                 key, fa ? g_sgA : g_sgB, (unsigned)slot, g_sgState, g_sgSlotMax ? "on" : "off",
                 g_sgOn && (!big || g_sgSlotMax) ? "it should be skipped and logged" : "the game should crash now, a known crash");
            if (fa) ((void (*)(void *, int, int, void *))(void *)(g_base + g_sgA))(fake, 0, slot, fake);
            else    ((void (*)(void *, int, int, int, int, void *))(void *)(g_base + g_sgB))(fake, slot, 0, 0, 0, fake);
            logf("TEST: the call returned, the game did not crash");
            Sleep(1000);                                     // one key press, one call
            g_testCrash = 0;
        }
        // Insert (3.7.0, functions C to L of the guard; all F keys are taken): the game's function C is called with
        // slot 0 THROUGH ITS ENTRY IN THE GAME'S METHOD TABLE, the way the game calls it, on a zeroed buffer. With the
        // guard on, the stub turns slot 0 into -1, C returns at once, and within 2 s the log shows "function C ... got a
        // bad slot". With GameBugGuard=0 the game crashes at +0x1EFB3FD, the crash both players had, as known crash 1.
        if ((GetAsyncKeyState(VK_INSERT) & 0x8000) && InterlockedCompareExchange(&g_testCrash, 11, 0) == 0) {
            void **vt = (void **)(g_base + TG_VT);
            if (!g_sgKnown || g_sgSearched || !readable((const unsigned char *)vt, 0x98)) {
                logf("TEST: Ctrl+Alt+Shift+Insert - function C's method table is not at its 5.0.17 place in this game; nothing done");
            } else {
                static unsigned char fakeC[0x400];
                void *fn = vt[0x50 / 8];
                logf("TEST: Ctrl+Alt+Shift+Insert - calling function C (witcher3.exe+0x%X) through the game's method table (entry -> %p) with slot 0: %s",
                     tg_defs[0].fn, fn, g_tgOn[0] ? "it should be turned into \"no slot\" and logged" : "the game should crash now at +0x1EFB3FD, a known crash");
                ((void (*)(void *, int, int, int, int, int))fn)(fakeC, 0, 0, 0, 0, 1);
                logf("TEST: the call returned, the game did not crash");
            }
            Sleep(1000);                                     // one key press, one call
            g_testCrash = 0;
        }
        // PageUp / PageDown (16 Dec 2026; Onno: "test in game"): the two game bugs of known crashes 4 and 5, for real, in
        // the game's own code (the build test can only pretend, with W3CF_TEST_KNOWN). Only on the 5.0.17 code they
        // were read on. PageUp calls +0x1FA9A60 with no item (r8 = 0), as the inventory figure does when an item is not
        // found: it crashes at +0x1FA9A95. Called directly, so the item lookup guard (which sits at the game's call) is
        // not in the way, and the report says it was on but the crash came another way. PageDown calls +0x26D1AB0 with a
        // made-up reader of saved state: file version 0xA4, reading, a flag byte with bit 4, and the game's own "no
        // memory block" answer (+0x31CDB0: xor eax,eax / ret), so it crashes at +0x26D1B2A reading 0x0.
        int kUp = (GetAsyncKeyState(VK_PRIOR) & 0x8000) != 0, kDn = (GetAsyncKeyState(VK_NEXT) & 0x8000) != 0;
        if ((kUp || kDn) && InterlockedCompareExchange(&g_testCrash, 12, 0) == 0) {
            const char *key = kUp ? "PageUp" : "PageDown";
            IMAGE_NT_HEADERS64 *nt = g_base ? (IMAGE_NT_HEADERS64 *)(g_base + ((IMAGE_DOS_HEADER *)g_base)->e_lfanew) : NULL;
            static const unsigned char f5[] = { 0x4c,0x8b,0xdc,0x53,0x55,0x41,0x54,0x41,0x57,0x48,0x83,0xec,0x68,0x32,0xc0,0x49,0x8b,0xe9,0x41,0x81,0x78,0x0c,0x9e,0x00,0x00,0x00 };
            static const unsigned char nomem[] = { 0x33,0xc0,0xc3 };
            if (!nt || nt->FileHeader.TimeDateStamp != W3_PATCH_502_TIMESTAMP || !readable(g_base + 0x26D1AB0, sizeof f5) || !readable(g_base + 0x31CDB0, 3)
                || memcmp(g_base + IL_CALLEE + 5, il_callee + 5, sizeof il_callee - 5) || memcmp(g_base + 0x26D1AB0, f5, sizeof f5) || memcmp(g_base + 0x31CDB0, nomem, 3)) {
                logf("TEST: Ctrl+Alt+Shift+%s - this is not the 5.0.17 game code the two game bugs were read on; nothing done", key);
                Sleep(1000); g_testCrash = 0; continue;
            }
            static unsigned char out[0x40], data[0x400];
            if (kUp) {
                logf("TEST: Ctrl+Alt+Shift+PageUp - calling the game's function at witcher3.exe+0x%X with no item, as the inventory figure does: the game should crash now at +0x%X (known crash 4)", IL_CALLEE, IL_FAULT);
                ((void (*)(void *, void *, void *, void *))(void *)(g_base + IL_CALLEE))(data, out, NULL, data);
            } else {
                static void *vt[16];
                static struct { void **vt; DWORD flags, ver; unsigned char rest[0x40]; } file;
                vt[1] = (void *)kc5_read; vt[9] = (void *)(g_base + 0x31CDB0);
                file.vt = vt; file.flags = 2; file.ver = 0xA4;
                logf("TEST: Ctrl+Alt+Shift+PageDown - calling the game's function at witcher3.exe+0x26D1AB0 with a reader of saved state that has no memory block: the game should crash now at +0x26D1B2A (known crash 5)");
                ((void (*)(void *, void *, void *, void *))(void *)(g_base + 0x26D1AB0))(data, NULL, &file, data);
            }
            logf("TEST: the call returned, the game did not crash");
            Sleep(1000); g_testCrash = 0;
        }
        // 1 / 2 (3.9.0): the two situations of the save text guard and the frame guard, for real, in the game's own code. 1 lets
        // the game's text reader read a length of -0x300001E (the bytes DE 80 80 30 of a player's save) from a made-up save reader; the
        // guard's idea of "the save reader" is pointed at it for that one call. 2 calls the worker job with a made-up frame
        // whose pointer is cleared during the job; 3 the same job with a pointer that is 0 from the start (the first check).
        // Guard on: a log line, no crash. GameBugGuard=0: known crash 6 / 7 / 7.
        int k1 = (GetAsyncKeyState('1') & 0x8000) != 0, k2 = (GetAsyncKeyState('2') & 0x8000) != 0, k3 = (GetAsyncKeyState('3') & 0x8000) != 0;
        if ((k1 || k2 || k3) && InterlockedCompareExchange(&g_testCrash, k1 ? 13 : 14, 0) == 0) {
            XGuard *g = k1 ? &g_sv : k2 ? &g_fr : &g_f1; size_t at = g->site - g->code; int kn = k1 ? 1 : k2 ? 2 : 3;
            if (!g_base || !readable(g_base + g->code, g->n) || memcmp(g_base + g->code, g->bytes, at) || memcmp(g_base + g->site + g->len, g->bytes + at + g->len, g->n - at - g->len))
                logf("TEST: Ctrl+Alt+Shift+%d - this is not the 5.0.17 game code this game bug was read on; nothing done", kn);
            else {
                logf("TEST: Ctrl+Alt+Shift+%d - %s (%s): %s", kn, k1 ? "the game reads a text with an impossible length from a save" : k2 ? "a frame is cleaned up while its last job still runs" : "a frame is cleaned up before its last job begins",
                     g->state, g->d ? "the guard should step in" : k1 ? "the game should crash now with a stack overflow (known crash 6)" : k2 ? "the game should crash now at +0x32FBC8 (known crash 7)" : "the game should crash now at +0x32FBB3 (known crash 7)");
                if (k1) {
                    static void *vt[16]; static struct { void **vt; DWORD flags, ver; unsigned char rest[0x40]; } file;
                    struct { void *text; DWORD n, pad; } str = { NULL, 0, 0 };
                    g_xtPos = 0; vt[1] = (void *)xt_read; file.vt = vt; file.flags = 2; file.ver = 0xA4;
                    void *was = NULL;
                    if (g->d) { was = g->d->vt; g->d->vt = (void *)vt; }
                    ((void (*)(void *, void *))(void *)(g_base + SV_FN))(&str, &file);
                    if (g->d) g->d->vt = was;
                    logf("TEST: the text has %lu letter(s) now (0 = read as empty)", (unsigned long)str.n);
                } else {
                    static void *vt[8]; static struct { void **vt; DWORD state, pad; } task;
                    static unsigned char frame[0x53E0]; void *ctx[2] = { frame, NULL };
                    vt[3] = (void *)xt_job; task.vt = vt; task.state = 0;
                    g_xtSlot = (void **)(void *)(frame + 0x53D8); *g_xtSlot = k2 ? (void *)&task : NULL;
                    ((void (*)(void *))(void *)(g_base + FR_FN))(ctx);
                }
                logf("TEST: the call returned, the game did not crash");
            }
            Sleep(1000); g_testCrash = 0;
        }
        // Home (item lookup guard, 16 Dec 2026): "pass over every item" on / off. The game's real call then takes the
        // guard's skip path for every item, with the game's real registers and stack, so the path is tested without
        // waiting for the rare unknown number. Open the inventory with it on: the preview figure should lose items (if
        // our reading of the subject is right) and the game must not crash; the log counts every skip. Test with a save
        // that does not matter.
        static int homeDown;
        int home = (GetAsyncKeyState(VK_HOME) & 0x8000) != 0;
        if (home && !homeDown) {
            if (!g_il) logf("TEST: Ctrl+Alt+Shift+Home - the item lookup guard is not on (%s); nothing done", g_ilState);
            else {
                g_il->all = !g_il->all;
                logf("TEST: Ctrl+Alt+Shift+Home - the item lookup guard now passes over %s", g_il->all ? "EVERY item (open the inventory: the figure may lose items, the game must not crash; press again for off)" : "only unknown item numbers again (normal)");
            }
        }
        homeDown = home;
        // F6 (3.4.0; known crash 2, the processor error): an access violation is raised with the parameters a
        // player's report had ("executing", at an address that is not the crash address). The real one happens inside
        // witcher3.exe; this one is raised from here, so for this key the "inside witcher3.exe" check is skipped and the
        // verdict names W3CrashFix's own code (expected in this test). The report must show known crash 2.
        if ((GetAsyncKeyState(VK_F6) & 0x8000) && InterlockedCompareExchange(&g_testCrash, 6, 0) == 0) {
            logf("TEST: Ctrl+Alt+Shift+F6 - the processor error: an execute fault at an address that is not the crash address");
            ULONG_PTR args[2] = { 8, (ULONG_PTR)g_base & ~(ULONG_PTR)0xFFFFFFFF };   // like 0x7FF600000000 in a player's report
            RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 2, args);
            // Only reached with CpuErrorRetry=1: the retry answered "carry on", so RaiseException returned. Each
            // further key press is one more processor error; press number W3CF_CPU_RETRY_MAX + 1 must crash.
            logf("TEST: the processor error was retried and the game goes on (%ld of %d retries used)", (long)g_cpuRetries, W3CF_CPU_RETRY_MAX);
            Sleep(1000);                                     // one key press, one error
            g_testCrash = 0;
        }
        // Ctrl+Alt+Shift+F5 (no crash): plays "another mod hooks function B after W3CrashFix". B's start is pointed at
        // a second jump in the stub page, which goes on to the guard's stub, so the game runs exactly as before; only
        // the jump at B is now another one. Within 2 seconds the log must say "another mod or add-on changed the
        // guard's jump", and a crash after that names it in the report's game bug guard line.
        static int f5done;
        if ((GetAsyncKeyState(VK_F5) & 0x8000) && !f5done) {
            f5done = 1;
            if (!g_sgOn || !g_sgStub) logf("TEST: Ctrl+Alt+Shift+F5 - the game bug guard is not on (%s); nothing done", g_sgState);
            else {
                unsigned char *tr = g_sgStub + 128;          // free space in the stub page, after stub B (64 + 49 bytes)
                DWORD old;
                if (VirtualProtect(g_sgStub, 0x1000, PAGE_EXECUTE_READWRITE, &old)) {
                    tr[0] = 0xE9; sg_rel(tr + 1, tr + 5, g_sgStub + 64);
                    VirtualProtect(g_sgStub, 0x1000, old, &old);
                    FlushInstructionCache(GetCurrentProcess(), g_sgStub, 0x1000);
                    // While the game runs: one 8-byte store (B is 16-byte aligned in 5.0.17), so no thread sees half a jump
                    unsigned char *site = g_base + g_sgB, q[8];
                    int ok = ((ULONG_PTR)site & 7) == 0 && VirtualProtect(site, 8, PAGE_EXECUTE_READWRITE, &old);
                    if (ok) {
                        memcpy(q, site, 8); q[0] = 0xE9; ok = sg_rel(q + 1, site + 5, tr);
                        if (ok) { LONG64 v; memcpy(&v, q, 8); InterlockedExchange64((volatile LONG64 *)site, v); }
                        VirtualProtect(site, 8, old, &old);
                        FlushInstructionCache(GetCurrentProcess(), site, 8);
                    }
                    logf("TEST: Ctrl+Alt+Shift+F5 - function B at witcher3.exe+0x%X now jumps to %p, which goes on to the guard (like another mod's hook): %s",
                         g_sgB, (void *)tr, ok ? "done; the log should report the change within 2 seconds" : "FAILED to write the jump");
                } else logf("TEST: Ctrl+Alt+Shift+F5 - the stub page could not be made writable (error %lu)", GetLastError());
            }
        }
        if ((GetAsyncKeyState(VK_F12) & 0x8000) && InterlockedCompareExchange(&g_testCrash, 7, 0) == 0) {
            logf("TEST: Ctrl+Alt+Shift+F12 - a call through an empty function pointer (crash address 0)");
            void (*volatile nothing)(void) = NULL;
            nothing();
        }
    }
    return 0;
}
#endif

// ---------------------------------------------------------------- init thread
typedef HRESULT (WINAPI *D3D12CreateDevice_t)(IUnknown *, D3D_FEATURE_LEVEL, REFIID, void **);
typedef HRESULT (WINAPI *CreateDXGIFactory1_t)(REFIID, void **);

static DWORD WINAPI init(LPVOID unused) {
    (void)unused;
    // Wait for the game itself to bring up D3D12 (D3D12Core.dll loads at device creation).
    for (int i = 0; i < 1200 && !GetModuleHandleW(L"D3D12Core.dll"); i++) Sleep(100);
    if (!GetModuleHandleW(L"D3D12Core.dll")) { logf("D3D12Core.dll never loaded - not hooking"); return 0; }
    Sleep(2000);

    HMODULE d3d12 = GetModuleHandleW(L"d3d12.dll");
    D3D12CreateDevice_t create = d3d12 ? (D3D12CreateDevice_t)GetProcAddress(d3d12, "D3D12CreateDevice") : NULL;

    // pick the adapter with the most dedicated VRAM (the RTX card, not the iGPU)
    HMODULE dxgi = LoadLibraryW(L"dxgi.dll");   // returns whatever dxgi the game already loaded
    CreateDXGIFactory1_t cf = dxgi ? (CreateDXGIFactory1_t)GetProcAddress(dxgi, "CreateDXGIFactory1") : NULL;
    IDXGIFactory1 *fac = NULL; IDXGIAdapter1 *best = NULL; SIZE_T bestMem = 0;
    if (cf && SUCCEEDED(cf(&IID_IDXGIFactory1, (void **)&fac))) {
        IDXGIAdapter1 *a;
        for (UINT i = 0; IDXGIFactory1_EnumAdapters1(fac, i, &a) != DXGI_ERROR_NOT_FOUND; i++) {
            DXGI_ADAPTER_DESC1 ad; IDXGIAdapter1_GetDesc1(a, &ad);
            if (ad.DedicatedVideoMemory > bestMem) { if (best) IDXGIAdapter1_Release(best); best = a; bestMem = ad.DedicatedVideoMemory; }
            else IDXGIAdapter1_Release(a);
        }
    }
    if (best) {
        IDXGIAdapter1_QueryInterface(best, &IID_IDXGIAdapter3, (void **)&g_adapter);
        DXGI_ADAPTER_DESC1 ad; IDXGIAdapter1_GetDesc1(best, &ad);
        char name[128]; WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, name, sizeof name, NULL, NULL);
        logf("adapter: %s (%llu MB)", name, (unsigned long long)(ad.DedicatedVideoMemory >> 20));
        // The graphics driver version (Onno, 19 Nov 2026, with the GPU crash diagnostics of 2.0.0): if several GPU
        // crashes share one driver, that is a lead. Windows reports it as four numbers, for example 32.0.15.6614;
        // NVIDIA's own number (566.14) is the last five digits. Read once here, never on the crash path.
        LARGE_INTEGER umd = {0};
        if (SUCCEEDED(IDXGIAdapter1_CheckInterfaceSupport(best, &IID_IDXGIDevice, &umd))) {
            unsigned a = (unsigned)(umd.HighPart >> 16) & 0xFFFF, b = (unsigned)umd.HighPart & 0xFFFF,
                     c = (unsigned)(umd.LowPart >> 16) & 0xFFFF, d = (unsigned)umd.LowPart & 0xFFFF;
            if (ad.VendorId == 0x10DE) {
                unsigned nv = (c % 10) * 10000 + d;
                snprintf(g_driver, sizeof g_driver, "%u.%u.%u.%u (NVIDIA %u.%02u)", a, b, c, d, nv / 100, nv % 100);
            } else snprintf(g_driver, sizeof g_driver, "%u.%u.%u.%u", a, b, c, d);
        }
        logf("driver: %s", g_driver);
        snprintf(g_adapterName, sizeof g_adapterName, "%s (%llu MB), driver %s", name, (unsigned long long)(ad.DedicatedVideoMemory >> 20), g_driver);
    }

    ID3D12Device *dev = NULL;
    // D3D12 devices are per-adapter singletons: this returns the game's own device (AddRef'd).
    HRESULT hr = create ? create((IUnknown *)best, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&dev) : E_FAIL;
    if (FAILED(hr) || !dev) { logf("D3D12CreateDevice failed 0x%08lX - not hooking", (unsigned long)hr); return 0; }
    g_dev = dev;                                      // kept for the crash report's "GPU state" (we hold a reference)

    D3D12_DESCRIPTOR_HEAP_DESC hd = { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0 };
    ID3D12DescriptorHeap *heap = NULL;
    ID3D12Device_CreateDescriptorHeap(dev, &hd, &IID_ID3D12DescriptorHeap, (void **)&heap);

    int ok = patch((void **)&dev->lpVtbl->CreateDescriptorHeap, (void *)h_CreateDescriptorHeap, (void **)&o_CreateDescriptorHeap);
    if (heap) {
        ok &= patch((void **)&heap->lpVtbl->Release, (void *)h_HeapRelease, (void **)&o_HeapRelease);
        o_HeapRelease(heap);
    }
    logf("hooks installed: %s (device vtbl %p)", ok ? "yes" : "PARTIAL", (void *)dev->lpVtbl);
    // The picture output (see there). All of Windows' factories share one function table, so the game's is covered too.
    // Both references are kept on purpose, like the device's: the function table must outlive the hook.
    IDXGIFactory2 *fac2 = NULL;
    if (fac && SUCCEEDED(IDXGIFactory1_QueryInterface(fac, &IID_IDXGIFactory2, (void **)&fac2)) && fac2
        && patch((void **)&fac2->lpVtbl->CreateSwapChainForHwnd, (void *)h_CreateSwapChainForHwnd, (void **)&o_CreateSwapChainForHwnd))
        InterlockedExchange(&g_scWatched, 1);
    else logf("picture output: not watched (the Windows function was not found or could not be changed)");
    // keep our device reference: it is the game's device and must outlive our hooks anyway
    guard_filter(0);

    game_settings(); other_files();
    for (;;) {
        for (int k = 0; k < 15; k++) { Sleep(2000); watch_events(); }
        summary("30s"); guard_filter(0); game_settings(); other_files();
    }
    return 0;
}

static void start_work(void);

#ifdef W3_LICENSE
// ---------------------------------------------------------------- license dialog
// At game start the mod shows a Windows dialog with the license (since 3.0.1 the GNU GPL v3 or later). Until the user accepts with OK, the mod does
// nothing: no hooks, no crash report. OK accepts: it stores the id of the license text as
// LicenseAccepted in W3CrashFix.ini next to the mod, and the dialog is not shown again unless the license changes (the
// installer stores the same when the user accepts there). OK with the "I decline" box ticked renames the mod's own file to
// W3CrashFix.removed, so that it no longer loads; nothing is deleted and no other program is started.
// Since 3.0.0 the dialog is shown on every game version (before: only on a build the fix supported).
#include "w3cf_license.h"
#define ID_ACCEPT  101
#define ID_DECLINE 102
#define ID_INTRO   104
#define ID_LICENSE 105
#define ID_NOTE    106
#define ID_CHANGED 108
#define ID_SOURCE  107
#define ID_DUMPS_TEXT 200   // the text of the crash-dump offer window (new in 3.1.0)
#define ID_DUMPS_YES  201
#define ID_DUMPS_NO   202
static HINSTANCE g_hmod;
static wchar_t g_self[MAX_PATH];                     // full path of the mod's own file
static const char g_licTitle[] = "W3CrashFix " W3CF_VERSION " - license";
static const char g_licIntro[] =
    "W3CrashFix is free software under the GNU General Public License, version 3 or later. It comes WITHOUT ANY WARRANTY: you use it at your own risk.\r\n\r\n"
    // 3.2.0: "no game code" no longer holds (the game bug guard); kept about as long as before, because the text
    // box is 64 dialog units high. The setting that switches it off is in W3CrashFix.ini, with its note.
    "It notices a crash of the game and saves a report about it on your PC. It changes no game files, blocks known "
    "game bugs while the game runs, and the mod itself sends nothing over the internet.\r\n\r\n"
    "Please read the license below, then click \"OK (Apply this mod)\". To decline, tick the box at the bottom first: "
    "W3CrashFix is then switched off and removed from this game.";
static const char g_licText[] = W3CF_LICENSE_TEXT;
static DWORD g_licOpened;                            // when the dialog appeared (GetTickCount)
static int g_licOlder;                               // an acceptance is stored, but for an earlier license text
static const char g_licChanged[] = "The license has changed since you accepted it. That is why this window is shown once more.";

// The acceptance is remembered per license text: LicenseAccepted in W3CrashFix.ini holds the id of the license it was
// given for (W3CF_LICENSE_ID). Without it the dialog is shown; with another id it is shown again and says why.
static int accepted_this_license(void) {
    char buf[64]; ini_get(L"LicenseAccepted", buf, sizeof buf);
    if (!buf[0]) return 0;
    if (!strcmp(buf, W3CF_LICENSE_ID)) return 1;
    g_licOlder = 1;                                  // accepted before, but another license text: the dialog says so
    return 0;
}

static WORD *dlg_item(WORD *p, DWORD style, short x, short y, short cx, short cy, WORD id, WORD cls, const wchar_t *text) {
    p = (WORD *)(((ULONG_PTR)p + 3) & ~(ULONG_PTR)3);              // every item starts on a 4-byte boundary
    DLGITEMTEMPLATE *it = (DLGITEMTEMPLATE *)p;
    it->style = style | WS_CHILD | WS_VISIBLE; it->dwExtendedStyle = 0;
    it->x = x; it->y = y; it->cx = cx; it->cy = cy; it->id = id;
    p = (WORD *)(it + 1);
    *p++ = 0xFFFF; *p++ = cls;                                     // predefined class: 0x80 button, 0x81 edit, 0x82 static
    while (*text) *p++ = *text++;
    *p++ = 0;
    *p++ = 0;                                                      // no creation data
    return p;
}

static INT_PTR CALLBACK lic_proc(HWND d, UINT m, WPARAM w, LPARAM l) {
    (void)l;
    switch (m) {
    case WM_INITDIALOG:
        SetWindowTextA(d, g_licTitle);
        SetDlgItemTextA(d, ID_INTRO, g_licIntro);
        if (g_licOlder) SetDlgItemTextA(d, ID_CHANGED, g_licChanged);
        {   // Keep the company's and the game's name on one line each: no-break spaces inside them, so the text
            // box never wraps there.
            static wchar_t lic[4000];
            static const wchar_t *whole[] = { W3CF_COMPANY_W, W3CF_GAME_W };
            MultiByteToWideChar(CP_UTF8, 0, g_licText, -1, lic, 4000);
            for (int k = 0; k < 2; k++)
                for (wchar_t *n = wcsstr(lic, whole[k]); n; n = wcsstr(n + 1, whole[k]))
                    for (size_t i = 0; i < wcslen(whole[k]); i++) if (n[i] == L' ') n[i] = 0x00A0;
            SetDlgItemTextW(d, ID_LICENSE, lic);
        }
        SetForegroundWindow(d);
        SetFocus(GetDlgItem(d, ID_LICENSE));   // not on a button: a key pressed to skip the game's intro must not choose
        SendDlgItemMessageW(d, ID_LICENSE, EM_SETSEL, 0, 0);       // the focus would otherwise select the whole text
        g_licOpened = GetTickCount();
        return FALSE;
    case WM_CLOSE:                             // Alt+F4: ignored. The dialog has no X; it only closes with the OK button
        return TRUE;
    case WM_COMMAND:
        switch (LOWORD(w)) {                   // IDCANCEL (Esc) is ignored on purpose
        case IDOK:                             // Enter: the same as the OK button, for players without a mouse - but
            if (GetTickCount() - g_licOpened < 3000) return TRUE;   // not in the first 3 seconds (intro-skipping keys)
            /* fall through */
        case ID_ACCEPT:                        // the OK button: accepts, unless the decline box is ticked
            EndDialog(d, IsDlgButtonChecked(d, ID_DECLINE) == BST_CHECKED ? 3 : 1);
            return TRUE;
        case ID_SOURCE: {                      // "View source code": the project page, in the user's own browser
            wchar_t line[] = L"explorer.exe \"" W3CF_SOURCE_URL_W L"\"";   // the same way the crash report page is opened
            STARTUPINFOW si; PROCESS_INFORMATION pi; memset(&si, 0, sizeof si); si.cb = sizeof si;
            if (CreateProcessW(NULL, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
            return TRUE;
        }
        case ID_DECLINE:                       // the decline box: the button says what OK will now do
            SetDlgItemTextA(d, ID_ACCEPT, IsDlgButtonChecked(d, ID_DECLINE) == BST_CHECKED ? "OK (Remove this mod)" : "OK (Apply this mod)");
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static int license_dialog(void) {
    static DWORD buf[256];                                         // DWORD array: correctly aligned for the template
    memset(buf, 0, sizeof buf);
    DLGTEMPLATE *t = (DLGTEMPLATE *)buf;
    t->style = DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP | WS_CAPTION;   // no WS_SYSMENU: no X in the title bar
    t->dwExtendedStyle = WS_EX_TOPMOST;                            // stays visible on top of the game's window
    // After an acceptance of an earlier license text, one extra line on top says why the window is back; everything
    // else moves down by o dialog units.
    short o = g_licOlder ? 22 : 0;
    t->cdit = g_licOlder ? 7 : 6; t->cx = 300; t->cy = 254 + o;
    WORD *p = (WORD *)(t + 1);
    *p++ = 0; *p++ = 0; *p++ = 0;                                  // no menu, default dialog class, title set later
    *p++ = 9;                                                      // font: 9 pt Segoe UI
    for (const wchar_t *f = L"Segoe UI"; *f; f++) *p++ = *f;
    *p++ = 0;
    if (g_licOlder) p = dlg_item(p, SS_LEFT, 7, 7, 286, 18, ID_CHANGED, 0x82, L"");
    p = dlg_item(p, SS_LEFT, 7, 7 + o, 286, 64, ID_INTRO, 0x82, L"");
    p = dlg_item(p, ES_MULTILINE | ES_READONLY | WS_VSCROLL | WS_BORDER | WS_TABSTOP, 7, 74 + o, 286, 118, ID_LICENSE, 0x81, L"");
    p = dlg_item(p, BS_AUTOCHECKBOX | WS_TABSTOP, 7, 198 + o, 220, 12, ID_DECLINE, 0x80, L"I decline. Remove W3CrashFix from this game.");
    p = dlg_item(p, BS_PUSHBUTTON | WS_TABSTOP, 7, 218 + o, 100, 15, ID_SOURCE, 0x80, L"View source code");
    p = dlg_item(p, BS_PUSHBUTTON | WS_TABSTOP, 193, 218 + o, 100, 15, ID_ACCEPT, 0x80, L"OK (Apply this mod)");   // text changes with the decline box
    p = dlg_item(p, SS_RIGHT, 7, 238 + o, 286, 10, ID_NOTE, 0x82, L"This window will not appear again unless the license changes.");
    INT_PTR r = DialogBoxIndirectParamW(g_hmod, t, NULL, lic_proc, 0);
    if (r < 0) logf("license: the dialog could not be shown (error %lu)", GetLastError());
    return (int)r;
}

// While the dialog is open the game must not continue behind it. A dialog can't be shown safely while Windows is still
// loading the mod, so the game is held a little later, at a safe point: when it asks Windows to create its window.
// The game's import of CreateWindowExA is pointed at h_CreateWindowExA, which waits until the user has chosen.
typedef HWND (WINAPI *CWEA_t)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
// g_licDone (see avx_notice): set once the user has chosen (or the dialog is gone)
static void **g_cwSlot;
static CWEA_t g_cwOrig;
static volatile LONG g_held;
// What the game is held for, for the log lines below: the license window, or (3.1.0) only the crash-dump offer.
// Before 30 Nov 2026 the dump offer's hold was logged as "license: ..." too, which was wrong on players' PCs.
static const char *g_holdFor = "license";
static HWND WINAPI h_CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR title, DWORD style, int x, int y, int w, int h,
                                     HWND parent, HMENU menu, HINSTANCE inst, LPVOID param) {
    if (WaitForSingleObject(g_licDone, 0) == WAIT_TIMEOUT) {
        if (InterlockedExchange(&g_held, 1) == 0) logf("%s: the game wants to create its window - held until the user has chosen", g_holdFor);
        WaitForSingleObject(g_licDone, INFINITE);
        logf("%s: the game continues", g_holdFor);
    }
    return g_cwOrig(ex, cls, title, style, x, y, w, h, parent, menu, inst, param);
}
static void set_slot(void **slot, void *value) {
    DWORD old;
    if (VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &old)) { *slot = value; VirtualProtect(slot, sizeof *slot, old, &old); }
}
static void hold_game(void) {
    unsigned char *b = (unsigned char *)GetModuleHandleW(NULL);
    IMAGE_NT_HEADERS64 *nt = (IMAGE_NT_HEADERS64 *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew);
    DWORD rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    HMODULE user = GetModuleHandleW(L"user32.dll");
    g_cwOrig = user ? (CWEA_t)GetProcAddress(user, "CreateWindowExA") : NULL;
    g_licDone = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (rva && g_cwOrig && g_licDone)
        for (IMAGE_IMPORT_DESCRIPTOR *im = (IMAGE_IMPORT_DESCRIPTOR *)(b + rva); im->Name && !g_cwSlot; im++) {
            if (lstrcmpiA((const char *)b + im->Name, "USER32.dll") || !im->OriginalFirstThunk) continue;
            IMAGE_THUNK_DATA64 *nm = (IMAGE_THUNK_DATA64 *)(b + im->OriginalFirstThunk), *sl = (IMAGE_THUNK_DATA64 *)(b + im->FirstThunk);
            for (; nm->u1.AddressOfData; nm++, sl++)
                if (!(nm->u1.Ordinal & IMAGE_ORDINAL_FLAG64) &&
                    !strcmp((const char *)((IMAGE_IMPORT_BY_NAME *)(b + nm->u1.AddressOfData))->Name, "CreateWindowExA")) {
                    g_cwSlot = (void **)&sl->u1.Function;
                    set_slot(g_cwSlot, (void *)h_CreateWindowExA);
                    break;
                }
        }
    logf(g_cwSlot ? "%s: the game will wait with its window until the user has chosen"
                  : "%s: the game's window function was not found - the game starts behind the dialog", g_holdFor);
}
static void release_game(void) {
    if (g_cwSlot) set_slot(g_cwSlot, (void *)g_cwOrig);            // back to Windows' own function
    if (g_licDone) SetEvent(g_licDone);
}

// ---------------------------------------------------------------- ask about crash dumps after an unknown crash
// Shown once per unknown crash, at the next game start, before the game's window is created (the game is held the
// same way as for the license dialog: its call to CreateWindowExA waits on g_licDone). It offers CrashDump=1 so the
// next time the same crash happens it comes with a dump. Off by default: the player chooses, and a "no" is not asked
// again until another unknown crash. The crash path itself never shows this: it only writes the marker
// (UnknownCrashPending=1) into W3CrashFix.ini, which the start flow reads back. That is the simplest safe way to
// remember "the last crash was unknown" across the game restart - the ini is already the mod's one settings file,
// it survives the restart, and writing one small key in the crash path is cheap.
// Test hook (W3_CRASHTEST builds): the setting AskDumpTest=1 forces the window to appear even without a previous
// unknown crash, so it can be seen without a real one. Release builds ignore it (it is not read), mirroring how the
// test builds' reserved ReportId=1337testlulz works.
static const char g_dumpsText[] =
    // 3.1.0 (Onno, 30 Nov 2026): a player who closed the report page without sending gets a second chance here: the
    // crash log is still on the PC until the next crash, so the first paragraph says where. Qwen's draft had this as a
    // fourth paragraph, which repeated the first one's request; merged on Onno's screenshot of test build 4 ("looks
    // good"). The names are the mod's own (W3CrashFix-report.html, written next to the mod in bin\x64_dx12).
    "The last crash of The Witcher 3: Wild Hunt Remastered was one we do not know yet. The most useful help now is "
    "to send the crash log. It is still on your PC until the next crash: open the report page W3CrashFix-report.html "
    "in the game's bin\\x64_dx12 folder and use its Send button.\r\n"
    "\r\n"
    "For the NEXT time this crash happens, you can switch on a crash dump: it shows what the game was working on "
    "when it crashed, much more than the log can. It can contain bits of the game's memory, such as file paths with "
    "your Windows user name, which is why it is off by default and you choose whether to send it.\r\n"
    "\r\n"
    "Nothing is sent by the mod itself: it only writes W3CrashFix.crash.dmp next to the crash log. You can switch it "
    "off again at any time (CrashDump=0 in W3CrashFix.ini).";
static DWORD g_dumpsOpened;                          // when the offer appeared (GetTickCount)
static INT_PTR CALLBACK dumps_proc(HWND d, UINT m, WPARAM w, LPARAM l) {
    (void)l;
    switch (m) {
    case WM_INITDIALOG:
        SetWindowTextA(d, "W3CrashFix " W3CF_VERSION " - crash dumps");
        SetDlgItemTextA(d, ID_DUMPS_TEXT, g_dumpsText);
        SetForegroundWindow(d);
        SetFocus(GetDlgItem(d, ID_DUMPS_TEXT));       // not on a button: a key pressed to skip the game's intro must not choose
        g_dumpsOpened = GetTickCount();
        return FALSE;
    case WM_CLOSE:                             // Alt+F4: ignored, like the license window
        return TRUE;
    case WM_COMMAND:
        switch (LOWORD(w)) {                   // IDCANCEL (Esc) is ignored on purpose
        case IDOK:                             // Enter: the same as the Yes button, for players without a mouse - but
            if (GetTickCount() - g_dumpsOpened < 3000) return TRUE;   // not in the first 3 seconds (intro-skipping keys)
            /* fall through */
        case ID_DUMPS_YES:                     // Yes: switch CrashDump on (start_work, right after, will load dbghelp.dll)
            // For THIS session too (fix, 10 Dec 2026, from a player's report of 9 Dec): load_settings read CrashDump
            // before the offer, so writing the ini alone left g_dumpWanted at 0 until the next game start - no dump,
            // and the crash report still said "the next game start will offer to switch on CrashDump".
            g_dumpWanted = 1;
            if (ini_set(L"CrashDump", "1")) logf("crash dumps: switched on by the offer at game start (CrashDump=1 in W3CrashFix.ini), from this session on");
            else logf("crash dumps: said yes, but W3CrashFix.ini could not be written (error %lu); on for this session only", GetLastError());
            ini_set(L"UnknownCrashPending", "0");
            EndDialog(d, 1);
            return TRUE;
        case ID_DUMPS_NO:                      // No: ask again only after another unknown crash
            ini_set(L"UnknownCrashPending", "0");
            logf("crash dumps: left off by the offer at game start (CrashDump stays off; asked again only after another unknown crash)");
            EndDialog(d, 0);
            return TRUE;
        }
        break;
    }
    return FALSE;
}
// Whether the crash-dump offer is due: the last crash was unknown (UnknownCrashPending=1; "No" writes 0, so test for
// "1", not for "not empty") and crash dumps are still off. In test builds AskDumpTest=1 forces it.
static int dump_offer_due(void) {
    char mark[8]; ini_get(L"UnknownCrashPending", mark, sizeof mark);
    char cd[8]; ini_get(L"CrashDump", cd, sizeof cd);
    int due = strcmp(mark, "1") == 0 && strcmp(cd, "1") != 0;
#ifdef W3_CRASHTEST
    static int said;                                    // called twice on a normal start (DllMain, then ask_dump_window): log once
    char ut[8]; ini_get(L"UnknownCrashTest", ut, sizeof ut);          // see UnknownCrashTest in crash_report
    if (!due && strcmp(ut, "1") == 0 && strcmp(mark, "1") == 0) { due = 1; if (!said++) logf("TEST: UnknownCrashTest=1 in W3CrashFix.ini - offering crash dumps although CrashDump=1 is set"); }
    char tst[8]; ini_get(L"AskDumpTest", tst, sizeof tst);
    if (strcmp(tst, "1") == 0) { due = 1; if (!said++) logf("TEST: AskDumpTest=1 in W3CrashFix.ini - showing the crash-dump offer without a previous unknown crash"); }
#endif
    return due;
}
static void ask_dump_window(void) {
    if (dump_offer_due()) {
        static DWORD buf[256];                                     // DWORD array: correctly aligned for the template
        memset(buf, 0, sizeof buf);
        DLGTEMPLATE *t = (DLGTEMPLATE *)buf;
        t->style = DS_SETFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP | WS_CAPTION;
        t->dwExtendedStyle = WS_EX_TOPMOST;                        // stays visible on top of the game's window
        // Sizes (dialog units) from Onno's screenshot of the first test (30 Nov 2026): the text needs about 80 units at
        // 300 wide; the buttons had a gap above and below them ("not too much though") - 6 units above, 10 below. The
        // second-chance paragraph (3.1.0, Onno, 30 Nov 2026) adds a blank line plus wrapped lines, about 40 units: the
        // text, the buttons and the dialog all grow by 40, so those two gaps stay what they were.
        t->cdit = 3; t->cx = 300; t->cy = 141;        // 30 Nov, after test build 4: 12 text rows of about 8.4 units, 8 above the buttons, 10 below
        WORD *p = (WORD *)(t + 1);
        *p++ = 0; *p++ = 0; *p++ = 0;
        *p++ = 9;
        for (const wchar_t *f = L"Segoe UI"; *f; f++) *p++ = *f;
        *p++ = 0;
        p = dlg_item(p, SS_LEFT, 7, 7, 286, 104, ID_DUMPS_TEXT, 0x82, L"");
        p = dlg_item(p, BS_PUSHBUTTON | WS_TABSTOP, 7, 116, 140, 15, ID_DUMPS_YES, 0x80, L"Yes, switch it on");
        p = dlg_item(p, BS_PUSHBUTTON | WS_TABSTOP, 153, 116, 140, 15, ID_DUMPS_NO, 0x80, L"No, keep it off");
        INT_PTR r = DialogBoxIndirectParamW(g_hmod, t, NULL, dumps_proc, 0);
        if (r < 0) logf("crash dumps: the offer could not be shown (error %lu)", GetLastError());
    }
}
// Run on its own thread once DllMain has returned (a dialog cannot be shown safely while Windows is still loading
// the mod). Used on the "already accepted" start: the license was accepted on an earlier session, so the mod does
// not go through license_thread. The offer must still come before the game's window, so the game is held (the same
// way as for the license) and this thread shows the offer, then releases the game and starts the mod, in that order.
static DWORD WINAPI offer_then_work(LPVOID unused) {
    (void)unused;
    ask_dump_window();
    release_game();
    start_work();
    return 0;
}
static DWORD WINAPI license_thread(LPVOID unused) {
    (void)unused;
    logf("license: asking the user to accept the license (GNU GPL v3 or later)");
    if (g_licOlder) logf("license: an acceptance of an earlier license text was found - the window says that the license has changed");
    int r = license_dialog();
    if (r == 1) {
        if (ini_set(L"LicenseAccepted", W3CF_LICENSE_ID)) logf("license: accepted (saved in W3CrashFix.ini; the dialog will not be shown again unless the license changes)");
        else logf("license: accepted, but W3CrashFix.ini could not be written (error %lu) - the dialog will return", GetLastError());
        ini_note_settings(); ini_space_settings();                  // the new line gets its explanation and its blank line now
        g_accepted = 1;
        if (g_dredWanted && g_cwSlot) dred_switch_on((LPVOID)1);    // the game is still held before its window: see dred_switch_on
        ask_dump_window();                                          // the game is still held: the offer appears before the game's window
        start_work();
    } else if (r == 3) {
        wchar_t to[MAX_PATH]; lstrcpyW(to, g_dir); lstrcatW(to, L"W3CrashFix.removed");
        DeleteFileW(g_ini);                                         // the settings go too: an earlier acceptance, the report id
        char msg[900], self8[MAX_PATH * 3], to8[MAX_PATH * 3];
        WideCharToMultiByte(CP_ACP, 0, g_self, -1, self8, sizeof self8, NULL, NULL);
        WideCharToMultiByte(CP_ACP, 0, to, -1, to8, sizeof to8, NULL, NULL);
        if (MoveFileExW(g_self, to, MOVEFILE_REPLACE_EXISTING)) {   // Windows allows a rename of a loaded file, but no delete and no Recycle Bin
            logf("license: declined - the mod's file was renamed to W3CrashFix.removed and will not load again");
            snprintf(msg, sizeof msg, "W3CrashFix is switched off and will not load again.\n\nIts file was renamed to:\n%s\n\nYou can delete that file.", to8);
        } else {
            logf("license: declined - the mod's file could not be renamed (error %lu); the mod stays off for this session", GetLastError());
            snprintf(msg, sizeof msg, "W3CrashFix is switched off for this session, but its file could not be renamed.\n\nTo remove the mod, close the game and delete:\n%s", self8);
        }
        MessageBoxA(NULL, msg, g_licTitle, MB_OK | MB_ICONINFORMATION | MB_TOPMOST | MB_SETFOREGROUND);
    } else logf("license: the dialog ended without a choice - the mod stays off for this session");   // only if it could not be shown
    release_game();
    return 0;
}
#endif

// Exported by the .asi build (see w3crashfix_asi.def) so that only this one symbol is public.
const char *W3CrashFixVersion(void) { return "W3CrashFix " W3CF_VERSION " for The Witcher 3: Wild Hunt Remastered (DX12)"; }

static HANDLE open_log(const wchar_t *path) {
    // GENERIC_READ (task 31): the crash report reads THIS session's log through this same handle, not by file
    // name (a second game start renames the file). FILE_APPEND_DATA keeps the next write at the end either way.
    return CreateFileW(path, GENERIC_READ | FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                       OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}

// W3CrashFix-send-log.html (Onno, 19 Nov 2026: "unmodded games without crashes require a way to submit .activity logs",
// "so do modded games", "go with 2"). The report page only appears after a crash, so a player whose game did NOT crash
// had no way to send a log. This page is written at every game start next to the mod and is never opened by the mod:
// the player opens it from the game's bin\x64_dx12 folder (README and Nexus say so). It has the same Send button as the
// report page, for W3CrashFix.activity.log. On a game older than patch 5.02 it says that the game should be updated
// first (since 3.0.0: only reports from 5.02 or newer are looked at). Nothing is sent by the mod.
static void write_send_page(void) {
    wchar_t path[MAX_PATH];
    HANDLE f = create_in_dir(L"W3CrashFix-send-log.html", path);
    if (f == INVALID_HANDLE_VALUE) { logf("send page: could not write W3CrashFix-send-log.html (%lu)", GetLastError()); return; }
    char dir8[3 * MAX_PATH], dirEsc[4 * MAX_PATH];
    WideCharToMultiByte(CP_UTF8, 0, g_dir, -1, dir8, sizeof dir8, NULL, NULL);
    html_esc(dir8, dirEsc, sizeof dirEsc);
    put(f, "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\"><title>Send your W3CrashFix log</title><style>"
           "body{font:16px/1.5 Segoe UI,Arial,sans-serif;max-width:860px;margin:32px 40px;padding:0 16px;box-sizing:border-box;background:#16181c;color:#e8e6e3}"
           "h1{font-size:26px;margin:0 0 4px}a{color:#8ab4f8}"
           ".b{display:inline-block;margin:6px 10px 6px 0;padding:10px 18px;border-radius:6px;border:0;background:#c8102e;color:#fff;font:inherit;font-weight:600;text-decoration:none;cursor:pointer}"
           ".g{background:#30363d;padding:6px 12px;font-weight:400}code{background:#0d0e11;padding:2px 5px;border-radius:4px}.s{color:#9aa0a6;font-size:14px}li{margin:4px 0}"
           ".o{background:#3a2a00;border:1px solid #b8860b;border-radius:6px;padding:10px 14px}"
           // Send button always in view (Onno, 20 Nov 2026: "the send button should always be visible. i had to scroll down"): its line sticks to the bottom of the window until the page is scrolled past it
           ".sb{position:sticky;bottom:0;margin:0;padding:10px 0;background:#16181c;border-top:1px solid #2c3036;z-index:1}"
           "</style></head><body><h1>Send your W3CrashFix log</h1>"
           "<p><b>Every log is welcome, also from a game that did not crash</b>, with or without other mods. A session without a crash "
           "shows how the game behaves when all goes well, and can be compared with sessions that crashed. "
           "Logs of both, with and without mods, from the same PC are especially helpful.</p>");
    if (g_oldGame)
        put(f, "<p class=\"o\"><b>Please update the game first.</b> This game is older than patch 5.02. That patch fixes a crash in the "
               "game itself, and we only look at logs and crash reports from game version 5.02 or newer. "
               // Onno, 30 Nov 2026: "remind them that doing so is useless, their files will be deleted without analysing them"
               "W3CrashFix keeps working here and the log is yours to read. <b>Only sending a file from this game version is of no use: "
               "it is deleted without being analysed.</b></p>");
    put(f, "<p class=\"s\">This page is a file on your own PC, not a website: look at the address bar, it starts with <code>file:</code>. "
           "The mod itself never connects to the internet. Only your browser does, and only when you click the button.</p>"
           "<p><b>The file to send:</b><br><code>");
    put(f, dirEsc);
    put(f, "W3CrashFix.activity.log</code><br><span class=\"s\">It holds the session that is running now, or the last one if the game is closed. "
           "Best sent after you close the game and before you start it again: at the next start it is renamed to "
           "<code>W3CrashFix.activity.previous.log</code> (you can send that one instead), and the start after that replaces it.</span></p>"
           // 3.5.0 (Onno, 7 Dec 2026: "Yes, write both"): three uploads in a few days held this page instead of, or next to, the
           // log. Windows hides file endings by default, so the two look alike in a file window.
           "<p class=\"o\"><b>Please send the log, not this page.</b> This page (<code>W3CrashFix-send-log</code>) only helps you send the log; "
           "there is no log in it. If you pick the file yourself, choose <code>W3CrashFix.activity</code>. Windows may show it with "
           "<code>.log</code> at the end.</p>"
           "<p class=\"sb\"><a class=\"b\" target=\"_blank\" rel=\"noopener\" href=\"" W3CF_UPLOAD_URL "\" data-p=\"");
    put(f, dirEsc);
    put(f, "W3CrashFix.activity.log\" onclick=\"cp(this)\">Send the activity log</a> <span class=\"s\" id=\"c\"></span></p>"
           "<p><b>How it works</b></p><ol>"
           "<li>Click the button. A pCloud page opens, and the log's path is copied. If the page shows a cookie notice, answer it first; it can cover the buttons.</li>"
           "<li>On that page, click <b>Click Here to Add Files</b>. In the window that opens, press Ctrl+V and then Enter.</li>"
           "<li>Type any name you like. A made-up one is fine.</li>"
           "<li>Click Upload. When you see &quot;Files are uploaded!&quot;, you are done and can close that tab.</li></ol>"
           "<p class=\"s\">pCloud then offers you an account. You don't need one.</p>"
           // Onno, 20 Nov 2026: "inform the user that accidentally uploading a wrong file is not a big problem"
           "<p class=\"s\">Sent the wrong file by mistake? No problem: anything that isn't a W3CrashFix log or crash dump is deleted. You can just send the right file afterwards.</p>"
           "<p class=\"s\">Ctrl+V pasted nothing? <button class=\"b g\" data-p=\"");
    put(f, dirEsc);
    put(f, "W3CrashFix.activity.log\" onclick=\"cp(this)\">Copy the file's path</button> and paste it again into the &quot;File name&quot; box.</p>"
           "<p class=\"s\">Did the game crash? Then send the crash log instead: W3CrashFix opens a report page for it after the crash. "
           "You can open that page again: it is <code>W3CrashFix-report.html</code>, in the same folder as this page.</p>"
           "<p class=\"s\">What is sent: only the file you pick, and the name you type on the upload page. The log is technical data, which can "
           "include the folder the game is installed in, the folder names of your in-game mods and the file names of other DLL and ASI mods in "
           "the game folder. Only the mod's author can see uploaded files. "
           "The &quot;report id&quot; in it is a random number made on your PC, so that several logs from the same machine/installation can be "
           "recognised; W3CrashFix puts nothing about you in it. A log sent this way can't be answered. For questions, use the "
           "<a target=\"_blank\" rel=\"noopener\" href=\"https://www.nexusmods.com/witcher3/mods/15624?tab=posts\">posts on Nexus Mods</a> or the "
           "<a target=\"_blank\" rel=\"noopener\" href=\"https://github.com/Havoc104/W3CrashFix/issues\">issues on GitHub</a>.</p>"
           "<p class=\"s\">W3CrashFix writes this page at every game start; the installer's Uninstall removes it.</p>"
           "<script>function cp(b){var t=b.getAttribute('data-p'),a=document.createElement('textarea');"
           "a.value=t;document.body.appendChild(a);a.select();try{document.execCommand('copy')}catch(e){}document.body.removeChild(a);"
           "if(navigator.clipboard&&navigator.clipboard.writeText){navigator.clipboard.writeText(t).catch(function(){})}"
           "if(b.tagName=='A'){document.getElementById('c').textContent='The path is copied: paste it with Ctrl+V on the upload page.'}"
           "else{b.textContent='Path copied'}}</script></body></html>");
    CloseHandle(f);
    logf("send page: W3CrashFix-send-log.html written (open it to send this log, also without a crash)");
}

// Everything the mod does: crash report, heap statistics. Runs only after the license is accepted.
// The on-screen message (3.7.0; Onno, 10 Dec 2026: "we need a way for the player to know that this "guard" stepped in
// while they are playing the game ... without the need to install an extra mod", then "we better hook it"). When the
// processor error retry lets the game carry on, the player sees it for about 12 seconds, so they can save in a new slot
// and restart. The game's own popups are script functions a native mod cannot reach, so this is a small window of our
// own on top of the game: layered (see-through), topmost, never active (WS_EX_NOACTIVATE, MA_NOACTIVATE) and
// click-through (WS_EX_TRANSPARENT, HTTRANSPARENT), so it cannot take the focus, the mouse or the keyboard from the game
// and it does not touch the game's picture. Only with CpuErrorRetry=1: then one thread waits on an event and costs
// nothing until the retry sets it (the exception handler itself only calls SetEvent). gdi32 is loaded when needed, so
// the mod's import list stays as it was. Anything that fails is logged and the message is skipped; the game goes on.
typedef HFONT (WINAPI *CreateFontW_t)(int, int, int, int, int, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, LPCWSTR);
typedef HGDIOBJ (WINAPI *SelectObject_t)(HDC, HGDIOBJ);
typedef COLORREF (WINAPI *SetTextColor_t)(HDC, COLORREF);
typedef int (WINAPI *SetBkMode_t)(HDC, int);
typedef HBRUSH (WINAPI *CreateSolidBrush_t)(COLORREF);
typedef BOOL (WINAPI *DeleteObject_t)(HGDIOBJ);
static struct { CreateFontW_t font; SelectObject_t sel; SetTextColor_t color; SetBkMode_t bk; CreateSolidBrush_t brush; DeleteObject_t del; } g_gdi;
static wchar_t g_msgText[400];
static HFONT g_msgFontT, g_msgFontB;                 // title and body
#define W3CF_MSG_MS 12000
// Debug of the freeze in Onno's game (3.7.0 test2, 10 Dec 2026: after F6 the game froze, no message line, even the
// [30s] lines stopped). Crash-test builds log each step of the message, and a watchdog thread notices a step that does
// not end within 8 s: it logs "STUCK at step ..." and writes W3CrashFix.hang.dmp (all threads' call stacks; needs
// CrashDump=1), so the next freeze shows where it hangs. Release builds: the steps cost nothing.
static volatile LONG g_msgStep;                      // 0 = nothing running; else the step in progress
static volatile LONG g_msgStepT;                     // GetTickCount() when that step began
static const char *volatile g_msgStepName;
#ifdef W3_CRASHTEST
#define MSG_STEP(n, name) do { g_msgStepName = name; g_msgStepT = (LONG)GetTickCount(); InterlockedExchange(&g_msgStep, n); logf("on-screen message: step %d, %s", n, name); } while (0)
#else
#define MSG_STEP(n, name) do { } while (0)
#endif
static int g_msgPad;                                 // inner padding in pixels (about one line of the body font)
static void msg_paint(HWND h, HDC dc) {
    MSG_STEP(20, "painting (WM_PAINT)");
    RECT r; GetClientRect(h, &r);
    HBRUSH bg = g_gdi.brush(RGB(22, 19, 16)), gold = g_gdi.brush(RGB(176, 146, 88));
    FillRect(dc, &r, bg);
    FrameRect(dc, &r, gold);
    RECT in = r; InflateRect(&in, -3, -3); FrameRect(dc, &in, gold);   // a double golden frame, like the game's boxes
    g_gdi.bk(dc, TRANSPARENT);
    int pad = g_msgPad;                                      // the same padding msg_show measured the window with
    RECT t = { r.left + pad, r.top + pad / 2 + 3, r.right - pad, r.bottom - pad / 2 - 3 };
    HGDIOBJ old = g_gdi.sel(dc, g_msgFontT);
    g_gdi.color(dc, RGB(214, 180, 108));
    RECT tt = t; DrawTextW(dc, L"W3CrashFix", -1, &tt, DT_CENTER | DT_TOP | DT_SINGLELINE | DT_CALCRECT);
    tt.left = t.left; tt.right = t.right; DrawTextW(dc, L"W3CrashFix", -1, &tt, DT_CENTER | DT_TOP | DT_SINGLELINE);
    g_gdi.sel(dc, g_msgFontB);
    g_gdi.color(dc, RGB(236, 226, 204));
    RECT b = { t.left, tt.bottom + pad / 3, t.right, t.bottom };
    DrawTextW(dc, g_msgText, -1, &b, DT_CENTER | DT_TOP | DT_WORDBREAK);
    g_gdi.sel(dc, old);
    g_gdi.del(bg); g_gdi.del(gold);
    MSG_STEP(21, "painted");
}
static LRESULT CALLBACK msg_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_NCHITTEST: return HTTRANSPARENT;                 // the mouse goes through to the game
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); msg_paint(h, dc); EndPaint(h, &ps); return 0; }
    case WM_TIMER: DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static void msg_show(void) {
    g_msgAsked = 0;
    MSG_STEP(1, "woken by the retry");
    LONG n = g_cpuRetries; if (n > W3CF_CPU_RETRY_MAX) n = W3CF_CPU_RETRY_MAX;
    _snwprintf(g_msgText, sizeof g_msgText / sizeof g_msgText[0] - 1,
               L"A processor error was caught and the game carried on (%ld of %d this session).\nSave in a new slot, then restart the game when you can.",
               (long)n, W3CF_CPU_RETRY_MAX);
    // Where: the monitor of the game's window (the one of its swap chain, else this program's window in front), near
    // the top and centred; the size follows the screen height, so it reads the same at 1080p and 4K.
    MSG_STEP(2, "finding the game window and its screen");
    HWND gw = g_gameWnd;
    if (!gw) { HWND f = GetForegroundWindow(); DWORD pid = 0; GetWindowThreadProcessId(f, &pid); if (pid == GetCurrentProcessId()) gw = f; }
    HMONITOR mon = MonitorFromWindow(gw, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = { sizeof mi };
    if (!GetMonitorInfoW(mon, &mi)) { logf("on-screen message: skipped, the screen could not be found"); return; }
    int sw = mi.rcMonitor.right - mi.rcMonitor.left, sh = mi.rcMonitor.bottom - mi.rcMonitor.top;
    // Size (Onno, 11 Dec 2026, after test5: "i want the hooked window to have a smaller font and no cut lines. it
    // could also be smaller"): a smaller font (36 px at 4K, 18 px at 1080p), and the window is measured around its
    // text, so each sentence stays on one line and nothing is cut off. Only on a very narrow screen does it wrap, and
    // then the height is measured with the wrapping.
    int fh = sh / 60; if (fh < 14) fh = 14;
    MSG_STEP(3, "making the fonts (CreateFontW)");
    // Made again when the screen height changed since the last message (Onno, 11 Dec 2026, test6: "it doesn't scale
    // with resolution. i switched from 2160 to 1080 and at 1080 the window is way too big" - the 4K fonts were kept).
    static int fontFh;
    if (fh != fontFh) {
        if (g_msgFontT) { g_gdi.del(g_msgFontT); g_msgFontT = NULL; }
        if (g_msgFontB) { g_gdi.del(g_msgFontB); g_msgFontB = NULL; }
        fontFh = fh;
    }
    if (!g_msgFontT) g_msgFontT = g_gdi.font(-(fh * 6 / 5), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Georgia");
    if (!g_msgFontB) g_msgFontB = g_gdi.font(-fh, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Georgia");
    int pad = fh; g_msgPad = pad;
    RECT tm = {0, 0, 0, 0}, bm = {0, 0, 0, 0};
    HDC mdc = GetDC(NULL);
    if (mdc) {
        HGDIOBJ o = g_gdi.sel(mdc, g_msgFontT);
        DrawTextW(mdc, L"W3CrashFix", -1, &tm, DT_CALCRECT | DT_SINGLELINE);
        g_gdi.sel(mdc, g_msgFontB);
        DrawTextW(mdc, g_msgText, -1, &bm, DT_CALCRECT);
        int maxw = sw * 9 / 10 - 2 * pad;
        if (bm.right > maxw) { bm.left = bm.top = 0; bm.right = maxw; bm.bottom = 0; DrawTextW(mdc, g_msgText, -1, &bm, DT_CALCRECT | DT_WORDBREAK); }
        g_gdi.sel(mdc, o);
        ReleaseDC(NULL, mdc);
    }
    if (bm.right <= 0 || bm.bottom <= 0) { bm.right = sw * 40 / 100; bm.bottom = fh * 3; }   // measuring failed: a safe size
    if (tm.bottom <= 0) tm.bottom = fh * 3 / 2;
    int ww = (bm.right > tm.right ? bm.right : tm.right) + 2 * pad + 8;
    int wh = tm.bottom + pad / 3 + bm.bottom + pad + 6;      // matches msg_paint: pad/2 + 3 above, pad/2 + 3 below
    int x = mi.rcMonitor.left + (sw - ww) / 2, y = mi.rcMonitor.top + sh / 12;
    MSG_STEP(4, "registering the window class");
    static ATOM cls;
    if (!cls) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = msg_proc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"W3CrashFixMessage";
        wc.hCursor = NULL;
        cls = RegisterClassW(&wc);
        if (!cls) { logf("on-screen message: skipped, its window class could not be registered (error %lu)", GetLastError()); return; }
    }
    HWND before = GetForegroundWindow();
    MSG_STEP(5, "creating the window (CreateWindowExW)");
    HWND h = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                             L"W3CrashFixMessage", L"W3CrashFix", WS_POPUP, x, y, ww, wh, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!h) { logf("on-screen message: skipped, its window could not be made (error %lu)", GetLastError()); return; }
    MSG_STEP(6, "see-through (SetLayeredWindowAttributes)");
    SetLayeredWindowAttributes(h, 0, 235, LWA_ALPHA);         // a touch see-through
    MSG_STEP(7, "showing it (ShowWindow)");
    ShowWindow(h, SW_SHOWNOACTIVATE);
    MSG_STEP(8, "on top (SetWindowPos TOPMOST)");
    SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    MSG_STEP(9, "timer (SetTimer)");
    SetTimer(h, 1, W3CF_MSG_MS, NULL);
    logf("on-screen message: shown for %d s (%dx%d at %d,%d), retry %ld of %d; the window in front %s",
         W3CF_MSG_MS / 1000, ww, wh, x, y, (long)n, W3CF_CPU_RETRY_MAX, GetForegroundWindow() == before ? "stayed in front" : "CHANGED");
    MSG m;
    MSG_STEP(10, "message loop");
    InterlockedExchange(&g_msgStep, 0);                      // waiting for messages is not a step
    while (GetMessageW(&m, NULL, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); InterlockedExchange(&g_msgStep, 0); }
    MSG_STEP(30, "closed after its time");
    InterlockedExchange(&g_msgStep, 0);
}
#ifdef W3_CRASHTEST
static DWORD WINAPI msg_watchdog(LPVOID unused) {
    (void)unused;
    for (;;) {
        Sleep(1000);
        LONG st = g_msgStep;
        if (g_msgAsked && (LONG)GetTickCount() - g_msgAskedT >= 8000) {
            st = -1; g_msgAsked = 0;
            logf("on-screen message: STUCK - its thread did not wake within 8 s of the retry");
        } else if (!st || (LONG)GetTickCount() - g_msgStepT < 8000) continue;
        else logf("on-screen message: STUCK at step %ld (%s) for 8 s", (long)st, g_msgStepName ? g_msgStepName : "?");
        if (g_mdwd) {
            wchar_t p[MAX_PATH]; lstrcpyW(p, g_dir); lstrcatW(p, L"W3CrashFix.hang.dmp");
            HANDLE f = CreateFileW(p, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            if (f != INVALID_HANDLE_VALUE) {
                logf("on-screen message: writing W3CrashFix.hang.dmp (call stacks of all threads) ...");
                BOOL ok = g_mdwd(GetCurrentProcess(), GetCurrentProcessId(), f, (MINIDUMP_TYPE)(MiniDumpWithThreadInfo | MiniDumpScanMemory), NULL, NULL, NULL);
                DWORD sz = GetFileSize(f, NULL); CloseHandle(f);
                logf("on-screen message: hang dump %s (%lu KB)", ok ? "written" : "FAILED", (unsigned long)(sz / 1024));
            } else logf("on-screen message: could not create W3CrashFix.hang.dmp (%lu)", GetLastError());
        } else logf("on-screen message: no hang dump (CrashDump=0 or dbghelp.dll not loaded)");
        if (st > 0) {
            while (g_msgStep == st) Sleep(1000);             // once per stuck step
            logf("on-screen message: step %ld ended after all", (long)st);
        }
    }
}
#endif
static DWORD WINAPI msg_thread(LPVOID unused) {
    (void)unused;
    HMODULE g = LoadLibraryW(L"gdi32.dll");
    if (g) {
        g_gdi.font = (CreateFontW_t)(void *)GetProcAddress(g, "CreateFontW");
        g_gdi.sel = (SelectObject_t)(void *)GetProcAddress(g, "SelectObject");
        g_gdi.color = (SetTextColor_t)(void *)GetProcAddress(g, "SetTextColor");
        g_gdi.bk = (SetBkMode_t)(void *)GetProcAddress(g, "SetBkMode");
        g_gdi.brush = (CreateSolidBrush_t)(void *)GetProcAddress(g, "CreateSolidBrush");
        g_gdi.del = (DeleteObject_t)(void *)GetProcAddress(g, "DeleteObject");
    }
    if (!g_gdi.font || !g_gdi.sel || !g_gdi.color || !g_gdi.bk || !g_gdi.brush || !g_gdi.del) {
        logf("on-screen message: off, gdi32.dll could not be loaded; the retry still works and is logged");
        return 0;
    }
    for (;;) {
        WaitForSingleObject(g_msgEvent, INFINITE);
        msg_show();                                          // a retry during the message shows it again after, with the new count
    }
}
static void start_work(void) {
    if (g_cpuRetry && !g_msgEvent) {                     // the on-screen message (see there): only with the retry on
        g_msgEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
        HANDLE g = g_msgEvent ? CreateThread(NULL, 0, msg_thread, NULL, 0, NULL) : NULL;
        if (g) CloseHandle(g); else logf("on-screen message: off, its thread could not be started (error %lu); the retry still works and is logged", GetLastError());
#ifdef W3_CRASHTEST
        HANDLE wd = g ? CreateThread(NULL, 0, msg_watchdog, NULL, 0, NULL) : NULL;
        if (wd) CloseHandle(wd);
#endif
    }
    char opv[8]; ini_get(L"OpenReportPage", opv, sizeof opv);
    if (!opv[0]) ini_set(L"OpenReportPage", "1");        // make the setting visible to anyone who opens the file
    char olf[8]; ini_get(L"OpenLogFolder", olf, sizeof olf);
    if (!olf[0]) ini_set(L"OpenLogFolder", "0");         // visible, off by default
    char gcd[8]; ini_get(L"GpuCrashDetails", gcd, sizeof gcd);
    if (!gcd[0]) ini_set(L"GpuCrashDetails", "0");       // the same, for the GPU details (off by default, see load_settings)
    if (g_dredWanted) {                                  // before the game creates its graphics device; init waits for that
        HANDLE g = CreateThread(NULL, 0, dred_switch_on, NULL, 0, NULL);
        if (g) CloseHandle(g);
    }
    char cdv[8]; ini_get(L"CrashDump", cdv, sizeof cdv);
    if (!cdv[0]) ini_set(L"CrashDump", "0");             // visible, off by default (see "crash dump")
    if (g_dumpWanted) {                                  // dbghelp.dll is loaded now, never during a crash
        HANDLE g = CreateThread(NULL, 0, dump_load, NULL, 0, NULL);
        if (g) CloseHandle(g);
    }
    // The game bug guard's setting (see "game bug guard"): written before ini_note_settings, so that a new
    // W3CrashFix.ini gets its explanation at the first game start too (3.3.0 wrote it after, so the note only
    // came at the second start; Onno, 3 Dec 2026: "GameBugGuard=1 has no explanation").
    char sgv[8]; ini_get(L"GameBugGuard", sgv, sizeof sgv);
    if (!sgv[0]) ini_set(L"GameBugGuard", "1");          // visible, on by default
    char crv[8]; ini_get(L"CpuErrorRetry", crv, sizeof crv);
    if (!crv[0]) ini_set(L"CpuErrorRetry", "0");         // visible, off by default (see "processor error retry")
    if (g_cpuRetry) logf("processor error retry: on (CpuErrorRetry=1 in W3CrashFix.ini, experimental): a processor error is retried at most %d times this session; the note in W3CrashFix.ini explains the risk", W3CF_CPU_RETRY_MAX);
    ini_shorten_notes();
    load_report_id();
    ini_note_settings();
    ini_space_settings();
    scan_mods();
    write_send_page();
    // The game bug guard: on unless GameBugGuard=0. Installed here, before the game loads anything.
    sg_install(strcmp(sgv, "0") != 0);
    unsigned tlTest = 0, olTest = 0;                     // the texture list and object list guards (see there), under the same setting
#ifdef W3_CRASHTEST
    char tlv[16]; ini_get(L"TextureListTestLimit", tlv, sizeof tlv); tlTest = (unsigned)strtoul(tlv, NULL, 10);
    char olv[16]; ini_get(L"ObjectListTestLimit", olv, sizeof olv); olTest = (unsigned)strtoul(olv, NULL, 10);
#endif
    tl_install(strcmp(sgv, "0") != 0, tlTest);
    ol_install(strcmp(sgv, "0") != 0, olTest);
    il_install(strcmp(sgv, "0") != 0);                   // the item lookup guard (see there), same setting
#ifdef W3_CRASHTEST
    xg_stubtest(); cpu_selftest();
#endif
    xg_install(&g_sv, strcmp(sgv, "0") != 0);            // the save text guard and the frame guard (see there), same setting
    xg_install(&g_f1, strcmp(sgv, "0") != 0);
    xg_install(&g_fr, strcmp(sgv, "0") != 0);
    so_prepare();                                        // the report thread for a stack overflow, before the handler that uses it
    guard_filter(1);                                     // installs ours; crash_notice first in line
    {                                                    // task 33: re-assert ours every 2 s (see guard_watch), also while init waits
        HANDLE gw = CreateThread(NULL, 0, guard_watch, NULL, 0, NULL);
        if (gw) CloseHandle(gw);
        else logf("crash handler: the 2 s check could not be started (error %lu) - the handler is only re-checked every 30 s", GetLastError());
    }
#ifdef W3_CRASHTEST
    logf("TEST BUILD - crash keys are enabled: Ctrl+Alt+Shift+F1 = stack overflow, F2 = no picture output, F7 = crash inside the mod, F8 = crash outside the mod, F9 = GPU crash (device removed), F6 = the processor error (with CpuErrorRetry=1: retried), F10 / F11 = the game bug of the game bug guard, F12 = call through an empty pointer, Home = the item lookup guard passes over every item (on / off), PageUp / PageDown = the game bugs of known crashes 4 / 5, 1 / 2 / 3 = the game bugs of the save text guard / the frame guard / its first check");
    HANDLE k = CreateThread(NULL, 0, crash_keys, NULL, 0, NULL);
    if (k) CloseHandle(k);
#endif
    HANDLE t = CreateThread(NULL, 0, init, NULL, 0, NULL);
    if (t) CloseHandle(t);
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r) {
    (void)r;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(h);
        g_t0 = GetTickCount();
        wchar_t p[MAX_PATH], prev[MAX_PATH];
        GetModuleFileNameW(h, p, MAX_PATH);
#ifdef W3_LICENSE
        g_hmod = h;
        lstrcpyW(g_self, p);
#endif
        wchar_t *s = wcsrchr(p, L'\\'); if (s) s[1] = 0;
        lstrcpyW(g_dir, p);
        lstrcpyW(prev, p);
        // The activity log. (Up to 1.5.0 it was W3CrashFix.log, which was easy to mix up with the crash log.)
        wchar_t old[MAX_PATH], oldPrev[MAX_PATH];
        lstrcpyW(old, p); lstrcatW(old, L"W3CrashFix.log");
        lstrcpyW(oldPrev, p); lstrcatW(oldPrev, L"W3CrashFix.previous.log");
        lstrcatW(p, L"W3CrashFix.activity.log");
        lstrcatW(prev, L"W3CrashFix.activity.previous.log");
#ifdef W3_ASI
        const char *flavor = "ASI plugin";
#else
        const char *flavor = "dinput8 proxy";
#endif
        // Only one copy may work in the game: dinput8.dll and the .asi build installed together would
        // otherwise hook everything twice. The second copy to load stays passive (and leaves the log alone).
        wchar_t name[64];
        wsprintfW(name, L"Local\\W3CrashFix-%lu", GetCurrentProcessId());
        HANDLE once = CreateMutexW(NULL, FALSE, name);
        if (once && GetLastError() == ERROR_ALREADY_EXISTS) {
            g_log = open_log(p);
            logf("==== W3CrashFix %s (%s) loaded, pid %lu: another copy is already active - this one does nothing ====",
                 W3CF_VERSION, flavor, GetCurrentProcessId());
            return TRUE;   // keep the mutex handle open for the process lifetime
        }
        // One log per game session; the previous session's log is kept (useful after a crash).
        // Logs under the old names: the last one becomes this session's "previous" log if there is none yet; the
        // rest is removed, so that no stale log is left to be read by mistake.
        int hadPrev = MoveFileExW(p, prev, MOVEFILE_REPLACE_EXISTING);
        if (!hadPrev) MoveFileExW(old, prev, MOVEFILE_REPLACE_EXISTING);
        DeleteFileW(old); DeleteFileW(oldPrev);
        g_log = open_log(p);
        logf("==== W3CrashFix %s (%s) loaded, pid %lu ====", W3CF_VERSION, flavor, GetCurrentProcessId());
        g_flavor = flavor;
        load_settings();
#ifdef W3_LICENSE
        // The license: accepted for this version in an earlier session (W3CrashFix.ini), or asked in a dialog.
        // The dialog is only for the game itself. Since 3.0.0 it is shown on every game version (before, a game
        // build the fix did not support got no dialog, because there was nothing to switch on).
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(NULL, exe, MAX_PATH);
        int ask = wcsstr(exe, L"witcher3.exe") && !accepted_this_license();
        g_accepted = !ask;
        game_version();
        cpu_info();
        if (!g_avx && g_base) AddVectoredExceptionHandler(1, avx_notice);
        if (!ask) {
            // The crash-dump offer (3.1.0): if the last session ended with an unknown crash and CrashDump is still
            // off, the offer is shown before the game's window is created, exactly like the license dialog. A dialog
            // cannot be shown safely while Windows is still loading the mod, so it runs on its own thread, and the
            // game is held (its CreateWindowExA waits on g_licDone) until the user has chosen.
            if (dump_offer_due()) {
                g_holdFor = "crash dumps";
                hold_game();
                HANDLE t = CreateThread(NULL, 0, offer_then_work, NULL, 0, NULL);   // runs once DllMain has returned
                if (t) CloseHandle(t); else { release_game(); start_work(); }
            } else start_work();
        }
        else {
            hold_game();
            HANDLE t = CreateThread(NULL, 0, license_thread, NULL, 0, NULL);   // runs once DllMain has returned
            if (t) CloseHandle(t); else release_game();
        }
#else
        game_version();
        start_work();
#endif
    }
    if (reason == DLL_PROCESS_DETACH && r != NULL) {
        // One last line when the game's own process ends (task 31: the log used to stop whether the player quit or
        // something cut the game off, and the two looked the same). r is non-NULL when the process is ending
        // (NULL means FreeLibrary or a failed load, which must not get a line). Active copy only (the passive one
        // never set g_flavor), and this session did not already report a crash (g_crashed is set in crash_filter).
        // Windows has already stopped the other threads, one may have held a lock - so one WriteFile to the handle
        // that is still open: no waiting, no locks, no heap, no C runtime, and the timestamp is written by hand
        // (logf calls snprintf, which is not safe here). This line does not prove a normal close (a game that
        // stops itself after an error also gets here), but its absence does not prove a crash.
        if (g_log != INVALID_HANDLE_VALUE && g_flavor[0] && !g_crashed) {
            static const char end[] = "game closed: the game process ended";
            char buf[160]; int n = 0;
            SYSTEMTIME st; GetLocalTime(&st);
            unsigned long up = (GetTickCount() - g_t0) / 1000; if (up > 99999) up = 99999;
            int d[6] = {st.wHour / 10, st.wHour % 10, st.wMinute / 10, st.wMinute % 10,
                        st.wSecond / 10, st.wSecond % 10};
            for (int i = 0; i < 6; i++) { buf[n++] = (char)('0' + d[i]); if (i == 1 || i == 3) buf[n++] = ':'; }
            buf[n++] = ' '; buf[n++] = '+';                        // same prefix as logf: " HH:MM:SS +"
            int fs = n; for (int i = 0; i < 5; i++) buf[fs + i] = ' ';   // a 5-wide field, right-aligned like logf
            unsigned long u = up; int col = fs + 4;                 // fill the field from the right (n stays put)
            do { buf[col--] = (char)('0' + u % 10); u /= 10; } while (u && col >= fs);   // at least one digit, so up=0 gives "    0" like logf
            n = fs + 5; buf[n++] = 's'; buf[n++] = ' '; buf[n++] = ' ';   // literal "s" + two spaces, as in logf's "+%5lus  "
            for (const char *p = end; *p; p++) buf[n++] = *p;
            buf[n++] = '\r'; buf[n++] = '\n';
            DWORD w; WriteFile(g_log, buf, n, &w, NULL);
        }
    }
    return TRUE;
}
