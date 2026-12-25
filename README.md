# W3CrashFix

**Stops six known bugs in The Witcher 3: Wild Hunt Remastered from crashing the game, and helps you find out why it crashed when something else goes wrong.**

- **It blocks six crash bugs in the game.** Five of the six guards are still experimental.
- **It explains other crashes.** After a crash, a page opens that says what crashed and, where it can tell, why: another mod, the graphics card, the processor or the game itself.
- **It is careful with your game and your data.** It changes no game files and no scripts. It changes the running game only in memory, only for its guards (one setting, `GameBugGuard`, switches all six off). It never connects to the internet. A report is only sent if you send it yourself.

For game version 5.02 or newer, in DirectX 12 mode, from any store.

**Quick facts**

- **Works on:** Steam, GOG and Epic, game version 5.02 or newer, DirectX 12 only. Tested on Steam.
- **Recommended:** the ASI version with Ultimate ASI Loader (the only loader we test with), placed directly in `bin\x64_dx12`, not in a subfolder. The standalone `dinput8.dll` version is only for players without an ASI loader; it clashes with other mods that bring their own `dinput8.dll` (the script extender or Script Compilation Window Restored, for example).
- **Files:** the settings (`W3CrashFix.ini`), the activity log and the report page sit next to the mod. Crash logs go in the folder `W3CrashFix crash report` there.
- **The report:** names a crash's cause when it knows it. With other mods it says another mod is a likely cause, not which one; it names a file only if that file is in the call stack of the crash.
- **The guards:** on by default. The game bug guard, its ten extra places and the two list guards switch on where they find the game's code; the item lookup guard, the save text guard and the frame guard need the code of game version 5.0.17.
- **Experimental and off by default:** `CpuErrorRetry`, which lets the game carry on after a processor error. It has a risk.
- **What it changes:** no game files. It changes the running game in memory, only to stop six known game bugs; `GameBugGuard=0` in `W3CrashFix.ini` switches all six guards off together.

**On this page:** [Quick start](#quick-start) · [The six game bugs](#the-six-game-bugs-it-blocks) · [When the game crashes](#when-the-game-crashes) · [Crashes it can't prevent](#crashes-it-cant-prevent-and-what-may-help) · [Questions](#questions) · [Installation in detail](#installation-in-detail) · [Settings](#settings) · [Crash reports in detail](#crash-reports-in-detail) · [Technical details](#technical-details) · [Changelog](#changelog) · [Building from source](#building-from-source)

## Quick start

1. Install [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases/latest) (x64): put its `dinput8.dll` in `<game folder>\bin\x64_dx12`. Skip this if you already have it.
2. Download the **ASI version** from the [latest release](https://github.com/Havoc104/W3CrashFix/releases/latest) and extract it into the game folder.
3. Start the game and accept the license. You only have to do that once.

That's all. There is nothing to set up.

**Don't want to install a loader?** Take the **standalone version** instead and extract it into the game folder. It is only for players who don't have an ASI loader. Don't use it if another mod already has a `dinput8.dll` there (the script extender or Script Compilation Window Restored, for example): only one can be in the folder. There is also an [installer](#optional-the-installeruninstaller).

## The six game bugs it blocks

- **The crash right after loading.** The game sometimes looks up something with a number that can't be right, and crashes. W3CrashFix makes it skip that step. This bug is rare: seen eight times so far, by seven players. Since 3.7.0 the guard covers ten more places in the game with the same bug: two players still crashed at one of them after the guard had stepped in. [More](#the-guard-against-the-crash-right-after-loading)
- **Too many textures** (experimental). The game has room for 8,192 textures in one of its lists, but doesn't check whether the list is full. We saw it overflow in a game with more than 270 mods. W3CrashFix leaves out what no longer fits. [More](#the-guards-for-textures-and-world-objects)
- **Too many objects in the world** (experimental). The same mistake in another list, with room for 102,400 objects. We saw this one in a game without any mods. [More](#the-guards-for-textures-and-world-objects)
- **An item the inventory can't find** (experimental). When you open the inventory, the game builds Geralt's figure with what he wears. Sometimes it looks up an item that isn't in its own list, and crashes. Three players sent this crash. W3CrashFix makes the game leave that one item out of the figure instead. [More](#the-item-lookup-guard)
- **A save with an impossible mod name** (experimental). A save holds a list of the mods that were installed. In some saves a name in that list has an impossible length, and the game crashes while loading. Eight players sent this crash, three of them without any mods. W3CrashFix makes the game read that one name as empty, so it can go on loading. [More](#the-save-text-guard-and-the-frame-guard)
- **A frame that was already cleaned up** (experimental). At the end of drawing a frame, one part of the game sometimes marks a frame as finished that another part has just cleaned up, and crashes. Three players sent this crash, two of them without any mods. W3CrashFix makes the game pass over that step, which was already done. [More](#the-save-text-guard-and-the-frame-guard)

We tested the two list guards in the game with the limits set much lower, and the last three guards with test keys. Our own game hasn't met any of these five bugs in normal play, so we haven't seen these guards step in there. The last three work on game version 5.0.17 (patch 5.02) only.

**Black trees or bushes?** That is what left-out textures looked like in our test. Open `W3CrashFix.activity.log` and look for `texture list is full`. If it's there, fewer mods that add textures may help. If it isn't, the black has another cause.

## When the game crashes

A report page opens in your browser. It tells you in plain words what W3CrashFix found. The crash log is saved in a folder of its own next to the mod, `W3CrashFix crash report`; the page's Send button copies that folder's path, so you can paste it on the upload page and pick the file there (or drag the file straight onto the page).

**A report from W3CrashFix doesn't mean W3CrashFix caused the crash.** It reports every crash of the game. In the reports sent so far, its own code was never part of the crash.

**Please send your crash log.** All six guards exist because of crash reports and crash dumps. You don't need an account:

1. Click **Send the crash log** on the report page. An upload page opens, and the crash log's folder path is copied.
2. Click **Click Here to Add Files**, press Ctrl+V and then Enter, and pick the crash log (with a crash dump: pick both). Or drag the file straight onto the page.
3. Type any name you like and click Upload.

We look at reports from game version 5.02 or newer, made by W3CrashFix 3.0.0 or newer. Older ones are deleted without being analysed. What a report contains, crash dumps and the report id are explained under [Crash reports in detail](#crash-reports-in-detail).

## Crashes it can't prevent, and what may help

### "Gpu Crash for unknown reasons"

The graphics card dropped out. This usually comes from the graphics driver or the hardware, and it happens with and without mods: twenty-nine players have reported it. W3CrashFix can't prevent it, so we no longer look into it. What may help:

- Update the graphics driver.
- Remove any overclock or undervolt of the graphics card.
- With 8 GB of video memory or less, lower texture quality and ray tracing.
- Look at Windows' own record: press Win+R, run `perfmon /rel` and look for a "Hardware error" at the time of the crash.

One exception: if the "GPU state" line of the crash log says INVALID_CALL or ACCESS_DENIED, a request to the graphics card was not allowed. Then the game, a mod or an add-on can be the cause, so also try without mods and add-ons.

### "The game could not create its picture output"

The game needs this output (the "swap chain") to bring its picture to its window. If it can't be created, the game stops itself. The game calls this a GPU crash, but the graphics card didn't drop out. We know what failed, not why. We have seen it once, at the start of a game without other mods. What may help:

- Restart the PC and start the game again.
- Update the graphics driver. If this began after a driver update, go back to the version before it.
- Try once without overlays, recording programs and add-ons such as ReShade.
- Send the crash log: its "Picture output" line can show the error code.

### "The processor reported an error"

The processor reported an error that the game's code at that place can't cause. This points to the processor, its settings or a program outside the game, not to a mod. What may help:

- Remove any overclock or undervolt of the processor.
- Try once with XMP or EXPO off.
- Update the BIOS, and check the processor's temperature while playing.
- Send the crash log: it helps to see how often this happens.

There is also an experimental setting that lets the game carry on after this error. It is off by default and has a risk: read [The processor error and the retry](#the-processor-error-and-the-retry) first.

### Many crashes, each in a different place

Does the game keep crashing without mods, and does the report name a different address almost every time? Then your PC is probably unstable: a bug in the game usually crashes in the same place. We can't fix that from our side. What may help:

- Remove any overclock or undervolt of the processor, the memory and the graphics card.
- Try once with XMP or EXPO off.
- Test your memory, for example with MemTest86.
- Check the temperatures while playing.

**@The player whose name starts with a D:** thank you for all your reports. They strongly suggest that your system is unstable. We can't fix that for you, but the tips above are a good place to start.

### "The game crashed while it restored the saved state of a place"

This happens when you arrive somewhere, for example after a fast travel. The game reads a value that was stored in a form its save reader can't handle, and goes on without checking. That is a bug in the game itself: two players sent it, both from games without mods. W3CrashFix can't guard against it, because passing over that value would leave the rest of the loading out of step. What may help:

- Load your last save again.
- If it happens every time at the same place, try an older save.
- Send the crash log: it helps to see when and where this happens.

### "The game uses AVX instructions, and this PC can't run them"

The game stops right at its start. It needs a processor with AVX, or AVX is switched off. No mod causes this, and W3CrashFix can't work around it. What may help:

- Look up your processor on its maker's website: the specifications say whether it has AVX. Its name is in the crash log, in the line "Processor".
- If it has AVX: check in the BIOS that AVX is not switched off, and update the BIOS.
- AVX can also be switched off in Windows, with the boot setting `xsavedisable`. If you or a program changed that, change it back and restart the PC.
- If it has no AVX, this version of the game can't run on it.

### Other crashes

- **Crashes caused by other mods.** The report says when another mod is the likely cause, and names the file if it can. The author of that mod is the one to ask. To find out which one, switch off half of your mods and play. If the crash stays away, the cause is probably in the half you switched off. Repeat with that half.
- **Stack overflow.** A part of the game ran out of its own working memory, usually because functions kept calling each other without end. It has nothing to do with how much memory your PC has. Since 3.6.0 this crash gets a full report too. Since 3.8.0 the report also tells when one part of the game asked for more of that memory at once than it has in total. That amount was probably wrong, for example because it came from damaged data: try another save, or let Steam, GOG or Epic check the game's files.
- **Too little memory.** Lower settings or fewer mods may help.
- **Freezes.** When the game stops responding without crashing, W3CrashFix can't make a crash report.
- **Other bugs in the game.** When a crash turns out to be a bug in the game, we try to guard against it as well. A guard is added only when it worked in our tests.

## Questions

**How do I know it works?** Start the game, then open `bin\x64_dx12\W3CrashFix.activity.log`. Near the top it says that W3CrashFix is loaded and whether the six guards are on. See [Check that it works](#check-that-it-works).

**Does it cost performance?** Not that we noticed. The guards add a few instructions at eighteen places in the game's code. With `GpuCrashDetails=1` it may cost a little frame rate on some PCs, which is why that is off by default.

**Does it work with other mods?** It should, because it changes no game files and no scripts, and the running game only for its guards. We can't promise it for every mod. See [Other mods](#other-mods).

**I'm on an older game version. What now?** Please update the game. The crash this mod was first made for is fixed in the game itself since patch 5.02. If you can't update, use W3CrashFix [2.3.0](https://github.com/Havoc104/W3CrashFix/releases/tag/v2.3.0-5.0.16): the last version with that old fix.

**Can I switch the guards off?** Yes. Set `GameBugGuard=0` in `W3CrashFix.ini`, next to the mod. The crash reports keep working.

**Can I stop the page from opening after a crash?** Yes. Set `OpenReportPage=0` in the same file. The crash log is still saved.

**Can this get me banned?** The Witcher 3: Wild Hunt Remastered is single-player and has no anti-cheat. The mod uses the same loading method as many popular Witcher 3 mods.

**How do I uninstall it?** See [Uninstall](#uninstall).

## Installation in detail

Installing by hand is always recommended: it's one file, and you can see exactly what goes where. Choose **one** of the two versions. The ASI version is recommended.

### A. ASI plugin (`W3CrashFix.asi`) - recommended

It works alongside your other ASI mods.

1. Install [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases/latest) (x64) in `<game folder>\bin\x64_dx12\`, saved as `dinput8.dll`. Skip this if you already have it. W3CrashFix is made for and tested with Ultimate ASI Loader only. You are free to try another ASI loader, but that is untested and not supported.
2. Copy `bin\x64_dx12\W3CrashFix.asi` from the zip into the same folder.

### B. Standalone (`dinput8.dll`)

Use this if you don't want to install Ultimate ASI Loader. The folder can hold only one `dinput8.dll`: if another mod already uses `dinput8.dll` (Ultimate ASI Loader, for example), this one replaces it and that mod stops working, and a mod that puts its own `dinput8.dll` there later switches W3CrashFix off in the same way. If another mod uses `dinput8.dll`, choose the ASI version.

1. Copy `bin\x64_dx12\dinput8.dll` from the zip into `<game folder>\bin\x64_dx12\`.

If you accidentally install both versions, only the one that loads first does the work. The other one does nothing.

### Optional: the installer/uninstaller

A small program that installs either version for you and can remove it again. The installer only exists for ease of use; manual installation is still recommended.

1. Download `W3CrashFix-<version>-Installer.exe` from the [latest release](https://github.com/Havoc104/W3CrashFix/releases/latest) on GitHub and run it. The installer is not offered on Nexus Mods.
2. It looks for the game in Steam, GOG and Epic. If it doesn't find it, click **Browse** and select the game folder.
3. Choose a version and click **Install**. The installer shows the license first; see [The license window](#the-license-window). You can use **Uninstall** later to remove the mod.
4. **Run game** starts the game once W3CrashFix is installed. A Steam copy is started through Steam. If the ASI version is installed without Ultimate ASI Loader, the installer first reminds you that other ASI loaders are untested and not supported.

**Uninstall** leaves a clean folder: besides the mod's own file it removes `W3CrashFix.ini` (the mod's settings: your license acceptance and the report id) and `W3CrashFix.removed` (left after declining), as well as the crash log with its folder, the report page and the activity logs. It leaves no traces of the mod behind.

The installer shows your game version, and says so when it is older than patch 5.02. It won't overwrite another mod's `dinput8.dll`. For the ASI version, it checks that Ultimate ASI Loader is installed. If it isn't found, it links you to it. Ultimate ASI Loader is a separate project and isn't included. Without it the installer warns you and asks before it installs the ASI version, so you can still try another ASI loader at your own risk.

**Windows will show a warning** ("Windows protected your PC") when you start the installer. That's normal: the installer isn't code-signed, because a signing certificate costs money. It is safe to run. It only copies the W3CrashFix file into your game folder, and its full source code is in this repository (`src\installer.c`). Click **More info**, then **Run anyway**.

**Scanned before every release.** Every release file is uploaded to [VirusTotal](https://www.virustotal.com), which checks it with about 70 virus scanners, and the results are in the release notes on GitHub. An installer that isn't code-signed is sometimes flagged by one or two lesser-known scanners; the full source code is here, so you can check what it does.

### Check that it works

Start the game and accept the license if the window appears (see below). Then open the mod's activity log, `<game folder>\bin\x64_dx12\W3CrashFix.activity.log`. It should contain:

```
==== W3CrashFix 3.9.0-5.0.17 (...) loaded, pid ... ====
game: exe timestamp ... (patch 5.02 or newer)
game bug guard: on - ...
game bug guard: also on for 10 more functions ...
texture list guard: on (experimental) - ...
object list guard: on (experimental) - ...
item lookup guard: on (experimental) - ...
save text guard: on (experimental) - ...
frame guard, first check: on (experimental) - ...
frame guard: on (experimental) - ...
hooks installed: yes (...)
picture output: swap chain created (...)
```

Every 30 seconds the mod adds a status line to the log, including live descriptor-heap counts. When the game ends without a crash, the last line is `game closed: the game process ended` (since 3.8.0). The previous session's log is kept as `W3CrashFix.activity.previous.log`.

### The license window

The first time you start the game with W3CrashFix, a small window appears before the game does. It shows the license under which the mod is published, the GNU General Public License (version 3 or later), and says in plain words that the mod comes without any warranty.

- **OK (Apply this mod)** accepts the license and switches the mod on. The window does not appear again unless the license itself changes; when it does, the window says so.
- To decline, tick **I decline. Remove W3CrashFix from this game.** The button then reads **OK (Remove this mod)**. The mod stays off and renames its own file to `W3CrashFix.removed`, so that it never loads again.
- **View source code** opens this repository in your browser.

The game waits until you have chosen. The window has no close button on purpose. The Enter key works as OK once the window has been open for three seconds, so you can also answer it without a mouse.

Until you accept, the mod does nothing at all: no crash report and no logging.

**Why is a file left behind after declining?** Windows does not allow a program to delete a file that is in use, and the game has the mod loaded for as long as it runs. Renaming is allowed, so that is what the mod does. It does not start a helper program to delete the file afterwards, because that is the kind of behaviour antivirus software is suspicious of. You can delete `W3CrashFix.removed` yourself, or let the installer's **Uninstall** do it.

If a mod manager (Vortex, for example) installed the mod for you, remove it in the mod manager instead of declining. A mod manager keeps track of the files it installed and may put the renamed file back.

If you use the installer, the license is shown there when you click **Install**, and the game starts without the window.

### Uninstall

Use **Uninstall** in the installer, or delete `dinput8.dll` (standalone) or `W3CrashFix.asi` (ASI) from `bin\x64_dx12`. You can also delete `W3CrashFix.ini` and, if they exist, `W3CrashFix.removed`, `W3CrashFix-report.html`, `W3CrashFix-send-log.html`, `W3CrashFix.activity.log`, `W3CrashFix.activity.previous.log` and the folder `W3CrashFix crash report`. The installer's Uninstall removes all of these, so no traces of the mod are left.

### Requirements

- The Witcher 3: Wild Hunt Remastered, **game version 5.02 or newer** (`witcher3.exe` in `bin\x64_dx12`). It runs on older versions too, but without the fix they need: see [Questions](#questions).
- **DX12 mode only.** The DX11 executable (`bin\x64`) is not covered.
- **Any store version.** The crash reporter works on every store version. The game bug guard is switched on where it finds the game's two functions and no other mod has changed them (see [its details](#the-guard-against-the-crash-right-after-loading)); the log says whether it is. Since 3.8.0 the game bug guard's ten extra places and the two list guards are also searched for in the same way. The item lookup guard needs the code of game version 5.0.17. All guards were made and tested on the Steam version.

**Version numbers** have the form `<mod version>-<game version>`. The game part is the game version the release was tested with: `3.9.0-5.0.17` is mod version 3.9.0, tested with game version 5.0.17 (5.02 Steam).

### Tested with

- The Witcher 3: Wild Hunt Remastered, Steam version, 5.0.17 (5.02 Steam), DirectX 12. The mod is made for the GOG and Epic versions too, but we only test on Steam.
- Ryzen 9 9950X3D, 64 GB RAM, RTX 5090 (32 GB), Windows 11, NVIDIA drivers 32.0.16.2114 and 32.0.16.2135.
- Not at stock settings: the processor runs Precision Boost Overdrive with a +200 MHz boost override; the memory is DDR5-6000 CL30 with EXPO on; the graphics card is overclocked (+350 MHz core, +1500 MHz memory).
- 4K, exclusive fullscreen, HDR, VSync on, 60 fps limit (applies to the base frame rate).
- All graphics settings at maximum, path tracing on, NVIDIA HairWorks on.
- DLSS 5 in Quality mode with Ray Reconstruction and dynamic frame generation, through the RenoDX DLSS add-on by ShortFuse (build 2026-10-16) with ReShade 6.8.0, in DLSS-NR mode, with `nvngx_dlssnr.dll` 310.8.SF. Installed with DLSS5oneclick. Also the RenoDX add-on for The Witcher 3 (build 2026-10-15).
- Other mods: Improved Horse Controls, Fast Pause Menu, Smooth Menus, The Black Patch Project.

Other ways of installing DLSS 5 (for example DLSS Manager) are untested.

### Other mods

W3CrashFix changes no game files and no scripts. It does change the running game in memory, only for its guards: the game's code in eight places, and ten entries in one of its function tables. `GameBugGuard=0` switches all of that off. So it should work alongside other mods (a mod that changes the same game functions is the exception: see the game bug guard). That can't be promised for every mod: only what is listed under "Tested with" has actually been played with.

**A crash report names your mods.** In-game mods are the ones the game itself loads: the folders in the game's `Mods` folder, and add-ons in its `DLC` folder. A folder there without a `content` folder inside (for example an unpacked `bin` or `W3CrashFix-docs` folder) is not a mod to the game, so it isn't counted; the log names it once. The mod notes their folder names at the start of its log, and a crash report lists them. Nothing is switched off because of a mod. The log and the crash report also list the other DLL and ASI files loaded from the game folder that are not the game's own (an ASI loader, ReShade, RenoDX, DLSS add-ons, a script extender, other ASI plugins), with their versions. Some mod managers load mods from a folder of their own, outside the game folder. Since 3.8.0 the report counts files loaded from such a "mods" folder, shows their number (not their names) and says that the list of in-game mods may not be complete.

**When another mod is the likely cause, the report says so.** If a file that is not part of the game or Windows is in the call stack of the crash, the verdict names it and says the crash is most likely caused by that mod or add-on. For a known crash it is named without blaming it. If the game runs mods but none of them is in the call stack, the verdict says another mod is a likely cause and gives the numbers; it can't say which one, but since 3.7.0 it says how to find out. In both cases the author of that mod is the one to ask. When the crash happened inside the graphics driver's own file, the verdict says that too (since 3.5.0) and suggests another driver version; that alone doesn't prove the driver is the cause. For an add-on version that shows up in several players' reports (so far the script extender tw3se.dll 1.4.4.0), the verdict also names that version and suggests checking for a newer one. We don't investigate crashes of modded games.

## Settings

The mod keeps its few settings in one small file next to itself, `W3CrashFix.ini`, which you can open with Notepad. The file itself explains every setting, in a short note above its line.

```ini
[W3CrashFix]
LicenseAccepted=GPL-3
ReportId=0123456789ABCDEF
OpenReportPage=1
OpenLogFolder=0
GpuCrashDetails=0
CrashDump=0
DefaultsSet=3
GameBugGuard=1
CpuErrorRetry=0
```

- `LicenseAccepted`: the license text you accepted. See [The license window](#the-license-window).
- `ReportId`: a random number, used only in crash reports. Want to be named, for example when we thank you for a report? Add `nxs` and your Nexus Mods name, or `git` and your GitHub name: `nxs_MyName_0123456789ABCDEF`. See [Crash reports in detail](#crash-reports-in-detail).
- `OpenReportPage`: set it to `0` if the report page should not open after a crash. The crash log is still saved.
- `OpenLogFolder`: set it to `1` if you like to drag the crash log onto the upload page. After a crash, a folder window with the file selected then opens too. It is off by default.
- `GpuCrashDetails`: set it to `1` if you want more detail after a "Gpu Crash for unknown reasons": the crash log then also says which work your graphics card had not finished, and where on the card a bad memory access happened, if any. It is off by default and may cost a little frame rate on some PCs. A change takes effect at the next game start. Every crash log says whether the graphics card was still working and, if not, why Windows stopped it, also with this setting off.
- `DefaultsSet`: written by the mod to remember which default settings your file has already been given. Leave it as it is.
- `CrashDump`: set it to `1` to also save a crash dump, `W3CrashFix.crash.dmp`, next to the crash log. A dump shows what the game was working on when it crashed, much more than the log can. It can contain bits of the game's memory, such as file paths with your Windows user name, so it is off by default and you choose whether to send it. Expect a few MB up to a few tens of MB. After an unknown crash the mod offers to switch this on at the next game start, and since 3.7.0 it then works from that session on; you can turn it off again here at any time.
- `UnknownCrashPending`: written by the mod after an unknown crash, so that it can offer a crash dump at the next game start. Leave it as it is.
- `GameBugGuard`: `1` (the default) switches on the [game bug guard](#the-guard-against-the-crash-right-after-loading), the [two list guards](#the-guards-for-textures-and-world-objects), the [item lookup guard](#the-item-lookup-guard), and the [save text guard and the frame guard](#the-save-text-guard-and-the-frame-guard). Set it to `0` and the game's code is not touched at all. A change takes effect at the next game start.
- `CpuErrorRetry`: experimental, `0` (off) by default. `1` makes the mod retry the ["processor error"](#the-processor-error-and-the-retry) instead of letting the game crash, at most 3 times per session, and shows a short message on screen each time. It has a risk, explained there and in the note above the setting: read it first. A change takes effect at the next game start.

## Crash reports in detail

**A crash report from W3CrashFix doesn't mean W3CrashFix caused the crash.** The mod notices every crash of the game and saves a report about it. The report's verdict says whether there is any sign that W3CrashFix was involved: it checks the crash address and the whole call stack for W3CrashFix's own code. When a mod, script extender, overlay or other add-on is in the call stack, the verdict names it and says that it is the most likely cause, unless the crash is a known one that mods don't cause. In the crash reports sent so far, W3CrashFix's code was never part of the crash.

The mod notices a crash and helps you report it:

- It writes what crashed (file and offset) into its activity log.
- It saves the crashed session as `W3CrashFix.crash.log`, in a folder of its own next to the mod: `W3CrashFix crash report`. The file starts with a short summary: the date and time of the crash, mod version, a random report id, the in-game mods that were enabled and the other DLL and ASI files that were loaded, whether the game is patch 5.02 or newer, the crash address with the call stack and the processor's registers, the graphics card with its driver and state, the picture output, the game's graphics settings, heap counts, memory, and the verdict. Only a newer crash overwrites that file. The report page shows the date and time of the crash too; opened again more than an hour later, it says it belongs to an older crash, so an old log isn't mistaken for a new one.
- It opens a report page, `W3CrashFix-report.html`, in your browser. The page shows the verdict and has one button, **Send the crash log** (**Send the crash files** when a crash dump was saved too). When a crash is a known one, or one that is new to us, the page says so in a box of its own.

**An unknown crash.** When the report's verdict says the crash is new to us (W3CrashFix says this only on a game without other mods or add-ons), the most useful help is to send the crash log with the button on the report page. The next time you start the game, W3CrashFix will ask whether to switch on a crash dump, so that if the same crash happens again it comes with more to look at. A dump can contain bits of the game's memory (see `CrashDump` under [Settings](#settings)), so you choose whether to turn it on. The report page shows such a crash in a box of its own, "This crash is new to us", and a crash dump saved with it is listed as the part that helps most. If you closed the page without sending, the window at the next game start says where the crash log still is.

**Sending a report.** The button opens an upload page of the author's online storage (pCloud) and copies the crash log's folder path at the same time. On that page, click **Click Here to Add Files**, press Ctrl+V in the window that opens, and then Enter; pick the crash log (with a crash dump: pick both). You can also drag the file straight onto the page. Then type any name you like (a made-up one is fine) and click Upload. You don't need an account. Sent the wrong file by mistake? No problem: anything that isn't a W3CrashFix log or crash dump is deleted. You can just send the right file afterwards.

**The report page is a file on your own PC, not a website, and the mod itself never connects to the internet.** Only your browser does, and only when you click the button. Nothing leaves your PC unless you upload the file yourself. The reason the report is shown in your browser is explained at the bottom of that page.

**What a report contains.** The crash log holds the summary and the mod's activity log of the crashed session (since 3.8.0 also when two copies of the game ran at the same time): technical data, such as the names of your graphics card and processor. It can include the folder the game is installed in, the folder names of your in-game mods and the file names of other DLL and ASI mods in the game folder (see [Other mods](#other-mods)). Only the author can see uploaded files. A report sent this way can't be answered; for questions, use the Posts tab on Nexus Mods or the issues here on GitHub.

**The report id** is a random number made on your PC the first time the mod works. Its only use is that several reports from the same machine/installation can be recognised as such. It is not derived from your hardware, Windows or your name, and it says nothing about you. It is kept as `ReportId` in `W3CrashFix.ini`; remove that line to get a new one. Crash reports stay anonymous. If you'd like to be named, for example when we thank you for a report, add `nxs` and your Nexus Mods name, or `git` and your GitHub name, to the id: `nxs_MyName_0123456789ABCDEF` (any order works). Letters, digits, `_` and `-` are allowed, 60 characters at most, and the 16 characters of the id must stay together. Without `nxs` or `git`, no name is used.

**Which reports we look at.** Reports from game version 5.02 or newer, made by W3CrashFix 3.0.0 or newer. Logs and crash dumps from older versions of the game or of W3CrashFix are no longer accepted: they are deleted without being analysed. A report from a game without other mods, or with only a few, tells the most: a crash that also happens on a clean game points at the game itself, and that is what we look for. A crash that only happens with mods points at one of them, and the report says so. Sending a report is not a promise that anything comes of it.

**No crash? Your log is welcome too.** A session without a crash shows how the game behaves when all goes well, and can be compared with sessions that crashed. To send it, open `W3CrashFix-send-log.html` in the game's `bin\x64_dx12` folder (the mod writes it at every game start). It has the same **Send** button as the report page, for `W3CrashFix.activity.log`. That log is the file to send, not the page itself. Its last line, `game closed: the game process ended`, shows that the game ended without a crash. Send it after you close the game and before you start it again; at the next start the log becomes `W3CrashFix.activity.previous.log`, which you can send instead.

The game's own crash reporter may also appear after a crash. That one reports to the game's developers; the W3CrashFix page is only about this mod. You can use both.

If you don't want the page to open after a crash, set `OpenReportPage=0` in `W3CrashFix.ini` (see [Settings](#settings)). The crash log is still saved.

## Technical details

### How the crash reporter works

The mod is loaded into the game as `dinput8.dll` or as an ASI plugin. It registers a crash handler and, because the game adds a handler of its own, puts itself first in line again: since 3.7.0 every 30 seconds, and since 3.8.0 every 2 seconds from the mod's start. Before that, a crash in the game's first half minute, in the main menu for example, could go without a report. It also hooks the D3D12 calls that create and release descriptor heaps, so that its log can show heap counts and which file created a heap. Since 3.6.0 it also watches the Windows function that creates the game's picture output (the swap chain), to log whether that worked; the call itself goes through unchanged. When the game crashes, the handler writes down the exception, the registers and the call stack, asks D3D12 whether the graphics device is still there (and why not, if it is gone), and saves the report. To name the places in a call stack it reads the game's own unwind data, as a debugger does. After a stack overflow the crashed thread has almost no room left to work in, so a second thread, made at game start, writes the report; the crashed thread waits for it, 40 seconds at most. Apart from the guards (below), it changes no game code.

### The guard against the crash right after loading

A crash dump of the author's own game and a crash log a player sent showed the same crash on two different PCs that share no mods: right after loading, the game crashed at `witcher3.exe+0x1F1D509` or `+0x1EFB491`, by the same route. The dump showed why. Two of the game's functions count their slots from 1 and take -1 as "no slot", but sometimes they are handed slot 0, and then they read far outside their table. That is a bug in the game itself, not in a mod.

**A funny story: W3CrashFix had this guard before.** On game version 5.0.16 this same bug crashed the author's game in the first days, at `+0x1eecf31`, and W3CrashFix 1.0.0 got a second fix for it: a guard against invalid handle IDs after fast travel. In all play sessions after that, the guard never had to step in, and a test without it, with lots of fast travel, didn't crash. So 1.1.0 removed it, with the note that there was no sign those crashes came from a bug in the game. Then patch 5.02 moved the game's code, and the same bug showed up again: the same table, the same slot 0, the same wrong address. The second fix was useful after all; the bug is just rare. 3.2.0 brings it back, for the new code.

Since 3.2.0, W3CrashFix has a **game bug guard** for it: it makes those two functions treat slot 0 the way the game already treats "no slot", so the game skips that read instead of crashing.

- **You can see when it acts.** At every game start the activity log says whether the guard is on. Each time it skips such a read, the log gets a line starting with `game bug guard: skipped`, with the slot number, and the crash report lists it among the events before a crash.
- **It was tested with test keys** that hand slot 0, and since 3.4.0 also a slot number far too large, to these two functions: with the guard on the game went on, with it off the game crashed at those addresses. **The bug is rare and hard to bring about**: it has been seen eight times so far, by seven players: twice on game version 5.0.16 (where the same functions sat at other addresses) and six times on 5.0.17, three of them with the guard on (see "Experimental" and "Ten more places" below), and loading many saves in a row on purpose did not trigger it. A log without such a line is the normal case. In normal play the log shows whether it acts: if you find a line with `game bug guard: skipped` or `got a bad slot` in yours, please send the log (see [No crash? Your log is welcome too](#crash-reports-in-detail)).
- **Tested on game version 5.0.17 (patch 5.02); since 3.3.0 it also looks for the bug in other game versions.** At every start the mod first checks the game's code at the 5.0.17 addresses. If it is not there, for example after a game update moves the code, the mod searches the game's code for the same two functions. It switches the guard on only if it finds each function exactly once and the code around them is what the guard expects; the log then says that this game version was not tested. Otherwise the guard stays off, and the log says so. If CD PROJEKT RED fixes the bug, the search will most likely not find the functions any more, and the guard simply stays off.
- **Experimental: slot numbers far too large.** A player's crash showed the same crash with the guard on: this time the game had handed the function a slot number of almost two billion instead of 0. Most likely it is the same bug, a slot that was never set, read right after loading. So the guard now also skips any slot number above the end of the game's table (234,861 on game version 5.0.17), which no real slot reaches. Each such skip is logged like the others, with the slot number, so logs will show whether it helps. On game versions found by the search this part stays off, because the table may be laid out differently there.
- **Ten more places since 3.7.0.** Two players' logs showed the guard skipping bad slots, followed by a crash at `witcher3.exe+0x1EFB3FD`. That is a third function with the same bug: the game hands the same slot to one function after the other. We then read through all functions of that part of the game and found ten that check only for -1. The guard now covers all ten. There it turns the bad slot into -1, and the game's own code does the rest. The log line for these says `got a bad slot`. Since 3.8.0 the mod also looks for them on other game versions (see below).
- **Another mod on the same functions.** Another mod can change the same two game functions. (W3PtSlotFix.asi, a fix for a violet glow on clothing under path tracing, does not change them, but it sits on the game's way into one of them.) If such a mod got there first, W3CrashFix's guard stays off, so that the two don't break each other, and the log says where the functions now jump to. If it changes them after W3CrashFix, the mod notices within 2 seconds and the log and the crash report say so. Use only one of the two. Among the ten extra places, one that another mod changed first is left alone, and the log names it.
- **You can switch it off** with `GameBugGuard=0` in `W3CrashFix.ini` (see [Settings](#settings)). Then the game's code is not touched at all.
- **The crash report recognises this crash**, with the guard on or off, and the report page says it is a bug in the game. Its advice follows what the guard was doing: switched off, kept off by another mod, or on.

**How it works.** The first two game functions are at `witcher3.exe+0x1EFB0A0` and `+0x1EFB470`. Each takes a slot number that counts from 1, checks only for -1 ("no slot"), and then computes the entry address as table + (slot - 1) × 0x1C0. With slot 0, slot - 1 wraps around in 32 bits to 0xFFFFFFFF, and the address lands 0x1C00021B700 bytes past the table: that exact value was in the registers of both crashes.

At the game's start, before it loads anything, the mod first compares the code of both functions, and of the read that crashes, with the code of 5.0.17. If that code is not at the 5.0.17 addresses, it searches the game's executable code for it (since 3.3.0). The search skips the bytes a rebuild of the game changes: jump distances, the address of the function A calls, and the numbers that describe the table (its start, its entry size). It accepts a result only if each function is found exactly once, A's call leads to the function with the read that crashes, and each function's "no slot" jump leads to a plain return, which is what the guard's own instructions rely on. The search was tried on the 5.0.17 game file, where it finds exactly the two tested functions, and on the game build that comes with REDkit, where it finds nothing and the guard would stay off. At every start the log also shows a self-test of the search, on a made-up piece of code with the functions at other places. Only if all of this matches does it replace the first instruction of each function with a jump to a few instructions of its own, in memory near the game. Before patching, it also checks that neither function already starts with another mod's jump; if one does, the guard stays off and the log says where the jump goes. Those instructions do the game's own -1 check, then one unsigned compare: slot 0, and since 3.4.0 any slot above 234,861 (the end of the table on 5.0.17), gets the same plain return as "no slot", and is counted, with the slot and the address of the caller. On game versions found by the search the limit is off and only slot 0 is skipped. Any other slot goes back into the game's function as before. Every 2 seconds the mod looks at the counts, writes a log line for each new skip, and checks that its own jumps are still in place: if another mod changed one, the log says so once.

The ten extra functions (the log calls them C to L) belong to the same game object. The game reaches them through that object's method table, at `witcher3.exe+0x389EFA8` on 5.0.17, so the guard sits there: each of the ten entries points to a few instructions of the mod's own. Those set a bad slot (0, or above 234,861) to -1 and go on into the game's function, which returns at once with its own "no slot" answer. A good slot goes through unchanged. This is only done for entries that still point at the game's own functions. On 5.0.17 the table is at its known place. On another game version the mod searches for the table and the ten functions (since 3.8.0); it guards a function only if it finds the table exactly once and that function's code is what the guard expects. The others stay off, and the log lists which were proven, which were found but not proven, and which were not found.

### The guards for textures and world objects

Crash dumps from two players showed the same kind of mistake in two places of the game: it keeps a list with a fixed number of places, and does not check whether the list is full before it adds something. One entry too many overwrites the data behind the list, and the game crashes soon after. Both are bugs in the game itself.

- **The texture list** has room for 8,192 textures. A game with more than 270 mods went over it in three crashes (`witcher3.exe+0x1C9C7AC` once and `+0x1C9BC99` twice). With that many mods, the game can end up with more textures than the list can hold.
- **The list of world objects** has room for 102,400. In a game without any mods it held 42 too many (crash at `+0x2686D7E`): the game adds the new objects before it removes the old ones. Why that game wanted so many objects is not known.

Since 3.5.0, W3CrashFix stops both lists when they are full: what no longer fits is left out, and the game goes on.

- **Black trees or bushes? The game's texture list may be full.** That is what left-out textures looked like in our test: plain black trees and bushes, also after fast travel. The activity log then has a line with `texture list is full`, which says this too. Fewer mods that add textures may help. Without such a line, the black has another cause.
- **Left-out world objects** can be added by the game at a later update, when there is room again. In our test we saw nothing missing, but with a full list that is possible.
- **How it was tested:** in the game, with a test build that calls the lists full much earlier (at 4,500 textures and at 12,000 objects). The game ran for about 9 and about 14 minutes with a full list, fast travel included, and didn't crash. Our own game doesn't reach the real limits, so the guards have not been seen at work there. That is why they are called experimental.
- **You can see when they act.** At every start the activity log says whether both guards are on, and it shows roughly how large the lists get. When a list is full, the log says so, at most once a minute. If you find `texture list is full` or `world objects is full` in your log, please send it.
- **Tested on game version 5.0.17 (patch 5.02); since 3.8.0 they also look for their code in other game versions.** If the code is not at the 5.0.17 place, the mod searches for it, and switches a guard on only if it finds the code exactly once and the list's size is the one the guard expects. Otherwise that guard stays off, and the log says why.
- **The same setting switches them off:** `GameBugGuard=0` in `W3CrashFix.ini` switches off all guards, and the game's code is not touched at all.

**How they work.** Both put one jump in the game's code, to a few instructions of their own in memory near the game, and only if the code around that place is that of 5.0.17, or the code found by the search. The places below are those of 5.0.17.

- **Texture list:** the function at `witcher3.exe+0x1C9AD90` adds a texture. It takes a free place if there is one, else it adds a place at the end (`+0x1C9AE00`), without looking at the limit of 8,192. With the list full, the guard goes to the function's own exit, which releases the list's lock, and lets it return 0. That is the game's own answer for "not added", and the three places that call the function accept it.
- **World objects:** the function at `+0x2686830` brings the list up to date. It first adds the newly wanted objects and then removes the old ones; its check against 102,400 comes after the adding, and only does something when a debugger is attached. With the list full, the guard goes on to the next object (`+0x2686AD0` to `+0x2686B12`), before the object is made or marked as added, so a later update can still add it. The game does this many times a second and tries the same objects again each time, so the number of skips in the log is not a number of objects.

### The item lookup guard

Three players sent the same crash at `witcher3.exe+0x1FA9A95`, on games with mods, with NVIDIA and AMD graphics cards. When the game builds Geralt's figure for the inventory screen, it looks up each item he wears in a list. If an item is not in that list, the game passes "nothing" on to the next function, which uses it without checking, and the game crashes. That is a bug in the game's own code. What puts the unknown item there is not known: a mod that adds or changes items is possible, but the game should not crash on it.

Since 3.8.0, W3CrashFix has an **item lookup guard** for it (experimental): when the item is not found, the game passes over that one item and goes on with the next.

- **What you may see:** one item missing on Geralt's figure in the inventory, instead of a crash.
- **How it was tested:** in the game, with a test key that makes the guard pass over every item. With the inventory open, Geralt's figure was shown without his gear, and the game went on. Our own game has never had an unknown item, so the guard has not been seen at work in normal play.
- **You can see when it acts.** At every start the activity log says whether the guard is on. Each time it passes over an item, the log gets a line with the item number that wasn't found, and the crash report says how often it did. If you find such a line in your log, please send it.
- **Game version 5.0.17 (patch 5.02) only.** It is switched on only if the game's code there is that of 5.0.17 and no other mod has changed it; otherwise it stays off, and the log says why.
- **The same setting switches it off:** `GameBugGuard=0` in `W3CrashFix.ini`.
- **The crash report recognises this crash** and says it is a bug in the game. Its advice follows what the guard was doing: off, on, or not working.

**How it works.** A loop in the game goes through the items and calls `witcher3.exe+0x1FA9A60` for each, at `+0x20672EF`. When the item is not in the list, it passes 0 instead of the item, and `+0x1FA9A60` reads from it at once, at `+0x1FA9A95`. The guard changes that one call so that it goes to a few instructions of its own in memory near the game: with an item, on to the game's function as before; without one, it counts the skip, notes the item number and goes on at `+0x20675E8`, where the game ends that round of its loop.

### The save text guard and the frame guard

Since 3.9.0, W3CrashFix has two more guards, both experimental.

**The save text guard.** Eight players' games crashed while loading a save, with a stack overflow at `witcher3.exe+0x1A5BE77`. The game reads the list of installed mods from the save, and one name in it has an impossible length: 50 million letters in most reports, 33 million in one. The game puts those letters in its working memory (the stack), which has room for 32 MB, so that always crashes. In the two crash dumps we have, the save really holds that length. Why the game writes it is not known.

- **What the guard does:** when the length is 32 MB or more, the game reads the name as empty and goes on after it. Shorter texts, and texts from anywhere but a save, are not touched.
- **What you lose:** one name in the list the game uses to warn about missing mods.
- **How it works:** a jump at `+0x26C970B`, right after the length is read, to a few instructions of its own.

**The frame guard.** Three players' games crashed in the same function: two at `witcher3.exe+0x32FBC8`, writing address 0x8, and one at `+0x32FBB3`, reading address 0x0. Two of the three had no mods. A job in the game follows a frame while it is drawn, and marks it as finished at the end. If the game has to clean up the frame early, it sets that mark itself and then removes the frame's object. A job that is still busy then, or begins just after that, uses an object that is gone.

- **What the guard does:** it checks twice, before the job uses the object and before it sets the mark. When the object is gone, the game passes over the rest of the job. The mark was already set.
- **How it works:** two jumps, at `+0x32FBAC` and at `+0x32FBC3`. The log calls the one at `+0x32FBAC` "frame guard, first check".

For both:

- **You can see when they act.** At every start the activity log says whether they are on, and each time they step in it gets a line. If you find such a line in your log, please send it.
- **Game version 5.0.17 (patch 5.02) only.** They are switched on only if the game's code there is that of 5.0.17 and no other mod has changed it; otherwise they stay off, and the log says why.
- **The same setting switches them off:** `GameBugGuard=0` in `W3CrashFix.ini`.
- **The crash report recognises both crashes** and says that they are bugs in the game.

### The processor error and the retry

Some crashes are reported by the processor in a way the game's code at that place cannot cause: Windows says the processor tried to run code at another address than the one it was at. Since 3.8.0 the report also recognises the form where Windows says the processor read or wrote an address, while the instruction at that place doesn't touch memory at all. Players' logs and a crash dump showed this on several PCs, on games with and without mods, always in the same part of the game: one that does heavy calculations on every frame. That points to the processor (an overclock, an undervolt, memory settings or heat) or to a program outside the game, not to a mod. Since 3.4.0 the crash report recognises this crash and says so.

An overclock or EXPO is not wrong in itself: our own test PC runs its processor with Precision Boost Overdrive and a raised boost clock, and its memory with EXPO (see [Tested with](#tested-with)), and has never had this crash. But one processor can be stable at a setting where another of the same model is not, and a setting can work for months and then fail in one heavy game. That is why trying once without it is the test.

**Experimental, off by default: retrying instead of crashing.** W3CrashFix cannot prevent this error, but it can answer it differently. With `CpuErrorRetry=1` in `W3CrashFix.ini`, the mod tells Windows to carry on at the same place when this exact error happens, instead of letting the game crash. It does that at most 3 times per game session and writes a line in `W3CrashFix.activity.log` each time; a fourth error in the same session crashes as before, and the crash report says how often it was retried. The retry is only for the first form, where the processor ran code at another address; whether it is safe for the read or write form is not known, so that one is reported, not retried.

Each time, a message shows near the top of the screen for about 12 seconds: a processor error was caught, how many times this session, and the advice to save in a new slot and restart the game when you can. It doesn't take the mouse or keyboard away from the game. It can help in a tight spot: you may be able to finish a boss fight, save in a new slot and then restart the game.

**In 3.5.0 and 3.6.0 the retry did not work.** In our tests the game added a crash handler of its own about 30 seconds after the start. It got to the error before W3CrashFix, and the game froze. Since 3.7.0, W3CrashFix puts itself first in line again, every 2 seconds since 3.8.0.

Read this before you switch it on:
- The retry repairs nothing. The cause stays: the processor, its settings (an overclock, an undervolt, memory speed, heat) or a program outside the game.
- With the retry on, the game goes on after an error that normally stops it. A processor that makes this error can make other errors that nobody notices, in the game and in other programs, save games included.
- So it is off by default, the mod never asks you to switch it on, and you use it at your own risk. Look for the cause first, with the [tips](#the-processor-reported-an-error).
- It has been tested with a simulated error only. We know this crash only from players' crash reports and have never had it on our own PC, so whether the retry carries a game through a real one is not known. A log with a "processor error retry" line helps to find out.
- The crash report of this crash names the setting and its risk, and with the retry on it says how often it stepped in.

### History: the crash this mod was first made for

W3CrashFix started as a fix for one crash: the game's DX12 renderer leaked descriptor heaps until the graphics driver refused to create more, and the game crashed after playing for a while (access violation at `witcher3.exe+0x280ad3d` in game version 5.01c). Game patch 5.02 (26 November 2026) fixes that leak in the game itself, so W3CrashFix no longer contains that fix since 3.0.0.

**Video (3 minutes):** [how the crash worked, and the fix](https://youtu.be/0h5bh2ZFebU).

Up to game version 5.01c, the DX12 renderer handed out shader-visible CBV/SRV/UAV descriptors from 1024-entry "pages", each its own `ID3D12DescriptorHeap`, like this:

- When the current page was full, the function at `+0x2809760` moved it to a *retired* list and took a page from the *free* list. If the free list was empty, it created a new heap.
- Pages only moved back from *retired* to *free* when a GPU-fence entry for them completed while they were no longer the current page.

The bug was in the case where the GPU keeps up with the CPU. A page's last fence entry often completed while that page was still the current page. When it was retired later, it had `pending == 0` and `usesThisFrame == 0`. It never got another fence entry, so it stayed in the retired list forever. About 1 in 5 retirements was lost this way, roughly 4 new heaps per second, until the driver refused to create more after about 4,000. `+0x2809760` then stored a NULL page without checking, and the next allocation dereferenced it at `+0x280ad3d`.

**The fix in W3CrashFix 1.0.0 to 2.3.0** replaced `+0x2809760` with an identical version that had one change: a retired page that is already idle goes straight to the free list. On the author's PC that ended more than 30 crashes at the same address, and the live heap count stayed flat at 7 to 9 instead of climbing to about 4,000.

**Patch 5.02** changed that function in the game: a page whose two counters are zero is now reused on the spot, and a failed heap creation returns an error instead of storing a NULL page. CD PROJEKT RED's patch notes don't mention it. We found it by reading the game's code, and a first long session confirmed it: 76 minutes on 5.02 with path tracing on and without W3CrashFix's fix, and the number of live descriptor heaps stayed between 4 and 10 the whole time. Before 5.02 it climbed by about 4 per second towards 4,000.

## Changelog

The name after a line says whose idea it was: Havoc's, Claude's, Qwen's, or something a player's log showed.

### 3.9.0-5.0.17

Happy Holidays! 🇺🇦 🇵🇸🎄🕎

- **Save text guard**, experimental: some saves hold a mod name with an impossible length, and the game crashes while loading them, also without mods. The guard makes the game read that one name as empty. Game version 5.0.17 only. - Claude, from players' logs
- **Frame guard**, experimental: the game could crash at the end of drawing a frame that it had already cleaned up. The guard makes it pass over that step. Game version 5.0.17 only. - Qwen, Claude, from players' logs
- **A processor without AVX.** The game needs AVX instructions. On a PC that can't run them it stops at its start; that now gets a crash report that says so. - Claude, from a player's log
- Crash report: crashes in three or more different places, in a game without other mods, now get a tip that the PC may not be stable, with what may help. - Havoc, Claude, from a player's logs
- Crash report: the save crash and the frame crash are recognised as known crashes. Before, the report blamed other mods. - Claude, from players' logs
- Crash report: the processor error is recognised in two more forms. - Claude, from players' logs
- Crash report and activity log: the name of the processor, and whether it can run AVX. - Claude
- New setting `OpenLogFolder`, off by default: after a crash, a folder window opens with the crash log selected, for players who like to drag the file onto the upload page. - Havoc
- README: advice for a game that keeps crashing in different places. - Havoc, Claude, from a player's logs
- `W3CrashFix.ini`: the note above `GameBugGuard` now explains all six guards. A note written by an earlier version is replaced once, at the next game start; your value stays as it is. - Claude

**How it was tested:** In the game: two sessions, of 65 and 29 minutes, with loading a save and without an unexpected crash, and three test keys that make both game bugs happen for real, in the game's own code. The save text guard read the impossible name as empty, both checks of the frame guard passed over the step, and the game went on. A test crash with `OpenLogFolder=1` opened the folder and the report page. With the frame guard off, the game's code crashes at exactly the addresses from the players' reports; that was tried outside the game. The other report changes were tested by the build's own checks, with a stand-in for the game. In normal play our own game hasn't met either bug, so neither guard has been seen at work there.

**Do I need to update?** It's recommended on game version 5.0.17 (patch 5.02). The two new guards are for crashes that eleven players sent between them, five of those without any mods.

**Thanks to everyone who uploaded logs and crash dumps.** Both new guards and most report changes exist because players sent their logs.

### 3.8.0-5.0.17

- **Item lookup guard**, experimental: when you open the inventory, the game builds Geralt's figure with what he wears. If it looks up an item that isn't in its own list, it crashes. The guard makes the game leave that one item out of the figure instead. Game version 5.0.17 only. - Qwen, Claude, from players' logs
- **Crash reports in the first half minute.** Fixed: a crash in the game's first half minute, in the main menu for example, could go without a report, because the game put its own crash handler in front of ours. W3CrashFix now checks every 2 seconds that it is still first in line. - Havoc
- The game bug guard's ten extra places and the two list guards now also look for the game's code on a game version we haven't tested, and stay off when they can't prove it. - Havoc
- Crash report: the inventory crash is recognised as a known crash. Its advice follows what the item lookup guard was doing. - Qwen, Claude, from players' logs
- Crash report: a new known crash, when the game restores the saved state of a place, for example after a fast travel. It's a bug in the game that W3CrashFix can't guard against, and the report says so. - Claude, from players' logs
- Crash report: the processor error is now also recognised when Windows says the processor read or wrote an address that the game's code at that place doesn't touch. Before, the report blamed another mod. - Claude, from a player's log
- Fixed: when two copies of the game ran at the same time, a crash report could hold the other copy's activity log. It now always holds the log of the game that crashed. - Claude, from a player's log
- New: when the game ends without a crash, the activity log ends with the line `game closed: the game process ended`. - Claude, from a player's log
- Crash report: a stack overflow where one part of the game asked for more memory at once than it has in total is explained, with what may help. - Claude, from a player's log
- Crash report: mods that a mod manager loads from a folder of its own are counted (not named), and the report says that the list of in-game mods may not be complete. Such a game is no longer taken for one without mods. - Claude, from a player's log
- Changed: a report id with "Havoc" in it is no longer refused. - Havoc
- `W3CrashFix.ini`: the note above `GameBugGuard` now explains all four guards. A note written by an earlier version is replaced once, at the next game start; your value stays as it is. - Claude

**How it was tested:** In the game: test keys that make both game bugs of the new known crashes happen for real, in the game's own code, and a test key that makes the item lookup guard leave out every item (Geralt's figure was shown without his gear, and the game went on). A test crash in the main menu now gives a report, and a normal close leaves its line in the log. The other report changes were tested outside the game only, by the build's own checks with a stand-in for the game. The search for the guards' code was tested the same way; on 5.0.17 the guards are where they were. In normal play our own game hasn't had an unknown item, so the item lookup guard hasn't been seen at work there.

**Do I need to update?** It's recommended on game version 5.0.17 (patch 5.02): the item lookup guard stops a crash that three players sent, and a crash in the first half minute now gets a report too.

**Thanks to everyone who uploaded logs and crash dumps.** The new guard, both new known crashes and most report changes exist because players sent their logs.

<details>
<summary><b>Older versions (3.7.0 to 1.0.0)</b></summary>

### 3.7.0-5.0.17

- **The game bug guard covers ten more places.** Fixed: a crash right after loading that the guard did not cover yet. The same game bug sits in ten more functions, and the guard now covers them all, on game version 5.0.17. - Claude, Havoc, from players' logs
- **The processor error retry works now.** Fixed: the experimental retry (`CpuErrorRetry=1`, off by default) did not work in 3.5.0 and 3.6.0. The game's own crash handler got to the error first, and the game froze. W3CrashFix now puts itself first in line again every 30 seconds. - Claude, Havoc, from Havoc's tests
- New: with `CpuErrorRetry=1`, a short message on screen tells you when the retry stepped in, so you can save in a new slot. It takes no mouse or keyboard input, and goes away after 12 seconds. - Havoc, Claude
- Changed: after a crash only the report page opens, no folder window any more. The Send button copies the path of the crash log's folder, so you can paste it on the upload page. - Havoc, Qwen
- Fixed: saying yes to the crash-dump offer now saves a dump from that game session on, not only from the next one. - Claude, from a player's log
- Crash report: when another mod is a likely cause, the report now says how to find out which one. - Claude
- Crash report: two more error codes of a graphics card drop-out are explained instead of called "another reason". - Claude, from players' logs
- Crash report: heap creations that failed after the graphics card dropped out are marked as a possible result of it. - Claude, from a player's log
- Crash report: after a drop-out with one of those two codes, the advice no longer blames only the graphics driver or the hardware: the game, a mod or an add-on can be the cause. - Claude, from Havoc's test
- Changed: the `CpuErrorRetry` explanation in `W3CrashFix.ini` is shorter and says when it can help. - Havoc
- Changed: `W3CrashFix.ini` has a blank line after each setting, and its explanations take fewer lines. - Havoc
- README and mod page: a "Quick facts" block at the top. - Havoc, Claude

**How it was tested:** In the game, with test keys that hand a bad slot to one of the ten new places and imitate the processor error. The game went on each time; a fourth processor error in one session crashed with a report, as designed. The message was checked at 4K and 1080p. The other nine places were tested outside the game only, by the build's own check. In normal play, our own game hasn't crashed at the new places or had a real processor error. The new report texts were checked in the game with a simulated graphics card drop-out and a test crash.

**Do I need to update?** It's recommended on game version 5.0.17 (patch 5.02): the game bug guard now also covers a crash that two players still had with 3.6.0. If you use `CpuErrorRetry=1`, please update: the retry did not work before.

**Thanks to everyone who uploaded logs and crash dumps.** The wider guard exists because players sent their logs.

### 3.6.0-5.0.17

- **Stack overflows get a full crash report.** This is a crash where a part of the game runs out of its own working memory. Before, it left only one line in the activity log, without a report page or a call stack. If the report gets stuck, the game still closes, after 40 seconds at most. - Claude, from a player's log
- **The game can't create its picture output:** this crash is now recognised as a known crash and explained, with tips. The game calls it a GPU crash, but the graphics card didn't drop out. - Claude, from a player's log
- Crash report: a new line, "Picture output", says whether the game could create it and, if the last try failed, the error code. For this the mod watches one more Windows function; it changes nothing about the call. - Claude

**How it was tested:** Both new reports were tested in the game, with test keys that cause a stack overflow and imitate the failed picture output. We know these crashes from players' logs and haven't had them in normal play ourselves. Normal game starts were tested with DLSS frame generation on and off; FSR and XeSS frame generation were not.

**Do I need to update?** If 3.5.0 works for you, there is no hurry: the three guards are the same. With 3.6.0, the report tells more about two kinds of crashes.

**Thanks to everyone who uploaded logs and crash dumps.** Both changes exist because players sent their logs.

### 3.5.0-5.0.17

- **Texture list guard**, experimental: the game's list of textures has room for 8,192, and the game doesn't check whether it is full. With very many mods it can go over and crash. The guard leaves out the textures that no longer fit, and the log says so. Left-out textures can show as black trees or bushes. - Claude, from a player's crash dumps
- **Object list guard**, experimental: the same kind of bug in the game's list of world objects (room for 102,400), seen in a game without mods. The guard leaves out what does not fit, and the game can add it later. - Claude, from a player's crash dump
- Both guards work on game version 5.0.17 only, and `GameBugGuard=0` in `W3CrashFix.ini` switches them off together with the game bug guard. - Claude
- Processor error retry, experimental and **off by default**: with `CpuErrorRetry=1` in `W3CrashFix.ini`, the mod lets the game carry on after a processor error instead of crashing, at most 3 times per game session. It repairs nothing and has a risk: read the note above the setting first. The crash report of this crash names the setting. - Havoc, Claude
- Crash report: when the game crashes inside the graphics driver's own file, the verdict now says so, names the file and its version, and gives advice (another driver version, no overclock or undervolt). - Claude, from a player's log
- Send page: it now says more clearly which file to send, and that the page itself is not the log. - Claude, from players' uploads
- Report page and send page: the list of what a log can contain now also names the file names of other DLL and ASI mods in the game folder, as the README already did. - Claude
- A crash inside W3PtSlotFix.asi gets its own advice: it probably comes from the game bug that the game bug guard stops, so try without that file. - Havoc, Claude, from a player's log
- Corrected: W3PtSlotFix.asi fixes a different bug (a violet glow on clothing under path tracing). 3.4.0 said it seemed to be meant for the same game bug as our guard. - Havoc, Claude
- W3CrashFix.ini: the note above GameBugGuard now explains all three guards, and that the game bug guard stays off when another mod has already changed the same game code. A note written by an earlier version is replaced once, at the next game start; your value stays as it is. - Claude
- The installer's subtitle names the game bug guard, and the license window says that the mod blocks known game bugs. - Claude

**Do I need to update?** It's recommended on game version 5.0.17 (patch 5.02), most of all if you play with very many mods: the two new guards stop two ways the game can crash. They are experimental; `GameBugGuard=0` switches them off.

**Thanks to everyone who uploaded logs and crash dumps.** Both new guards exist because players sent a crash dump with their log.

### 3.4.0-5.0.17

- A crash where the processor reports an error that the game's code at the crash address cannot cause is now recognised as a known crash, with tips (CPU overclock or undervolt, memory settings, BIOS, temperature). - Claude, from players' logs
- Game bug guard, experimental: it now also skips slot numbers far beyond the end of the game's table (game version 5.0.17), seen in a crash with the guard on; each skip is logged with the slot number. - Havoc, Claude, from a player's log
- When another mod changes the same game functions as the game bug guard, the guard stays off if that mod was first, and the log and the crash report say so either way. - Havoc, Claude, from a player's log
- A known crash no longer blames an add-on that is in its call stack; W3PtSlotFix.asi gets its own advice. The advice for the game bug crash now follows what the guard was doing. - Havoc, Claude, from a player's log
- Folders in Mods or DLC without a content folder (like an unpacked bin or W3CrashFix-docs folder) are no longer counted as mods. - Claude, from a player's log
- Crash reports stay anonymous. If you'd like to be named, add nxs and your Nexus Mods name, or git and your GitHub name, to your report id in W3CrashFix.ini, for example nxs_MyName_0123456789ABCDEF; W3CrashFix.ini explains it. Report ids may now be 60 characters long. - Havoc
- W3CrashFix.ini: on a new file, GameBugGuard now has its explanation from the first game start. - Havoc

### 3.3.0-5.0.17

**Sorry for 3.2.0: we rushed its release.** Its texts said the game bug had been seen twice, while our own earlier reports show it four times, by three players. They missed that W3CrashFix 1.0.0 had already guarded against the same bug. And its guard only works on one game version. 3.3.0 corrects the texts, and its guard also looks for the bug in other game versions.

- Game bug guard: when the game's two functions are not at their 5.0.17 addresses, for example after a game update, the mod now searches the game's code for them, skipping the bytes a rebuild changes. The guard is switched on only if each function is found exactly once and the code around them is what it expects; the log names the addresses it found and says that this game version was not tested. The crash report recognises the known crash at the addresses found. - Havoc
- The activity log shows a self-test of that search at every start. - Claude
- The story of the 1.0.0 guard: the same bug, on game 5.0.16, was what W3CrashFix 1.0.0's second fix guarded against. It is told under the game bug guard, and the 1.1.0 changelog line got a correction. - Havoc
- W3CrashFix.ini: the last two lines, DefaultsSet and UnknownCrashPending, now have an explanation too. - Havoc

**Do I need to update?** On game version 5.0.17 nothing changes: the guard works as in 3.2.0. 3.3.0 matters after a game update that moves the code: 3.2.0's guard would then switch itself off, 3.3.0's looks for the functions.

### 3.2.0-5.0.17

- **Game bug guard**: a bug in the game can crash it right after loading (at `witcher3.exe+0x1F1D509` or `+0x1EFB491`): two of its functions are sometimes handed slot 0, which they count from 1, and read far outside their table. The guard makes them treat slot 0 as "no slot", so the game skips that read. Only on game 5.0.17, after checking the game's code at every start; `GameBugGuard=0` in `W3CrashFix.ini` switches it off. The activity log says at start whether it is on, and writes a line each time it skips a read. - Havoc, Claude, from players' logs
- Crash report: that crash is now a **known crash**, recognised by its two addresses on game 5.0.17. The report page says it is a bug in the game itself, and the verdict leaves out the sentence that another mod is a likely cause. - Havoc, Claude, from players' logs
- The license window's short description said the mod changes no game code; it now says the mod blocks one known game bug while the game runs. - Claude

### 3.1.0-5.0.17

- Crash report: for an **unknown crash** (one W3CrashFix does not recognise, on a game without other mods or add-ons), the verdict asks you to send the crash log and says the next game start will offer to switch on a crash dump, so the same crash again comes with more to look at. The report page shows this crash in a box of its own, "This crash is new to us"; when a crash dump was saved with it, it is not listed as optional but as the part that helps most for this crash. - Havoc, Claude, Qwen
- A small window at the next game start, shown before the game's window, offers to switch on **`CrashDump`** after an unknown crash. It says in plain words what a dump is and that it can contain bits of the game's memory, and that you can switch it off again in `W3CrashFix.ini`; nothing is sent automatically. It also says where the crash log of that crash still is (through the report page `W3CrashFix-report.html` in the game's `bin\x64_dx12` folder), so a log not sent at the crash can still be sent. A "no" is asked again only after another unknown crash. - Havoc, Claude
- README and description: for an unknown crash, the most useful help is to send the crash log and, when the game offers it, to switch on the crash dump. - Havoc
- On a game older than patch 5.02, the crash report page and the send page now say plainly that sending is of no use: files from older game versions are deleted without being analysed. The mod itself keeps working there, and the report stays yours to read. - Havoc
- Crash report: when a known version of an add-on is in the call stack (so far **tw3se.dll 1.4.4.0**, the script extender), the verdict says which version that is and asks you to check for a newer one for patch 5.02. The verdict already names the file and points you to its author; this adds that exact version. - Havoc, Claude, from players' logs

### 3.0.1-5.0.17

3.0.1 replaces 3.0.0, which was online for about an hour on 27 November 2026: the same crash reporter, under a new license.

- **New license: the GNU General Public License, version 3 or later.** Everyone may still use, change and share W3CrashFix for free. Whoever shares a changed version must share its source code under the same license. Because the license changed, the license window appears once more. W3CrashFix 3.0.0 and older were published under the MIT License, and stay under it. - Havoc
- The additional permission for CD PROJEKT RED S.A. is gone with it. It was written for the fix, which the game now has itself. - Havoc

The rest, new since 2.3.0:

W3CrashFix is now a crash reporter. Game patch 5.02 fixes the descriptor heap leak in the game itself, so the fix this mod was made for is obsolete and has been taken out. So far forty-five crash reports from twenty-eight players have arrived; thank you to everyone who sent one.

- **The fix is gone.** The mod no longer changes the game's code, and no longer looks for particular code in it. Everything around it stays: the crash report, the report page, the logs. - Havoc
- **On a game older than patch 5.02** the activity log, the crash report, the send page and the installer say that the game should be updated first. 2.3.0 stays available as the last version with the fix. - Claude
- **We only look at crash reports from game version 5.02 or newer, made by W3CrashFix 3.0.0 or newer.** Logs and crash dumps from older versions of the game or of W3CrashFix are no longer accepted: they are deleted without being analysed. - Havoc
- Crash report: the verdict says in plain words when **another mod is the likely cause**. A mod or add-on in the call stack is named as the most likely cause; a modded game without one in the call stack gets "another mod or add-on is a likely cause", with the numbers. - Havoc
- Crash report: the **"Gpu Crash for unknown reasons"** crash is recognised by what happened, no longer by an address, so it is explained on every game version. It is a matter of the graphics driver or the hardware, and we no longer look into it. A new tip points to Windows' own record of the drop-out (`perfmon /rel`). - Havoc
- Setting **`GpuCrashDetails` is off by default again**, as before 2.3.0: the details were switched on to investigate the GPU crash, and that has stopped. A `1` that 2.3.0 set by itself is switched off once, at the next game start; set it back to `1` if you want the details. See [Settings](#settings). - Havoc and Claude
- Crash report: the draw-call crash that 2.3.0 recognised (`witcher3.exe+0x1EECD86` and `+0x1EECF31`) is no longer recognised: those are addresses of the older game version. - Claude
- Crash summary: one "Game:" line says whether the game is patch 5.02 or newer. The lines about the fix are gone. - Claude
- The license window appears on every game version, and its text describes a crash reporter. - Claude
- Version numbers: the game part is now 5.0.17, the game version this release was tested with (5.02 Steam). - Havoc
- Installer: it shows the game version and warns on a game older than patch 5.02. - Claude

**Do I need to update?** On game version 5.02 or newer: yes, if you want crash reports; 2.3.0's fix is switched off there anyway, and its log says the game is "not supported", which is out of date. On an older game version: update the game first, or stay on 2.3.0.

### 2.3.0-5.0.16

Crash reports now say more without you switching anything on. So far forty-one crash reports from twenty-six players have arrived; thank you to everyone who sent one.

- Setting **`GpuCrashDetails` is on by default**. A report of the "Gpu Crash for unknown reasons" crash now also names the work the graphics card had not finished. A `0` written by an earlier version is switched on once, at the next game start; set it back to `0` to switch it off. See [Settings](#settings). - Claude
- Report page: a **second known crash** is recognised, the crash while the game prepares a draw call (`witcher3.exe+0x1EECD86` and `+0x1EECF31`), reported by three players. The page says what is known and asks for a crash dump. - Claude, from players' logs
- Installer: on a game version other than 5.0.16 it says the release was tested with 5.0.16 and that other versions may work too. It used to say the fix stays inactive there, which a player's log showed is no longer true. - Havoc and Claude
- README and description: a player's crash log showed the fix switching itself on in game version 5.0.15.65482, where the code sits at other places. - Havoc, from a player's log
- README and description: the game part of the version number is the game version the release was tested with; older or newer game versions may work too. - Havoc
- README and description: Epic players are asked to try the latest version of the mod. - Havoc
- README and description: a "Known issue" section for the second known crash. - Claude
- The descriptor page fix is unchanged.

**Do I need to update?** The fix itself is the same, so there is no hurry. If you get the GPU crash or the draw-call crash, a report from 2.3.0 says more about it.

### 2.2.0-5.0.16

A small release that tidies up what 2.1.0 added. So far thirty crash reports from eighteen players have arrived; thank you to everyone who sent one.

- Crash report and activity log: the list of other DLL and ASI files no longer includes the **game's own files in `bin\ddi`** (such as `Steam.dll`). - Claude
- `W3CrashFix.ini`: the explanations are **shorter lines** that fit in Notepad without word wrap. The long lines from 2.1.0 are replaced once, at the next game start; your values stay as they are. - Havoc
- Report page: the button says "Send the crash files" when a crash dump was saved with the log (`CrashDump=1`). - Claude
- Installer: the file's properties in Windows show the right version (the 2.1.0 installer said 2.0.0.0 there). - Claude
- The changelogs say whose idea each change was. - Havoc
- The descriptor page fix is unchanged.

**Do I need to update?** The fix itself is the same, so there is no hurry. If you send crash logs, 2.2.0's list of other files is a little cleaner.

### 2.1.0-5.0.16

A crash report now shows by itself what else was running in the game, so you no longer have to tell us. So far twenty-six crash reports from sixteen players have arrived; thank you to everyone who sent one.

- Crash report and activity log: the **other DLL and ASI files in the game folder** that are not the game's own, with their versions: an ASI loader, ReShade, a script extender, ASI mods and so on. In-game mods were already listed. - Claude
- Crash report: when a file that is **not part of the game or Windows** is in the call stack (a mod, script extender, overlay or other add-on), the verdict names it, because it may be involved. - Havoc
- Report page and send page: no more requests to put "clean" or "no crash" in the name of your upload. The log shows it. - Havoc
- `W3CrashFix.ini`: **every setting has a short explanation** above its line. They are added at the next game start; your values stay as they are. - Havoc
- Activity log: "game settings changed" is only written when a setting really changed. On some PCs it was written every 30 seconds. - Claude, from a player's log
- The descriptor page fix is unchanged.

**Do I need to update?** The fix itself is the same. If you send crash logs, 2.1.0's logs tell more about what else was loaded, so it's recommended; otherwise there is no hurry.

### 2.0.0-5.0.16

W3CrashFix is now also a **diagnostic tool for the game's other crashes**. Thanks to everyone who sent a crash log: twenty-one reports from thirteen players have come in since 1.7.0, and they showed what a crash report needs to say. They also showed a second crash that six players run into, "Gpu Crash for unknown reasons" (see [Known issue](#gpu-crash-for-unknown-reasons)).

- Crash report: **the state of the graphics card.** Every report says whether the graphics card was still working and, if not, why Windows stopped it. - Claude
- New setting **`GpuCrashDetails`** (off by default): with `1`, a GPU crash report also says which work the graphics card had not finished and where a bad memory access happened. See [Settings](#settings). - Claude
- New setting **`CrashDump`** (off by default): with `1`, a crash also saves a crash dump next to the crash log. The report page lists it as an optional second file to send. - Claude
- Crash report: the **graphics driver version**, the game's **graphics settings** (ray tracing, path tracing, upscaler, frame generation, resolution), the **files in the call stack with their versions**, and **what happened just before** the crash (a loading screen, an alt-tab). - Claude
- Crash report: a crash at an empty address now has a call stack too. - Claude
- Crash report: the verdict says whether there is **any sign that W3CrashFix was involved**: it checks the crash address and the whole call stack for W3CrashFix's own code. - Havoc
- Report page: **known crashes** are recognised, with tips that may help. The first one is the GPU crash. - Claude
- Report page: the Send button always stays in view, and a wrongly sent file is no problem. - Havoc
- `W3CrashFix.ini`: a tip for players with more than one installation of the game. - Havoc
- Installer: Uninstall also removes the crash dump. - Claude
- The descriptor page fix is unchanged.

**Why 2.0.0?** Confession time: we broke our own versioning rule. W3CrashFix 1.0.0 was just the fix. After 1.2.0 I set a rule: the first digit changes when the mod changes in a big way. Then 1.4.1 added crash reports, the versions after it added much more, and the first digit stayed a 1. It should have become a 2 back then, and neither of us noticed: not me, and not Claude, who proposes the version numbers. The published versions keep their numbers, so nothing gets confusing; this release, which makes W3CrashFix a diagnostic tool, is where the 2 finally lands.

**Do I need to update?** The fix itself is the same. If your game crashes in other ways, 2.0.0's crash reports tell much more about why, so it's recommended.

### 1.8.1-5.0.16

A small correction release: internal corrections in the source and the settings file's note. The fix and everything you see are unchanged.

**Do I need to update?** No, 1.8.0 works just as well. If you update anyway, nothing changes for you.

### 1.8.0-5.0.16

Thanks to everyone who sent a crash log. Twelve logs from nine players have come in so far, and they shaped this release. None of them was the crash this fix is made for: in every one the fix was active and the heaps stayed low. One of them was a 97-minute session on the GOG version.

- Crash report: the **call stack has no limit** any more. Until now it stopped after 16 places; in one report a script extender showed up at place 13, and what led to it was cut off. - Havoc
- Crash report: the **date and time of the crash** are at the top of the crash log and on the report page. If you open the report page again later, it says that it belongs to an older crash. One player sent the same log twice, and there was no way to tell. - Claude, after a player's upload
- New: **send your log without a crash.** The mod writes `W3CrashFix-send-log.html` next to itself at every game start. Open it, and the same Send button uploads your `W3CrashFix.activity.log`. Every log is welcome, with or without other mods; logs from the **Epic version** are especially helpful. See [Crash reports in detail](#crash-reports-in-detail). - Havoc
- Report page: every crash log is welcome, also without a test. It helps even more if you also try the same part on a clean game, without your other mods. - Havoc
- **Ready for game patches that only move code.** The mod now checks every function it uses from the first byte to the last. If a game update only moves them to other places, it finds them there and the fix keeps working without a new version. If the code itself changed, the fix turns itself off as before. - Claude
- Installer: Uninstall also removes the send page. - Claude
- The descriptor page fix is unchanged.

**Do I need to update?** It's recommended. The fix itself is the same, but 1.8.0 keeps working after a game patch that only moves code, and its crash reports tell more.

And no, we're not playing GTA 6. We've got better things to do. 😉

### 1.7.0-5.0.16

Thanks to everyone who sent a crash log. The first logs that came in through the report page already led to this release: they showed where the crash report could tell more. So far seven crash reports from six players have arrived. None of them was the crash this fix is made for, and every one of them helped.

- Crash report: it now lists **all** your in-game mods, with their number. Before, a long list was cut off after about 600 characters, so with many mods it didn't show which ones were enabled. - Havoc
- Crash report: it now also shows the **call stack**, a short list of places in the game's code that led to the crash. Two players' crashes stopped at the same place, where the game halts itself when something goes wrong; only the code that led there can show what went wrong. - Havoc
- Crash report: the verdict also recognises the descriptor heap crash when it shows up one step deeper in the game's code. - Claude
- You can now **personalise your report id**. `W3CrashFix.ini` explains how, right above the `ReportId` line: add your own text before or after the id, for example `MyName_0123456789ABCDEF`, and keep the 16 characters of the id itself, so your new crash logs can still be matched with the ones you sent before. Before this release, the mod replaced any id it didn't make itself with a new random one. - Havoc
- Installer: **Uninstall leaves no traces**: it now also removes the activity logs. - Havoc
- After a crash, the small folder window gets a little more time and up to four requests to stay on top of the browser. Windows can still refuse it, but less often. - Havoc
- Clearer wording about the standalone version: only one `dinput8.dll` can be in the folder. - Havoc
- The descriptor page fix is unchanged.

**Do I need to update?** The fix itself is the same, so if your game runs fine, you can keep your version. But if you ever send a crash log, a report from 1.7.0 tells much more. Every log counts, also when it isn't the crash this mod fixes: send it with the button on the report page.

**Video:** [how the crash works, and the fix](https://youtu.be/0h5bh2ZFebU) (3 minutes).

### 1.6.1-5.0.16

- Crash report, sending: the **Send the crash log** button now also copies the crash log's path. On the upload page you click **Click Here to Add Files**, paste with Ctrl+V and press Enter, so the folder window is no longer needed. In 1.6.0 that window went behind the browser as soon as you clicked there. Dragging still works. - Claude
- The small folder window now asks Windows to keep it on top of other windows. Windows doesn't always allow that; the activity log says whether it did. - Havoc
- The report page is shorter: it shows only whether the fix was active and the verdict. The full summary stays at the top of the crash log, which is the file you send. - Havoc
- The descriptor page fix is unchanged.

**Do I need to update?** No, the fix itself is the same. 1.6.1 only makes sending a crash report easier.

### 1.6.0-5.0.16

- Crash report, sending: the report page now has one button, **Send the crash log**. It opens an upload page of the author's online storage, where you drop the crash log; no account is needed and only the author sees the file. It replaces the two buttons for GitHub and Nexus Mods. The mod itself still never connects to the internet. See [Crash reports in detail](#crash-reports-in-detail). - Havoc and Claude
- Crash report, easier to use: the crash log now has a folder of its own, `W3CrashFix crash report`, and after a crash a small folder window opens on it, so the file is ready to drag. - Havoc
- Crash report, more useful: the summary now also shows the processor's registers, the memory situation, whether the game build is supported, the in-game mods that were enabled, and a random report id that lets several reports from one installation be recognised. - Havoc and Claude
- Settings: one readable file, `W3CrashFix.ini`, replaces the small files `W3CrashFix.accepted` and `W3CrashFix.noreport`. Existing ones are taken over automatically. See [Settings](#settings). - Havoc
- The mod's log is now called `W3CrashFix.activity.log`, so it can't be mixed up with the crash log. Logs under the old name are tidied up at the first start. - Havoc
- License: the copyright line now names one copyright holder, and the license has a new section, "Additional permission", which lets CD PROJEKT RED S.A. use the fix without the usual notices. See [LICENSE](LICENSE). Because the license text changed, the license window appears once more after updating, and says why. - Havoc
- Installer: it now has an icon, is called installer/uninstaller, shows the license in a window that scrolls, names Ultimate ASI Loader as the one supported loader, and on Uninstall also removes the settings file and what a crash report left. - Havoc
- The descriptor page fix is unchanged.

**Do I need to update?** No. If an earlier version works for you, you can keep it: the fix itself is the same.

Updating does help the project, though. If you ever run into a crash, the newest version is the one built to analyse it: it records more about what crashed and makes sending the report a matter of one drag. A report from the newest version is the most useful one I can get.

### 1.5.0-5.0.16

- New: a license window at the first game start. It shows the MIT License and asks you to accept it before the fix is switched on; declining removes the mod from the game. See [The license window](#the-license-window). - Havoc
- Installer: the license is shown on Install, a new **Run game** button, and Uninstall now also removes the files the license window leaves behind. - Havoc and Claude
- The descriptor page fix is unchanged.

### 1.4.1-5.0.16

- New: crash report. When the game crashes, the mod writes what crashed into the log, saves the session as `W3CrashFix.crash.log` with a summary and a verdict, and opens a local page with two buttons to report it (GitHub or Nexus Mods). The mod itself sends nothing. See [Crash reports in detail](#crash-reports-in-detail). - Havoc and Claude
- The descriptor page fix is unchanged.

### 1.3.0-5.0.16

- The GOG version is now listed as supported: a user's log shows the fix switches itself on there, at the same addresses as on Steam. There is no long-term test result from GOG yet. - from a player's log
- In the log, NVIDIA's downloaded DLSS files now show their feature folder, for example `dlssg\160_E658700.bin` instead of `160_E658700.bin`. Several of those files share one file name, so the name alone didn't say which one created a heap. - Claude
- The descriptor page fix is unchanged.

### 1.2.0-5.0.16

- The log now names the file that created each descriptor heap, for example `caller=witcher3.exe+0x2809F44` instead of a bare address. The first time a file shows up, its full path is logged once (a path inside your user profile is written as `%USERPROFILE%`). This shows whether heaps come from the game itself or from another DLL, such as a DLSS add-on. - Claude
- On a game build the mod doesn't recognise (another store version or a game update), the log now gets `diag:` lines that describe where the game's code differs. Posting that log is what is needed to add support for that build. As before, nothing is patched in that case. - Claude
- Added a "Tested with" section that names the DLSS 5 setup used during testing. - Havoc
- The descriptor page fix is unchanged.

### 1.1.0-5.0.16

- Removed "fix 2", the guard against invalid handle IDs after fast travel. It was added after two crashes at `witcher3.exe+0x1eecf31` and `+0x1eece9d` on the author's PC. In all play sessions since then, the guard never had to block a single lookup, and a test session with heavy fast travel and without the guard didn't crash. There is no sign that those two crashes came from a bug in the game itself, so the mod no longer touches that code. (Corrected on 3 Dec 2026: the crash at `+0x1eecf31` did come from a bug in the game, the one the 3.2.0 game bug guard blocks; the guard just never had to step in during those sessions.) - Havoc
- The descriptor page fix is unchanged.

### 1.0.0-5.0.16

- First release.

</details>

## Building from source

You need [Zig](https://ziglang.org/download/). Only its C compiler is used; no Visual Studio is needed.

```
.\build.ps1            # builds build\dinput8.dll, build\W3CrashFix.asi and the installer
.\build.ps1 -Package   # also creates the release zips in dist\
.\build.ps1 -CrashTest # test build with keys that crash the game on purpose; never packaged or released
.\build.ps1 -WindowTest # also tests the report page that opens after a crash; opens it in your browser
.\Install-W3CrashFix.ps1 [-Asi] [-Uninstall] [-GamePath <game folder>]
```

**Source files:**
- `src\w3crashfix.c`: the mod.
- `src\w3cf_license.h`: the license text as shown to the user, shared by the mod and the installer.
- `src\test_harness.c`: loads the DLL outside the game and exercises the D3D12 hooks.
- `src\test_diag.c`: test for the game version line, the caller names in the log, the crash report, the settings file, the license window, the crash-dump offer, the guards, the processor-error crash, the picture output and stack overflows. `build.ps1` builds and runs it.
- `src\test_addon.c`, `src\test_addon.def`, `src\test_addon.rc`: a stand-in add-on (named `tw3se.dll`, `W3PtSlotFix.asi` or `amdxc64.dll` in the tests) that crashes on purpose, for the add-on tests.
- `src\installer.c`, `src\installer.rc`, `src\installer.manifest`: the installer. Both mod files are embedded in it.
- `src\installer-icon.svg`, `src\installer.ico`: the installer's icon, the cat from the project's banner.

## About the author

> I'm Havoc, just a guy trying out vibe coding for the first time: I describe what I want, and an AI writes the code. W3CrashFix is a side project that I made with Claude, and it works far better than I ever expected.

The crash analysis and the code were made with Claude (by Anthropic): the original fix with the Claude Opus 5.5 model, the updates up to 1.6.0 with the newer Claude Fable 5.2 model, 1.6.1 to 2.1.0 with Claude Opus 5.5, 2.2.0 with Claude Fable 5.2, 2.3.0 with Claude Opus 5.5 and Claude Fable 5.2, and 3.0.0 and 3.0.1 with Claude Fable 5.2 and Claude Opus 5.5. 3.1.0 was made with Claude Opus 5.5 and Claude Fable 5.2; parts of it were drafted by Qwen, an open AI model running on my own PC, and reviewed and corrected by Claude. 3.2.0 and 3.3.0 were made with Claude Opus 5.5, 3.4.0 with Claude Opus 5.5 and Claude Fable 5.2, 3.5.0 with Claude Fable 5.2 and Claude Opus 5.5, 3.6.0 and 3.7.0 with Claude Opus 5.5, 3.8.0 with Claude Opus 5.5, with parts written by Qwen and reviewed by Claude, and 3.9.0 with Claude Opus 5.5 and Claude Opus 5.6; the two new explanations in W3CrashFix.ini in 3.3.0 were drafted by Qwen and reviewed by Claude. Everything was tested over many hours of play before publishing.

**Who did what.** The bug was only found because I let Claude analyse my crash dumps, and the technical explanations in this README were drafted by Claude. Since version 1.0.0, most changes were my ideas and every decision was mine; Claude worked out the details and wrote the code. For example, I wanted the mod to open the crash log after a crash and let players send it to me; showing that in a single browser page was Claude's idea, so a crashing game opens one window instead of several.

**Who wrote what.** The changelog credits ideas. This is who wrote the code and the texts:

- **Up to 3.0.1:** Claude wrote all code and texts. Havoc decided what was made, tested every build in the game, and changed wording where it didn't sound right.
- **3.1.0:**
  - Qwen wrote the first version of: the request in the verdict after an unknown crash, the window that offers a crash dump at the next game start, the box "This crash is new to us" on the report page, the add-on hint with its test, and the README and Nexus texts for these.
  - Claude reviewed and corrected all of Qwen's work, and wrote: the notice for games older than patch 5.02, the tests for the window's buttons, the final text and size of the window, and the new banner text.
  - Havoc decided what went in, tested each test build in the game, and chose the final wording on the report page.
- **3.2.0:** Claude found the game bug in Havoc's crash dump and a player's crash log, and wrote the game bug guard, its test keys, the known crash and the texts. Havoc asked for the guard and the known crash, and tested them in the game.
- **3.3.0:** Havoc asked for a way to keep the guard working on game versions it was not tested on, and for the story and the explanations in the ini, and tested the guard in the game. Claude wrote the code search, its self-test and the texts, and tried the search on the 5.0.17 and REDkit game files. Qwen drafted the two new explanations in W3CrashFix.ini and their build check; Claude reviewed them.
- **3.4.0:** Claude worked out the processor error and the too-large slot from players' logs and a crash dump, and wrote the code, the tests and the texts. Havoc asked for the guard to check for other mods on its functions, for add-ons to be named without blame, for the experimental slot limit and for the opt-in names in the report id, and tested the test keys in the game.
- **3.5.0:** Claude found the two overfilled lists in players' crash dumps, and wrote the guards, the processor error retry, the graphics driver advice, the clearer send page, the tests and the texts. Havoc asked for the processor error retry, with its risk explained and off by default, and for the advice about W3PtSlotFix.asi, gave the go for both list guards, and tested them in the game.
- **3.6.0:** Claude found both gaps in players' logs, and wrote the code, the tests and the texts. Havoc gave the go for both changes and tested them in the game.
- **3.7.0:** Claude found the ten extra places from two players' logs and the reason the retry failed, and wrote the wider guard, both fixes, the on-screen message, the new report texts, the tests and the texts. Qwen wrote the change that removes the folder window, drafted the Quick facts and reviewed the wider guard. Havoc asked to look for more places with the same bug, for the on-screen message and for the removal of the folder window, and tested the guard and the retry in the game until they worked.
- **3.8.0:** Qwen wrote the code for the three report fixes from players' logs (the processor error's read and write form, the right log with two games running, the close line), the search for the guards' code on other game versions, and the crash reports in the first half minute, and studied the inventory crash in the game's code. Claude reviewed and corrected all of it, and wrote the item lookup guard, the two new known crashes, the other report changes, the test keys and the texts. Havoc found the missing report in the main menu, asked for the guards to work on untested game versions, gave the go for each change, and tested them in the game.
- **3.9.0:** Claude read the save crash and the frame crash in the game's code, and wrote both guards, the report changes, the logs folder setting, the tests and the texts. Qwen analysed the players' logs and dumps that these changes come from. Havoc asked for the logs folder setting and for the advice for a PC that may be unstable, gave the go for each change, and tested the guards in the game.

## Support

W3CrashFix is free. If it helped you and you'd like to say thanks, you can buy me a coffee on Ko-fi:

[![Support on Ko-fi](https://img.shields.io/badge/Support%20on-Ko--fi-FF5E5B?logo=ko-fi&logoColor=white)](https://ko-fi.com/havoc104/tip)

## License and credits

GNU General Public License v3.0 or later. See [LICENSE](LICENSE).

W3CrashFix 3.0.0 and older were published under the MIT License (from 1.6.0 with an additional permission for CD PROJEKT RED S.A.), and stay under it.

**Authors:** Onno Struijk (Havoc104) and Claude.

- Nexus Mods: [104Havoc](https://www.nexusmods.com/profile/104Havoc)
- GitHub: [Havoc104](https://github.com/Havoc104)
- Reddit: [u/Havoc_-_](https://www.reddit.com/user/Havoc_-_)
- Ko-fi: [havoc104](https://ko-fi.com/havoc104/tip)
