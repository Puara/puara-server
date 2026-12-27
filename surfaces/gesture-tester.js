// gesture-tester: the calibrations of the puara-gestures test bench, and a
// strip divided into zones (docs/GESTURE-TESTER.md).
//
//   ┌─────────┬─────────┬─────────┐
//   │  TARE   │ CENTRE  │  ALIGN  │
//   ├───────┬─┴─────┬───┴───┬─────┤
//   │       │       │       │     │
//   │   0   │   1   │   2   │  3  │
//   │       │       │       │     │
//   └───────┴───────┴───────┴─────┘
//
// The addon computes the zones from the `touch` stream, over the whole width of
// the screen. The strip shows where they are. Any other surface with buttons of
// these names calibrates the descriptors in the same way.
//
// OSC (with the `surface` stream on):
//   /puara/audience/<id>/gesture-tester/tare     i   1 while held
//   /puara/audience/<id>/gesture-tester/centre   i   1 while held
//   /puara/audience/<id>/gesture-tester/align    i   1 while held

const TOP = 0.2; // share of the height that the buttons take

const BUTTONS = [
  { name: 'tare', label: 'Tare', hint: { fr: 'cette pose est à niveau', en: 'this pose is level' } },
  { name: 'centre', label: 'Centre', hint: { fr: 'ceci est l’avant', en: 'this is the front' } },
  { name: 'align', label: 'Align', hint: { fr: 'maintenez, visez le curseur', en: 'hold, aim at the cursor' } },
];

export default {
  label: 'gesture tester',
  description: 'For the puara-gestures (C++) panel: tare, centre, and align buttons, and a strip of zones.',

  params: {
    zones: {
      type: 'number', min: 1, max: 8, step: 1, default: 4,
      label: 'zones drawn (use the value of the "zones: number" constant)',
    },
    language: { type: 'enum', list: ['fr', 'en'], default: 'fr', label: 'language on the phone' },
  },

  outputs: Object.fromEntries(BUTTONS.map(({ name }) => [name, { type: 'button' }])),

  create({ html }) {
    const fingers = new Map(); // pointerId -> name of the button, or '' on the strip
    const held = name => [...fingers.values()].includes(name);

    const box = (left, width, top, height) => 'position:absolute; box-sizing:border-box; '
      + 'display:flex; flex-direction:column; align-items:center; justify-content:center; '
      + 'text-align:center; border:1px solid rgba(255,255,255,0.25); '
      + `left:${left * 100}%; width:${width * 100}%; top:${top * 100}%; height:${height * 100}%;`;

    return {
      render({ params, feedback }) {
        const zones = Math.max(1, Math.round(params.zones));
        return html`
          <div style="position:absolute; inset:0; color:#c8cdd6;">
            ${BUTTONS.map(({ name, label, hint }, k) => html`
              <div style="${box(k / BUTTONS.length, 1 / BUTTONS.length, 0, TOP)}
                background:${feedback && held(name) ? '#1b3a6b' : 'transparent'};">
                <strong style="font-size:1.2rem; text-transform:uppercase;">${label}</strong>
                <span style="font-size:0.8rem; opacity:0.6;">${hint[params.language] || hint.fr}</span>
              </div>`)}
            ${Array.from({ length: zones }, (_, zone) => html`
              <div style="${box(zone / zones, 1 / zones, TOP, 1 - TOP)}">
                <span style="font-size:2rem; opacity:0.5;">${zone}</span>
              </div>`)}
          </div>`;
      },

      // A finger keeps the control it landed on, so a slide along the strip
      // never presses a button.
      down(pointerId, x, y, width, height) {
        const column = Math.min(BUTTONS.length - 1, Math.floor((x / width) * BUTTONS.length));
        fingers.set(pointerId, y < height * TOP ? BUTTONS[column].name : '');
      },

      move() {},

      up(pointerId) {
        fingers.delete(pointerId);
      },

      clear() {
        fingers.clear();
      },

      read() {
        return Object.fromEntries(BUTTONS.map(({ name }) => [name, held(name)]));
      },
    };
  },
};
