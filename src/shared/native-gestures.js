// The bridge between puara-server and the real puara-gestures C++ library.
//
// The phones keep computing the JS ports of src/shared/gestures.js and emitting
// them under `/puara/audience/...`; the C++ descriptors go out in parallel under
// `/puara/gestures/...` from the same input, so `oscdump` shows the two
// implementations of a gesture side by side.
//
// Imported by the browser dashboard as well as the node bridge, so no node
// builtins here. Loading the addon lives in src/shared/native-addon.js.

export const NATIVE_ROOT = '/puara/gestures';

// Tunables surfaced to the dashboard. `key` is what applyParams() reads in
// native/src/puara_addon.cpp, and `default` is the only place where the default
// is written. The ranges are wider than the useful ones, which this test bench
// helps to find.
export const NATIVE_PARAMS = [
  { key: 'impactThreshold', label: 'impact: threshold (m/s²)', min: 0, max: 60, step: 0.5, default: 18 },
  { key: 'impactReleaseThreshold', label: 'impact: release', min: 0, max: 60, step: 0.5, default: 12 },
  { key: 'impactMinInterval', label: 'impact: refractory (ms)', min: 0, max: 2000, step: 10, default: 120 },
  { key: 'envelopeAttack', label: 'envelope: attack', min: 0, max: 1, step: 0.01, default: 0.5 },
  { key: 'envelopeRelease', label: 'envelope: release', min: 0, max: 1, step: 0.01, default: 0.05 },
  { key: 'stillnessThreshold', label: 'stillness: threshold', min: 0, max: 10, step: 0.05, default: 0.4 },
  { key: 'stillnessSettleTime', label: 'stillness: settle (ms)', min: 0, max: 5000, step: 50, default: 700 },
  { key: 'segmenterOnThreshold', label: 'segmenter: on', min: 0, max: 20, step: 0.1, default: 1.2 },
  { key: 'segmenterOffThreshold', label: 'segmenter: off', min: 0, max: 20, step: 0.1, default: 0.6 },
  { key: 'freefallThreshold', label: 'freefall: threshold', min: 0, max: 10, step: 0.1, default: 3 },
  { key: 'spinDeadzone', label: 'spin: deadzone (°/s)', min: 0, max: 100, step: 1, default: 5 },
  { key: 'rhythmSmoothing', label: 'rhythm: smoothing', min: 0, max: 0.99, step: 0.01, default: 0.5 },
  { key: 'rhythmTimeout', label: 'rhythm: timeout (ms)', min: 100, max: 10000, step: 100, default: 3000 },
  { key: 'ribbonTapMaxTime', label: 'ribbon: tap window (ms)', min: 10, max: 2000, step: 10, default: 250 },
  { key: 'ribbonTapMaxTravel', label: 'ribbon: tap travel', min: 0, max: 1, step: 0.01, default: 0.05 },
  { key: 'zonesCount', label: 'zones: number across the screen', min: 1, max: 8, step: 1, default: 4 },
  { key: 'zonesHysteresis', label: 'zones: margin at the edges (share of a zone)', min: 0, max: 0.49, step: 0.01, default: 0.2 },
  { key: 'shakeThreshold', label: 'shake: threshold (m/s²)', min: 0, max: 50, step: 0.1, default: 0.1 },
  { key: 'jabThreshold', label: 'jab: threshold (m/s²)', min: 0, max: 100, step: 0.5, default: 5 },
  { key: 'buttonCountInterval', label: 'button: count window (ms)', min: 50, max: 2000, step: 10, default: 200 },
  { key: 'buttonHoldInterval', label: 'button: hold (ms)', min: 100, max: 20000, step: 100, default: 5000 },
  { key: 'jabMinInterval', label: 'jab: refractory (ms)', min: 0, max: 2000, step: 10, default: 0 },
  { key: 'rhythmEstimateTimeSignature', label: 'rhythm: guess the meter (0/1)', min: 0, max: 1, step: 1, default: 0 },
  { key: 'pointerAxis', label: 'pointer: axis (0 top edge, 1 back camera)', min: 0, max: 1, step: 1, default: 0 },
  { key: 'pointerSmoothing', label: 'pointer: smoothing (s)', min: 0, max: 1, step: 0.01, default: 0.05 },
  { key: 'domeRadius', label: 'dome: radius (m)', min: 0.5, max: 30, step: 0.5, default: 9 },
  { key: 'domeFov', label: 'dome: fisheye aperture (°)', min: 90, max: 360, step: 5, default: 180 },
  { key: 'domeEyeX', label: 'dome: seat x, right of centre (m)', min: -15, max: 15, step: 0.1, default: 0 },
  { key: 'domeEyeY', label: 'dome: seat y, front of centre (m)', min: -15, max: 15, step: 0.1, default: 0 },
  { key: 'domeEyeZ', label: 'dome: hand z, above centre (m)', min: -15, max: 15, step: 0.1, default: 0 },
  { key: 'screenDistance', label: 'screen: distance ahead (m)', min: 0.1, max: 30, step: 0.1, default: 2 },
  { key: 'screenWidth', label: 'screen: width (m)', min: 0.1, max: 30, step: 0.1, default: 1.6 },
  { key: 'screenHeight', label: 'screen: height (m)', min: 0.1, max: 30, step: 0.1, default: 0.9 },
  { key: 'sweepThreshold', label: 'sweep: change of elevation (°)', min: 1, max: 180, step: 1, default: 54 },
  { key: 'sweepWindowMs', label: 'sweep: window (ms)', min: 50, max: 3000, step: 10, default: 600 },
  { key: 'sweepSmoothMs', label: 'sweep: low-pass (ms)', min: 0, max: 1000, step: 10, default: 120 },
  { key: 'sweepMinInterval', label: 'sweep: refractory (ms)', min: 0, max: 5000, step: 50, default: 800 },
  { key: 'sweepWatch', label: 'sweep: direction (1 up, -1 down, 0 both)', min: -1, max: 1, step: 1, default: 0 },
  { key: 'comboGapMs', label: 'combo: pause between steps (ms)', min: 20, max: 2000, step: 10, default: 200 },
  { key: 'comboWindowMs', label: 'combo: whole command (ms)', min: 50, max: 5000, step: 50, default: 600 },
  { key: 'comboChargeMs', label: 'combo: hold (ms)', min: 50, max: 5000, step: 50, default: 800 },
  { key: 'comboSimultaneousMs', label: 'combo: chord (ms)', min: 0, max: 500, step: 5, default: 50 },
  { key: 'comboMinInterval', label: 'combo: refractory (ms)', min: 0, max: 5000, step: 50, default: 0 },
  { key: 'comboAllowNoise', label: 'combo: accept other inputs between steps (0/1)', min: 0, max: 1, step: 1, default: 1 },
  { key: 'comboLenientDiagonals', label: 'combo: accept a skipped diagonal (0/1)', min: 0, max: 1, step: 1, default: 1 },
  { key: 'comboStickDeadzone', label: 'combo: stick deadzone', min: 0, max: 1, step: 0.05, default: 0.5 },
  { key: 'phraseGapMs', label: 'phrase: pause between gestures (ms)', min: 100, max: 5000, step: 50, default: 1500 },
  { key: 'phraseWindowMs', label: 'phrase: whole phrase (ms)', min: 100, max: 10000, step: 100, default: 3000 },
  { key: 'phraseChargeMs', label: 'phrase: hold (ms)', min: 50, max: 5000, step: 50, default: 800 },
];

// Commands of the two Combo descriptors, { name: sequence }, in the notation of
// docs/combo.md in puara-gestures. The first one has priority. A block in
// config/puara.yaml replaces the whole list. The names a sequence can use are
// in kComboButtons, phraseEvents() and phraseStates() (native/src/puara_addon.cpp),
// and phrases also have zone0 to zone7.
export const NATIVE_COMMANDS = {
  comboCommands: {
    shoryuken: '623south',
    hadouken: '236south',
    tatsumaki: '214east',
    sonicboom: '[4]6south',
    chord: 'west&north',
    dash: '66',
  },
  phraseCommands: {
    raisedrop: 'sweepUp > sweepDown',
    jabdouble: 'jabX+ > doubletap',
    holdjab: '[touch] > jabY+',
    slide: 'zone0 > zone3',
    zonejab: 'zone3&jabZ+',
  },
};

export const NATIVE_PARAM_DEFAULTS = {
  ...Object.fromEntries(NATIVE_PARAMS.map(({ key, default: value }) => [key, value])),
  ...NATIVE_COMMANDS,
};

// Momentary flags: true for exactly one update() of the descriptor that owns
// them. Emitted as a bang when they fire instead of being diffed like a level,
// because the interesting event is the transition and a 30 Hz tick can carry a
// true and its own false inside one frame. A new flag of this kind needs its
// name here, and the addon has to report it as a boolean.
const MOMENTARY = new Set(['strike', 'onset', 'offset', 'landed', 'tap', 'doubleTap', 'tripleTap', 'trigger', 'changed']);

// Walks whatever the addon returned into flat OSC-ready entries. A descriptor
// added to the C++ side shows up as soon as the addon reports it.
export function flatten(outputs, prefix = []) {
  const entries = [];

  for (const [key, value] of Object.entries(outputs)) {
    const trail = [...prefix, key];
    const address = trail.join('/');

    if (Array.isArray(value)) {
      entries.push({ address, values: value, type: 'float', momentary: false });
    } else if (typeof value === 'boolean') {
      entries.push({
        address,
        values: [value ? 1 : 0],
        type: 'integer',
        momentary: MOMENTARY.has(key),
      });
    } else if (typeof value === 'number') {
      entries.push({ address, values: [value], type: 'float', momentary: false });
    } else if (typeof value === 'string') {
      entries.push({ address, values: [value], type: 'string', momentary: false });
    } else if (value !== null && typeof value === 'object') {
      entries.push(...flatten(value, trail));
    }
  }

  return entries;
}

export const nativeAddress = (id, address) => `${NATIVE_ROOT}/${id}/${address}`;
