// Test for the unsupported-build diagnostic. Built as a program NAMED witcher3.exe that is not the game:
// it carries four of the five function patterns at "wrong" addresses and only the first 12 bytes of the fifth,
// then loads the mod (path given as the first argument). The mod must not patch anything and must log where it
// found each pattern. Run by build.ps1; the log is checked there.
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <stdio.h>
#include <d3d12.h>
#include <dxgi1_4.h>

#define CODE __attribute__((section(".text"), used))
CODE static const unsigned char pad0[64] = {0xcc};
CODE static const unsigned char f_ensure[]     = {0x40,0x53,0x48,0x83,0xec,0x20,0x03,0x11,0x48,0x8b,0xd9,0x3b,0x91,0x30,0x01,0x00,0x00,0x0f,0x8e,0x8c,0x00,0x00,0x00,0x48, 0xc3};
CODE static const unsigned char f_forcenew[]   = {0x48,0x89,0x5c,0x24,0x08,0x57,0x48,0x83,0xec,0x20,0x48,0x8d,0xb9,0xe8,0x00,0x00,0x00,0x48,0x8b,0xd9,0x48,0x8b,0x47,0x10, 0xc3};
CODE static const unsigned char f_invalidate[] = {0x48,0x81,0xc1,0x58,0x01,0x00,0x00,0x41,0xb8,0x04,0x00,0x00,0x00,0x45,0x33,0xc9,0x48,0x8b,0x41,0xf8,0x48,0x85,0xc0,0x74, 0xc3};
CODE static const unsigned char f_createpage[] = {0x48,0x89,0x5c,0x24,0x10,0x57,0x48,0x83,0xec,0x30,0x8b,0x81,0x30,0x01,0x00,0x00,0x4c,0x8d,0x4c,0x24,0x40,0x89,0x44,0x24, 0xc3};
// vecgrow: same first 12 bytes, different body -> "starts the same way"
CODE static const unsigned char f_vecgrow[]    = {0x48,0x89,0x5c,0x24,0x10,0x48,0x89,0x6c,0x24,0x18,0x48,0x89, 0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,
                                                  0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90, 0xc3};

// "Finding the code" tests (arguments "reloc" / "relocdup" <path of the real witcher3.exe 5.0.16>, since 1.8.0): before
// the mod is loaded, the six functions of the real game are copied from that file into 'area', a block in this
// program's own code, at other places than in the game, and their calls to each other are set to reach the copies.
// The mod must then find them, report them as moved and put its detour on the copy of ensure. "relocdup" also puts a
// second copy of ensure there: two places with the same code, so the mod must leave everything alone. The game's code
// is only read from the installed game at test time; none of it is in this source.
CODE static const unsigned char area[0x1800] = {0xcc};
// 'area' is declared const (so the compiler puts it in the code section), which also lets the compiler assume it never
// changes and drop or fold the writes and reads below. Everything goes through this volatile pointer instead.
static unsigned char *volatile g_area = (unsigned char *)area;
static const struct { unsigned rva, len; } g_fn[6] = {
    {0x2809760, 0xA9}, {0x2809810, 0x9C}, {0x2809BB0, 0x222}, {0x2809EF0, 0x103}, {0x28080D0, 0xE6}, {0x280ABA0, 0x1EB}};
static const struct { int from; unsigned at; int to; } g_call[] = {
    {0, 0x36, 4}, {0, 0x7D, 2}, {0, 0x92, 3}, {1, 0x27, 4}, {1, 0x69, 2}, {1, 0x83, 3}, {5, 0x159, 0}};
static unsigned g_pos[6];
static int copy_game_code(const wchar_t *exe, int dup) {
    HANDLE f = CreateFileW(exe, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) { printf("reloc: cannot open the game executable (%lu)\n", GetLastError()); return 0; }
    DWORD size = GetFileSize(f, NULL), got = 0;
    unsigned char *d = HeapAlloc(GetProcessHeap(), 0, size);
    if (!d || !ReadFile(f, d, size, &got, NULL) || got != size) { CloseHandle(f); puts("reloc: cannot read the game executable"); return 0; }
    CloseHandle(f);
    IMAGE_NT_HEADERS64 *nt = (IMAGE_NT_HEADERS64 *)(d + ((IMAGE_DOS_HEADER *)d)->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    DWORD old;
    unsigned char *a = g_area;
    if (!VirtualProtect(a, sizeof area, PAGE_EXECUTE_READWRITE, &old)) { puts("reloc: VirtualProtect failed"); return 0; }
    memset(a, 0xcc, sizeof area);
    unsigned pos = 0x40;
    for (int i = 0; i < 6; i++) {                     // in reverse order of the game, with gaps: every place is different
        int k = 5 - i;
        unsigned fo = 0;
        for (unsigned s = 0; s < nt->FileHeader.NumberOfSections; s++)
            if (g_fn[k].rva >= sec[s].VirtualAddress && g_fn[k].rva < sec[s].VirtualAddress + sec[s].SizeOfRawData)
                fo = sec[s].PointerToRawData + (g_fn[k].rva - sec[s].VirtualAddress);
        if (!fo || fo + g_fn[k].len > size) { puts("reloc: function outside the file"); return 0; }
        g_pos[k] = pos;
        memcpy(a + pos, d + fo, g_fn[k].len);
        pos += (g_fn[k].len + 0x30) & ~0xfu;
    }
    if (dup) memcpy(a + pos, a + g_pos[0], g_fn[0].len);   // a second ensure
    for (unsigned c = 0; c < sizeof g_call / sizeof g_call[0]; c++) {
        int rel = (int)g_pos[g_call[c].to] - (int)(g_pos[g_call[c].from] + g_call[c].at + 4);
        memcpy(a + g_pos[g_call[c].from] + g_call[c].at, &rel, 4);
    }
    VirtualProtect(a, sizeof area, old, &old);
    FlushInstructionCache(GetCurrentProcess(), a, sizeof area);
    printf("reloc: ensure copied to w3+0x%X\n", (unsigned)(a + g_pos[0] - (unsigned char *)GetModuleHandleW(NULL)));
    return 1;
}

// License dialog test (arguments "accept" / "decline"): find the mod's dialogs in this process and press their buttons.
// Control ids as in w3crashfix.c: 101 OK button, 102 "I decline" checkbox.
static HWND g_found;
static BOOL CALLBACK find_dialog(HWND w, LPARAM want) {
    DWORD pid = 0; wchar_t cls[16] = L"";
    GetWindowThreadProcessId(w, &pid);
    GetClassNameW(w, cls, 16);
    if (pid != GetCurrentProcessId() || wcscmp(cls, L"#32770") || !IsWindowVisible(w) || !IsWindowEnabled(w)) return TRUE;
    if (!GetDlgItem(w, (int)want)) return TRUE;
    g_found = w;
    return FALSE;
}
static int press(int id, int tick) {                 // waits up to 10 s for an enabled dialog with this button; tick = id of a checkbox to tick first, or 0
    for (int i = 0; i < 100; i++) {
        g_found = NULL;
        EnumWindows(find_dialog, id);
        if (g_found) {
            if (tick) SendMessageW(GetDlgItem(g_found, tick), BM_SETCHECK, BST_CHECKED, 0);
            PostMessageW(g_found, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), (LPARAM)GetDlgItem(g_found, id));
            Sleep(300);
            return 1;
        }
        Sleep(100);
    }
    printf("no dialog with button %d\n", id);
    return 0;
}

static volatile LONG g_windowMade;
static DWORD WINAPI make_window(LPVOID unused) {
    (void)unused;
    HWND w = CreateWindowExA(0, "STATIC", "test", 0, 0, 0, 10, 10, NULL, NULL, NULL, NULL);
    g_windowMade = 1;
    if (w) DestroyWindow(w);
    return 0;
}

// For "crashwin": a visible window whose thread stops answering messages.
static volatile int g_frozenShown;
static DWORD WINAPI frozen_window(LPVOID unused) {
    (void)unused;
    HWND h = CreateWindowExW(0, L"STATIC", L"W3CrashFix crash report (stand-in for a frozen game window)", WS_OVERLAPPEDWINDOW,
                             60, 60, 520, 120, NULL, NULL, GetModuleHandleW(NULL), NULL);
    ShowWindow(h, SW_SHOWNORMAL);                          // twice: the first call may be overruled by how the
    ShowWindow(h, SW_SHOWNORMAL);                          // program was started (hidden); the second one shows it
    g_frozenShown = h && IsWindowVisible(h);
    Sleep(INFINITE);                                       // never pumps messages
    return 0;
}

static volatile int g_deepStop;                         // never set: deep() calls itself until the stack is full
static __attribute__((noinline)) int deep(unsigned n) {
    volatile char b[200];
    b[n % sizeof b] = (char)n;
    return g_deepStop ? 0 : deep(n + 1) + b[n % sizeof b];
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) { puts("usage: witcher3.exe <path to W3CrashFix.asi or dinput8.dll>"); return 2; }
    volatile const unsigned char *keep[] = {pad0, f_ensure, f_forcenew, f_invalidate, f_createpage, f_vecgrow, area}; (void)keep;
    int reloc = argc > 3 && (!wcscmp(argv[2], L"reloc") || !wcscmp(argv[2], L"relocdup"));
    if (reloc && !copy_game_code(argv[3], !wcscmp(argv[2], L"relocdup"))) return 3;
    HMODULE m = LoadLibraryW(argv[1]);
    if (!m) { printf("LoadLibrary failed %lu\n", GetLastError()); return 1; }
    Sleep(300);
    puts("loaded");
    if (reloc) {                                             // did the mod put its detour (mov rax, imm64) on the copy of ensure?
        volatile const unsigned char *e = g_area + g_pos[0];
        printf("reloc: detour on the copy of ensure: %s\n", e[0] == 0x48 && e[1] == 0xB8 ? "yes" : "no");
        return 0;
    }
    if (argc > 2 && !wcscmp(argv[2], L"accept")) {           // press OK
        // The "game window": a second thread asks for a window right away. The mod must hold it until OK.
        HANDLE th = CreateThread(NULL, 0, make_window, NULL, 0, NULL);
        Sleep(1500);
        if (g_windowMade) { puts("the window was created while the dialog was still open"); return 5; }
        if (!press(101, 0)) return 4;
        if (WaitForSingleObject(th, 5000) != WAIT_OBJECT_0 || !g_windowMade) { puts("the window was not created after OK"); return 6; }
        Sleep(500);
        return 0;
    }
    if (argc > 2 && !wcscmp(argv[2], L"enter")) {            // the Enter key: ignored at first, OK after 3 seconds
        HWND dlg = NULL;
        for (int i = 0; i < 100 && !dlg; i++) { g_found = NULL; EnumWindows(find_dialog, 101); dlg = g_found; if (!dlg) Sleep(100); }
        if (!dlg) { puts("no dialog"); return 4; }
        PostMessageW(dlg, WM_COMMAND, IDOK, 0);
        Sleep(700);
        if (!IsWindow(dlg)) { puts("Enter closed the dialog right away"); return 7; }
        Sleep(3000);
        PostMessageW(dlg, WM_COMMAND, IDOK, 0);
        for (int i = 0; i < 30 && IsWindow(dlg); i++) Sleep(100);
        if (IsWindow(dlg)) { puts("Enter did not work after 3 seconds"); return 8; }
        Sleep(500);
        return 0;
    }
    // 3.1.0, arguments "dumpyes" / "dumpno": the crash-dump offer window (ids 201 Yes, 202 No in w3crashfix.c). Like
    // "accept": the game's window must be held while the offer is open and created right after the answer.
    if (argc > 2 && (!wcscmp(argv[2], L"dumpyes") || !wcscmp(argv[2], L"dumpno"))) {
        HANDLE th = CreateThread(NULL, 0, make_window, NULL, 0, NULL);
        Sleep(1500);
        if (g_windowMade) { puts("the window was created while the crash-dump offer was still open"); return 5; }
        if (!press(!wcscmp(argv[2], L"dumpyes") ? 201 : 202, 0)) return 4;
        if (WaitForSingleObject(th, 5000) != WAIT_OBJECT_0 || !g_windowMade) { puts("the window was not created after the answer"); return 6; }
        Sleep(500);
        return 0;
    }
    if (argc > 2 && !wcscmp(argv[2], L"decline")) {          // tick "I decline", press OK, then "OK" in the final message
        if (!press(101, 102) || !press(IDCANCEL, 0)) return 4;   // the one button of an MB_OK box has id 2
        Sleep(500);
        return 0;
    }
    // Argument "crashwin": like "crash", but first a second thread creates a visible window and then never answers
    // a message again, like the window of a game that is frozen in a crash. Its title even begins like the report
    // page's. The mod's window handling after a crash must neither wait for this window nor mistake it for the
    // browser; the test passes if this program ends by itself. (A test build once hung on exactly this.)
    // "crashdeepwin": the same with a stack overflow, where the mod's report and windows come from another thread.
    if (argc > 2 && (!wcscmp(argv[2], L"crashwin") || !wcscmp(argv[2], L"crashdeepwin"))) {
        HANDLE th = CreateThread(NULL, 0, frozen_window, NULL, 0, NULL);
        (void)th;
        Sleep(1000);
        if (!g_frozenShown) { puts("the frozen stand-in window is not visible, so the test would prove nothing"); return 9; }
        SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
        if (!wcscmp(argv[2], L"crashdeepwin")) return deep(0);
        *(volatile int *)0 = 1;
    }
    // Argument "crashaddon" (3.1.0 add-on hint test): load tw3se.dll from this program's folder and crash inside its
    // exported function, so the crash address and the call stack are in tw3se.dll. That makes the "Files in the call
    // stack:" line read "tw3se.dll <version>", exactly what the add_on_hints table in w3crashfix.c matches (name and
    // exact version). The .def in this folder is the export table; build.ps1 built tw3se.dll before this run.
    // An optional third argument names another file to load instead (3.4.0: "W3PtSlotFix.asi", the same test
    // add-on under that name, for the known-crash-1 wording).
    if (argc > 2 && !wcscmp(argv[2], L"crashaddon")) {
        const wchar_t *file = argc > 3 ? argv[3] : L"tw3se.dll";
        HMODULE a = LoadLibraryW(file);
        if (!a) { printf("crashaddon: %ls not loaded (%lu)\n", file, GetLastError()); return 20; }
        void (*fn)(void) = (void (*)(void))GetProcAddress(a, "Tw3seCrash");
        if (!fn) { printf("crashaddon: Tw3seCrash not found (%lu)\n", GetLastError()); return 21; }
        fn();   // the crash: the report must name tw3se.dll in the call stack
        printf("crashaddon: tw3se.dll did not crash\n");   // not reached: the crash aborts this process
        return 22;
    }
    // Argument "crashcpu" (known crash 2, the processor error): an access violation "executing" an address that is not
    // the crash address, as in the players' reports. RtlRaiseException puts its caller's address (this program, the
    // stand-in witcher3.exe) in the record as the crash address, and keeps the two parameters as given.
    // "crashcpu4" (3.5.0, the processor error retry): the same error four times in a row. With CpuErrorRetry=1 the
    // first three are retried (each call returns) and the fourth crashes; "crashcpu" with CpuErrorRetry=1 returns once
    // and the program ends without a crash (exit code 24).
    if (argc > 2 && (!wcscmp(argv[2], L"crashcpu") || !wcscmp(argv[2], L"crashcpu4"))) {
        int times = !wcscmp(argv[2], L"crashcpu4") ? 4 : 1;
        SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
        Sleep(200);
        void (WINAPI *rre)(EXCEPTION_RECORD *) = (void (WINAPI *)(EXCEPTION_RECORD *))(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlRaiseException");
        if (!rre) { printf("crashcpu: RtlRaiseException not found\n"); return 23; }
        EXCEPTION_RECORD r = {0};
        r.ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
        r.NumberParameters = 2;
        r.ExceptionInformation[0] = 8;                      // executing
        r.ExceptionInformation[1] = (ULONG_PTR)0x7FF600000000ULL;   // like a player's report: not where the program is
        for (int i = 0; i < times; i++) { rre(&r); Sleep(50); }
        Sleep(1500);                                        // 3.7.0: time for the on-screen message to be shown and logged
        printf("crashcpu: did not crash\n");
        return 24;
    }
    // Argument "crashswap" (known crash 3, no picture output): after the mod's hooks are in, ask Windows for a swap chain
    // it must refuse (flip model with one buffer), then stop with a breakpoint like the game does. "crashswapok": the same,
    // but a good swap chain is created after the bad one, so the breakpoint must NOT count as known crash 3.
    // Exit codes: 3 = no D3D12 device on this PC, 25 = the bad request was accepted, 26 = the good one failed.
    if (argc > 2 && (!wcscmp(argv[2], L"crashswap") || !wcscmp(argv[2], L"crashswapok"))) {
        SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
        ID3D12Device *dev = NULL; ID3D12CommandQueue *q = NULL; IDXGIFactory2 *fac = NULL; IDXGISwapChain1 *sc = NULL;
        HRESULT (WINAPI *cf)(REFIID, void **) = (HRESULT (WINAPI *)(REFIID, void **))(void *)GetProcAddress(LoadLibraryW(L"dxgi.dll"), "CreateDXGIFactory1");
        D3D12_COMMAND_QUEUE_DESC qd = { D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0 };
        if (!cf || FAILED(D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&dev))
            || FAILED(ID3D12Device_CreateCommandQueue(dev, &qd, &IID_ID3D12CommandQueue, (void **)&q))
            || FAILED(cf(&IID_IDXGIFactory2, (void **)&fac))) { puts("crashswap: no D3D12 device, queue or factory"); return 3; }
        Sleep(5000);                                           // the mod waits 2 s after D3D12Core.dll appears
        HWND w = CreateWindowExW(0, L"STATIC", L"test", WS_OVERLAPPEDWINDOW, 0, 0, 320, 200, NULL, NULL, GetModuleHandleW(NULL), NULL);
        DXGI_SWAP_CHAIN_DESC1 d = {0};
        d.Width = 320; d.Height = 200; d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        d.BufferCount = 1;                                     // not allowed with the flip model
        HRESULT hr = IDXGIFactory2_CreateSwapChainForHwnd(fac, (IUnknown *)q, w, &d, NULL, NULL, &sc);
        if (SUCCEEDED(hr)) { puts("crashswap: the bad swap chain was accepted"); return 25; }
        if (!wcscmp(argv[2], L"crashswapok")) {
            d.BufferCount = 2; sc = NULL;
            hr = IDXGIFactory2_CreateSwapChainForHwnd(fac, (IUnknown *)q, w, &d, NULL, NULL, &sc);
            if (FAILED(hr)) { printf("crashswapok: the good swap chain failed 0x%08lX\n", (unsigned long)hr); return 26; }
        }
        __debugbreak();
        return 27;
    }
    // Argument "crashdeep": a real stack overflow (a function that keeps calling itself). The mod must still write its
    // normal report, from another thread. "crashdeepheap": the same while this thread holds the lock of the process heap,
    // so the report thread can get stuck; this program must then still end by itself (the mod waits 40 s at most).
    if (argc > 2 && (!wcscmp(argv[2], L"crashdeep") || !wcscmp(argv[2], L"crashdeepheap"))) {
        SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
        Sleep(500);
        if (!wcscmp(argv[2], L"crashdeepheap")) HeapLock(GetProcessHeap());
        return deep(0) ? 28 : 29;                              // not reached
    }
    // Argument "crash": crash on purpose, so the mod's crash report (log line, crash log, report page) can be checked.
    if (argc > 2 && !wcscmp(argv[2], L"crash")) {
        SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);   // no Windows error dialog for this test
        Sleep(200);
        *(volatile int *)0 = 1;
    }
    // Optional second part (argument "heap"): create a D3D12 device and one shader-visible heap after the mod has
    // hooked the device, so the log gets a "create ... caller=witcher3.exe+0x..." line naming this program.
    if (argc > 2 && !wcscmp(argv[2], L"heap")) {
        ID3D12Device *dev = NULL;
        HRESULT hr = D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&dev);
        if (FAILED(hr)) { printf("no D3D12 device 0x%08lX\n", (unsigned long)hr); return 3; }
        Sleep(5000);                                           // the mod waits 2 s after D3D12Core.dll appears
        D3D12_DESCRIPTOR_HEAP_DESC hd = { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 8, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
        ID3D12DescriptorHeap *heap = NULL;
        hr = ID3D12Device_CreateDescriptorHeap(dev, &hd, &IID_ID3D12DescriptorHeap, (void **)&heap);
        printf("heap 0x%08lX\n", (unsigned long)hr);
        if (heap) ID3D12DescriptorHeap_Release(heap);
    }
    return 0;
}
