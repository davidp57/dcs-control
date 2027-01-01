# This modified version and the official DCS Control

This repository is a modified version of DCS Control, under the same license (GPL-3.0-or-later). It is not the official
release. It is called **DCS Control (fork)**. Both can be installed on one PC. Only one of them may change DCS at a time.

## What is separate

| | Official | This version |
|---|---|---|
| Program | `%LOCALAPPDATA%\Programs\DcsControl` | `%LOCALAPPDATA%\Programs\DcsControlFork` |
| Settings, presets, DCS originals, logs | `%LOCALAPPDATA%\DcsControl` | `%LOCALAPPDATA%\DcsControlFork` |
| OpenXR layers when the user name is not plain ASCII | `%ProgramData%\DcsControl-<SID>` | `%ProgramData%\DcsControlFork-<SID>` |
| Settings > Apps, Start menu, desktop, window title | DCS Control | DCS Control (fork) |

The other documents describe the official version: read `DcsControlFork` where they name one of these folders.

- **Updates.** This version does not look for updates, and **Go back** is off: both would install the official release.
  Install a new version with its setup. Notices on Home still come from the official project. They install nothing, and
  **Show notices on Home** under Help turns them off.
- **Your settings.** The first start offers to copy the settings and presets of the official version. It only reads them.
  A change in one version does not reach the other one later. If a file cannot be copied, nothing changes and the next start
  offers it again.
- **Shortcuts of your own.** A script or a launcher that starts `DcsVr.Cli.exe` of the official version keeps starting
  that one. Point it at `%LOCALAPPDATA%\Programs\DcsControlFork\files\DcsVr.Cli.exe`.

## What stays shared

- **The files in DCS**: `options.lua`, and the files both versions put in the DCS folder and in Saved Games. Each version
  keeps its own copy of what was there before its first change, and that copy is right only when DCS was stock then.
- The name of the program (`DcsControl.exe`), of the setup file (`DcsControl-<version>-Setup.exe`) and of the setup's log
  in `%TEMP%`. Look at the title of the setup's window: this version's says **DCS Control (fork)**.
- One app at a time: while one version is open, the other one does not start. The same goes for the setups.
- The Sboys driver in `%LOCALAPPDATA%\Programs\CustomHeadset-<version>`.

## Change from one to the other

The same steps in both directions:

1. Close DCS.
2. In the version you used, press **Back to stock DCS** under Help. Wait until it says that DCS is back to stock.
3. Close it, and open the other version.
4. Press **Apply** or **Launch DCS** there.

This version checks step 2: while the official version's record says that DCS is changed, it refuses to launch, to apply
and to go back to stock, and it writes nothing. The official version does not know this one and **does not check**. Do step
2 yourself before you go back to it.

### Both were applied, one over the other

This happens when the official version was applied while this one had changed DCS. Nothing is lost. Undo them in the
reverse order, and change nothing else in between:

1. **Back to stock DCS** in the official version. DCS then has this version's changes again, or a part of them.
2. **Back to stock DCS** in this version. DCS's own files are back.

Do not delete `%LOCALAPPDATA%\DcsControl\originals` or `%LOCALAPPDATA%\DcsControlFork\originals` before both say that DCS is
back to stock. If a file is still wrong, the DCS repair puts DCS's program files back; `options.lua` is not one of them, so
keep a copy of it before your first try.

## Uninstall

Each version has its own entry in Settings > Apps, and removes only its own files. Press **Back to stock DCS** first. When
only the official version has changed DCS, this one can be uninstalled at once: it leaves DCS as it is.

## For developers

The names are in `src/DcsVr.Core/Fork.cs`, and again in `native/setup/setup.cpp` and `scripts/installer.ps1`. `ForkTests.cs`
compares them, and tests the rules on this page.
