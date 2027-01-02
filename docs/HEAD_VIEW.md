# Head view: pivot and snap views

`XR_APILAYER_DCSVR_head_view` (`native/head_view`) is an OpenXR API layer that shows DCS another head than the real one:

- **Pivot**: the view turns further than the head, so you can look behind you without turning all the way.
- **Snap views**: a key or button shows a view you set up, to the left panel or over the shoulder, and back.

The calculations are those of VectorXR's Pivot and Snap Views (DienerTech, MPL-2.0, see [THIRD_PARTY](THIRD_PARTY.md)); how
the state is kept is new. The layer has not flown yet.

The app installs it (`src/DcsVr.Core/HeadView.cs`; the page is View and head, `ui/headview.js`) while Pivot is on, or Snap views with at
least one view. Off, nothing of it is installed. Beside Keep VectorXR head rotation it is refused: only one may turn the head. With Fast
head-turn compensation Checks warns, as the two have never flown together. How to copy a VectorXR setup: the
[user guide](USER_GUIDE.md#coming-from-vectorxr).

## Place in the chain

Right under Quad Views and above OFXR, where DCS Control loads VectorXR ([INTERFACE](INTERFACE.md#vectorxr-head-rotation)).
Quad Views then places the focus area in the turned view, and frame generation works with the real head. With Quad Views off, Cheeky sits
right above and asks for the runtime's extensions before any instance exists; the layer lets the loaded runtime answer.

## What it does

- **One turned head per display time.** The head is turned once for each display time, and `xrLocateViews`, the VIEW
  space in `xrLocateSpace` and `xrLocateSpaces`, and anything asked for relative to it all answer from that one. A time asked again gets the same;
  a new one goes on from the newest before it.
- **The real head below.** In `xrEndFrame` every pose of the picture gets its real head back, each image that of the time it was
  drawn for, known by the very poses DCS hands in. A pose that comes back unchanged is the runtime's own again, to the bit. Panels (quad layers)
  DCS placed in the world move back with it. OFXR and the runtime never see the turned view.
- **The gaze relative to the head** is the runtime's, and so are the eyes' places in the head. Hands stay where they are in the room.
  Velocities (`XrSpaceVelocity`) stay the runtime's.
- **Nothing jumps.** Every switch starts from the view that is shown and eases to the new one, also half way through another.
- **Off** (`Enabled=0` and no snap view), every call passes as it is. Waiting for a key, the answers are the runtime's too.

### Pivot

Past the deadzone each degree of the head counts `YawMultiplier` times; at the edge of the deadzone nothing is added yet, so nothing
jumps there. The head's place turns with the view, about where you sit: leaning forward goes where you look. Where you sit is where the head was
when the pivot came on. While nothing is added it follows the head within seconds, unless an origin is set. The view never goes past straight up or down. Behind you the view goes on
the same way until the head is three quarters round, then eases to the other side; above 80° of pitch the added turn waits, as a head that looks
straight up faces nowhere.

### Snap views

`Yaw` and `Pitch` are angles from ahead, wherever the head is when the key is pressed; afterwards the head looks around
in that view. By itself a snap view hides the pivot's motion. With `ApplyToSnapViews=1` it goes on, measured from the head at the press.
The next view takes over from the one before. With `Hold=1` the view lasts while its key is down.

### Ahead

Ahead is the headset's own ahead. **Set origin** makes it where the head is and looks now, for the pivot and the snap views;
**release origin** undoes that, and so does switching pivot and all snap views off. At a recentre an origin goes with it: ahead and the seat are the new ones. Some runtimes recentre without telling; a
head that moves more than 10 cm and faster than 3 m/s from one image to the next is taken for that.

## Settings

`HeadView.ini` beside the DLL, read again in flight within about a second of a change. A value out of range is brought into
it, one that is no number takes the default; the log says which. Yaw is positive to the right, pitch upwards.

`[Pivot]`

| Key | Default | Range | |
|---|---|---|---|
| `Enabled` | 0 | 0, 1 | 0 is off, its key too. Snap views do not need it. |
| `ActiveAtStart` | 0 | 0, 1 | On when DCS starts, and when `Enabled` goes to 1. Else its key turns it on. |
| `YawMultiplier`, `PitchMultiplier` | 1.5 | 1 to 3 | 1 adds nothing. |
| `YawDeadzone` | 8° | 0 to 180 | |
| `PitchDeadzone` | 8° | 0 to 90 | |
| `YawMaxExtra`, `PitchMaxExtra` | 120° | 0 to 180 | What is added at most; 0 is no limit. |
| `RampSeconds` | 0.35 | 0 to 2 | How long it takes to come on and to go. |
| `Smoothing` | 0.2 | 0 to 1 | Higher is softer and later. |
| `ApplyToSnapViews` | 0 | 0, 1 | |

`[SnapView1]` to `[SnapView16]`; a view exists when its section does.

| Key | Default | Range | |
|---|---|---|---|
| `Name` | none | | For the log. |
| `Yaw` | 0° | -180 to 180 | |
| `Pitch` | 0° | -85 to 85 | |
| `RightCm`, `UpCm`, `ForwardCm` | 0 | -100 to 100 | How far the head moves, in the axes of ahead. |
| `TransitionSeconds` | 0.18 | 0 to 2 | The way there and back. |
| `Hold` | 0 | 0, 1 | 1: while held. 0: one press on, the next off. |

The app keeps a view's number for as long as the view exists, so deleting one changes neither the others nor their keys. Without the view its key does nothing.

## Keys

The layer reads no keyboard. The app does, and writes into a block of shared memory for this DCS:
[`dcsvr_head_keys.h`](../native/head_view/dcsvr_head_keys.h) has the layout and the rules. Each action has a counter of its
presses, so none is lost between two images, and whether it is held now. The app moves a beat on every 100 ms; when it stands still for
half a second no action counts as held.

| Action | |
|---|---|
| 0 | Pivot on and off |
| 1, 2 | Set origin, release origin |
| 8 to 23 | Snap view 1 to 16 |
| 3 | Pivot the other way round while it is held: on when it is off, off when it is on |
| 4 to 7, 24 to 31 | Reserved |

## Checks

`scripts/build-head-view.ps1` builds the DLL and runs both tests. The calculations' needs no Windows:
`g++ -std=c++17 native/head_view/head_view_tests.cpp`. The other one puts the built DLL between a DCS and a runtime it plays itself.

`HeadView.log` beside the DLL has the settings, every switch and recentre, and once a minute how many images came back by their
poses, by their time alone, or unknown. Only a flight can judge: that the world stays still while the view turns, that frame generation stays clean
in a fast turn, and that the focus area stays where you look.
