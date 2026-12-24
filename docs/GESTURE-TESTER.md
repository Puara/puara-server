# gesture-tester — puara-server as a test bench for puara-gestures

puara-server doubles as a live test platform for
[puara-gestures](https://github.com/Puara/puara-gestures). This started on a
separate `gesture-tester` branch; it is now part of `main`, as an **optional**
native addon: the install scripts build it when a puara-gestures checkout and a
C++ compiler are available, and without it the audience system runs exactly as
before (the bridge says so at startup).

The library code under test is whatever your puara-gestures checkout holds. Each
branch of puara-server names the puara-gestures version its addon is built for
in `native/puara-gestures.ref`, which the install scripts and CI read. On `main`
it is a release tag (`v1.2.0`). The `gesture-tester` branch names `development`,
where new descriptors and utils land before a release, and stays as the
permanent test bench for them. It is never merged into `main`. Gestures that
prove good on it are added to `main`, which then moves its tag to the release
that contains them. To test PRs that are still open, build a branch from them on
top of `development` with
[`scripts/combine-gestures-prs.sh`](./COMBINE-GESTURES-PRS.md).

## What it does

Phones stream raw sensor and touch data, as they already do. The bridge feeds
that data into the **real C++ descriptors** through a Node addon and emits the
results under a namespace of its own:

```
[phones] --wss--> [server] --state--> [puara-bridge] --+-- /puara/audience/...  (JS ports, computed on the phone)
                                                       |
                                                       +-- /puara/gestures/...  (C++ library, computed in the bridge)
```

Both run at once, from the same input. `src/shared/gestures.js` — the JS ports —
is untouched, and the phones keep computing and sending them. So a single
`oscdump` shows the same gesture computed two ways, which is the point: the
comparison is the test.

```
/puara/audience/0/shake  fff  0.117 0.000 0.000     <- JS port, on the phone
/puara/gestures/0/shake  fff  0.121 0.000 0.000     <- C++ library, in the bridge
```

## Why the descriptors run in the bridge, not on the phone

On `main` they deliberately run on the phone: the network then carries gestures
instead of the motion behind them, which is what makes an audience of hundreds
affordable. That argument does not apply here.

Running the real library on a phone would mean compiling it to WebAssembly
(emscripten, a ~1 GB toolchain that is not on this machine). Running it in the
bridge needs only a C++ compiler, which is. And a test bench is a small-N
setting — `config/puara.yaml` already calls 100 Hz an "R&D/small-N default (≤ 5
devices)" — so the extra uplink traffic from raw streams is not a constraint.

The cost is honest and worth stating: **this is not the phone's arithmetic.** It
tests the library, not the library-on-a-phone. Timing comes from the bridge's
tick and the C++ monotonic clock, not from the browser's sensor callbacks, so a
descriptor whose behaviour depends on sample rate will behave differently here
than it would on a device. Compare shapes and values, not latency.

## Install and run

```sh
git clone --recursive --branch "$(cat native/puara-gestures.ref)" https://github.com/Puara/puara-gestures ../puara-gestures

./scripts/install.sh     # builds the addon as one of its steps
./scripts/start.sh       # server + bridge, as usual
./scripts/start.sh --dump  # ...and an oscdump on the first OSC port
```

On Windows the same steps are `scripts\install.cmd` and `scripts\start.cmd`.

`install.sh` looks for puara-gestures **beside this repo**. Point it elsewhere
with `PUARA_GESTURES_PATH=/path/to/clone ./scripts/install.sh` (Windows:
`set PUARA_GESTURES_PATH=C:\path\to\clone` before `scripts\install.cmd`).

To test open library PRs on top of `development`, assemble a branch from the PRs
you care about. The script also clones the checkout (on `development`) if it is
missing, so it can replace the `git clone` above:

```sh
./scripts/combine-gestures-prs.sh --all --build
./scripts/combine-gestures-prs.sh 136 137 --build   # or only these PR numbers
```

A checkout older than the version in `native/puara-gestures.ref` fails the addon
build on the first descriptor it lacks. Switch it to that version with these
commands:

```sh
git -C ../puara-gestures fetch origin "$(cat native/puara-gestures.ref)"
git -C ../puara-gestures checkout --detach FETCH_HEAD
git -C ../puara-gestures submodule update --init --recursive
```

See [COMBINE-GESTURES-PRS.md](./COMBINE-GESTURES-PRS.md).

The addon is optional. Without it — no checkout, no compiler, missing submodule —
every step above still works, the audience system behaves exactly as on `main`,
and the bridge says why at startup:

```
> puara-gestures addon unavailable: addon not built — run ./scripts/install.sh
  the audience system runs as usual; no /puara/gestures output
```

To rebuild after changing the library (a new branch, an edited header):

```sh
npm run build:native
```

Nothing else needs rebuilding — the addon compiles the headers directly from your
working copy, so `git switch` in puara-gestures plus `npm run build:native` is
the whole loop.

## Reading the output

Two places, same numbers:

- **the dashboard** — a *puara-gestures (C++)* panel lists every descriptor per
  connected phone, addressed exactly as the bridge emits it, so a value you see
  can be grepped straight out of `oscdump`;
- **OSC** — `/puara/gestures/<id>/<descriptor>[/<field>]`.

Addresses are derived from what the addon reports, not from a table: a descriptor
added to the C++ side appears in both places as soon as the addon returns it.
Nested outputs become path segments (`impact/intensity`), arrays become
multi-argument messages (`shake fff`), booleans become `i`.

Levels are sent **on change**, so an idle phone does not restate every address at
each tick. Momentary flags (`strike`, `onset`, `offset`, `landed`, `tap`,
`doubleTap`, `tripleTap`, and the `trigger` of `jabEvent`, `sweep`, `combo` and
`phrase`) are sent as a bang when they fire, because they are true for exactly one `update()` and a
30 Hz tick can contain both the true and its own false.

The 47 constants in *puara-gestures constants (C++)* apply live, per phone, with
no rebuild — the C++ objects take them through `setParams()`. They are seeded
from the `nativeGestures` block of `config/puara.yaml` and are **separate** from
the `gestures` block, which tunes the JS ports. Two implementations, two sets of
constants, on purpose.

## What is wired, and what is not

Chosen by what a phone browser can actually measure.

| descriptor | fed from | notes |
|---|---|---|
| `Shake3D`, `Jab3D` | gravity-free acceleration | the same signals the JS ports compute |
| `Envelope`, `Impact`, `Stillness`, `Segmenter`, `Derivative` | magnitude of gravity-free acceleration | one activity signal, five readings of it |
| `Freefall` | **total** acceleration magnitude | weightless is ~0, so gravity must stay in |
| `Spin3D` | gyroscope, per axis | `revolutions` and `turns` accumulate |
| `Tilt_Roll` | acceleration | the accel-only pair; `Tilt`/`Roll` proper need a magnetometer |
| `MultiTouch` | first two pointers | re-references on each new two-finger gesture |
| `Ribbon` | primary pointer x | the touch surface read as a 1D strip |
| `Button`, `Rhythm` | touch as a key | `Rhythm` counts `Button`'s taps, so tapping gives tempo |
| `BrushRubDetector` | primary pointer, per axis | two instances, x and y |
| `Pointer` | `deviceorientation` angles | calibrated with the `centre` and `align` buttons of the constellation surface (see below) |
| `PointerSphere`, `PointerPlane` | `Pointer`'s direction | a dome (`dome`) and a screen (`screen`), set by the `dome*` and `screen*` constants |
| `Sweep` | `Pointer`'s elevation, in degrees | a raise or a drop of the arm |
| `Combo` (`combo`), `Numpad` | the buttons, the d-pad and the left stick of the gamepad surface | sequences such as `236south` (see below) |
| `Combo` (`phrase`) | the gestures of the other descriptors | sequences such as `sweepUp > sweepDown` (see below) |

`Jab3D` reports twice. `jab` is its `current_value()`, at the address of the JS
port it is compared with. `jabEvent` gives the events of the library since 1.1.0
(`trigger` once per jab, `direction`, `intensity` and `count` per axis,
`strongest` axis, and `magnitude`).

### Pointing

The phone streams its `deviceorientation` angles in the `sensors` interaction
mode, with the orientation stream on (the default). Browsers start alpha at an
arbitrary heading, so the pointer needs a calibration, which the buttons of the
phone's surface drive. Pick the constellation surface, and turn its surface
stream on so the phone sends its buttons:

- **CENTRE** (a tap) gives the direction the phone points at azimuth 0. Point at
  the front of the room first.
- **ALIGN** (hold, point at the frozen cursor, let go) corrects the drift and
  the tilt wherever the user looks. `pointer/aligning` is 1 while it is held.

Any surface with buttons named `centre` and `align` works the same way. The
library's [pointer guide](https://github.com/Puara/puara-gestures/blob/development/docs/pointer.md)
explains the calibration, the dome and screen outputs, and the parallax of a
seat away from the centre (the `domeEye*` constants).

### Sequences

Two `Combo` run for each phone. The library's
[combo guide](https://github.com/Puara/puara-gestures/blob/development/docs/combo.md)
explains the notation, the timing, and the limits.

- **`combo`** reads the gamepad surface. Pick it on the dashboard and turn the
  surface stream on. The digits 1 to 9 come from the d-pad, or from the left
  stick when no arm of the d-pad is held. The other names are `south`, `east`,
  `west`, `north`, `l1`, `r1`, `l2`, `r2`, `select` and `start`. Any surface with
  buttons of these names works the same way.
- **`phrase`** reads gestures: `jabX+`, `jabX-`, `jabY+`, `jabY-`, `jabZ+`,
  `jabZ-`, `sweepUp`, `sweepDown`, `tap`, `doubletap` and `tripletap`, which have
  no duration, and `touch` and `still`, which can be held (`[touch]`).

The commands are in the `comboCommands` and `phraseCommands` blocks of
`config/puara.yaml`, written `name: "sequence"`. The first one has priority. A
change needs a restart, and the bridge names every command that `Combo` refuses:

```
> puara-gestures command ignored: comboCommands.broken (236A): the sequence uses an unknown name
```

The `combo*` and `phrase*` constants tune the timing live. The defaults of
`Combo` are starting points for a stick and buttons, and finding better ones by
playing is the reason to have it here.

`trigger` is the last message of a command, so `name`, `index` and `speed` have
already arrived. They are sent on change, like every level: a command played
twice sends its `trigger` and its `count` twice, and its `name` once.

The bridge passes each change of the surface to `Combo` when it arrives, and
looks for a command at the tick. The times inside a command are therefore those
of the arrivals (network jitter included), and `trigger` comes up to one tick
later (33 ms at 30 Hz). `phrase` works at the tick only.

Not wired, and why:

- **`Heading`, `Tilt`, `Roll`**: they need the raw magnetometer vector. Phones
  have a magnetometer, but browsers do not give web pages its raw readings. The
  orientation the browser fuses from it drives `Pointer`.
- **`Breath`** — needs a pressure sensor.
- **`TouchArrayGestureDetector`** — expects a capacitive strip's discrete
  channels, not a screen's coordinate pairs. Mapping one onto the other is a
  design decision, not a wiring detail; left out until it is made deliberately.

Gravity is estimated in the addon (a low-pass on
`accelerationIncludingGravity`, the same coefficient `src/clients/player.js`
uses) rather than on the phone, so the addon receives exactly what the browser
reported.

## Notes for the library

We found these points in puara-gestures while wiring up this branch. The list
below gives their state on `development` at 9982c39:

- **Fixed in [puara-gestures#159](https://github.com/Puara/puara-gestures/pull/159).**
  `descriptors/button.h` held a self-assignment (`value = value;`) with no
  effect, and that PR removed it. `update()` now takes a `double` and compares
  it with a `double` threshold.
- **Fixed in [puara-gestures#162](https://github.com/Puara/puara-gestures/pull/162).**
  The end of a hold set the unsigned `Button::count` to -1. When
  `countInterval` was longer than the hold, `count` read 4294967295 until the
  tap window closed. The release of a hold now sets `count` to 0.
- **Documented in [puara-gestures#161](https://github.com/Puara/puara-gestures/pull/161).**
  `MultiTouch::anchor()` copies the geometry of the last update, so a call
  before the first update of a new gesture keeps the old reference and `scale`
  stays 1. The class docs now say to call `reset()` before the first update of
  a gesture, or `anchor()` after an update.
- **Still open.** The Madgwick and Mahony filters (`utils/madgwickQuaternion.h`
  and `utils/mahonyQuaternion.h`) declare unused variables that
  `-Wunused-variable` reports.

## Files

| path | role |
|---|---|
| `scripts/combine-gestures-prs.sh` | builds a library branch from chosen PRs ([docs](./COMBINE-GESTURES-PRS.md)) |
| `native/binding.gyp` | addon build, C++20, includes from the puara-gestures checkout |
| `native/gestures-path.cjs` | resolves that checkout; CommonJS because gyp shells out to `node -p` |
| `native/src/puara_addon.cpp` | one `Bank` per phone: raw frame in, every descriptor out |
| `src/shared/native-gestures.js` | address derivation and the constants spec; browser-safe |
| `src/shared/native-addon.js` | loads the compiled addon; node-only |
| `src/clients/puara-bridge.js` | a bank per player, fed at the tick, emitted and published |
| `src/clients/controller.js` | the readout and the constants panel |
| `config/puara.yaml` | `nativeGestures:` seeds the constants |
