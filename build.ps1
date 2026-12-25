# Builds W3CrashFix with Zig (https://ziglang.org, any recent version; only `zig cc` is used).
#   .\build.ps1            -> build\dinput8.dll, build\W3CrashFix.asi, build\W3CrashFix-Installer.exe
#   .\build.ps1 -Package   -> also creates the release files:
#        dist\github\  asi + standalone zips, Installer.exe, source zip   (author shown as on GitHub)
#        dist\nexus\   asi + standalone + installer zips                 (author shown as on Nexus Mods;
#                                                                          Nexus only accepts archives)
#   .\build.ps1 -CrashTest  -> TEST BUILD with keys that crash the game on purpose (never for release; see w3crashfix.c)
param([switch]$Package, [switch]$CrashTest, [switch]$WindowTest, [string]$Zig)
#   .\build.ps1 -WindowTest -> after the normal tests, also tries the report page that opens after a crash, outside the
#                              game: the stand-in game crashes while one of its own windows is frozen. This OPENS the
#                              report page in your browser, so it is not part of the normal tests.
#                              Run it whenever the code that handles the report page after a crash has changed.
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
[Environment]::CurrentDirectory = $PSScriptRoot   # .NET calls with a relative path use this one, not Set-Location's
if (-not $Zig) {
    $local = Get-ChildItem tools -Recurse -Filter zig.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    $Zig = if ($local) { $local.FullName } else { 'zig' }
}
New-Item -ItemType Directory -Force build | Out-Null
if ($Package -and $CrashTest) { throw 'A crash-test build must never be packaged for release.' }

# The version stands in four places; they must agree (2.1.0 went out with installer.manifest still saying 2.0.0.0).
$verMod = [regex]::Match((Get-Content src\w3crashfix.c -Raw), '#define W3CF_VERSION "(\d+\.\d+\.\d+)-').Groups[1].Value
$verIns = [regex]::Match((Get-Content src\installer.c -Raw), '#define W3CF_VERSION\s+L"(\d+\.\d+\.\d+)-').Groups[1].Value
$verRc  = [regex]::Match((Get-Content src\installer.rc -Raw), 'FILEVERSION (\d+),(\d+),(\d+),').Groups[1..3].Value -join '.'
$verMan = [regex]::Match((Get-Content src\installer.manifest -Raw), 'name="W3CrashFix\.Installer" version="(\d+\.\d+\.\d+)\.').Groups[1].Value
if (-not $verMod -or @($verMod, $verIns, $verRc, $verMan | Select-Object -Unique).Count -ne 1) {
    throw "Version mismatch, nothing was built: w3crashfix.c $verMod, installer.c $verIns, installer.rc $verRc, installer.manifest $verMan"
}

# Privacy check before a release (Onno, 19 Nov 2026, after the 1.8.0 changelog told readers that an example id had
# been a real player's: "we need to work together to prevent this type of thing from happening again"). Nothing is
# built when a published text contains a player's report id, an upload name or another private term. The terms live
# in promo\private-terms.txt and the ids in promo\private-ids.txt; promo\ is never packaged or committed, so this
# script itself names none of them. The ids are taken from the 'Report id' lines of the crash logs that were
# already scanned and analysed (promo\pcloud-analysed.txt), when the pCloud drive is there; ids found once are kept.
function Test-Privacy {
    $terms = @(Get-Content promo\private-terms.txt, promo\endorsers.txt -ErrorAction SilentlyContinue | Where-Object { $_.Trim() -and -not $_.StartsWith('#') } | ForEach-Object { $_.Trim() })
    $idFile = 'promo\private-ids.txt'
    $ids = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    Get-Content $idFile -ErrorAction SilentlyContinue | Where-Object { $_ -match '^[0-9A-F]{16}$' } | ForEach-Object { [void]$ids.Add($_) }
    $logRoot = (Get-Content promo\pcloud-folder.txt -TotalCount 1 -ErrorAction SilentlyContinue)   # where the uploads land on this PC
    if ($logRoot -and (Test-Path -LiteralPath $logRoot)) {
        foreach ($line in Get-Content promo\pcloud-analysed.txt -ErrorAction SilentlyContinue | Where-Object { $_ -notmatch '^#' }) {
            $rel = ($line -split "`t")[1]; if (-not $rel) { continue }
            $f = Join-Path $logRoot $rel
            if (-not (Test-Path -LiteralPath $f)) { continue }
            foreach ($l in Get-Content -LiteralPath $f -TotalCount 40) {
                foreach ($m in [regex]::Matches($l, '(?i)report id:\s*\S*?([0-9A-F]{16})')) { [void]$ids.Add($m.Groups[1].Value.ToUpper()) }
            }
        }
        [IO.File]::WriteAllLines("$PWD\$idFile", [string[]]($ids | Sort-Object), (New-Object Text.UTF8Encoding $false))
    } else { 'NOTE: privacy check without the pCloud drive: only the report ids already in promo\private-ids.txt are checked' }
    if (-not $terms.Count) { throw 'Privacy check: promo\private-terms.txt is missing or empty' }
    $ver = (Select-String src\w3crashfix.c -Pattern '#define W3CF_VERSION "(.+)"').Matches[0].Groups[1].Value
    $short = $ver.Split('-')[0]
    # Everything that goes into the release files, plus the texts that go on GitHub and Nexus by hand.
    $files = @(Get-ChildItem src, .github -Recurse -File) + @(Get-Item build.ps1, Install-W3CrashFix.ps1, README.md, LICENSE, .gitignore, nexus\description.bbcode) +
             @(Get-ChildItem "promo\release-$short" -File -ErrorAction SilentlyContinue)
    $text = '\.(md|c|h|ps1|rc|manifest|def|py|yml|bbcode|txt|svg|gitignore)$|LICENSE$'
    $found = @()
    foreach ($f in $files | Where-Object { $_.Name -match $text }) {
        $t = [IO.File]::ReadAllText($f.FullName)
        foreach ($w in $terms) {
            $rx = '(?i)(?<![\w])' + [regex]::Escape($w) + '(?![\w])'
            if ($t -match $rx) { $found += "$($f.FullName.Substring($PWD.Path.Length + 1)): private term '$w'" }
        }
        foreach ($id in $ids) {   # the whole id, or its first 8 characters on their own (as in "0123ABCD...")
            if ($t -match "(?i)$id" -or $t -match "(?i)(?<![0-9A-F])$($id.Substring(0, 8))(?![0-9A-F])") { $found += "$($f.FullName.Substring($PWD.Path.Length + 1)): a player's report id ($($id.Substring(0, 4))...)" }
        }
    }
    if ($found.Count) { throw "Privacy check failed, nothing was built:`n  " + ($found -join "`n  ") }
    "Privacy check passed: $($files.Count) files, $($terms.Count) private terms, $($ids.Count) report ids"
}
if ($Package) { Test-Privacy }
$cc = @('cc', '-target', 'x86_64-windows-gnu', '-O2', '-Wall')
[string[]]$modFlags = @('-DW3_LICENSE'); if ($CrashTest) { $modFlags += '-DW3_CRASHTEST' }   # W3_LICENSE: the license dialog at game start
$guiLibs = @('-luser32', '-lkernel32', '-lshell32', '-lole32', '-ladvapi32', '-lgdi32', '-lversion')
function Run { & $Zig @args; if ($LASTEXITCODE) { throw "zig failed: $args" } }
# Fill in the PE checksum field (the linker leaves it 0; Microsoft's toolchain and signed files always set it).
Add-Type -Namespace W3 -Name Img -MemberDefinition @'
[DllImport("imagehlp.dll", CharSet = CharSet.Unicode)]
public static extern uint MapFileAndCheckSumW(string file, out uint headerSum, out uint checkSum);
'@ -ErrorAction SilentlyContinue
function Set-PeChecksum($path) {
    $full = (Resolve-Path $path).Path
    $h = 0; $c = 0
    if ([W3.Img]::MapFileAndCheckSumW($full, [ref]$h, [ref]$c) -ne 0) { throw "checksum failed: $path" }
    $b = [IO.File]::ReadAllBytes($full)
    $off = [BitConverter]::ToInt32($b, 0x3C) + 24 + 64            # PE header + COFF header + CheckSum offset
    [BitConverter]::GetBytes([uint32]$c).CopyTo($b, $off)
    [IO.File]::WriteAllBytes($full, $b)
}
$installerFlags = @('-s', '-municode', '-Wl,--subsystem,windows', '-Wl,--build-id=none')

Run @cc @modFlags -shared -o build\dinput8.dll src\w3crashfix.c src\dinput8.def -luser32 -lkernel32
Run @cc @modFlags -shared -DW3_ASI -o build\W3CrashFix.asi src\w3crashfix.c src\w3crashfix_asi.def -luser32 -lkernel32
# installer embeds both files above (see src\installer.rc), so it is built after them
Run @cc @installerFlags -o build\W3CrashFix-Installer.exe src\installer.c src\installer.rc @guiLibs
Set-PeChecksum build\W3CrashFix-Installer.exe
'Built build\dinput8.dll, build\W3CrashFix.asi and build\W3CrashFix-Installer.exe'

# 3.1.0: a crash the stand-in game counts as unknown sets UnknownCrashPending=1, and the next start would then hold the
# stand-in game with the crash-dump offer window, which nobody clicks in a build test. Clear the marker after each test crash.
function Clear-DumpOffer([string]$dir) { $ini = Join-Path $dir 'W3CrashFix.ini'; if (Test-Path $ini) { $l = @(Get-Content $ini | Where-Object { $_ -notmatch '^(UnknownCrashPending|LastCrashes)=' }); Set-Content $ini $l -Encoding ascii } }
# Test: a stand-in "witcher3.exe" that is not the game (src\test_diag.c). The mod must say which game version it sees
# ('game:' line) and - if this PC has a D3D12 device - name the caller of a descriptor heap. Since 3.0.0 the mod holds
# no fix and reads no game code, so the tests for finding and patching the game's code are gone; the log must not
# mention a fix being active or disabled. (3.2.0: the game bug guard reads two functions' bytes; see its check below.)
$t = 'build\test\diag'
New-Item -ItemType Directory -Force $t | Out-Null
Remove-Item "$t\*.log" -ErrorAction SilentlyContinue
Run @cc -municode -o "$t\witcher3.exe" src\test_diag.c -ld3d12 -ldxguid -luser32
# 3.4.0: zig writes a file date made from a hash of the file, so after a change to test_diag.c the stand-in
# could count as older than patch 5.02 by chance (it did, 5 Dec 2026: 0x54C989C9). The tests assume 5.02 or newer, so
# the date is set here to that of patch 5.02 (W3_PATCH_502_TIMESTAMP in w3crashfix.c).
$sb = [System.IO.File]::ReadAllBytes("$PWD\$t\witcher3.exe"); $pe = [BitConverter]::ToInt32($sb, 0x3C)
[BitConverter]::GetBytes([uint32]0x6B070671).CopyTo($sb, $pe + 8); [System.IO.File]::WriteAllBytes("$PWD\$t\witcher3.exe", $sb)
Copy-Item build\W3CrashFix.asi $t -Force
$licId = (Select-String src\w3cf_license.h -Pattern '#define W3CF_LICENSE_ID "(.+)"').Matches[0].Groups[1].Value
Remove-Item "$t\W3CrashFix.ini", "$t\W3CrashFix.accepted", "$t\W3CrashFix.id", "$t\W3CrashFix.noreport" -ErrorAction SilentlyContinue
# Since 3.0.0 the license dialog is shown on every game version, so the tests accept it up front, the way the installer does.
Set-Content "$t\W3CrashFix.ini" "[W3CrashFix]`r`nLicenseAccepted=$licId" -Encoding ascii
# A value from the mod's settings file (W3CrashFix.ini), or '' if the file or the key is missing.
function IniVal($file, $key) {
    if (Test-Path $file) { $m = Select-String -Path $file -Pattern "^$key=(.*)$"; if ($m) { return $m[0].Matches[0].Groups[1].Value.Trim() } }
    ''
}
$out =& "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" heap
$code = $LASTEXITCODE
$log = if (Test-Path "$t\W3CrashFix.activity.log") { Get-Content "$t\W3CrashFix.activity.log" -Raw } else { '' }
if ($log -notmatch 'game: exe timestamp 0x[0-9A-F]{8}, image size 0x[0-9A-F]+ \((older than patch 5\.02|patch 5\.02 or newer)\)') { throw 'test_diag: the log lacks the game version line' }
foreach ($gone in 'FIX DISABLED', 'ACTIVE', 'diag:', 'detour') { if ($log.Contains($gone)) { throw "test_diag: the log still mentions '$gone' (the fix is gone since 3.0.0)" } }
if ($log.Contains('license: asking')) { throw 'test_diag: the license dialog was shown although the license was accepted in W3CrashFix.ini' }
# 3.2.0, the game bug guard: the stand-in game is named witcher3.exe but has none of the game's code, so the guard must
# refuse to patch (its byte check) and say so, and the setting must be written, visible and on by default.
# 3.3.0: the code search must pass its self-test (the functions put at other places in made-up code), then
# search the stand-in game and not find the functions.
if ($log -notmatch 'game bug guard: search self-test passed') { throw 'test_diag: the game bug guard search self-test did not pass' }
if ($log -notmatch 'game bug guard: C to L search self-test passed') { throw 'test_diag: the C to L search self-test did not pass' }
if ($log -notmatch "game bug guard: not installed - the game's two functions were not found by the code search \(function A 0 times, B 0 times") { throw 'test_diag: the game bug guard did not search the stand-in game, or found something in it' }
if ($log -match 'game bug guard: on') { throw 'test_diag: the game bug guard patched a game whose code is not that of 5.0.17' }
# 3.4.0, the experimental slot limit: test builds run the real stubs on slots -1, 0, 1, 234861, 234862 and
# 1902126784 (from a player's report), the limit on and off (see sg_stubtest in w3crashfix.c).
if ($CrashTest -and $log -notmatch 'game bug guard: stub test passed') { throw "test_diag: the game bug guard's stub test did not pass: $([regex]::Match($log, 'game bug guard: stub test[^\r\n]*').Value)" }
# 3.7.0, functions C to L (the game's method table): every stub on the same slots and 561156432 (a player's crash); a bad slot
# must reach the game's function as -1 (its own "no slot"), counted (see tg_stubtest in w3crashfix.c).
if ($CrashTest -and $log -notmatch 'game bug guard: table stub test passed') { throw "test_diag: the guard's stub test for functions C to L did not pass: $([regex]::Match($log, 'game bug guard: table stub test[^\r\n]*').Value)" }
# 3.5.0, the texture list guard: not on the stand-in game (other code); test builds run its stub with room and when full.
# task-32 stage 2: the texture list code search must pass its self-test (seven made-up cases) before it is ever used -
# the stand-in game has none of the game's code, so the search runs and must say it passed, and the guard stays off.
if ($log -notmatch 'texture list guard: search self-test passed') { throw 'test_diag: the texture list guard search self-test did not pass' }
# review-7 point 4: the step-3 context line must not say "not installed" (that reads as a final answer and the
# real answer still comes), and the stand-in game has none of the code, so the real answer is "not found".
if ($log -match 'texture list guard: not installed - the game''s code') { throw 'test_diag: the texture list context line still says "not installed"' }
if ($log -notmatch 'texture list guard: not found \(off\) - the texture list code was not found') { throw 'test_diag: the texture list guard did not say it searched the stand-in game and found nothing' }
if ($log -match 'texture list guard: on') { throw 'test_diag: the texture list guard patched a game whose code is not that of 5.0.17' }
if ($CrashTest -and $log -notmatch 'texture list guard: stub test passed') { throw "test_diag: the texture list guard's stub test did not pass: $([regex]::Match($log, 'texture list guard: stub test[^\r\n]*').Value)" }
# 3.5.0, the object list guard: the same checks.
# task-32 stage 2: the object list code search must pass its self-test (nine made-up cases) before it is ever used -
# the stand-in game has none of the game's code, so the search runs and must say it passed, and the guard stays off
# (the same as the texture list check above).
if ($log -notmatch 'object list guard: search self-test passed') { throw 'test_diag: the object list guard search self-test did not pass' }
# review-7 point 4: the same as the texture list above - the context line must not say "not installed", and the
# real answer for the stand-in game (no code) is "not found".
if ($log -match 'object list guard: not installed - the game''s code') { throw 'test_diag: the object list context line still says "not installed"' }
if ($log -notmatch 'object list guard: not found \(off\) - the object list code was not found') { throw 'test_diag: the object list guard did not say it searched the stand-in game and found nothing' }
if ($log -match 'object list guard: on') { throw 'test_diag: the object list guard patched a game whose code is not that of 5.0.17' }
if ($CrashTest -and $log -notmatch 'object list guard: stub test passed') { throw "test_diag: the object list guard's stub test did not pass: $([regex]::Match($log, 'object list guard: stub test[^\r\n]*').Value)" }
# 3.9.0, the save text guard and the frame guard: not on the stand-in game (other code); test builds run both stubs, and the
# check of the instruction at the crash address on the bytes of two players' crashes. The processor line is in every log.
foreach ($g in 'save text guard', 'frame guard, first check', 'frame guard') {
    if ($log -notmatch "${g}: not installed - the game's code") { throw "test_diag: the $g did not say that the stand-in game has other code" }
    if ($log -match "${g}: on") { throw "test_diag: the $g patched a game whose code is not that of 5.0.17" }
    if ($CrashTest -and $log -notmatch "${g}: stub test passed") { throw "test_diag: the ${g}'s stub test did not pass: $([regex]::Match($log, "${g}: stub test[^\r\n]*").Value)" }
}
if ($CrashTest -and $log -notmatch 'processor error check: self-test passed') { throw "test_diag: $([regex]::Match($log, 'processor error check: [^\r\n]*').Value)" }
if ($log -notmatch 'processor: [^\r\n]+; AVX (yes|NO|SWITCHED OFF)') { throw 'test_diag: the log lacks the processor line' }
if ((IniVal "$t\W3CrashFix.ini" 'GameBugGuard') -ne '1') { throw 'test_diag: GameBugGuard=1 was not written to W3CrashFix.ini' }
# 3.5.0: the processor error retry is off by default, visible, and silent while off.
if ((IniVal "$t\W3CrashFix.ini" 'CpuErrorRetry') -ne '0') { throw 'test_diag: CpuErrorRetry=0 was not written to W3CrashFix.ini (it must be visible and off by default)' }
if ($log -match 'processor error retry') { throw 'test_diag: the log mentions the processor error retry although CpuErrorRetry=0' }
if ($log -match 'on-screen message') { throw 'test_diag: the on-screen message was set up although CpuErrorRetry=0' }
# 3.4.0: already after this FIRST start every setting line has its explanation (3.3.0 wrote GameBugGuard=1 after the
# explanations were added, so a new W3CrashFix.ini lacked that note until the second start; Onno, 3 Dec 2026).
$iniFirst = Get-Content "$t\W3CrashFix.ini" -Raw
foreach ($k in 'GpuCrashDetails', 'CrashDump', 'CpuErrorRetry', 'OpenReportPage', 'OpenLogFolder', 'GameBugGuard', 'DefaultsSet', 'ReportId', 'LicenseAccepted', 'UnknownCrashPending') {
    if ($iniFirst -match "(?m)^$k=" -and $iniFirst -notmatch "; ${k}: ") { throw "test_diag: after the first game start, $k= has no explanation in W3CrashFix.ini" }
}
# 3.5.0: an old GameBugGuard note is replaced once by the current one, the value stays. Since 3.8.0 the old note is the
# one of 3.7.0, which called the list guards "tested game version only"; 3.8.0 begins with "blocks" instead of "stops".
$oldGuard = "; GameBugGuard: 1 = W3CrashFix stops four known game bugs that can crash the game (default).`r`n; The other two (experimental, tested game version only): the game can overfill its list of`r`n; textures (seen with very many mods) and its list of objects in the world (seen without mods).`r`n; Takes effect at the next game start.`r`n"
$iniOld = [regex]::Replace($iniFirst, '(?s); GameBugGuard: .*?(?=GameBugGuard=)', $oldGuard).Replace('GameBugGuard=1', 'GameBugGuard=0')
if (-not $iniOld.Contains($oldGuard + 'GameBugGuard=0')) { throw 'test_diag: could not make an old-style GameBugGuard note for the upgrade test' }
Set-Content "$t\W3CrashFix.ini" $iniOld -Encoding ascii -NoNewline
1..2 | ForEach-Object { & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" heap | Out-Null }; $global:LASTEXITCODE = 0   # twice: replaced once only
$iniNew = Get-Content "$t\W3CrashFix.ini" -Raw
if (([regex]::Matches($iniNew, '; GameBugGuard: ')).Count -ne 1 -or $iniNew.Contains('stops four known game bugs') -or $iniNew.Contains('tested game version only): the game can overfill') -or -not $iniNew.Contains('blocks six known game bugs') -or $iniNew -notmatch '(?m)^GameBugGuard=0\r?$') { throw 'test_diag: the old GameBugGuard note was not replaced once, or its value changed' }
if ($iniNew.Replace('GameBugGuard=0', 'GameBugGuard=1') -ne $iniFirst) { throw 'test_diag: replacing the GameBugGuard note changed something else in W3CrashFix.ini' }
Set-Content "$t\W3CrashFix.ini" $iniFirst -Encoding ascii -NoNewline
'Test passed: the GameBugGuard note of an earlier version is replaced once, its value stays'
# 3.7.0: the CpuErrorRetry note of 3.5.0 to 3.6.0 is replaced once by the shorter one with the boss-fight example (Onno,
# 10 Dec 2026); the value stays.
$oldCpu = "; CpuErrorRetry: experimental. 0 = off (default). 1 = when the processor`r`n; reports an error that the game's code cannot cause.`r`n; Takes effect at the next game start.`r`n"
$iniOld = [regex]::Replace($iniFirst, '(?s); CpuErrorRetry: .*?(?=CpuErrorRetry=)', $oldCpu).Replace('CpuErrorRetry=0', 'CpuErrorRetry=1')
if (-not $iniOld.Contains($oldCpu + 'CpuErrorRetry=1')) { throw 'test_diag: could not make an old-style CpuErrorRetry note for the upgrade test' }
Set-Content "$t\W3CrashFix.ini" $iniOld -Encoding ascii -NoNewline
1..2 | ForEach-Object { & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" heap | Out-Null }; $global:LASTEXITCODE = 0   # twice: replaced once only
$iniNew = Get-Content "$t\W3CrashFix.ini" -Raw
if (([regex]::Matches($iniNew, '; CpuErrorRetry: ')).Count -ne 1 -or $iniNew.Contains('0 = off (default). 1 = when the processor') -or -not $iniNew.Contains('finish a boss fight') -or $iniNew -notmatch '(?m)^CpuErrorRetry=1\r?$') { throw 'test_diag: the old CpuErrorRetry note was not replaced once, or its value changed' }
if ($iniNew.Replace('CpuErrorRetry=1', 'CpuErrorRetry=0') -ne $iniFirst) { throw 'test_diag: replacing the CpuErrorRetry note changed something else in W3CrashFix.ini' }
Set-Content "$t\W3CrashFix.ini" $iniFirst -Encoding ascii -NoNewline
'Test passed: the CpuErrorRetry note of an earlier version is replaced once, its value stays'
# 3.7.0: a blank line after each setting (Havoc, 12 Dec 2026), and the OpenReportPage note of 3.6.0 and older, which names
# the folder window that is gone, is replaced. From an old-style file (no blank lines, old note) two starts must give
# the same file as a new one, with the value kept.
$nl = [regex]::Match($iniFirst, '(?m)^[^;\[\r\n][^=\r\n]*=[^\r\n]*\r?\n(?=[^\r\n])')
if ($nl.Success) { throw "test_diag: W3CrashFix.ini has no blank line after $($nl.Value.Trim())" }
$oldPage = "; OpenReportPage: 1 = after a crash the report page and a small folder`r`n; window open (default). 0 = nothing opens.`r`n; The crash log is saved either way.`r`n"
$iniOld = [regex]::Replace($iniFirst, '(?s); OpenReportPage: .*?(?=OpenReportPage=)', $oldPage).Replace('OpenReportPage=1', 'OpenReportPage=0') -replace '(\r\n){2,}', "`r`n"
if (-not $iniOld.Contains($oldPage + 'OpenReportPage=0')) { throw 'test_diag: could not make an old-style OpenReportPage note for the upgrade test' }
Set-Content "$t\W3CrashFix.ini" $iniOld -Encoding ascii -NoNewline
1..2 | ForEach-Object { & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" heap | Out-Null }; $global:LASTEXITCODE = 0   # twice: no blank lines pile up
$iniNew = Get-Content "$t\W3CrashFix.ini" -Raw
if ($iniNew.Replace('OpenReportPage=0', 'OpenReportPage=1').TrimEnd() -ne $iniFirst.TrimEnd()) { throw 'test_diag: an old-style W3CrashFix.ini did not become the same as a new one (blank lines, OpenReportPage note)' }
Set-Content "$t\W3CrashFix.ini" $iniFirst -Encoding ascii -NoNewline
'Test passed: a blank line after each setting in W3CrashFix.ini, also in an older file, and the old OpenReportPage note is replaced'
# 3.7.0: the explanations are wrapped wider (Havoc, 12 Dec 2026). A file with the narrow ones of 3.6.0 and older gets the
# new ones, once, with every value kept: here all notes of the new file wrapped at 72, with two values changed.
$narrow = foreach ($part in ($iniFirst.TrimEnd() -split '\r\n\r\n')) {
    $cur = ';'
    foreach ($l in ($part -split '\r\n')) {
        if (-not $l.StartsWith(';')) { if ($cur -ne ';') { $cur; $cur = ';' }; $l; continue }
        foreach ($w in ($l.Substring(1).Trim() -split ' ')) { if ($cur.Length + 1 + $w.Length -gt 72) { $cur; $cur = ';' }; $cur += " $w" }
    }
}
$iniOld = (($narrow -join "`r`n") + "`r`n").Replace('GameBugGuard=1', 'GameBugGuard=0').Replace('OpenReportPage=1', 'OpenReportPage=0')
if (@($iniOld -split '\r\n' | Where-Object { $_.Length -gt 80 }).Count -or $iniOld -eq $iniFirst) { throw 'test_diag: could not make an ini with narrow notes for the upgrade test' }
Set-Content "$t\W3CrashFix.ini" $iniOld -Encoding ascii -NoNewline
1..2 | ForEach-Object { & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" heap | Out-Null }; $global:LASTEXITCODE = 0
$iniNew = Get-Content "$t\W3CrashFix.ini" -Raw
if ($iniNew.Replace('GameBugGuard=0', 'GameBugGuard=1').Replace('OpenReportPage=0', 'OpenReportPage=1').TrimEnd() -ne $iniFirst.TrimEnd()) { throw 'test_diag: an ini with narrow notes did not become the same as a new one' }
Set-Content "$t\W3CrashFix.ini" $iniFirst -Encoding ascii -NoNewline
'Test passed: the narrow explanations of earlier versions are replaced by the wider ones, all values stay'
if ($code -eq 0) {
    if ($log -notmatch 'caller=witcher3\.exe\+0x[0-9A-F]+') { throw 'test_diag: heap caller was not named' }
    if ($log -notmatch 'driver: \d+\.\d+\.\d+\.\d+') { throw 'test_diag: the graphics driver version was not logged (2.0.0)' }
    # after 2.0.0: the other DLL and ASI files in the game folder (the stand-in game may list none or its own test files)
    if ($log -notmatch 'other files: DLL and ASI files in the game folder that are not the game''s own: ') { throw 'test_diag: the other-files line is missing' }
    # 2.0.0: the game's render settings, read from Documents\The Witcher 3\dx12user.settings (or "not found" on a PC
    # without the game); the file's path must never be in the log (it holds the Windows user name).
    if ($log -notmatch 'game settings: (ray tracing (ON|off|\?), path tracing (ON|off|\?) \||not found)') { throw 'test_diag: the game settings line is missing (2.0.0)' }
    if ($log -match 'dx12user\.settings' -and $log -notmatch 'not found \(no Documents') { throw 'test_diag: the log names the settings file path' }
    if ($log -notmatch 'module: witcher3\.exe = ') { throw 'test_diag: module path line missing' }
    # Same program run from a folder laid out like NVIDIA's downloaded DLSS files: the feature folder must show.
    $ngx = "$t\NGX\models\dlssg\versions\1\files"
    New-Item -ItemType Directory -Force $ngx | Out-Null
    Remove-Item "$ngx\*.log" -ErrorAction SilentlyContinue
    Copy-Item "$t\witcher3.exe", "$t\W3CrashFix.asi" $ngx -Force
    Set-Content "$ngx\W3CrashFix.ini" "[W3CrashFix]`r`nLicenseAccepted=$licId" -Encoding ascii   # accepted: no license dialog here
    & "$ngx\witcher3.exe" "$PWD\$ngx\W3CrashFix.asi" heap | Out-Null
    $log2 = if (Test-Path "$ngx\W3CrashFix.activity.log") { Get-Content "$ngx\W3CrashFix.activity.log" -Raw } else { '' }
    if ($log2 -notmatch 'caller=dlssg\\witcher3\.exe\+0x[0-9A-F]+') { throw 'test_diag: feature folder missing from the caller name' }
    # Crash report: the same program crashes on purpose. OpenReportPage=0 keeps the report page from opening here.
    # The setting is given the old way, as an empty W3CrashFix.noreport: the mod must take that
    # over into W3CrashFix.ini and remove the file.
    # The crash log has a folder of its own, with nothing else in it. One left in the old place by an earlier version must go.
    $clf = "$t\W3CrashFix crash report\W3CrashFix.crash.log"
    Remove-Item "$t\W3CrashFix crash report" -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item "$t\W3CrashFix-report.html", "$t\W3CrashFix.ini", "$t\W3CrashFix-send-log.html" -ErrorAction SilentlyContinue
    Set-Content "$t\W3CrashFix.ini" "[W3CrashFix]`r`nLicenseAccepted=$licId" -Encoding ascii   # accepted, as after the installer: no license dialog
    Set-Content "$t\W3CrashFix.crash.log" 'an old crash log in the old place' -Encoding ascii
    Remove-Item 'build\Mods', 'build\DLC' -Recurse -Force -ErrorAction SilentlyContinue
    Set-Content "$t\W3CrashFix.noreport" '' -Encoding ascii
    & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crash | Out-Null; Clear-DumpOffer $t
    if ($LASTEXITCODE -eq 0) { throw 'test_diag: the crash test did not crash' }
    $global:LASTEXITCODE = 0                                  # the crash was the point of this test
    # next release (task 31, part 3, a player's log, 12 Dec 2026): the close line is only for a close without a crash. This session
    # crashed, so the activity log must not have the close line (g_crashed keeps it out). The "close" test below is the
    # positive side: the time-stamped close line must be there, exactly once.
    if ((Get-Content "$t\W3CrashFix.activity.log" -Raw).Contains('game closed: the game process ended')) { throw 'test_diag: close: a session that crashed has a close line in the activity log' }
    $cl = if (Test-Path $clf) { Get-Content $clf -Raw } else { '' }
    $rp = if (Test-Path "$t\W3CrashFix-report.html") { Get-Content "$t\W3CrashFix-report.html" -Raw } else { '' }
    foreach ($need in 'W3CrashFix crash report', 'Crash: exception 0xC0000005 (access violation, writing address 0x0) at witcher3.exe+0x', 'Registers: rax=', 'r15=', 'In-game mods: none', 'Verdict: ', 'Game: ', '!!!! CRASH: exception 0xC0000005', 'not opened because OpenReportPage=0 in W3CrashFix.ini', 'mods: no in-game mods found', 'W3CrashFix.noreport was taken over into W3CrashFix.ini') {
        if (-not $cl.Contains($need) -and -not (Get-Content "$t\W3CrashFix.activity.log" -Raw).Contains($need)) { throw "test_diag: crash log lacks '$need'" }
    }
    if ((Test-Path "$t\W3CrashFix.noreport") -or (IniVal "$t\W3CrashFix.ini" 'OpenReportPage') -ne '0') { throw 'test_diag: W3CrashFix.noreport was not taken over into W3CrashFix.ini as OpenReportPage=0' }
    if (Test-Path "$t\W3CrashFix.crash.log") { throw 'test_diag: the crash log of an earlier version in the old place was not removed' }
    # 2.0.0: the GPU state line (answered by a thread of its own, so the report must still come out if D3D12 is slow)
    # and the visible GpuCrashDetails=0 default in W3CrashFix.ini.
    if ($cl -notmatch 'GPU state: [^\r\n]+') { throw 'test_diag: the crash summary has no "GPU state:" line' }
    if (-not (Get-Content "$t\W3CrashFix.activity.log" -Raw).Contains('[CRASH] GPU state: ')) { throw 'test_diag: the activity log lacks the GPU state line' }
    if ((IniVal "$t\W3CrashFix.ini" 'GpuCrashDetails') -ne '0') { throw 'test_diag: W3CrashFix.ini does not show GpuCrashDetails=0 (off by default again since 3.0.0)' }
    if ((IniVal "$t\W3CrashFix.ini" 'DefaultsSet') -ne '3') { throw 'test_diag: W3CrashFix.ini does not show DefaultsSet=3' }
    # 1.6.2: the call stack. It starts at the crash address and names at least one caller in the stand-in game.
    $csLine = ($cl -split "`r?`n" | Where-Object { $_ -like 'Call stack: *' } | Select-Object -First 1)
    $crAt = [regex]::Match($cl, 'Crash: exception [^\r\n]* at (witcher3\.exe\+0x[0-9A-F]+)').Groups[1].Value
    if (-not $csLine) { throw 'test_diag: the crash summary has no "Call stack:" line' }
    if (-not $crAt -or -not $csLine.StartsWith("Call stack: $crAt")) { throw "test_diag: the call stack does not start at the crash address ($crAt): $csLine" }
    if (([regex]::Matches($csLine, 'witcher3\.exe\+0x[0-9A-F]+')).Count -lt 2) { throw "test_diag: the call stack names no caller in the stand-in game: $csLine" }
    if (-not (Get-Content "$t\W3CrashFix.activity.log" -Raw).Contains('[CRASH] call stack: ')) { throw 'test_diag: the activity log lacks the call stack line' }
    if (@(Get-ChildItem "$t\W3CrashFix crash report").Count -ne 1) { throw 'test_diag: the crash log''s own folder must hold exactly one file' }
    # 2.0.0: files in the call stack with versions, the events line, and CrashDump=0 visible by default (no dump then).
    if ($cl -notmatch 'Files in the call stack: [^\r\n]*witcher3\.exe') { throw 'test_diag: the crash summary does not list witcher3.exe under "Files in the call stack:"' }
    if ($cl -notmatch 'Before the crash: [^\r\n]+') { throw 'test_diag: the crash summary has no "Before the crash:" line' }
    if ((IniVal "$t\W3CrashFix.ini" 'CrashDump') -ne '0') { throw 'test_diag: W3CrashFix.ini does not show CrashDump=0' }
    # 2.0.0: with CrashDump=1 the same crash also writes W3CrashFix.crash.dmp (a minidump: starts with MDMP) next to
    # the log, the log says so, and the next crash replaces it rather than leaving an old one.
    (Get-Content "$t\W3CrashFix.ini") -replace '^CrashDump=0$', 'CrashDump=1' | Set-Content "$t\W3CrashFix.ini" -Encoding ascii
    # the second crash rewrites the report page and the logs; the checks further down are about the first crash
    $keep = "$t\keep-first-crash"; New-Item -ItemType Directory -Force $keep | Out-Null
    Copy-Item "$t\W3CrashFix-report.html", "$t\W3CrashFix.activity.log", $clf $keep -Force
    & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crash | Out-Null; Clear-DumpOffer $t
    if ($LASTEXITCODE -eq 0) { throw 'test_diag: the crash dump test did not crash' }
    $global:LASTEXITCODE = 0
    $dmp = "$t\W3CrashFix crash report\W3CrashFix.crash.dmp"
    if (-not (Test-Path $dmp)) { throw 'test_diag: CrashDump=1 wrote no W3CrashFix.crash.dmp' }
    $sig = [System.Text.Encoding]::ASCII.GetString([System.IO.File]::ReadAllBytes($dmp), 0, 4)
    if ($sig -ne 'MDMP') { throw "test_diag: W3CrashFix.crash.dmp is not a minidump (starts with '$sig')" }
    if (-not (Get-Content "$t\W3CrashFix.activity.log" -Raw).Contains('crash dump: written, W3CrashFix.crash.dmp')) { throw 'test_diag: the log does not say the dump was written' }
    # With a dump listed, the report page's button says "Send the crash files"
    if (-not (Get-Content "$t\W3CrashFix-report.html" -Raw).Contains('onclick="cp(this)">Send the crash files</a>')) { throw 'test_diag: with a crash dump the report page button does not say "Send the crash files"' }
    # 3.1.0, the dump wording (B): this crash is the same plain stand-in crash as the first one (no mods, no other
    # files, 5.02+ game), so it counts as unknown even with the dump on. With a dump the box uses its "with a dump"
    # wording, and the dump is not listed as optional: it is "the part that helps most for this crash", with the
    # privacy sentence kept word for word.
    $bRp = Get-Content "$t\W3CrashFix-report.html" -Raw
    if (-not $bRp.Contains('Your crash log and the crash dump are the most useful things you can send. With them, we can look at what happened.')) { throw 'test_diag: the unknown-crash box (with a dump) lacks the crash-log-and-dump request' }
    if (-not $bRp.Contains('It helps most for this crash,')) { throw 'test_diag: for an unknown crash the dump is not listed as the part that helps most' }
    if ($bRp.Contains('optional: the crash dump')) { throw 'test_diag: for an unknown crash the dump is still listed as "optional"' }
    if (-not $bRp.Contains("and it may contain bits of the game's memory, such as file paths with your Windows user name.")) { throw 'test_diag: the privacy sentence of the crash dump is not kept word for word' }
    "Test passed: crash dump with CrashDump=1 ($([math]::Round((Get-Item $dmp).Length / 1KB)) KB)"
    (Get-Content "$t\W3CrashFix.ini") -replace '^CrashDump=1$', 'CrashDump=0' | Set-Content "$t\W3CrashFix.ini" -Encoding ascii
    Remove-Item $dmp
    Copy-Item "$keep\W3CrashFix-report.html", "$keep\W3CrashFix.activity.log" $t -Force
    Copy-Item "$keep\W3CrashFix.crash.log" $clf -Force
    Remove-Item $keep -Recurse -Force
    # Send page for the activity log (Onno, 19 Nov 2026): written at every start, never opened by the mod. The stand-in
    # game has no "update the game" notice to show unless its file date is older than patch 5.02. Exactly one script.
    $sp = if (Test-Path "$t\W3CrashFix-send-log.html") { Get-Content "$t\W3CrashFix-send-log.html" -Raw } else { '' }
    if (-not $sp) { throw 'test_diag: W3CrashFix-send-log.html was not written' }
    # 3.1.0: the "sending is of no use, deleted without being analysed" notice is for games older than patch 5.02 only.
    # The stand-in counts as 5.02 or newer, so neither page may show it. (The old-game side has no stand-in to test with.)
    if ($sp.Contains('of no use') -or $rp.Contains('of no use')) { throw 'test_diag: the "of no use" notice for old games shows on a 5.02 game' }
    foreach ($need in 'Send the activity log', 'u.pcloud.com/#/puplink?code=', 'W3CrashFix.activity.log" onclick="cp(this)">Send the activity log</a>', 'also from a game that did not crash', 'W3CrashFix.activity.previous.log', "Copy the file's path", 'Please send the log, not this page.', 'choose <code>W3CrashFix.activity</code>', 'the file names of other DLL and ASI mods') {
        if (-not $sp.Contains($need)) { throw "test_diag: the send page lacks '$need'" }
    }
    if (([regex]::Matches($sp, '<script')).Count -ne 1) { throw 'test_diag: the send page must have exactly one script' }
    if (-not (Get-Content "$t\W3CrashFix.activity.log" -Raw).Contains('send page: W3CrashFix-send-log.html written')) { throw 'test_diag: the activity log lacks the send page line' }
    # The report id: 16 hex digits, the same in the summary and in W3CrashFix.ini.
    # Test builds (-CrashTest) on a fresh ini use the fixed id 1337testlulz and write it to W3CrashFix.ini, note
    # included (an own id in the ini is kept and gets _1337testlulz added; tested further down).
    # Nowhere in the mod's own texts may personalising the id be mentioned (only in W3CrashFix.ini).
    foreach ($txt in @($cl, (Get-Content "$t\W3CrashFix.activity.log" -Raw), $rp)) {
        if ($txt -match '(?i)personali[sz]') { throw 'test_diag: the log or the report page mentions personalising the report id' }
    }
    if ($CrashTest) {
        $rid = '1337testlulz'
        if ((IniVal "$t\W3CrashFix.ini" 'ReportId') -ne $rid) { throw 'test_diag: a test build did not write ReportId=1337testlulz into W3CrashFix.ini' }
        if (-not (Get-Content "$t\W3CrashFix.ini" -Raw).Contains('; ReportId: ')) { throw 'test_diag: a test build did not add the note above the ReportId line' }
    } else {
        $rid = IniVal "$t\W3CrashFix.ini" 'ReportId'
        if ($rid -notmatch '^[0-9A-F]{16}$') { throw "test_diag: W3CrashFix.ini does not hold a report id ('$rid')" }
        # The note about personalising the id: only in W3CrashFix.ini, once, right above the ReportId line.
        $iniText = Get-Content "$t\W3CrashFix.ini" -Raw
        if (([regex]::Matches($iniText, '; ReportId: ')).Count -ne 1 -or $iniText -notmatch '; Allowed: [^\r\n]*\r?\n; Anything else is replaced by a new random id\.\r?\nReportId=') { throw 'test_diag: W3CrashFix.ini lacks the note above the ReportId line (or has it twice)' }
        # 2.0.0: the line about several installations, exactly once, right above "; Allowed:"
        if (([regex]::Matches($iniText, '; More than one installation of the game\?')).Count -ne 1 -or $iniText -notmatch '(?s); More than one installation.{0,220}?tell your installations apart\.\r?\n; Crash reports stay anonymous\.') { throw 'test_diag: W3CrashFix.ini lacks the line about several installations (or has it twice, or not right above the nxs lines)' }
        # 3.4.0: the lines about being named (nxs, git), exactly once, right above "; Allowed:", which says 60.
        if (([regex]::Matches($iniText, '; Crash reports stay anonymous\.')).Count -ne 1 -or $iniText -notmatch '(?s); Crash reports stay anonymous\..{0,300}?Without nxs or git, no name is used\.\r?\n; Allowed: letters, digits, _ and -, 60 characters at most\.') { throw 'test_diag: W3CrashFix.ini lacks the nxs lines above "; Allowed:" (or has them twice), or "; Allowed:" does not say 60' }
    }
    if (-not $cl.Contains("Report id: $rid")) { throw 'test_diag: the crash summary does not show the report id from W3CrashFix.ini' }
    # 2.1.0: every setting has its explanation, exactly once (also after several game starts), right above its line.
    $iniAll = Get-Content "$t\W3CrashFix.ini" -Raw
    $iniFlat = $iniAll -replace '\r?\n; ', ' '   # each explanation on one line: where it wraps does not matter here
    foreach ($s in @(@('GpuCrashDetails', 'Takes effect at the next game start\.'), @('CrashDump', 'Takes effect at the next game start\.'), @('OpenReportPage', 'The crash log is saved either way\.'), @('OpenLogFolder', '0 = off \(default\)\.'), @('GameBugGuard', 'Takes effect at the next game start\.'), @('DefaultsSet', 'applied, so it never undoes your own choices\. Leave it as it is\.'))) {
        if (([regex]::Matches($iniAll, "; $($s[0]): ")).Count -ne 1 -or $iniFlat -notmatch "$($s[1])\r?\n$($s[0])=") { throw "test_diag: W3CrashFix.ini lacks the explanation above $($s[0])= (or has it twice)" }
    }
    # UnknownCrashPending is only written after an unknown crash, so this check runs only when the line exists.
    if ($iniAll -match '(?m)^UnknownCrashPending=' -and (([regex]::Matches($iniAll, '; UnknownCrashPending: ')).Count -ne 1 -or $iniFlat -notmatch "The mod sets it back to 0\. Leave it as it is\.\r?\nUnknownCrashPending=")) { throw "test_diag: W3CrashFix.ini lacks the explanation above UnknownCrashPending= (or has it twice)" }
    # No line of the settings file is longer than 98 characters (it must read well in Notepad without word wrap; 80 until 3.7.0).
    $long = @(($iniAll -split "`r?`n") | Where-Object { $_.Length -gt 98 })
    if ($long.Count) { throw "test_diag: W3CrashFix.ini has line(s) longer than 98 characters: $($long[0])" }
    if ($iniAll -match '(?m)^LicenseAccepted=' -and ([regex]::Matches($iniAll, '; LicenseAccepted: ')).Count -ne 1) { throw 'test_diag: W3CrashFix.ini lacks the explanation above LicenseAccepted= (or has it twice)' }
    # The report page: one button, to the upload page; the crash log's folder is named; nothing left of the two old buttons.
    foreach ($need in 'Send the crash log', 'u.pcloud.com/#/puplink?code=', 'The folder stays on your PC until the game crashes again', "Copy the folder's path", 'W3CrashFix crash report" onclick="cp(this)"', 'Files are uploaded!', 'Why use my browser?', 'The mod itself never connects to the internet') {
        if (-not $rp.Contains($need)) { throw "test_diag: report page lacks '$need'" }
    }
    if (([regex]::Matches($rp, '<script')).Count -ne 1) { throw 'test_diag: the report page must hold exactly one script (the copy button)' }
    # 1.6.1: the Send button copies the path as well, and the steps say where to paste it.
    foreach ($need in 'W3CrashFix crash report" onclick="cp(this)">Send the crash log</a>', 'Click Here to Add Files', 'press Ctrl+V and then Enter', 'id="c"') {
        if (-not $rp.Contains($need)) { throw "test_diag: report page lacks '$need'" }
    }
    if (([regex]::Matches($rp, 'onclick="cp\(this\)"')).Count -ne 2) { throw 'test_diag: both the Send button and the small button must copy the path' }
    # 1.7.1: the date and time of the crash, in the crash log and on the page, and the "older crash" notice (hidden at first).
    $today = Get-Date
    $whenRx = '{0} {1} {2:0000}, \d\d:\d\d' -f $today.Day, $today.ToString('MMM', [Globalization.CultureInfo]::InvariantCulture), $today.Year
    if ($cl -notmatch "(?m)^W3CrashFix crash report\r?\nCrashed at: $whenRx \(this PC's time\)\r?\nMod: ") { throw 'test_diag: the crash log lacks the "Crashed at:" line (date and time) right below its first line' }
    if ($rp -notmatch "<p class=""s"" id=""w"" data-t=""\d{13}"">Crash of $whenRx \(your PC's time\)\.</p>") { throw 'test_diag: the report page lacks the date and time of the crash' }
    $dataT = [int64]([regex]::Match($rp, 'data-t="(\d{13})"').Groups[1].Value)
    $nowMs = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()
    if ([math]::Abs($nowMs - $dataT) -gt 600000) { throw "test_diag: the page's crash time (data-t=$dataT) is not the time of the test crash" }
    foreach ($need in '<p class="o" id="o" hidden><b>This page belongs to an older crash</b>', 'Date.now()-t>3600000', "document.getElementById('o').hidden=false") {
        if (-not $rp.Contains($need)) { throw "test_diag: report page lacks the older-crash notice part '$need'" }
    }
    # The footnote names the page's own size, and it must be right (KB with one decimal, rounded).
    $rpBytes = (Get-Item "$t\W3CrashFix-report.html").Length
    $want = '{0}.{1}' -f [math]::Floor([math]::Floor(($rpBytes * 10 + 512) / 1024) / 10), ([math]::Floor(($rpBytes * 10 + 512) / 1024) % 10)
    if (-not $rp.Contains("but the file itself ($want KB), and the installer's Uninstall removes it.")) { throw "test_diag: the footnote does not give the page's size ($rpBytes bytes = $want KB)" }
    # The page shows only the verdict (Onno, 17 Nov 2026); the full summary stays in the crash log. Since 3.0.0 no "Fix active" line.
    foreach ($need in 'Verdict: ') { if (-not $rp.Contains($need)) { throw "test_diag: report page lacks '$need'" } }
    foreach ($gone in 'Mod: W3CrashFix', 'Report id: ', 'In-game mods:', 'Game build supported:', 'Fix active:', 'Game: ', 'Registers:', 'Session length:', 'Graphics card:', 'Descriptor heaps:', 'Memory: VRAM', 'summary above') {
        if ($rp.Contains($gone)) { throw "test_diag: report page still shows '$gone' (only the verdict belongs there)" }
    }
    foreach ($gone in 'Report on GitHub', 'open Nexus Mods', 'issues/new', 'Open the folder', 'file:///') {
        if ($rp.Contains($gone)) { throw "test_diag: report page still contains '$gone'" }
    }
    # In-game mods. The stand-in game sits in build\test\diag, so its "game folder" is build (two levels up, as
    # <game>\bin\x64_dx12 is). The mod only names them: a crash report is made as always, with the same report id,
    # and lists the mods. The game's own add-on folders in DLC (bob, ep1, dlc + digits) are not named.
    $mods = 'build\Mods'; $dlc = 'build\DLC'
    Remove-Item $mods, $dlc -Recurse -Force -ErrorAction SilentlyContinue
    # Since 3.4.0 a folder only counts as a mod when it has a "content" folder inside (a player's report:
    # "bin" and "W3CrashFix-docs" from our own zip, unpacked into DLC, were counted as 2 mods). Real mods get one here;
    # DLC\bin and DLC\W3CrashFix-docs without one must not be counted, and the log must name them once.
    foreach ($m in "$mods\mod0rt_shadow_fixes", "$mods\modSomethingElse", "$dlc\dlcMyAddon", "$dlc\dlc7", "$dlc\bob") { New-Item -ItemType Directory -Force "$m\content" | Out-Null }
    foreach ($m in "$dlc\bin\x64_dx12", "$dlc\W3CrashFix-docs") { New-Item -ItemType Directory -Force $m | Out-Null }
    # A long mod list (since 1.6.2): the crash summary must name every one of them, however long the list is
    # (a 1.6.1 report was cut off at 600 characters). 150 long names make about 9 KB.
    $many = 1..150 | ForEach-Object { 'modListTest{0:D3}_AVeryLongModFolderNameLikeRealOnes' -f $_ }
    foreach ($m in $many) { New-Item -ItemType Directory -Force "$mods\$m\content" | Out-Null }
    Remove-Item $clf, "$t\W3CrashFix-report.html"
    & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crash | Out-Null; Clear-DumpOffer $t
    $global:LASTEXITCODE = 0
    $cl = if (Test-Path $clf) { Get-Content $clf -Raw } else { '' }
    if (-not (Test-Path "$t\W3CrashFix-report.html")) { throw 'test_diag: no report page was made although in-game mods must not switch reporting off' }
    foreach ($need in 'mod0rt_shadow_fixes', 'modSomethingElse', 'dlcMyAddon', "Report id: $rid", 'mods: in-game mods found (153): ', 'shortened here; a crash report lists all of them') {
        if (-not $cl.Contains($need)) { throw "test_diag: with in-game mods, the crash log lacks '$need'" }
    }
    $modLine = ($cl -split "`r?`n" | Where-Object { $_ -like 'In-game mods*' } | Select-Object -First 1)
    if ($modLine -notlike 'In-game mods (153): *') { throw "test_diag: the summary's mods line does not start with 'In-game mods (153): '" }
    # 3.7.0: with in-game mods as the likely cause, the verdict says how to find the one (switch off half, repeat).
    if (-not $cl.Contains('To find out which one: switch off half of your mods and play.')) { throw 'test_diag: with in-game mods, the verdict does not say how to find the mod' }
    if ($modLine -match 'dlc7|bob') { throw "test_diag: the game's own add-on folders were named as mods ($modLine)" }
    if ($modLine -match '\bbin\b|W3CrashFix-docs') { throw "test_diag: folders without a content folder were counted as mods ($modLine)" }
    if (-not (Get-Content "$t\W3CrashFix.activity.log" -Raw).Contains('mods: not counted (no "content" folder inside, so the game does not load them as mods): DLC\bin, DLC\W3CrashFix-docs')) { throw 'test_diag: the log does not name the folders that were not counted as mods' }
    foreach ($need in @('mod0rt_shadow_fixes', 'modSomethingElse', 'dlcMyAddon') + $many) {
        if (-not $modLine.Contains($need)) { throw "test_diag: the summary's mods line lacks '$need' (the list must be complete)" }
    }
    if ($modLine.Contains('...') -or $modLine.Contains('more (too many')) { throw 'test_diag: the summary cut the mods list short' }
    # 3.1.0, the unknown-crash box (negative case): this crash runs 153 in-game mods, so it is NOT unknown (unknown is
    # only for a clean game, no mods or add-ons). The report page must therefore have no unknown-crash box at all.
    if ((Get-Content "$t\W3CrashFix-report.html" -Raw).Contains('This crash is new to us')) { throw 'test_diag: a modded crash (153 mods) shows the unknown-crash box (it must not - unknown is only for a clean game)' }
    # 3.4.0, known crash 2 (the processor error): the stand-in raises an access violation "executing" an
    # address that is not the crash address, from inside itself (witcher3.exe). With the 153 mods still in place the
    # report must name known crash 2, must NOT blame the mods, and must not call it unknown.
    Remove-Item $clf, "$t\W3CrashFix-report.html"
    & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crashcpu | Out-Null; Clear-DumpOffer $t
    $global:LASTEXITCODE = 0
    $cl = if (Test-Path $clf) { Get-Content $clf -Raw } else { '' }
    if (-not $cl) { throw 'test_diag: the processor-error test (crashcpu) made no crash log' }
    if ($cl -notmatch 'Crash: exception 0xC0000005 \(access violation, executing address 0x7FF600000000\) at witcher3\.exe\+0x') { throw 'test_diag: crashcpu: the crash line is not an execute fault inside witcher3.exe' }
    if (-not $cl.Contains('Known crash: The processor reported an error that the game''s code at the crash address cannot cause')) { throw 'test_diag: crashcpu: the report does not show known crash 2' }
    if (-not $cl.Contains('XMP or EXPO off')) { throw 'test_diag: crashcpu: the tips of known crash 2 are missing' }
    if ($cl.Contains('is a likely cause')) { throw 'test_diag: crashcpu: the verdict blames other mods for the processor error' }
    $cpuPage = Get-Content "$t\W3CrashFix-report.html" -Raw
    if (-not $cpuPage.Contains('The processor reported an error')) { throw 'test_diag: crashcpu: the report page lacks known crash 2' }
    if ($cpuPage.Contains('This crash is new to us')) { throw 'test_diag: crashcpu: the report page calls known crash 2 unknown' }
    if ($cl.Contains('processor error retry')) { throw 'test_diag: crashcpu: the crash log mentions the retry although CpuErrorRetry=0' }
    # 3.5.0: known crash 2 names the experimental setting, off by default, with its risk, in the log and on the page.
    $offTip = 'Experimental, off by default: with CpuErrorRetry=1 in W3CrashFix.ini, W3CrashFix lets the game carry on after this error instead of crashing, at most 3 times per game session. It does not remove the cause and it has a risk: read the note above that setting first.'
    if (-not $cl.Contains($offTip)) { throw 'test_diag: crashcpu: the crash log lacks the tip about CpuErrorRetry' }
    if (-not $cpuPage.Contains('with CpuErrorRetry=1 in W3CrashFix.ini, W3CrashFix lets the game carry on')) { throw 'test_diag: crashcpu: the report page lacks the tip about CpuErrorRetry' }
    # 3.5.0, the processor error retry (experimental, off by default): with CpuErrorRetry=1 one such error is
    # retried, the stand-in goes on and ends by itself (exit code 24, "did not crash"), and no crash log is written.
    # Four in a row: three are retried and logged, the fourth crashes as known crash 2, and the report says how often
    # it was retried. Afterwards the setting goes back to 0.
    Remove-Item $clf, "$t\W3CrashFix-report.html"
    (Get-Content "$t\W3CrashFix.ini") -replace '^CpuErrorRetry=0$', 'CpuErrorRetry=1' | Set-Content "$t\W3CrashFix.ini" -Encoding ascii
    & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crashcpu | Out-Null
    if ($LASTEXITCODE -ne 24) { throw "test_diag: retry: with CpuErrorRetry=1 the stand-in did not go on after one processor error (exit code $LASTEXITCODE, expected 24)" }
    $global:LASTEXITCODE = 0
    if (Test-Path $clf) { throw 'test_diag: retry: a crash log was written although the processor error was retried' }
    $rl = Get-Content "$t\W3CrashFix.activity.log" -Raw
    if (-not $rl.Contains('processor error retry: on (CpuErrorRetry=1 in W3CrashFix.ini, experimental)')) { throw 'test_diag: retry: the log does not say that the retry is on' }
    if ($rl -notmatch 'processor error retry: the processor reported an error at witcher3\.exe\+0x[0-9A-F]+ \(executing address 0x7FF600000000\) - retried, 1 of 3 this session') { throw 'test_diag: retry: the retry was not logged' }
    # 3.7.0, the on-screen message (Onno, 10 Dec 2026: "we better hook it"): shown after the retry, without taking the
    # window in front away.
    if ($rl -notmatch 'on-screen message: shown for 12 s \(\d+x\d+ at -?\d+,-?\d+\), retry 1 of 3; the window in front stayed in front') { throw "test_diag: retry: the on-screen message was not shown, or it changed the window in front: $([regex]::Match($rl, 'on-screen message:[^\r\n]*').Value)" }
    & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crashcpu4 | Out-Null; Clear-DumpOffer $t
    $global:LASTEXITCODE = 0
    $cl = if (Test-Path $clf) { Get-Content $clf -Raw } else { '' }
    if (-not $cl) { throw 'test_diag: retry: the fourth processor error in a row made no crash log (the limit of 3 did not hold)' }
    if (-not $cl.Contains('- retried, 3 of 3 this session')) { throw 'test_diag: retry: the third retry is not in the crash log' }
    if (-not $cl.Contains('again - not retried, the limit of 3 per session is reached')) { throw 'test_diag: retry: the log does not say that the limit was reached' }
    if (-not $cl.Contains('[CRASH] processor error retry: on (CpuErrorRetry=1), retried 3 time(s) this session')) { throw 'test_diag: retry: the crash log lacks the retry count' }
    if (-not $cl.Contains('Known crash: The processor reported an error')) { throw 'test_diag: retry: the crash after the limit is not shown as known crash 2' }
    if (-not $cl.Contains('The experimental retry was on (CpuErrorRetry=1 in W3CrashFix.ini): it let the game carry on 3 time(s) this session before this crash. The cause is still there.')) { throw 'test_diag: retry: the known-crash tip does not say how often the retry stepped in' }
    if ($cl.Contains('Experimental, off by default: with CpuErrorRetry=1')) { throw 'test_diag: retry: the report suggests switching on a retry that was already on' }
    if (-not (Get-Content "$t\W3CrashFix-report.html" -Raw).Contains('The experimental retry was on')) { throw 'test_diag: retry: the report page lacks the retry count' }
    (Get-Content "$t\W3CrashFix.ini") -replace '^CpuErrorRetry=1$', 'CpuErrorRetry=0' | Set-Content "$t\W3CrashFix.ini" -Encoding ascii
    # next release, known crash 2, the SECOND form (task 31, a player's log, 12 Dec 2026: "writing address 0x1" at an instruction that cannot
    # touch memory). Two cases, one that MUST be named and one that MUST NOT, as the task asks. Both run with the 153 mods
    # still in place, so the negative case is exactly "a modded game with an ordinary read/write fault".
    # Positive: the crash address is XOR EAX,EAX (31 C0, no memory operand). Must be named known crash 2 with the
    # read/write wording ("writing ... an address the instruction ... cannot touch"), must NOT blame the mods, and the
    # retry tip must NOT be shown (the retry is for the executing form only, and is off by default anyway).
    Remove-Item $clf, "$t\W3CrashFix-report.html"
    & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crashcpu2 | Out-Null; Clear-DumpOffer $t
    $global:LASTEXITCODE = 0
    $cl = if (Test-Path $clf) { Get-Content $clf -Raw } else { '' }
    if (-not $cl) { throw 'test_diag: crashcpu2 (recognised): no crash log' }
    if ($cl -notmatch 'Crash: exception 0xC0000005 \(access violation, writing address 0x1\) at witcher3\.exe\+0x') { throw 'test_diag: crashcpu2 (recognised): the crash is not a write fault to address 0x1 inside witcher3.exe' }
    if (-not $cl.Contains('Known crash: The processor reported an error that the game''s code at the crash address cannot cause')) { throw 'test_diag: crashcpu2 (recognised): the report does not name known crash 2' }
    if (-not $cl.Contains('tried to write to an address the instruction at the crash address cannot touch')) { throw 'test_diag: crashcpu2 (recognised): the known-crash text is not the read/write form' }
    if ($cl.Contains('tried to run code at another address')) { throw 'test_diag: crashcpu2 (recognised): the executing-form text must not be shown for the read/write form' }
    if (-not $cl.Contains('XMP or EXPO off')) { throw 'test_diag: crashcpu2 (recognised): the tips of known crash 2 are missing' }
    if ($cl.Contains('is a likely cause')) { throw 'test_diag: crashcpu2 (recognised): the verdict blames other mods for the processor error' }
    if ($cl.Contains('Experimental, off by default: with CpuErrorRetry=1') -or $cl.Contains('The experimental retry was on')) { throw 'test_diag: crashcpu2 (recognised): the retry tip must not be shown for the read/write form' }
    $cpu2Page = Get-Content "$t\W3CrashFix-report.html" -Raw
    if (-not $cpu2Page.Contains('tried to write to an address the instruction at the crash address cannot touch')) { throw 'test_diag: crashcpu2 (recognised): the report page lacks the read/write form' }
    if ($cpu2Page.Contains('This crash is new to us')) { throw 'test_diag: crashcpu2 (recognised): the report page calls the processor error unknown' }
    # Negative: the same "writing address 0x1", but at an instruction that DOES touch memory (89 01 = MOV [ECX], EAX).
    # Opcode 89 (mov) IS on the list, so the list check passes; the refusal comes only from the ModRM check (byte 01 is
    # below C0). The mod must NOT name it known crash 2: it is an ordinary read/write fault, and on this modded game the
    # verdict says a mod/add-on is a likely cause - the report stays as it does today for such a crash.
    Remove-Item $clf, "$t\W3CrashFix-report.html"
    & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crashcpu2neg | Out-Null; Clear-DumpOffer $t
    $global:LASTEXITCODE = 0
    $cl = if (Test-Path $clf) { Get-Content $clf -Raw } else { '' }
    if (-not $cl) { throw 'test_diag: crashcpu2neg (instruction that touches memory): no crash log' }
    if ($cl -notmatch 'Crash: exception 0xC0000005 \(access violation, writing address 0x1\) at witcher3\.exe\+0x') { throw 'test_diag: crashcpu2neg: the crash is not a write fault to address 0x1 inside witcher3.exe' }
    if ($cl.Contains('Known crash:')) { throw 'test_diag: crashcpu2neg: an instruction that touches memory was named a known crash' }
    if (-not $cl.Contains('another mod or add-on is a likely cause')) { throw 'test_diag: crashcpu2neg: on a modded game the verdict does not point at a mod or add-on' }
    'Test passed: the second form of the processor error is named, an instruction that touches memory is not'
    # next release, part 2 (task 31, a player's log, 12 Dec 2026): the crash report must carry the log of the game that crashed, read through
    # the handle this game writes, not by file name. The stand-in reproduces the two-game condition: before it crashes
    # it renames its own activity log (as a second game start does) and starts a fresh one with a marker line, so the
    # NAME now points at the marker file. The crash log must hold the stand-in's own session header (read via the
    # handle) and must NOT hold the marker (which only the by-name open would pick up).
    Remove-Item $clf, "$t\W3CrashFix-report.html"
    & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crashlog | Out-Null; Clear-DumpOffer $t
    $global:LASTEXITCODE = 0
    $cl = if (Test-Path $clf) { Get-Content $clf -Raw } else { '' }
    if (-not $cl) { throw 'test_diag: crashlog: no crash log was made' }
    if ($cl -notmatch 'W3CrashFix crash report\r?\nCrashed at: .*\(this PC''s time\)') { throw 'test_diag: crashlog: the crash log lacks its own summary header' }
    if (-not $cl.Contains('---------------- full log of the crashed session ----------------')) { throw 'test_diag: crashlog: the crash log lacks the section for the crashed session''s log' }
    if (-not $cl.Contains(' loaded, pid ')) { throw 'test_diag: crashlog: the crash log does not hold the stand-in''s own session header (read through the handle, so the rename did not lose it)' }
    if ($cl -match 'SECOND GAME SESSION') { throw 'test_diag: crashlog: the crash log carries the log of the OTHER game - it was read by name, not through the handle of the game that crashed' }
    'Test passed: the crash log holds the crashed game''s own log, not the other game''s'
    # next release, part 3 (task 31, a player's log, 12 Dec 2026): the stand-in does nothing and ends (no crash); the mod's DllMain must
    # then write exactly one close line, time-stamped like every other line, "game closed: the game process ended". The check is on the
    # START of the line (time + "game closed: ...") with a pattern, so a wrong time format cannot slip through. This is the positive side
    # of the pair; the "crash" test above is the negative side (a session that crashed must not get a close line).
    Remove-Item $clf, "$t\W3CrashFix-report.html", "$t\*.log" -ErrorAction SilentlyContinue
    $so = & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" close; $sx = $LASTEXITCODE; $global:LASTEXITCODE = 0
    if ($sx -ne 0) { throw "test_diag: close: the stand-in did not end normally (exit code $sx): $so" }
    $act = Get-Content "$t\W3CrashFix.activity.log" -Raw
    $clz = ([regex]::Matches($act, '\d{2}:\d{2}:\d{2} \+[ ]{0,4}\d{1,5}s  game closed: the game process ended')).Count
    if ($clz -ne 1) { throw "test_diag: close: the time-stamped close line must be there exactly once, it is there $clz time(s)" }
    if (-not $act.Contains(' loaded, pid ')) { throw 'test_diag: close: the activity log lost the session header' }
    if (Test-Path $clf) { throw 'test_diag: close: a close without a crash must not make a crash log' }
    'Test passed: a close leaves one time-stamped close line, and a crashed session has none'
    # Known crash 3 (Onno, 8 Dec 2026: "yes, write the swap chain explanation for the next release"): the stand-in asks for
    # a swap chain that Windows refuses and stops with a breakpoint. The watch must log the error code, the report must show
    # known crash 3 and must not blame the 153 mods. With a good swap chain after the bad one it is an ordinary crash.
    foreach ($arg in 'crashswap', 'crashswapok') {
        Remove-Item $clf, "$t\W3CrashFix-report.html" -ErrorAction SilentlyContinue
        $so = & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" $arg; $sx = $LASTEXITCODE; $global:LASTEXITCODE = 0; Clear-DumpOffer $t
        if ($sx -in 3, 25, 26, 27) { throw "test_diag: ${arg}: the stand-in did not get to its crash (exit code $sx): $so" }
        $cl = if (Test-Path $clf) { Get-Content $clf -Raw } else { '' }
        if (-not $cl) { throw "test_diag: ${arg}: no crash log" }
        if ($cl -notmatch 'Crash: exception 0x80000003 \([^)]*\) at witcher3\.exe\+0x') { throw "test_diag: ${arg}: the crash is not a breakpoint inside witcher3.exe" }
        if ($cl -notmatch 'picture output: creating the swap chain FAILED with 0x887A0001 \(INVALID_CALL[^)]*\); 320x200, [^\r\n]*no output given, caller=witcher3\.exe\+0x') { throw "test_diag: ${arg}: the failed swap chain was not logged with its error code" }
        $page = Get-Content "$t\W3CrashFix-report.html" -Raw
        $known = $cl.Contains('Known crash: The game could not create its picture output') -and $page.Contains('The game could not create its picture output')
        if ($arg -eq 'crashswap') {
            if ($cl -notmatch 'Picture output: the last try to create it FAILED with 0x887A0001') { throw 'test_diag: crashswap: the summary lacks the failed picture output' }
            if (-not $known) { throw 'test_diag: crashswap: known crash 3 is missing from the crash log or the report page' }
            if (-not $cl.Contains('its "Picture output" line can show the error code.')) { throw 'test_diag: crashswap: the last tip of known crash 3 is missing or cut off' }
            if ($cl.Contains('is a likely cause')) { throw 'test_diag: crashswap: the verdict blames other mods' }
            if ($page.Contains('This crash is new to us')) { throw 'test_diag: crashswap: the report page calls known crash 3 unknown' }
        } else {
            if ($cl -notmatch 'Picture output: created 1 time\(s\), failed 1 time\(s\) this session') { throw 'test_diag: crashswapok: the summary does not count the good and the failed swap chain' }
            if ($cl.Contains('Known crash:')) { throw 'test_diag: crashswapok: a crash after a good swap chain is shown as a known crash' }
        }
    }
    'Test passed: a failed picture output is logged with its error code and shown as a known crash'
    # Stack overflow (Onno, 9 Dec 2026: "Yes, write it"): the report is written by a thread made beforehand. First the bad
    # case: the crashed thread holds the heap's lock, so that thread can get stuck. The stand-in must still end by itself
    # (the mod waits 40 s at most), and the crash address must be in the activity log. Then the normal case: a full report.
    Remove-Item $clf, "$t\W3CrashFix-report.html" -ErrorAction SilentlyContinue
    $dp = Start-Process "$PWD\$t\witcher3.exe" -ArgumentList "`"$PWD\$t\W3CrashFix.asi`" crashdeepheap" -WindowStyle Hidden -PassThru
    if (-not $dp.WaitForExit(90000)) { $dp.Kill(); throw 'test_diag: crashdeepheap: the stand-in hung after a stack overflow with the heap locked' }
    Clear-DumpOffer $t
    if ((Get-Content "$t\W3CrashFix.activity.log" -Raw) -notmatch 'stack overflow: at witcher3\.exe\+0x[0-9A-F]+ - the crash report is written by another thread') { throw 'test_diag: crashdeepheap: the crash address is missing from the activity log' }
    Remove-Item $clf, "$t\W3CrashFix-report.html" -ErrorAction SilentlyContinue
    $dp = Start-Process "$PWD\$t\witcher3.exe" -ArgumentList "`"$PWD\$t\W3CrashFix.asi`" crashdeep" -WindowStyle Hidden -PassThru
    if (-not $dp.WaitForExit(90000)) { $dp.Kill(); throw 'test_diag: crashdeep: the stand-in hung after a stack overflow' }
    Clear-DumpOffer $t
    $cl = if (Test-Path $clf) { Get-Content $clf -Raw } else { '' }
    if (-not $cl) { throw 'test_diag: crashdeep: no crash log after a stack overflow' }
    if ($cl -notmatch 'Crash: exception 0xC00000FD \(stack overflow\) at witcher3\.exe\+0x') { throw 'test_diag: crashdeep: the summary does not show the stack overflow' }
    if ($cl -notmatch 'Call stack: witcher3\.exe\+0x[^\r\n]* < \.\.\. \d+ entries left out here \.\.\. < [^\r\n]*ntdll\.dll\+0x[0-9A-F]+\r?\n') { throw 'test_diag: crashdeep: the call stack is not shown from the crash to the start of the thread, shortened in the middle' }
    if (-not $cl.Contains('This was a stack overflow: a part of the game ran out of the memory')) { throw 'test_diag: crashdeep: the verdict does not explain the stack overflow' }
    if ($cl.Contains("W3CrashFix's own code is in the call stack")) { throw 'test_diag: crashdeep: the report takes its own thread for the crashed one' }
    if ($cl.Contains('was not finished within 40 s')) { throw 'test_diag: crashdeep: the report took longer than 40 s' }
    if (-not (Get-Content "$t\W3CrashFix-report.html" -Raw).Contains('stack overflow')) { throw 'test_diag: crashdeep: the report page lacks the stack overflow' }
    if ($cl.Contains('one function asked for')) { throw 'test_diag: crashdeep: functions calling each other are reported as one request that is too big' }
    'Test passed: a stack overflow gets a full crash report, and the game still ends when that report gets stuck'
    # One request for more stack than there is (a player's 3.7.0 report, 12 Dec 2026): the verdict must say that, with the
    # amount (1 GB in this test), and must not say that functions kept calling each other.
    Remove-Item $clf, "$t\W3CrashFix-report.html" -ErrorAction SilentlyContinue
    $dp = Start-Process "$PWD\$t\witcher3.exe" -ArgumentList "`"$PWD\$t\W3CrashFix.asi`" crashbig" -WindowStyle Hidden -PassThru
    if (-not $dp.WaitForExit(90000)) { $dp.Kill(); throw 'test_diag: crashbig: the stand-in hung after a stack overflow' }
    Clear-DumpOffer $t
    $cl = if (Test-Path $clf) { Get-Content $clf -Raw } else { '' }
    if ($cl -notmatch 'Crash: exception 0xC00000FD \(stack overflow\) at witcher3\.exe\+0x') { throw 'test_diag: crashbig: the summary does not show the stack overflow' }
    if ($cl -notmatch 'one function asked for 1048576 KB \(1024 MB\) of stack memory at once, while this part of the game has \d+ KB') { throw 'test_diag: crashbig: the verdict does not say that one request was too big' }
    if ($cl.Contains('keep calling each other')) { throw 'test_diag: crashbig: the verdict still says that functions keep calling each other' }
    'Test passed: one request for more stack than there is gets its own explanation'
    Remove-Item $mods, $dlc -Recurse -Force
    # 3.1.0 add-on hint: a crash inside a stand-in tw3se.dll (built from src\test_addon.c, named tw3se.dll, with a
    # version resource) must be named in the call stack, and the verdict must carry the hint for the version that is
    # in the add_on_hints table (1.4.4.0) but NOT for one that is not (1.4.5.0 - the hint must not reach a player
    # who already updated). The crash sits inside tw3se.dll, so the "Files in the call stack:" line reads
    # "tw3se.dll <version>", which is exactly what the hint check in w3crashfix.c matches.
    function Build-VersionedAddOn([string]$ver) {
        # 1.4.4.0 uses the committed resource (src\test_addon.rc); any other version (the negative case, 1.4.5.0)
        # is generated into the build folder, because two .rc files cannot share a name in src\.
        if ($ver -eq '1.4.4.0') { $rc = 'src\test_addon.rc' }
        else {
            $rc = "build\test\addon\tw3se_$($ver -replace '\.','_').rc"
            New-Item -ItemType Directory -Force (Split-Path $rc) | Out-Null
            $v = $ver.Split('.')
            $text = @"
1 VERSIONINFO
FILEVERSION  $($v[0]), $($v[1]), $($v[2]), $($v[3])
PRODUCTVERSION $($v[0]), $($v[1]), $($v[2]), $($v[3])
BEGIN
  BLOCK "StringFileInfo"
  BEGIN
    BLOCK "040904B0"
    BEGIN
      VALUE "FileDescription", "W3CrashFix test add-on (stand-in for tw3se.dll)"
    END
  END
  BLOCK "VarFileInfo"
  BEGIN
    VALUE "Translation", 0x409, 1200
  END
END
"@
            [IO.File]::WriteAllText($rc, $text)
        }
        Run @cc -shared -o "$t\tw3se.dll" src\test_addon.c src\test_addon.def $rc
    }
    function CrashAddon([string]$ver) {
        Build-VersionedAddOn $ver
        Set-Content "$t\W3CrashFix.ini" "[W3CrashFix]`r`nLicenseAccepted=$licId`r`nOpenReportPage=0" -Encoding ascii
        Remove-Item "$t\W3CrashFix crash report", "$t\W3CrashFix-report.html" -Recurse -Force -ErrorAction SilentlyContinue
        $cl = ''
        & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crashaddon | Out-Null
        if ($LASTEXITCODE -eq 0) { throw "test_diag: the add-on hint test ($ver) did not crash" }
        $global:LASTEXITCODE = 0
        $clf = "$t\W3CrashFix crash report\W3CrashFix.crash.log"
        if (Test-Path $clf) { $cl = Get-Content $clf -Raw }
        return $cl
    }
    # positive case: tw3se.dll 1.4.4.0 is in the table
    $clA = CrashAddon '1.4.4.0'
    # Mods from a mod manager's own folder (a player's report, 12 Dec 2026): the same stand-in add-on, loaded from a "mods"
    # folder outside the game folder. The report must say that its list may not be complete, without naming the file; the
    # run above (no such file) must not say it.
    if ($code -eq 0) {
        if ($clA.Contains('Mod manager:')) { throw 'test_diag: the report names a mod manager without a file from outside the game folder' }
        $mm = Join-Path ([IO.Path]::GetTempPath()) 'w3cf-modmanager-test'
        New-Item -ItemType Directory -Force "$mm\mods\Some Mod" | Out-Null
        Copy-Item "$t\tw3se.dll" "$mm\mods\Some Mod\ManagedTest.asi" -Force
        Remove-Item $clf, "$t\W3CrashFix-report.html" -ErrorAction SilentlyContinue
        & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crashmanaged "$mm\mods\Some Mod\ManagedTest.asi" | Out-Null; Clear-DumpOffer $t
        $global:LASTEXITCODE = 0
        Remove-Item $mm -Recurse -Force
        $cl = if (Test-Path $clf) { Get-Content $clf -Raw } else { '' }
        foreach ($need in 'In-game mods in the game folder: none', 'Mod manager: 1 file(s) loaded from a "mods" folder outside the game folder', "that W3CrashFix can see, and probably more from a mod manager's own folder", 'switch off half of your mods') {
            if (-not $cl.Contains($need)) { throw "test_diag: with a file from a mod manager's folder, the crash log lacks '$need'" }
        }
        if ($cl.Contains('ManagedTest')) { throw 'test_diag: the report names the file from the mod manager''s folder' }
        'Test passed: mods from a mod manager''s own folder are noticed'
    }
    if ($clA -notmatch 'Files in the call stack: [^\r\n]*tw3se\.dll 1\.4\.4\.0') { throw 'test_diag: with tw3se.dll 1.4.4.0 the crash log does not list "tw3se.dll 1.4.4.0" in the call stack' }
    if ($clA -notmatch 'The script extender tw3se\.dll 1\.4\.4\.0 is in the call stack') { throw 'test_diag: with tw3se.dll 1.4.4.0 the verdict does not carry the add-on hint' }
    # negative case: tw3se.dll 1.4.5.0 is not in the table - no hint
    $clB = CrashAddon '1.4.5.0'
    if ($clB -notmatch 'Files in the call stack: [^\r\n]*tw3se\.dll 1\.4\.5\.0') { throw 'test_diag: with tw3se.dll 1.4.5.0 the crash log does not list "tw3se.dll 1.4.5.0" in the call stack' }
    if ($clB -match 'The script extender tw3se\.dll 1\.4\.4\.0 is in the call stack') { throw 'test_diag: with tw3se.dll 1.4.5.0 the verdict carries the add-on hint (it must not - only the exact version in the table)' }
    # 3.7.0, the texts of a graphics card drop-out: the test build's W3CF_TEST_GPU makes the report say that the card
    # dropped out with that code, with 3 failed heap creations, 2 of them after it. Without it neither text is there.
    if ($CrashTest) {
        $gpuTexts = [ordered]@{
            '0x887A0001' = 'INVALID_CALL: the game or an add-on sent a request that isn''t allowed'
            '0x887A002B' = 'ACCESS_DENIED: something used graphics data it had no access to'
            '0x887A0006' = 'DEVICE_HUNG: the GPU took too long on a task and Windows reset the driver'
            '0x887A00FF' = 'another reason'
            ''           = ''
        }
        foreach ($gc in $gpuTexts.Keys) {
            Remove-Item "$t\W3CrashFix crash report", "$t\W3CrashFix-report.html" -Recurse -Force -ErrorAction SilentlyContinue
            if ($gc) { $env:W3CF_TEST_GPU = $gc }
            try { & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crash | Out-Null } finally { Remove-Item Env:W3CF_TEST_GPU -ErrorAction SilentlyContinue }
            $global:LASTEXITCODE = 0; Clear-DumpOffer $t
            $f = "$t\W3CrashFix crash report\W3CrashFix.crash.log"
            if (-not (Test-Path $f)) { throw "test_diag: GPU reason '$gc': no crash log" }
            $c = Get-Content $f -Raw
            $note = $c.Contains('3 failed creations (2 after the graphics card dropped out: these can be a result of the drop-out)')
            if ($gc -and -not $c.Contains("GPU state: REMOVED, reason $gc ($($gpuTexts[$gc]))")) { throw "test_diag: GPU reason ${gc}: the GPU state line lacks '$($gpuTexts[$gc])'" }
            if ($gc -and -not $note) { throw "test_diag: GPU reason ${gc}: the failed creations are not marked as a possible result of the drop-out" }
            if (-not $gc -and $c.Contains('a result of the drop-out')) { throw 'test_diag: failed creations are marked although the graphics card did not drop out' }
        }
        # Known crash 0 (a breakpoint in the game with the card gone): after INVALID_CALL and ACCESS_DENIED the advice must
        # not call it a driver or hardware matter; after DEVICE_HUNG it must. In the crash log and on the report page.
        foreach ($gc in '0x887A0001', '0x887A002B', '0x887A0006') {
            Remove-Item "$t\W3CrashFix crash report", "$t\W3CrashFix-report.html" -Recurse -Force -ErrorAction SilentlyContinue
            $env:W3CF_TEST_GPU = $gc
            try { & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crashswapok | Out-Null } finally { Remove-Item Env:W3CF_TEST_GPU -ErrorAction SilentlyContinue }
            $global:LASTEXITCODE = 0; Clear-DumpOffer $t
            foreach ($f in "$t\W3CrashFix crash report\W3CrashFix.crash.log", "$t\W3CrashFix-report.html") {
                if (-not (Test-Path $f)) { throw "test_diag: drop-out advice ${gc}: $f is missing" }
                $c = Get-Content $f -Raw
                $hw = $c.Contains('a matter of the graphics driver or the hardware')
                $req = $c.Contains('a request to the graphics card was not allowed') -and $c.Contains('Play once without mods and without add-ons')
                if ($gc -eq '0x887A0006') { if (-not $hw -or $req) { throw "test_diag: drop-out advice ${gc}: the driver or hardware advice is missing in $f" } }
                elseif ($hw -or -not $req) { throw "test_diag: drop-out advice ${gc}: wrong advice in $f" }
            }
        }
        'Test passed: the reasons of a graphics card drop-out, the advice that fits them, and failed heap creations after it'
    }
    # 3.9.0, crashes in different places: a clean game (the stand-in has no in-game mods here) with two earlier places in
    # W3CrashFix.ini gets the tip at the third; the same place again, or places of another build of the game, do not count.
    # And no AVX (test builds): the report comes from the first notice and names it; with AVX it is an ordinary crash.
    if ($code -eq 0) {
        $mv = @(Get-ChildItem $t -File | Where-Object { $_.Extension -in '.asi', '.dll' -and $_.Name -ne 'W3CrashFix.asi' })
        $aside = "$t\aside-3.9.0"; New-Item -ItemType Directory -Force $aside | Out-Null
        $mv | ForEach-Object { Move-Item -LiteralPath $_.FullName $aside -Force }
        function CrashPlaces([string]$last, [string]$mode) {
            Set-Content "$t\W3CrashFix.ini" ("[W3CrashFix]`r`nLicenseAccepted=$licId`r`nOpenReportPage=0" + $(if ($last) { "`r`nLastCrashes=$last" })) -Encoding ascii
            Remove-Item "$t\W3CrashFix crash report", "$t\W3CrashFix-report.html" -Recurse -Force -ErrorAction SilentlyContinue
            & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" $mode | Out-Null; $global:LASTEXITCODE = 0
            $f = "$t\W3CrashFix crash report\W3CrashFix.crash.log"
            if (-not (Test-Path $f)) { throw "test_diag: places/AVX ($mode, '$last'): no crash log" }
            return (Get-Content $f -Raw)
        }
        try {
            $hint = 'different places, without other mods'
            $c = CrashPlaces '' 'crash'
            $one = IniVal "$t\W3CrashFix.ini" 'LastCrashes'
            if ($one -notmatch '^6B070671,[0-9A-F]+$') { throw "test_diag: places: the first crash was not remembered as expected: '$one' (files: $([regex]::Match($c, 'Other DLL and ASI files:[^\r\n]*').Value))" }
            if ($c.Contains($hint)) { throw 'test_diag: places: the tip is shown at the first crash' }
            $c = CrashPlaces "$one,1111" 'crash'
            if ($c.Contains($hint)) { throw 'test_diag: places: the same place counts twice' }
            $c = CrashPlaces '11111111,AAAA,BBBB,CCCC' 'crash'
            if ($c.Contains($hint)) { throw 'test_diag: places: addresses of another build of the game were counted' }
            $c = CrashPlaces '6B070671,AAAA,BBBB' 'crash'
            if (-not $c.Contains("in 3 $hint")) { throw 'test_diag: places: the tip is missing at the third place' }
            if (-not (Get-Content "$t\W3CrashFix-report.html" -Raw).Contains('Is this PC stable?')) { throw 'test_diag: places: the report page lacks the tip' }
            if ($CrashTest) {
                $avx = 'Known crash: The game uses AVX instructions, and this PC can''t run them'
                $c = CrashPlaces '' 'crashill'
                if ($c.Contains($avx)) { throw 'test_diag: AVX: an illegal instruction on a PC with AVX is called "no AVX"' }
                $env:W3CF_TEST_NOAVX = '1'
                try { $c = CrashPlaces '' 'crashill' } finally { Remove-Item Env:W3CF_TEST_NOAVX }
                if (-not $c.Contains($avx) -or $c -notmatch 'Processor: [^\r\n]+\(no AVX, or AVX switched off\)') { throw 'test_diag: AVX: the report does not name the missing AVX' }
                if (([regex]::Matches($c, '!!!! CRASH')).Count -ne 1) { throw 'test_diag: AVX: the crash was not reported exactly once' }
            }
        } finally { Get-ChildItem $aside -File | ForEach-Object { Move-Item -LiteralPath $_.FullName $t -Force }; Remove-Item $aside }   # and the crash-dump offer goes, or the next start waits at it
        Clear-DumpOffer $t
        'Test passed: crashes in different places get their tip' + $(if ($CrashTest) { ', and a PC without AVX gets its explanation' })
    }
    # 3.4.0, known crash 1 with W3PtSlotFix.asi in the call stack (Onno, 4 Dec 2026: "it should be named. Not
    # necessarily as a culprit"): the same test add-on under that name. The stand-in game has none of the game's code,
    # so the test build's W3CF_TEST_KNOWN1 makes the crash count as known crash 1, with three states of the guard.
    if ($CrashTest) {
        Copy-Item "$t\tw3se.dll" "$t\W3PtSlotFix.asi" -Force
        function CrashSlot([string]$state) {
            Remove-Item "$t\W3CrashFix crash report", "$t\W3CrashFix-report.html" -Recurse -Force -ErrorAction SilentlyContinue
            $env:W3CF_TEST_KNOWN1 = $state
            try { & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crashaddon W3PtSlotFix.asi | Out-Null } finally { Remove-Item Env:W3CF_TEST_KNOWN1 }
            $global:LASTEXITCODE = 0
            $f = "$t\W3CrashFix crash report\W3CrashFix.crash.log"
            if (-not (Test-Path $f)) { throw "test_diag: W3PtSlotFix ($state): no crash log" }
            return (Get-Content $f -Raw)
        }
        foreach ($state in 'guardoff', 'changed', 'first') {
            $c = CrashSlot $state
            if (-not $c.Contains('Also in the call stack: W3PtSlotFix.asi')) { throw "test_diag: W3PtSlotFix ($state): the file is not named" }
            if (-not $c.Contains('It is named here, not blamed: this crash is a known bug in the game itself.')) { throw "test_diag: W3PtSlotFix ($state): the file is not named neutrally" }
            if ($c.Contains('most likely caused by another mod')) { throw "test_diag: W3PtSlotFix ($state): the verdict blames the add-on for a game bug" }
            if (-not $c.Contains('W3PtSlotFix.asi fixes a different path tracing bug (a violet glow on some clothing), but it sits on the game''s way into the same game function.')) { throw "test_diag: W3PtSlotFix ($state): the W3PtSlotFix sentence is missing" }
            if (-not $c.Contains('Known crash: The game read far outside one of its own tables')) { throw "test_diag: W3PtSlotFix ($state): known crash 1 is missing" }
            $off = $c.Contains('turning it on (GameBugGuard=1) is the next thing to try, if it happens again also without W3PtSlotFix.asi')
            $both = $c.Contains('Try with only one of the two: W3CrashFix''s guard (GameBugGuard=1) or W3PtSlotFix.asi.')
            if ($state -eq 'guardoff' -and (-not $off -or $both)) { throw 'test_diag: W3PtSlotFix (guard off): the advice is not "turn the guard on"' }
            if ($state -ne 'guardoff' -and (-not $both -or $off)) { throw "test_diag: W3PtSlotFix ($state): the advice is not ""only one of the two""" }
            # 3.4.0: known crash 1's second tip follows the guard's state (it said "Keep GameBugGuard=1 ... skip this read" always).
            $tipOff = $c.Contains('Turn the guard on with GameBugGuard=1 in W3CrashFix.ini (the default)')
            $tipMod = $c.Contains('Another mod or add-on changed the same game function as W3CrashFix''s game bug guard, so the guard could not do its work.')
            if ($c.Contains('Keep GameBugGuard=1')) { throw "test_diag: W3PtSlotFix ($state): the old fixed guard tip is still shown" }
            if ($state -eq 'guardoff' -and (-not $tipOff -or $tipMod)) { throw 'test_diag: known crash 1 (guard off): the tip is not "turn the guard on"' }
            if ($state -ne 'guardoff' -and (-not $tipMod -or $tipOff)) { throw "test_diag: known crash 1 ($state): the tip is not ""another mod changed the same function""" }
        }
        'Test passed: known crash 1 with W3PtSlotFix.asi in the call stack (guard off, changed after, hooked first)'
        # Known crashes 4 and 5 (16 Dec 2026; Onno: "Add hook and build"): the inventory figure (+0x1FA9A95) and the saved
        # state of a place (+0x26D1B2A). The stand-in game has none of the game's code, so W3CF_TEST_KNOWN makes the crash
        # count as one of them; for crash 4 with three states of the item lookup guard. The add-on in the call stack must
        # be named, not blamed, as with the other game bugs.
        function CrashKnown([string]$state) {
            Remove-Item "$t\W3CrashFix crash report", "$t\W3CrashFix-report.html" -Recurse -Force -ErrorAction SilentlyContinue
            $env:W3CF_TEST_KNOWN = $state
            try { & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crashaddon W3PtSlotFix.asi | Out-Null } finally { Remove-Item Env:W3CF_TEST_KNOWN }
            $global:LASTEXITCODE = 0; Clear-DumpOffer $t
            $f = "$t\W3CrashFix crash report\W3CrashFix.crash.log"
            if (-not (Test-Path $f)) { throw "test_diag: known crash ($state): no crash log" }
            return (Get-Content $f -Raw)
        }
        $k4Tips = @{
            '4off'    = 'Turn on W3CrashFix''s item lookup guard with GameBugGuard=1 in W3CrashFix.ini (the default)'
            '4on'     = 'W3CrashFix''s item lookup guard was on, but this crash reached the same game function by another way, which the guard does not watch.'
            '4broken' = 'W3CrashFix''s item lookup guard was not working in this session: the "item lookup guard" lines in the log say why.' }
        foreach ($state in '4off', '4on', '4broken', '5') {
            $c = CrashKnown $state
            $what = if ($state -eq '5') { 'Known crash: The game crashed while it restored the saved state of a place' } else { 'Known crash: The game crashed while it built Geralt''s figure for the inventory screen.' }
            if (-not $c.Contains($what)) { throw "test_diag: known crash $state`: the explanation is missing" }
            if (-not $c.Contains('It is named here, not blamed: see the known crash below.')) { throw "test_diag: known crash $state`: the add-on is not named neutrally" }
            if ($c.Contains('most likely caused by another mod')) { throw "test_diag: known crash $state`: the verdict blames the add-on for a game bug" }
            if ($state -eq '5') {
                if (-not $c.Contains('W3CrashFix cannot guard against it')) { throw 'test_diag: known crash 5: the "no guard" sentence is missing' }
                if ($c.Contains('another mod or add-on is a likely cause')) { throw 'test_diag: known crash 5: mods are named as a likely cause' }
            } else {
                foreach ($k in $k4Tips.Keys) {
                    $has = $c.Contains($k4Tips[$k])
                    if ($k -eq $state -and -not $has) { throw "test_diag: known crash 4 ($state): its guard tip is missing" }
                    if ($k -ne $state -and $has) { throw "test_diag: known crash 4 ($state): the guard tip for $k is shown" }
                }
            }
        }
        # 3.9.0, known crashes 6 (save text guard) and 7 (frame guard), the same way.
        foreach ($n in '6', '7') {
            $gn = if ($n -eq '6') { 'save text guard' } else { 'frame guard' }
            $what = if ($n -eq '6') { 'Known crash: The game crashed while it loaded a save.' } else { 'Known crash: The game crashed at the end of drawing a frame.' }
            $tips = @{ off = "Turn on W3CrashFix's $gn with GameBugGuard=1"; on = "W3CrashFix's $gn was on, but this crash"; broken = "W3CrashFix's $gn was not working in this session" }
            foreach ($st in 'off', 'on', 'broken') {
                $c = CrashKnown "$n$st"
                if (-not $c.Contains($what)) { throw "test_diag: known crash $n$st`: the explanation is missing" }
                if ($c.Contains('most likely caused by another mod') -or $c.Contains('another mod or add-on is a likely cause')) { throw "test_diag: known crash $n$st`: a mod is blamed for a game bug" }
                foreach ($k in $tips.Keys) { if ($c.Contains($tips[$k]) -ne ($k -eq $st)) { throw "test_diag: known crash $n$st`: the guard tip for '$k' is wrong" } }
            }
        }
        'Test passed: known crashes 6 (save text guard) and 7 (frame guard), each with the guard off, on and not working'
        'Test passed: known crashes 4 (item lookup guard off, on, not working) and 5, with an add-on in the call stack named, not blamed'
        # 3.4.0 (Onno, 5 Dec 2026: "i also want to use it in test builds"): a usable id of the player's own in
        # W3CrashFix.ini stays there; the test build reports it with _1337testlulz added. An id that already holds
        # 1337testlulz is not usable, so the test build falls back to plain 1337testlulz.
        $iniF = "$t\W3CrashFix.ini"
        foreach ($case in @(@('nxs_Tester_git_Tester2_0123456789ABCDEF', 'nxs_Tester_git_Tester2_0123456789ABCDEF_1337testlulz', 'nxs_Tester_git_Tester2_0123456789ABCDEF'), @('nxs_104Havoc_Havoc104_git_0123456789ABCDEF', 'nxs_104Havoc_Havoc104_git_0123456789ABCDEF_1337testlulz', 'nxs_104Havoc_Havoc104_git_0123456789ABCDEF'), @('Me_0123456789ABCDEF_1337testlulz', '1337testlulz', '1337testlulz'))) {
            (Get-Content $iniF -Raw) -replace '(?m)^ReportId=[^\r\n]*', "ReportId=$($case[0])" | Set-Content $iniF -Encoding ascii -NoNewline
            $c = CrashSlot 'guardoff'
            if (-not $c.Contains("Report id: $($case[1])`r") -and -not $c.Contains("Report id: $($case[1])`n")) { throw "test_diag: with ReportId=$($case[0]) a test build does not report '$($case[1])'" }
            if ((IniVal $iniF 'ReportId') -ne $case[2]) { throw "test_diag: with ReportId=$($case[0]) a test build left ReportId=$(IniVal $iniF 'ReportId') in W3CrashFix.ini (expected $($case[2]))" }
        }
        Remove-Item "$t\W3PtSlotFix.asi" -ErrorAction SilentlyContinue      # after the report id cases, which crash through it too
        'Test passed: test builds keep the ini''s own report id and report it with _1337testlulz'
    }
    # 3.5.0 (Onno, 5 Dec 2026: "yes, add it"): a crash INSIDE W3PtSlotFix.asi, renamed with a prefix as in the player's
    # report, is called the guard's game bug read by that file, with the advice to try without it. No test hook needed.
    Copy-Item "$t\tw3se.dll" "$t\00_W3PtSlotFix.asi" -Force
    try {
        Remove-Item "$t\W3CrashFix crash report", "$t\W3CrashFix-report.html" -Recurse -Force -ErrorAction SilentlyContinue
        & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crashaddon 00_W3PtSlotFix.asi | Out-Null; $global:LASTEXITCODE = 0; Clear-DumpOffer $t
        $f = "$t\W3CrashFix crash report\W3CrashFix.crash.log"
        if (-not (Test-Path $f)) { throw 'test_diag: crash inside 00_W3PtSlotFix.asi: no crash log' }
        $c = Get-Content $f -Raw
        if ($c -notmatch 'Crash: [^\r\n]* at 00_W3PtSlotFix\.asi\+0x') { throw 'test_diag: crash inside 00_W3PtSlotFix.asi: the crash address is not in that file' }
        if (-not $c.Contains('The crash happened inside W3PtSlotFix.asi itself.')) { throw 'test_diag: crash inside 00_W3PtSlotFix.asi: the W3PtSlotFix hint is missing' }
        if (-not $c.Contains('Try without W3PtSlotFix.asi (you lose its violet glow fix while you test), with W3CrashFix''s game bug guard on (GameBugGuard=1, the default).')) { throw 'test_diag: crash inside 00_W3PtSlotFix.asi: the advice is missing' }
        if ($c.Contains('most likely caused by another mod')) { throw 'test_diag: crash inside 00_W3PtSlotFix.asi: the general add-on sentence is still there' }
        $pg = Get-Content "$t\W3CrashFix-report.html" -Raw -ErrorAction SilentlyContinue
        if ($pg -and -not $pg.Contains('The crash happened inside W3PtSlotFix.asi itself.')) { throw 'test_diag: crash inside 00_W3PtSlotFix.asi: the report page lacks the hint' }
    } finally { Remove-Item "$t\00_W3PtSlotFix.asi" -ErrorAction SilentlyContinue }
    'Test passed: a crash inside W3PtSlotFix.asi (any prefix) gets the W3PtSlotFix hint'
    # 3.5.0 (Onno, 7 Dec 2026: "Yes, write both"): a crash inside the graphics driver's file. The stand-in is the test add-on
    # under AMD's file name. In the game folder it is an add-on like any other, so no driver advice; with the test build's
    # W3CF_TEST_DRIVER it counts as the driver's own file: the advice is there, nobody is blamed, the crash stays unknown.
    Copy-Item "$t\tw3se.dll" "$t\amdxc64.dll" -Force
    try {
        foreach ($asDriver in @($false) + @($true | Where-Object { $CrashTest })) {
            Remove-Item "$t\W3CrashFix crash report", "$t\W3CrashFix-report.html" -Recurse -Force -ErrorAction SilentlyContinue
            if ($asDriver) { $env:W3CF_TEST_DRIVER = '1' }
            try { & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crashaddon amdxc64.dll | Out-Null } finally { Remove-Item Env:W3CF_TEST_DRIVER -ErrorAction SilentlyContinue }
            $global:LASTEXITCODE = 0; Clear-DumpOffer $t
            $f = "$t\W3CrashFix crash report\W3CrashFix.crash.log"
            if (-not (Test-Path $f)) { throw "test_diag: crash inside amdxc64.dll (as driver: $asDriver): no crash log" }
            $c = Get-Content $f -Raw
            if ($c -notmatch 'Crash: [^\r\n]* at amdxc64\.dll\+0x') { throw "test_diag: crash inside amdxc64.dll (as driver: $asDriver): the crash address is not in that file" }
            $advice = $c -match 'The crash happened inside the graphics driver \(amdxc64\.dll 1\.4\.5\.0\), not in the game''s own code\.' -and $c.Contains('update the graphics driver, or, if the crashes began after a driver update, go back to the version before it.')
            $blame = $c.Contains('most likely caused by another mod')
            if ($asDriver -and (-not $advice -or $blame)) { throw "test_diag: crash inside the graphics driver: advice $advice, blames an add-on $blame (expected True, False)" }
            if ($asDriver -and -not $c.Contains('This crash is one we do not know yet.')) { throw 'test_diag: crash inside the graphics driver: it no longer counts as an unknown crash' }
            if (-not $asDriver -and ($c.Contains('inside the graphics driver') -or -not $blame)) { throw 'test_diag: an amdxc64.dll in the game folder is taken for the graphics driver' }
        }
    } finally { Remove-Item "$t\amdxc64.dll" -ErrorAction SilentlyContinue }
    "Test passed: a driver's file name in the game folder is an add-on$(if ($CrashTest) { '; a crash inside the graphics driver gets the driver advice' })"
    Remove-Item "$t\tw3se.dll" -ErrorAction SilentlyContinue
    'Test passed: add-on hint (tw3se.dll 1.4.4.0 yes, 1.4.5.0 no)'
    # A personalised report id (since 1.6.2): kept as the user wrote it. One with characters that are not allowed is
    # replaced by a new random id. Release builds only: test builds always use 1337testlulz.
    if (-not $CrashTest) {
        # 3.4.0: a note written by an earlier version (no nxs lines, "40 characters at most") gets the nxs lines
        # above its "; Allowed:" line, once, and says 60; nothing else in it changes.
        $ini = Get-Content "$t\W3CrashFix.ini" -Raw
        $oldNote = [regex]::Replace($ini, '(?s); Crash reports stay anonymous\..*?Without nxs or git, no name is used\.\r\n', '').Replace('60 characters at most', '40 characters at most')
        if ($oldNote -eq $ini -or $oldNote.Contains('Crash reports stay anonymous')) { throw 'test_diag: could not make an old-style ReportId note for the upgrade test' }
        Set-Content "$t\W3CrashFix.ini" $oldNote -Encoding ascii -NoNewline
        & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" heap | Out-Null; $global:LASTEXITCODE = 0
        & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" heap | Out-Null; $global:LASTEXITCODE = 0   # twice: added once only
        $up = Get-Content "$t\W3CrashFix.ini" -Raw
        if (([regex]::Matches($up, '; Crash reports stay anonymous\.')).Count -ne 1 -or $up -notmatch 'Without nxs or git, no name is used\.\r\n; Allowed: letters, digits, _ and -, 60 characters at most\.' -or $up.Contains('40 characters at most')) { throw 'test_diag: an old ReportId note did not get the nxs lines once, or still says 40' }
        if ($up -notmatch '(?m)^ReportId=' ) { throw 'test_diag: the note upgrade lost the ReportId line' }
        # Text before or after the id is kept (Onno, 18 Nov 2026). A completely own id is shelved for 1.7.0, and text in
        # the middle breaks the id: both replaced, like too long or other characters.
        $mid = $rid.Substring(0, 8) + 'CIRI' + $rid.Substring(8)
        # 3.4.0: nxs (named by the Nexus Mods name) in any place, and room for a long name: 60 characters at most.
        $long = 'nxs_' + ('N' * 39) + "_$rid"                                   # 60 characters: kept
        foreach ($case in @(@("Ciri_$rid", "Ciri_$rid"), @("$($rid)ciri", "$($rid)ciri"), @('Geralt_of_Rivia-1272', $null), @($mid, $null),
                            @("nxs_Geralt_$rid", "nxs_Geralt_$rid"), @("$($rid)_Geralt_nxs", "$($rid)_Geralt_nxs"), @("NXS-$($rid)-Geralt", "NXS-$($rid)-Geralt"),
                            @($long, $long), @(($long + 'x'), $null), @("git_Geralt-of-Rivia_$rid", "git_Geralt-of-Rivia_$rid"), @("$($rid)-Geralt_git", "$($rid)-Geralt_git"),
                            @('bad id!', $null), @('Geralt1272', $null), @(('x' * 61), $null),
                            @('Ciri_1337TestLulz_abc', $null))) {   # the test builds' id is reserved, in any case
            $ini = Get-Content "$t\W3CrashFix.ini" -Raw
            Set-Content "$t\W3CrashFix.ini" ($ini -replace '(?m)^ReportId=.*$', "ReportId=$($case[0])") -Encoding ascii -NoNewline
            Remove-Item $clf, "$t\W3CrashFix-report.html" -ErrorAction SilentlyContinue
            & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crash | Out-Null; Clear-DumpOffer $t
            $global:LASTEXITCODE = 0
            $cl = if (Test-Path $clf) { Get-Content $clf -Raw } else { '' }
            $now = IniVal "$t\W3CrashFix.ini" 'ReportId'
            if ($case[1]) {
                if ($now -ne $case[1] -or -not $cl.Contains("Report id: $($case[1])")) { throw "test_diag: the personalised report id '$($case[1])' was not kept (ini: '$now')" }
            } elseif ($now -notmatch '^[0-9A-F]{16}$' -or -not $cl.Contains("Report id: $now")) { throw "test_diag: the invalid report id was not replaced by a new random one (ini: '$now')" }
        }
        # A refused id is reported in W3CrashFix.ini, once, right above ReportId=, with the new id and without a
        # reason (Onno: "notified that their id is invalid ... without revealing the reason"). It stays while the id
        # is the one the mod made, and goes once the user sets a usable id of their own.
        $iniText = Get-Content "$t\W3CrashFix.ini" -Raw; $now = IniVal "$t\W3CrashFix.ini" 'ReportId'
        $notice = "; The ReportId you entered (Ciri_1337TestLulz_abc) can't be used, so a new random id was made: $now"
        if (([regex]::Matches($iniText, '; The ReportId you entered')).Count -ne 1 -or -not $iniText.Contains("$notice`r`nReportId=")) { throw 'test_diag: the refused report id is not reported in W3CrashFix.ini as expected' }
        foreach ($txt in @($iniText, (Get-Content "$t\W3CrashFix.activity.log" -Raw))) { if ($txt -match '(?i)reserved|test build') { throw 'test_diag: the reason for refusing the report id is given away' } }
        & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" heap | Out-Null; $global:LASTEXITCODE = 0
        if (-not (Get-Content "$t\W3CrashFix.ini" -Raw).Contains($notice)) { throw 'test_diag: the notice went away although the id is still the one the mod made' }
        $iniText = Get-Content "$t\W3CrashFix.ini" -Raw
        Set-Content "$t\W3CrashFix.ini" ($iniText -replace '(?m)^ReportId=.*$', "ReportId=Ciri_$now") -Encoding ascii -NoNewline
        & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" heap | Out-Null; $global:LASTEXITCODE = 0
        if ((Get-Content "$t\W3CrashFix.ini" -Raw).Contains('; The ReportId you entered')) { throw 'test_diag: the notice stayed after the user set a usable id' }
        # After 3.7.0 (Onno, 12 Dec 2026): the mod maker's names are no longer blocked in a report id; such an id is
        # used as it is, like any other, and W3CrashFix.ini keeps it without a notice.
        foreach ($res in @("nxs_104Havoc_Havoc104_git_$rid", "hAvOc_$rid", "$($rid)-xhavocx")) {
            $iniText = Get-Content "$t\W3CrashFix.ini" -Raw
            Set-Content "$t\W3CrashFix.ini" ($iniText -replace '(?m)^ReportId=.*$', "ReportId=$res" -replace '(?m)^; ReportId: [^\r\n]*', '; ReportId: an explanation of an earlier version') -Encoding ascii -NoNewline
            Remove-Item $clf, "$t\W3CrashFix-report.html" -ErrorAction SilentlyContinue
            & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crash | Out-Null; Clear-DumpOffer $t
            $global:LASTEXITCODE = 0
            $cl = if (Test-Path $clf) { Get-Content $clf -Raw } else { '' }
            if ((IniVal "$t\W3CrashFix.ini" 'ReportId') -ne $res) { throw "test_diag: ReportId=$res was changed in W3CrashFix.ini" }
            if (-not $cl.Contains("Report id: $res`r") -and -not $cl.Contains("Report id: $res`n")) { throw "test_diag: the report id $res is not used in the crash log" }
            if ((Get-Content "$t\W3CrashFix.ini" -Raw).Contains('; The ReportId you entered')) { throw "test_diag: a notice was written about the usable id $res" }
            # 3.7.0: the explanation of an earlier version is replaced here too (the first 3.7.0 build only took it out).
            $iniText = Get-Content "$t\W3CrashFix.ini" -Raw
            if (([regex]::Matches($iniText, '; ReportId: ')).Count -ne 1 -or $iniText.Contains('an explanation of an earlier version') -or $iniText -notmatch "; Anything else is replaced by a new random id\.\r?\nReportId=$res") { throw "test_diag: with ReportId=$res the explanation above ReportId= is missing, old or there twice" }
        }
        $iniText = Get-Content "$t\W3CrashFix.ini" -Raw
        Set-Content "$t\W3CrashFix.ini" ($iniText -replace '(?m)^ReportId=.*$', "ReportId=Ciri_$now") -Encoding ascii -NoNewline
        'Test passed: the mod maker''s name in a report id is used as it is'
    }
    Remove-Item "$t\W3CrashFix.ini"
    # License dialog (since 3.0.0 the released mod itself; it is shown on every game version): without an acceptance in W3CrashFix.ini the mod asks. The test program presses the buttons
    # itself, so two dialogs flash by. OK must store the acceptance; OK + "I decline" must rename the mod's file and remove the settings.
    $lic = 'build\test\license'
    if (Test-Path $lic) { Remove-Item $lic -Recurse -Force }
    New-Item -ItemType Directory -Force $lic | Out-Null
    Copy-Item "$t\witcher3.exe", build\W3CrashFix.asi $lic
    & "$lic\witcher3.exe" "$PWD\$lic\W3CrashFix.asi" accept | Out-Null
    if ($LASTEXITCODE) { throw "test_diag: the license dialog did not appear or Accept failed (exit $LASTEXITCODE)" }
    $ll = Get-Content "$lic\W3CrashFix.activity.log" -Raw
    foreach ($need in 'license: asking the user to accept the license (GNU GPL v3 or later)', 'held until the user has chosen', 'license: the game continues', 'license: accepted (saved in W3CrashFix.ini') {
        if (-not $ll.Contains($need)) { throw "test_diag: license log lacks '$need'" }
    }
    if ((IniVal "$lic\W3CrashFix.ini" 'LicenseAccepted') -ne $licId) { throw 'test_diag: OK did not store the license id in W3CrashFix.ini' }
    # An acceptance given for another license text does not count: the dialog must come back and the value must be replaced.
    Set-Content "$lic\W3CrashFix.ini" "[W3CrashFix]`r`nLicenseAccepted=OLD-0" -Encoding ascii
    & "$lic\witcher3.exe" "$PWD\$lic\W3CrashFix.asi" accept | Out-Null
    if ($LASTEXITCODE) { throw "test_diag: the dialog did not return for an acceptance of another version (exit $LASTEXITCODE)" }
    if ((IniVal "$lic\W3CrashFix.ini" 'LicenseAccepted') -ne $licId) { throw 'test_diag: LicenseAccepted in W3CrashFix.ini was not updated to this license id' }
    if ((Get-Content "$lic\W3CrashFix.activity.log" -Raw) -notmatch 'license: an acceptance of an earlier license text was found') { throw 'test_diag: the dialog did not say that the license has changed' }
    # Coming from 1.5.0: the acceptance is in W3CrashFix.accepted. It must be taken over (no dialog) and the old file removed.
    Remove-Item "$lic\W3CrashFix.ini"
    Set-Content "$lic\W3CrashFix.accepted" $licId -Encoding ascii
    & "$lic\witcher3.exe" "$PWD\$lic\W3CrashFix.asi" heap | Out-Null
    $global:LASTEXITCODE = 0
    $ll = Get-Content "$lic\W3CrashFix.activity.log" -Raw
    if ($ll.Contains('license: asking')) { throw 'test_diag: the license was asked again although 1.5.0 had stored the acceptance in W3CrashFix.accepted' }
    if ((Test-Path "$lic\W3CrashFix.accepted") -or (IniVal "$lic\W3CrashFix.ini" 'LicenseAccepted') -ne $licId) { throw 'test_diag: W3CrashFix.accepted was not taken over into W3CrashFix.ini' }
    if ((IniVal "$lic\W3CrashFix.ini" 'OpenReportPage') -ne '1') { throw 'test_diag: W3CrashFix.ini does not show OpenReportPage=1' }
    if ((IniVal "$lic\W3CrashFix.ini" 'OpenLogFolder') -ne '0') { throw 'test_diag: W3CrashFix.ini does not show OpenLogFolder=0 (off by default)' }
    # The Enter key: ignored in the first 3 seconds, then the same as the OK button (for players without a mouse).
    Remove-Item "$lic\W3CrashFix.ini"
    $enterOut = & "$lic\witcher3.exe" "$PWD\$lic\W3CrashFix.asi" enter
    if ($LASTEXITCODE) { throw "test_diag: the Enter key test failed (exit $LASTEXITCODE): $enterOut" }
    if ((IniVal "$lic\W3CrashFix.ini" 'LicenseAccepted') -ne $licId) { throw 'test_diag: Enter after 3 seconds did not accept the license' }
    # 3.1.0, the crash-dump offer (added 30 Nov 2026 at Onno's go, "Yes, add the tests"). The test program presses the
    # real buttons (stand-in modes "dumpyes" / "dumpno"), and checks that the game's window waits for the answer.
    # (1) an unknown crash (the stand-in has no mods and no other files) leaves UnknownCrashPending=1;
    # (2) "No" writes 0 and leaves CrashDump off; (3) after "No" the offer does not come back;
    # (4) "Yes" switches CrashDump on; (5) with CrashDump already on, the offer is not shown.
    function Set-DumpIni($pending, $dump) { Set-Content "$lic\W3CrashFix.ini" "[W3CrashFix]`r`nLicenseAccepted=$licId`r`nOpenReportPage=0`r`nCrashDump=$dump$(if ($pending -ne '') { "`r`nUnknownCrashPending=$pending" })" -Encoding ascii }
    Set-DumpIni '' '0'
    & "$lic\witcher3.exe" "$PWD\$lic\W3CrashFix.asi" crash | Out-Null
    if ($LASTEXITCODE -eq 0) { throw 'test_diag: the crash-dump offer test: the stand-in did not crash' }
    $global:LASTEXITCODE = 0
    if ((IniVal "$lic\W3CrashFix.ini" 'UnknownCrashPending') -ne '1') { throw 'test_diag: an unknown crash did not write UnknownCrashPending=1' }
    # 3.1.0, the unknown-crash box (positive case): this crash IS unknown (no mods, no other files, 5.02+ game), so the
    # report page must show the box of its own, after the verdict and before "The file to send" (no dump yet, so the
    # "crash log is the most useful thing" wording, and "optional" is not a word anywhere - there is no dump listed).
    $uRp = if (Test-Path "$lic\W3CrashFix-report.html") { Get-Content "$lic\W3CrashFix-report.html" -Raw } else { '' }
    if (-not $uRp) { throw 'test_diag: the unknown-crash report page was not made (W3CrashFix-report.html missing)' }
    if (-not $uRp.Contains('<div class="u"><b>This crash is new to us.</b>')) { throw 'test_diag: an unknown crash does not show its own box on the report page' }
    if (-not $uRp.Contains('Your crash log is the most useful thing you can send. With it, we can look at what happened.')) { throw 'test_diag: the unknown-crash box (no dump) lacks the crash-log request' }
    if ($uRp.Contains('This crash is known')) { throw 'test_diag: an unknown crash shows the known-crash box (it must not)' }
    $o = & "$lic\witcher3.exe" "$PWD\$lic\W3CrashFix.asi" dumpno
    if ($LASTEXITCODE) { throw "test_diag: the crash-dump offer did not appear or did not hold the game for No (exit $LASTEXITCODE): $o" }
    $ll = Get-Content "$lic\W3CrashFix.activity.log" -Raw
    if (-not $ll.Contains('crash dumps: left off by the offer')) { throw 'test_diag: No did not log "crash dumps: left off by the offer"' }
    if ((IniVal "$lic\W3CrashFix.ini" 'UnknownCrashPending') -ne '0' -or (IniVal "$lic\W3CrashFix.ini" 'CrashDump') -ne '0') { throw 'test_diag: No did not leave UnknownCrashPending=0 and CrashDump=0' }
    & "$lic\witcher3.exe" "$PWD\$lic\W3CrashFix.asi" dumpno | Out-Null      # no offer due: the game's window is not held, so the stand-in ends with 5
    if ($LASTEXITCODE -ne 5 -or (Get-Content "$lic\W3CrashFix.activity.log" -Raw).Contains('crash dumps:')) { throw "test_diag: the crash-dump offer came back after No (exit $LASTEXITCODE)" }
    $global:LASTEXITCODE = 0
    Set-DumpIni '1' '0'
    $o = & "$lic\witcher3.exe" "$PWD\$lic\W3CrashFix.asi" dumpyes
    if ($LASTEXITCODE) { throw "test_diag: the crash-dump offer did not appear or did not hold the game for Yes (exit $LASTEXITCODE): $o" }
    if (-not (Get-Content "$lic\W3CrashFix.activity.log" -Raw).Contains('crash dumps: switched on by the offer')) { throw 'test_diag: Yes did not log "crash dumps: switched on by the offer"' }
    if ((IniVal "$lic\W3CrashFix.ini" 'CrashDump') -ne '1' -or (IniVal "$lic\W3CrashFix.ini" 'UnknownCrashPending') -ne '0') { throw 'test_diag: Yes did not write CrashDump=1 and UnknownCrashPending=0' }
    Set-DumpIni '1' '1'
    & "$lic\witcher3.exe" "$PWD\$lic\W3CrashFix.asi" dumpno | Out-Null      # crash dumps already on: no offer, the game's window is not held (exit 5)
    if ($LASTEXITCODE -ne 5 -or (Get-Content "$lic\W3CrashFix.activity.log" -Raw).Contains('crash dumps:')) { throw "test_diag: the crash-dump offer appeared although CrashDump=1 (exit $LASTEXITCODE)" }
    $global:LASTEXITCODE = 0
    # Decline: the mod's file is renamed and the settings file goes (here it holds a report id from an earlier acceptance).
    Set-Content "$lic\W3CrashFix.ini" "[W3CrashFix]`r`nReportId=0123456789ABCDEF" -Encoding ascii
    & "$lic\witcher3.exe" "$PWD\$lic\W3CrashFix.asi" decline | Out-Null
    if ($LASTEXITCODE) { throw "test_diag: Decline failed (exit $LASTEXITCODE)" }
    $ll = Get-Content "$lic\W3CrashFix.activity.log" -Raw
    if ((Test-Path "$lic\W3CrashFix.asi") -or -not (Test-Path "$lic\W3CrashFix.removed")) { throw 'test_diag: Decline did not rename the mod''s file' }
    if (Test-Path "$lic\W3CrashFix.ini") { throw 'test_diag: Decline did not remove W3CrashFix.ini' }
    if (-not $ll.Contains('license: declined - the mod''s file was renamed')) { throw 'test_diag: license log lacks the decline line' }
    if ($ll.Contains('hooks installed') -or $ll.Contains('crash handler')) { throw 'test_diag: the mod started working although the license was declined' }
    'Test passed: diagnostic, caller names, crash report, report id, in-game mods, settings file, license dialog and crash-dump offer'
    # Task 33 (Onno, 15 Dec 2026: the crash in the main menu, a few seconds in, left no report): the game takes the
    # mod's top-level filter's place, and a crash a few seconds later. The stand-in overwrites the process's top-level
    # filter with a foreign one (that stands in for the game's own reporter, which handles the crash and ends the
    # process, so the mod never gets to it), waits through a gap the old code's 30 s check could not reach, and
    # crashes. Old code: the foreign filter is in front at crash time, so no report is made. New code: the 2 s check
    # has put the mod's filter back in front, so the mod reports first and then hands over to the foreign one. The
    # run FAILS when no crash log is made, so it fails on the old code and passes on the new (a test that fails
    # first). Placed at the end of this section on purpose: it makes a fresh crash log and report page, and restores
    # the settings file exactly as it was; nothing after it reads those, so it cannot disturb the checks that came
    # before it.
    Remove-Item "$t\W3CrashFix crash report" -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item "$t\W3CrashFix-report.html" -ErrorAction SilentlyContinue
    $cgIni = "$t\W3CrashFix.ini"; $cgKeep = if (Test-Path $cgIni) { [IO.File]::ReadAllText($cgIni) } else { $null }   # the earlier tests may leave no settings file
    Set-Content "$t\W3CrashFix.ini" "[W3CrashFix]`r`nLicenseAccepted=$licId`r`nOpenReportPage=0" -Encoding ascii   # accepted, no dialog, no page
    $so = & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crashguard | Out-Null; $sx = $LASTEXITCODE; $global:LASTEXITCODE = 0; Clear-DumpOffer $t
    if ($null -ne $cgKeep) { [IO.File]::WriteAllText($cgIni, $cgKeep) } else { Remove-Item $cgIni -ErrorAction SilentlyContinue }   # restore the settings file exactly as it was before this test
    if ($sx -eq 0) { throw 'test_diag: crashguard: the stand-in did not crash (exit code 0): a crash in the gap was expected' }
    # The foreign handler ends the process with 55. Seeing 55 proves the mod reported first and then handed over to
    # the game's own reporter (the foreign one ran after us). Any other code would mean the foreign one never got its
    # turn (or that our own report took the crash), which is the re-entry bug task 33 round 2 closes.
    if ($sx -ne 55) { $got = "$sx"; throw "test_diag: crashguard: expected exit code 55 (the foreign handler ran after our report) but got $got - the game's own reporter did not get its turn after the report" }
    $cl = if (Test-Path $clf) { Get-Content $clf -Raw } else { '' }
    if (-not $cl) { throw 'test_diag: crashguard: no crash log was made - the foreign handler was in front at crash time and no 2 s check put the mod''s filter back in front (task 33)' }
    if (-not $cl.Contains('!!!! CRASH: exception 0xC0000005')) { throw 'test_diag: crashguard: the crash log lacks the crash line' }
    if (-not $cl.Contains('Crash: exception 0xC0000005 (access violation, writing address 0x0) at witcher3.exe+0x')) { throw 'test_diag: crashguard: the crash log lacks the crash address' }
    'Test passed: a crash a few seconds after the game took our top-level filter''s place still gets a report (task 33)'
    # Task 33 r2 (case a, the re-entry the old code could loop in): the game's way of calling our filter back.
    # The stand-in replaces the mod's top-level filter with one that SAVES the mod's filter (g_callingSaved, like the
    # game does), and when it gets the crash it calls the saved one back and acts on the answer, like a real reporter:
    # "nothing to add" (EXCEPTION_CONTINUE_SEARCH) -> the game's own reporter runs, it ends the process with 57;
    # "handled" (EXCEPTION_EXECUTE_HANDLER) -> the mod claimed it, so the game's reporter does not run, it ends with 59.
    # New code: the mod's re-entry sees g_inPrevThis (we are inside its own hand-off, a per-thread flag since round 3)
    # and answers "nothing to add" -> 57.
    # Round 1: the mod's re-entry answers "handled" -> 59. So this test fails on the present (round 1) code and passes
    # on the new. build.ps1 checks for 57.
    Remove-Item "$t\W3CrashFix crash report" -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item "$t\W3CrashFix-report.html" -ErrorAction SilentlyContinue
    $cbIni = "$t\W3CrashFix.ini"; $cbKeep = if (Test-Path $cbIni) { [IO.File]::ReadAllText($cbIni) } else { $null }   # the earlier tests may leave no settings file
    Set-Content "$t\W3CrashFix.ini" "[W3CrashFix]`r`nLicenseAccepted=$licId`r`nOpenReportPage=0" -Encoding ascii
    $cb = & "$t\witcher3.exe" "$PWD\$t\W3CrashFix.asi" crashback | Out-Null; $cbx = $LASTEXITCODE; $global:LASTEXITCODE = 0; Clear-DumpOffer $t
    if ($null -ne $cbKeep) { [IO.File]::WriteAllText($cbIni, $cbKeep) } else { Remove-Item $cbIni -ErrorAction SilentlyContinue }   # restore the settings file exactly as it was before this test
    if ($cbx -ne 57) { $got = "$cbx"; throw "test_diag: crashback: expected exit code 57 (the re-entry answered 'nothing to add', so the game's reporter ended the process) but got $got - the re-entry claimed the crash (task 33 r2, case a)" }
    $cbcl = if (Test-Path $clf) { Get-Content $clf -Raw } else { '' }
    if (-not $cbcl.Contains('!!!! CRASH: exception 0xC0000005')) { throw 'test_diag: crashback: the crash log lacks the crash line - the mod did not report before the re-entry' }
    'Test passed: a handler that calls our filter back gets the "nothing to add" answer (no loop, the game''s reporter still runs) (task 33 r2, case a)'
} elseif ($code -eq 3) { 'Test passed: diagnostic (no D3D12 device here, caller names not tested)' }
else { throw "test_diag exited with $code`: $out" }

# Uninstall leaves no traces (Onno, 18 Nov 2026: "no traces should be left behind"): in a stand-in game folder with
# every file the mod and the installer can leave in bin\x64_dx12, "--uninstall" must leave only the game's own file.
$u = 'build\test\uninstall'; $ub = "$u\bin\x64_dx12"
Remove-Item $u -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force "$ub\W3CrashFix crash report" | Out-Null
Copy-Item "$t\witcher3.exe" $ub
Copy-Item build\W3CrashFix.asi "$ub\W3CrashFix.asi"; Copy-Item build\W3CrashFix.asi "$ub\W3CrashFix.removed"
foreach ($n in 'W3CrashFix.ini', 'W3CrashFix.accepted', 'W3CrashFix.id', 'W3CrashFix.noreport', 'W3CrashFix-report.html', 'W3CrashFix.crash.log',
               'W3CrashFix crash report\W3CrashFix.crash.log', 'W3CrashFix crash report\W3CrashFix.crash.dmp', 'W3CrashFix.activity.log', 'W3CrashFix.activity.previous.log', 'W3CrashFix.log', 'W3CrashFix.previous.log', 'W3CrashFix-send-log.html') {
    Set-Content "$ub\$n" 'x' -Encoding ascii
}
$p = Start-Process build\W3CrashFix-Installer.exe -ArgumentList '--uninstall', "`"$PWD\$u`"" -Wait -PassThru -WindowStyle Hidden
if ($p.ExitCode) { throw "uninstall test: the installer's --uninstall failed (exit $($p.ExitCode))" }
$left = @(Get-ChildItem $ub -Force | Where-Object { $_.Name -ne 'witcher3.exe' } | ForEach-Object Name)
if ($left.Count) { throw "uninstall test: Uninstall left traces behind: $($left -join ', ')" }
Remove-Item $u -Recurse -Force
'Test passed: Uninstall leaves no traces'

# The report page after a crash, outside the game (see -WindowTest at the top). The stand-in game crashes while one of
# its own windows is frozen; the mod must open the report page and then let the program end. If the
# program is still there after 30 seconds, the mod is waiting for something it must never wait for.
if ($WindowTest) { foreach ($wa in 'crashwin', 'crashdeepwin') {   # a plain crash, then a stack overflow (9 Dec 2026)
    # Onno, 20 Nov 2026: "if you open windows and tabs during building, could you close them when you're done?" The test
    # opens the report page in the default browser; it is closed again
    # at the end. The browser tab is the active report-page tab right after
    # the test (see the clean-up below).
    $browsers = 'chrome', 'msedge', 'firefox', 'brave', 'opera'
    function Get-ReportTabWindows { @(Get-Process $browsers -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowTitle -like 'W3CrashFix crash report*' }) }
    $wt = 'build\test\window'
    if (Test-Path $wt) { Remove-Item $wt -Recurse -Force }
    New-Item -ItemType Directory -Force $wt | Out-Null
    Copy-Item "$t\witcher3.exe", build\W3CrashFix.asi $wt
    Set-Content "$wt\W3CrashFix.ini" "[W3CrashFix]`r`nLicenseAccepted=$licId`r`nOpenReportPage=1`r`nOpenLogFolder=$(if ($wa -eq 'crashwin') { 1 } else { 0 })" -Encoding ascii   # accepted: no license dialog in this test; the folder window (24 Dec 2026) in the first run only
    # Onno, 3 Dec 2026: "if you test something in chrome while chrome wasn't running, close chrome when ur done".
    $browsersBefore = @(Get-Process $browsers -ErrorAction SilentlyContinue | ForEach-Object ProcessName | Sort-Object -Unique)
    $proc = Start-Process "$PWD\$wt\witcher3.exe" -ArgumentList "`"$PWD\$wt\W3CrashFix.asi`"", $wa -PassThru -WindowStyle Hidden
    $ended = $proc.WaitForExit(30000)
    if ($ended -and $proc.ExitCode -eq 9) { throw 'window test: the frozen stand-in window was not visible, so the test proves nothing' }
    if (-not $ended) { Stop-Process -Id $proc.Id -Force; throw 'window test: the stand-in game was still there 30 seconds after its crash - the mod hangs in its crash handling' }
    $wl = Get-Content "$wt\W3CrashFix.activity.log" -Raw
    foreach ($need in $(if ($wa -eq 'crashwin') { '!!!! CRASH: exception 0xC0000005' } else { '!!!! CRASH: exception 0xC00000FD' }), 'crash report: page opened; the folder path is copied by its Send button', 'crash report: saved and opened W3CrashFix-report.html') {
        if (-not $wl.Contains($need)) { throw "window test: the log lacks '$need'" }
    }
    if ($wl.Contains("opened the crash log's folder (OpenLogFolder=1)") -ne ($wa -eq 'crashwin')) { throw "window test ($wa): the log folder must open with OpenLogFolder=1 and stay closed with 0" }
    if ($wl.Contains('took longer than 12 seconds')) { throw 'window test: opening the page ran into the 12-second limit' }
    if ($wl.Contains('its browser window was not found')) { throw 'window test: the browser window was not found; the test proves nothing' }
    "Window test passed ($wa): with a frozen window of its own, the stand-in game ended by itself after its crash. Log lines:"
    ($wl -split "`r?`n" | Where-Object { $_ -match 'crash report:' }) | ForEach-Object { '  ' + $_ }
    # Clean up what the test opened.
    $closed = @()
    # The folder window of this test only: matched on its full path, so other Explorer windows stay open.
    $wtDir = (Resolve-Path $wt).Path + '\W3CrashFix crash report'
    $folders = @((New-Object -ComObject Shell.Application).Windows() | Where-Object { try { $_.Document.Folder.Self.Path -eq $wtDir } catch { $false } })
    if ($wa -eq 'crashwin' -and -not $folders) { throw 'window test: OpenLogFolder=1, but no folder window on the crash log is open' }
    foreach ($w in $folders) { $w.Quit(); $closed += 'the folder window' }
    # The test's page opens as a new tab, and a new tab is the active one, so the browser window's title shows it.
    # Only that one active tab is closed (Ctrl+W once), even if an older report page is open in another tab
    # (Onno, 20 Nov 2026: "you didn't close the chrome tab that you opened during building").
    $ws = New-Object -ComObject WScript.Shell
    $b = Get-ReportTabWindows | Select-Object -First 1
    if ($b -and $ws.AppActivate($b.Id)) { Start-Sleep -Milliseconds 300; $ws.SendKeys('^w'); $closed += "the report page tab ($($b.ProcessName))" }
    # Windows may refuse to bring the browser to the front from a background program; then Ctrl+W would not reach it.
    # Say so plainly instead of leaving the tab open without a word (Onno, 11 Dec 2026: "you left some tabs open in chrome").
    elseif ($b) { "WARNING: the report page tab of this window test is still open in $($b.ProcessName) (Windows did not let the build bring it to the front): close it by hand" }
    # A browser that was not running before the test was started by it: close it the normal way (its windows get
    # the close message, as when you click X), so nothing of the test stays open.
    Start-Sleep -Milliseconds 800
    foreach ($name in @(Get-Process $browsers -ErrorAction SilentlyContinue | ForEach-Object ProcessName | Sort-Object -Unique)) {
        if ($browsersBefore -contains $name) { continue }
        $n = 0
        foreach ($bp in @(Get-Process $name -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 })) { if ($bp.CloseMainWindow()) { $n++ } }
        $closed += "$name (it was not running before the test; $n window(s) asked to close)"
    }
    if ($closed) { 'Closed after the window test: ' + ($closed -join ', ') }
} }

# A release build must not contain the crash-test keys.
if (-not $CrashTest -and (Select-String -Path build\W3CrashFix.asi, build\dinput8.dll -Pattern 'crash keys are enabled' -Encoding ascii -Quiet)) {
    throw 'The built mod contains crash-test code, but -CrashTest was not given.'
}
# The mod that gets released has the license dialog.
foreach ($f in 'build\W3CrashFix.asi', 'build\dinput8.dll') {
    if (-not (Select-String -Path $f -Pattern 'license: asking the user' -Encoding ascii -Quiet)) { throw "The license dialog is missing from $f." }
}
if ($CrashTest) { 'NOTE: this is a CRASH-TEST BUILD (Ctrl+Alt+Shift+F1, F2, F6, F7, F8, F9 and F12 crash the game; F10 / F11 test the game bug guard with slot 0, F3 / F4 with a slot far too large, F5 plays another mod hooking it, Insert calls function C through the game''s own method table with slot 0). Do not release it.' }

if ($Package) {
    $ver = (Select-String src\w3crashfix.c -Pattern '#define W3CF_VERSION "(.+)"').Matches[0].Groups[1].Value
    try { if (Test-Path dist) { Remove-Item dist -Recurse -Force -ErrorAction Stop } }
    catch { throw "Can't clear dist\ - is a zip open in 7-Zip or Explorer? ($($_.Exception.Message))" }
    $gitAuthor = 'Onno Struijk (Havoc104)'      # as written in the repository
    $utf8 = New-Object Text.UTF8Encoding $false

    function Zip($stage, $zip) { Compress-Archive -Path "$stage\*" -DestinationPath $zip; Remove-Item $stage -Recurse -Force }
    # README/LICENSE with the platform's author name
    function Docs($dir, $author) {
        New-Item -ItemType Directory -Force $dir | Out-Null
        foreach ($d in 'README.md', 'LICENSE') {
            [IO.File]::WriteAllText("$PWD\$dir\$d", [IO.File]::ReadAllText("$PWD\$d").Replace($gitAuthor, $author), $utf8)
        }
    }
    # installer whose file properties show the platform's author name
    function Installer($author, $out) {
        if ($author -eq $gitAuthor) { Copy-Item build\W3CrashFix-Installer.exe $out; return }
        $rc = [IO.File]::ReadAllText("$PWD\src\installer.rc").Replace($gitAuthor, $author)
        $rc = $rc.Replace('"installer.manifest"', '"../../src/installer.manifest"').Replace('"installer.ico"', '"../../src/installer.ico"').Replace('"../build/', '"../../build/')
        New-Item -ItemType Directory -Force build\variant | Out-Null
        [IO.File]::WriteAllText("$PWD\build\variant\installer.rc", $rc, $utf8)
        Run @cc @installerFlags -o $out src\installer.c build\variant\installer.rc @guiLibs
        Set-PeChecksum $out
    }
    function Pack($platform, $author, [switch]$InstallerAsZip) {
        $out = "dist\$platform"; New-Item -ItemType Directory -Force $out | Out-Null
        foreach ($kind in 'asi', 'standalone') {
            $stage = "$out\stage"
            New-Item -ItemType Directory -Force "$stage\bin\x64_dx12" | Out-Null
            Copy-Item $(if ($kind -eq 'asi') { 'build\W3CrashFix.asi' } else { 'build\dinput8.dll' }) "$stage\bin\x64_dx12\"
            Docs "$stage\W3CrashFix-docs" $author
            Zip $stage "$out\W3CrashFix-$ver-$kind.zip"
        }
        if ($InstallerAsZip) {
            $stage = "$out\stage"
            Docs $stage $author
            Installer $author "$stage\W3CrashFix-Installer.exe"
            Zip $stage "$out\W3CrashFix-$ver-installer.zip"
        } else {
            Installer $author "$out\W3CrashFix-$ver-Installer.exe"
        }
    }

    Pack github $gitAuthor
    $src = "dist\github\stage\W3CrashFix-$ver"   # source archive (what GitHub also generates from a tag)
    New-Item -ItemType Directory -Force $src | Out-Null
    Copy-Item src, .github, build.ps1, Install-W3CrashFix.ps1, README.md, LICENSE, .gitignore $src -Recurse
    Compress-Archive -Path $src -DestinationPath "dist\github\W3CrashFix-$ver-source.zip"
    Remove-Item dist\github\stage -Recurse -Force

    Pack nexus 'Onno Struijk (104Havoc)'

    Get-ChildItem dist -Recurse -File | Select-Object @{n = 'File'; e = { $_.FullName.Substring($PWD.Path.Length + 1) } }, Length
}
