# puara-server as a test bench for puara-gestures

puara-server also runs the descriptors of
[puara-gestures](https://github.com/Puara/puara-gestures), the C++ library, on
the data of real phones. An optional Node addon does it. The install scripts
build the addon when they find a puara-gestures checkout and a C++ compiler.
Without it the audience system works as usual, and the bridge says so at startup.

Each branch of puara-server names the version of puara-gestures its addon is
built for in `native/puara-gestures.ref`, which the install scripts and CI read:

- `main` names a release tag.
- `gesture-tester` names `development`, where new descriptors land before a
  release. This branch is the permanent test bench for them and is never merged
  into `main`. Gestures that prove good on it are added to `main`, which then
  moves to the release that contains them.

## What it does

Phones stream raw sensor and touch data. The bridge feeds that data to the C++
descriptors and sends the results under a namespace of their own:

```
[phones] --wss--> [server] --state--> [puara-bridge] --+-- /puara/audience/...  (JS ports, computed on the phone)
                                                       |
                                                       +-- /puara/gestures/...  (C++ library, computed in the bridge)
```

The JS ports of `src/shared/gestures.js` still run on the phones, from the same
input. An `oscdump` therefore shows the same gesture computed by the two
implementations, which can be compared:

```
/puara/audience/0/shake  fff  0.117 0.000 0.000     <- JS port, on the phone
/puara/gestures/0/shake  fff  0.121 0.000 0.000     <- C++ library, in the bridge
```

The JS ports run on the phones so that the network carries gestures and the
system can serve an audience of hundreds. The C++ descriptors run in the bridge,
which needs a compiler and no WebAssembly toolchain, and which suits a test with
a few phones. Their timing comes from the tick of the bridge and the clock of
the computer. A descriptor that depends on the sample rate behaves differently
here than on a device, so compare the shapes and the values of the outputs, and
leave their latency out.

## Install and run

```sh
git clone --recursive --branch "$(cat native/puara-gestures.ref)" https://github.com/Puara/puara-gestures ../puara-gestures

./scripts/install.sh       # builds the addon as one of its steps
./scripts/start.sh         # server and bridge, as usual
./scripts/start.sh --dump  # the same, with an oscdump on the first OSC port
```

On Windows the same steps are `scripts\install.cmd` and `scripts\start.cmd`.

`install.sh` looks for puara-gestures **beside this repo**. Point it elsewhere
with `PUARA_GESTURES_PATH=/path/to/clone ./scripts/install.sh` (Windows:
`set PUARA_GESTURES_PATH=C:\path\to\clone` before `scripts\install.cmd`).

A checkout older than the version in `native/puara-gestures.ref` fails the addon
build on the first descriptor it lacks. Switch it to that version with these
commands:

```sh
git -C ../puara-gestures fetch origin "$(cat native/puara-gestures.ref)"
git -C ../puara-gestures checkout --detach FETCH_HEAD
git -C ../puara-gestures submodule update --init --recursive
```

Without a checkout, a compiler, or the submodules, the bridge gives the reason
at startup:

```
> puara-gestures addon unavailable: addon not built — run ./scripts/install.sh
  the audience system runs as usual; no /puara/gestures output
```

After a change in the library (another branch, an edited header), rebuild the
addon, which compiles the headers of your checkout:

```sh
npm run build:native
```

## Reading the output

The same numbers appear in two places:

- **On the dashboard**, the *puara-gestures (C++)* panel lists every descriptor
  of each connected phone, with the addresses the bridge uses.
- **Over OSC**, the addresses are `/puara/gestures/<id>/<descriptor>[/<field>]`.

The addresses follow from what the addon reports. Nested outputs become path
segments (`impact/intensity`), arrays become messages with several arguments
(`shake fff`), and booleans become integers.

Levels are sent when they change, so an idle phone does not repeat every address
at each tick. Momentary flags (`strike`, `onset`, `offset`, `landed`, `tap`,
`doubleTap`, `tripleTap`, `changed`, and the `trigger` of `jabEvent`, `sweep`, `combo`, and
`phrase`) are true for one `update()` only, so they are sent as a 1 when they
fire.

The constants of the *puara-gestures constants (C++)* panel apply live, per
phone. Their first values come from the `nativeGestures` block of
`config/puara.yaml`. The `gestures` block of the same file tunes the JS ports.

## What is wired

A descriptor is wired when a phone browser can measure what it needs:

| Descriptor | Input | Notes |
|---|---|---|
| `Shake3D`, `Jab3D` | acceleration without gravity | the same signals as the JS ports |
| `Envelope`, `Impact`, `Stillness`, `Segmenter`, `Derivative` | magnitude of the acceleration without gravity | |
| `Freefall` | magnitude of the total acceleration | a weightless phone reads about 0 |
| `Spin3D` | gyroscope | in the order of the phone's `gyro` stream (about z, x, and y) |
| `Tilt_Roll` | total acceleration | sent as `orientation` |
| `Tilt`, `Roll` | total acceleration and gyroscope | `tilt` and `roll`, the same angles as `orientation`, steadier while the phone moves |
| `MahonyQuaternionFilter` | total acceleration and gyroscope | the whole orientation, as `mahony/quaternion` (w, x, y, z) and `mahony/ypr` (yaw, pitch, and roll in degrees). The yaw drifts, because the filter has no magnetometer |
| `MultiTouch` | first two fingers | takes a new reference with each new pair |
| `Ribbon` | first finger, x | the touch surface read as a strip |
| `utils::Zones` | first finger, x | the strip divided into `zonesCount` zones. `zones/value` is -1 without a finger |
| `Button`, `Rhythm` | touch | each touch is an onset, so tapping gives the tempo |
| `BrushRubDetector` | first finger, x and y | two detectors |
| `Pointer` | `deviceorientation` angles | calibrated with the `centre` and `align` buttons (see "Pointing") |
| `PointerSphere`, `PointerPlane` | direction of `Pointer` | a dome (`dome`) and a screen (`screen`), set by the `dome*` and `screen*` constants |
| `Sweep` | elevation of `Pointer`, in degrees | a raise or a drop of the arm |
| `Combo` (`combo`), `Numpad` | buttons, d-pad, and left stick of the gamepad surface | sequences such as `236south` (see "Sequences") |
| `Combo` (`phrase`) | gestures of the other descriptors, and the zones as a group | sequences such as `sweepUp > sweepDown` and `zone3&jabZ+` (see "Sequences") |

`Jab3D` reports twice. `jab` is its `current_value()`, at the address of the JS
port it is compared with. `jabEvent` gives the events of the library since 1.1.0
(`trigger` once per jab, `direction`, `intensity`, and `count` per axis,
`strongest` axis, and `magnitude`). `intensity` grows while the jab lasts, so it
reaches its final value after `trigger`.

The others are not wired:

- **`Heading`** and **`ImuCalibration`** need the raw reading of the
  magnetometer. Phones have one, but browsers do not give its reading to web
  pages. The orientation that the browser fuses from it drives `Pointer`.
- **`Breath`** needs a pressure sensor.
- **`TouchArrayGestureDetector`** reads the separate channels of a capacitive
  strip. How a screen should stand for such a strip is still to be decided.

The addon estimates gravity with a low-pass filter on
`accelerationIncludingGravity`, with the coefficient that `src/clients/player.js`
uses.

### Level and front

The gesture tester surface has the buttons of the calibrations, and draws the
zones of the strip. Pick `gesture-tester` on the dashboard and turn the surface
stream on. Any surface with buttons of the same names works too.

- **TARE** (a tap) makes the current pose of the phone the level one, for
  `orientation`, `tilt`, `roll`, and `mahony`. Their tilt and pitch become 0, and
  their roll becomes the one of a phone that lies flat (PI/2 for `orientation`
  and `roll`, 0 for `mahony/ypr`). To return to the normal angles, lay the phone
  flat and tap TARE again.
- **CENTRE** (a tap) also sets the yaw of `mahony/ypr` to 0. Tap TARE first,
  because it can change the yaw.

To check the axes of the filter, lay the phone flat with its screen up, then tap
TARE and CENTRE. The yaw has to grow when the phone turns counterclockwise, the
pitch when its right edge goes down, and the roll when its top edge goes up.

### Pointing

The phone streams its `deviceorientation` angles in the `sensors` interaction
mode, with the orientation stream on (the default). Browsers start alpha at an
arbitrary heading, so the pointer needs a calibration, which the buttons of the
phone's surface drive. Pick the constellation surface, and turn its surface
stream on so that the phone sends its buttons:

- **CENTRE** (a tap) gives the direction the phone points at azimuth 0. Point at
  the front of the room first.
- **ALIGN** (hold, point at the frozen cursor, let go) corrects the drift and
  the tilt wherever the user looks. `pointer/aligning` is 1 while it is held.

Any surface with buttons named `centre` and `align` works the same way. The
[pointer guide](https://github.com/Puara/puara-gestures/blob/development/docs/pointer.md)
of the library explains the calibration, the dome and screen outputs, and the
parallax of a seat away from the centre (the `domeEye*` constants).

### Sequences

Two `Combo` run for each phone. The
[combo guide](https://github.com/Puara/puara-gestures/blob/development/docs/combo.md)
of the library explains the notation, the timing, and the limits.

- **`combo`** reads the gamepad surface. Pick it on the dashboard and turn the
  surface stream on. The digits 1 to 9 come from the d-pad, or from the left
  stick when no arm of the d-pad is held. The other names are `south`, `east`,
  `west`, `north`, `l1`, `r1`, `l2`, `r2`, `select`, and `start`. Any surface
  with buttons of these names works the same way.
- **`phrase`** reads gestures: `jabX+`, `jabX-`, `jabY+`, `jabY-`, `jabZ+`,
  `jabZ-`, `sweepUp`, `sweepDown`, `tap`, `doubletap`, and `tripletap`, which
  have no duration, and `touch` and `still`, which can be held (`[touch]`). The
  zone of the first finger is a group of states, `zone0` to `zone7` from the
  left. In `zone3&jabZ+`, the jab can come at any time while the finger stays in
  zone 3. A finger on a button of the surface is in a zone too.

The commands are in the `comboCommands` and `phraseCommands` blocks of
`config/puara.yaml`, written `name: "sequence"`. The first one has priority. A
change needs a restart, and the bridge names every command that `Combo` refuses:

```
> puara-gestures command ignored: comboCommands.broken (236A): the sequence uses an unknown name
```

The `combo*` and `phrase*` constants tune the timing live. The defaults of
`Combo` are starting points for a stick and buttons, and playing here is the way
to find better ones.

`values` holds the values of the first four steps of the command, and 0 for the
steps it does not have. A zone has the height of the finger as its value, from 0
at the top to 1 at the bottom, in place of the pressure that an instrument would
give. The other inputs have the value 1, and a diagonal that the player skipped
has 0.

`trigger` is the last message of a command, so `name`, `index`, `speed`, and
`values` have already arrived. They are sent on change, like every level: a command played
twice sends its `trigger` and its `count` twice, and its `name` once.

The bridge passes each change of the surface to `Combo` when it arrives, and
looks for a command at the tick. The times inside a command are therefore those
of the arrivals (network jitter included), and `trigger` comes up to one tick
later (33 ms at 30 Hz). `phrase` works at the tick only.

## Add a descriptor

1. In `native/src/puara_addon.cpp`, add the descriptor to the members of `Bank`,
   and update it in `updateMovement()`, `updateOrientation()`,
   `updatePointing()`, or `updateTouch()`. If it needs data that `Frame` does not
   have, read it in `readFrame()`, and pass it from `runNativeGestures()` in
   `src/clients/puara-bridge.js`. The buttons of a surface arrive in `Input()`.
2. Report its outputs in `describe()`. The names there become the OSC addresses
   and the lines of the dashboard. Report a flag that lasts one update with
   `flag()`, and add its name to `MOMENTARY` in `src/shared/native-gestures.js`.
3. For each constant to tune live, add a line to `applyParams()`, an entry with
   its default to `NATIVE_PARAMS` in `src/shared/native-gestures.js`, and a line
   to the `nativeGestures` block of `config/puara.yaml`.
4. If phrases should name the gesture, add it to `phraseEvents()` or
   `phraseStates()`.
5. Run `npm run build:native` and `npm run build`, and add the descriptor to the
   table above.

## Files

| Path | Role |
|---|---|
| `native/puara-gestures.ref` | version of puara-gestures the addon is built for |
| `native/binding.gyp` | build of the addon (C++20) |
| `native/gestures-path.cjs` | finds the puara-gestures checkout (CommonJS, because gyp calls `node -p`) |
| `native/src/puara_addon.cpp` | one `Bank` per phone, which takes a frame and returns every output |
| `src/shared/native-gestures.js` | addresses and constants, also used by the dashboard |
| `src/shared/native-addon.js` | loads the addon (Node only) |
| `src/clients/puara-bridge.js` | feeds the banks at each tick and sends their outputs |
| `src/clients/controller.js` | the two panels of the dashboard |
| `config/puara.yaml` | the `nativeGestures` block, first values of the constants |
