// Test add-on: a stand-in for tw3se.dll (the script extender), used only by build.ps1 to check the 3.1.0 add-on hint.
// It exports one function that crashes on purpose. The build.ps1 addon test builds this file twice, as tw3se.dll,
// with a version resource of 1.4.4.0 and of 1.4.5.0 (see Build-VersionedAddOn), then runs the stand-in game with the
// "crashaddon" argument, which loads tw3se.dll and crashes inside its exported function.
// The crash then sits inside tw3se.dll, so the call stack names "tw3se.dll <version>", which is exactly what the
// add_on_hints table in w3crashfix.c matches (name + exact version). With 1.4.4.0 the verdict must carry the hint;
// with 1.4.5.0 (a version not in the table) it must not.
// No fix, no D3D12, no hooks: only a crash, like the "crash" argument of test_diag.c.
#include <windows.h>

__declspec(dllexport) void Tw3seCrash(void) {
    SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);   // no Windows error dialog in the test
    *(volatile int *)0 = 1;                                          // the crash: inside tw3se.dll
}
