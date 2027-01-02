# Head smoothing

`XR_APILAYER_DCSVR_head_smoothing` (`native/head_smoothing`) is an OpenXR API layer that takes the small tremor out of the
head pose: the heartbeat, the neck. What DCS fixes to the head, above all the helmet symbology, shakes with it. The filter and the rule for
`xrEndFrame` come from [dcs-hmd-smoothing](https://github.com/davidp57/dcs-hmd-smoothing) (MIT), where they flew. This layer
itself has not flown yet.

## Place in the chain

Right below OFXR, above the eye-tracker bridge and the runtime: everything above sees one and the same head. It sees the two
eyes, never the quad views. Above Quad Views the focus view came loose from the picture in dcs-hmd-smoothing.

OFXR asks the layer below it for the runtime's extensions before any instance exists, and frame generation in DCS needs
the answer (`XR_KHR_D3D12_enable`). A layer knows nothing below itself at that moment, so this one finds the loaded
runtime by its export `xrNegotiateLoaderRuntimeInterface` and lets it answer, and adds the eye gaze when the
eye-tracker bridge is loaded, which gives it. The log has a line for it.

## What it does

- **One head per display time.** The head is located once for each display time, in LOCAL, and filtered. `xrLocateViews`,
  `xrLocateSpace` and `xrLocateSpaces` all answer from that head, and a time asked again gets the same one.
- **Times out of order.** Frame generation asks for later times, for the present, then for the next image. Each answer keeps the
  filter's state; a new time continues from the newest answer before it, so an older time never moves a later one.
- **`xrEndFrame` is not touched.** DCS submits its images at the filtered poses it drew them with, and the runtime
  corrects from those to the real head, so the world stays still. Declaring the real pose instead makes the whole
  image trail the head: nausea at once.
- **It starts over** at a recentre, a jump (more than 30° or 25 cm from one answer to the next), a pause of 0.25 s and a lost head.
- **The gaze relative to the head** is the runtime's, and so are the eyes' places in the head.
- **Off**, every call passes as it is and the runtime is asked nothing more.
- **Hands** stay where they are in the room, also when their joints are asked for relative to the head.
- Velocities (`XrSpaceVelocity`) stay the runtime's.

## What it costs

The filtered head is behind the real one while the head turns, 3.5° at 90°/s with the default settings. The runtime turns the
picture to the real head, so that much can be missing at the leading edge of the view. Fast head-turn compensation in OFXR asks
this layer for the head and does not see that part: with both on, it covers less than the strip. A higher `RotBeta` makes it
smaller. Not seen in a flight yet.

## Settings

`HeadSmoothing.ini` beside the DLL, section `[HeadSmoothing]`, read again in flight within about a second of a change. A value
out of range is brought into it, one that is no number takes the default; the log says which.

| Key | Default | Range | |
|---|---|---|---|
| `Enabled` | 0 | 0, 1 | |
| `RotMinCutoff` | 1.0 Hz | 0.05 to 20 | Lower is steadier, with more lag on a slow turn. |
| `RotBeta` | 2.0 | 0 to 50 | Higher is less lag on a fast turn. |
| `PosEnabled` | 1 | 0, 1 | 0 leaves the position alone. |
| `PosMinCutoff` | 0.5 Hz | 0.05 to 20 | As `RotMinCutoff`. |
| `PosBeta` | 20.0 | 0 to 200 | As `RotBeta`. |
| `DCutoff` | 1.0 Hz | 0.1 to 20 | How fast the filter notices a move. |

The environment variable `DCSVR_SMOOTH_HOTKEY` (`virtual-key:modifiers`, as `DCSVR_PUPIL_HOTKEY`; `0:0` or absent is none)
switches it in flight while `Enabled=1`: a high beep on, a low one off. Switching the feature on in the app undoes the key's off.

The app writes the file (`src/DcsVr.Core/HeadSmoothing.cs`; the page is View and head). Its **Head smoothing strength** is no key
here: at 200 both `MinCutoff` values are written halved, at 50 doubled, within their range. The manifest goes below every
other layer, or right above the eye-tracker bridge, which has to stay next to the runtime. Off, nothing of it is installed.

## Checks

`scripts/build-head-smoothing.ps1` builds the DLL and runs both tests. The filter's alone needs no Windows:
`g++ -std=c++17 native/head_smoothing/head_smoothing_tests.cpp`. With the default settings they measure: a 6 Hz tremor of 0.1° divided
by 5.8, and 3.5° behind in a turn of 90°/s.

`HeadSmoothing.log` beside the DLL has the settings, every recentre and, once a minute, how far the filtered head was from
the real one. Only a flight can judge: that the symbology is steadier, and that the world has no new lag or tremor, with
frame generation on.
