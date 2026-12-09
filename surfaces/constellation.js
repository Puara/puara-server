// constellation — the controller for dome-constellation, a capture game played
// on the whole dome. The phone is a pointer: its top edge aims a cursor at the
// worlds on the dome, and the screen holds four controls.
//
//   ┌───────────────┬───────────────┐
//   │ ALIGNER       │ CENTRER       │
//   │ (hold, point  │ (aim at your  │
//   │ at your       │ home world,   │
//   │ cursor, let   │ tap)          │
//   │ go)           │               │
//   ├───────────────┴───────────────┤
//   │                               │
//   │     zone name (or SAISIR)     │
//   │   hold on your world, aim,    │
//   │   release on the target       │
//   │                               │
//   ├───────┬───────┬───────┬───────┤
//   │  25 % │  50 % │  75 % │ 100 % │
//   └───────┴───────┴───────┴───────┘
//
// Every word on the phone comes from WORDS, French first for the SAT audience
// in Québec, with the English under it (the `language` param shows one of the
// two instead). The OSC names stay in English.
//
// The team is the phone's zone (the QR code it was scanned from): the surface
// takes the colour of the team at the zone's index in config/puara.yaml, and
// the game puts the phone on that team.
//
// OSC (with the `surface` stream on):
//   /puara/audience/<id>/constellation/aim       ff  yaw, pitch in degrees
//   /puara/audience/<id>/constellation/grab      i   1 while held
//   /puara/audience/<id>/constellation/centre    i   1 while held
//   /puara/audience/<id>/constellation/align     i   1 while held
//   /puara/audience/<id>/constellation/fraction  f   0.25, 0.5, 0.75 or 1
//
// `aim` is where the phone's top edge points. Pitch is absolute (0 level, 90
// straight up). Yaw is clockwise seen from above, from whatever heading the
// browser started from: phones report a relative heading, so the game turns it
// into a dome azimuth when the player taps CENTRE. ALIGN corrects the rest
// (drift, a seat away from the centre): the game holds the cursor still while
// ALIGN is down, the player points the phone at it, and letting go maps the
// phone's aim onto it, in azimuth and in elevation.

const TEAM_COLOURS = ['#59c4ff', '#ff76c4', '#ffbf45', '#aaff81', '#da95ff', '#59f9ed', '#fff36c', '#ff957c'];
const FRACTIONS = [0.25, 0.5, 0.75, 1];
const TOP = 0.16;
const BOTTOM = 0.84;
const DEG = Math.PI / 180;
const NBSP = '\u00a0';

const WORDS = {
  align: { fr: 'Aligner', en: 'Align' },
  centre: { fr: 'Centrer', en: 'Centre' },
  grab: { fr: 'Saisir', en: 'Grab' },
  alignHint: { fr: 'maintenez, visez votre curseur, relâchez', en: 'hold, point at your cursor, let go' },
  centreHint: { fr: 'visez votre monde d’origine et touchez', en: 'aim at your home world and tap' },
  grabHint: {
    fr: 'maintenez sur votre monde, visez, relâchez sur la cible',
    en: 'hold on your world, aim, release on the target',
  },
  noSensor: { fr: 'autorisez l’accès au mouvement pour viser', en: 'allow motion access to aim' },
  needsHttps: { fr: 'la visée exige une adresse https', en: 'aiming needs an https address' },
};

// [main, second]: the line in the main language and, in 'fr+en', the English
// one shown smaller under it
function wordsFor(key, language) {
  const entry = WORDS[key];
  if (language === 'en') {
    return [entry.en, null];
  }
  return [entry.fr, language === 'fr' ? null : entry.en];
}

// One listener per page: create() runs again whenever the surface is
// reloaded, and the latest reading is all any instance needs. `onSeen` runs at
// the first reading: nothing re-renders the surface then, and the warning
// drawn before it has to go.
function orientationSource() {
  if (!window.__constellationOrientation) {
    const state = { alpha: 0, beta: 0, seen: false, onSeen: null };
    window.addEventListener('deviceorientation', e => {
      if (e.alpha == null && e.beta == null) {
        return;
      }
      state.alpha = e.alpha || 0;
      state.beta = e.beta || 0;
      if (!state.seen) {
        state.seen = true;
        state.onSeen?.();
      }
    });
    window.__constellationOrientation = state;
  }
  return window.__constellationOrientation;
}

// The device's +y axis (its top edge) in the browser's earth frame, from the
// W3C Z-X'-Y'' angles. Gamma turns the phone about that axis, so it drops out.
function aimOf({ alpha, beta }) {
  const a = alpha * DEG;
  const b = beta * DEG;
  const x = -Math.sin(a) * Math.cos(b);
  const y = Math.cos(a) * Math.cos(b);
  const z = Math.sin(b);
  const yaw = Math.atan2(x, y) / DEG;
  const pitch = Math.asin(Math.max(-1, Math.min(1, z))) / DEG;
  return [Math.round(yaw * 10) / 10, Math.round(pitch * 10) / 10];
}

function controlAt(x, y, width, height) {
  if (y < height * TOP) {
    return x < width / 2 ? 'align' : 'centre';
  }
  if (y >= height * BOTTOM) {
    return `fraction-${Math.min(3, Math.floor((x / width) * 4))}`;
  }
  return 'grab';
}

export default {
  label: 'Constellation',
  description: 'Controller for dome-constellation: aim with the phone, hold to grab a world, release on a target.',
  stylesheet: './constellation/constellation.css',

  params: {
    fraction: { type: 'enum', list: ['25', '50', '75', '100'], default: '50', label: 'starting send fraction (%)' },
    language: { type: 'enum', list: ['fr+en', 'fr', 'en'], default: 'fr+en', label: 'language on the phone' },
    hints: { type: 'boolean', default: true, label: 'show instructions' },
    dim: { type: 'number', min: 0.2, max: 1, step: 0.05, default: 0.6, label: 'brightness' },
  },

  outputs: {
    aim: { type: 'value', size: 2 },
    grab: { type: 'button' },
    centre: { type: 'button' },
    align: { type: 'button' },
    fraction: { type: 'value', size: 1 },
  },

  format({ outputs }) {
    const [yaw, pitch] = outputs.aim || [0, 0];
    const held = [outputs.grab ? 'GRAB' : '', outputs.align ? 'ALIGN' : '', outputs.centre ? 'CENTRE' : '']
      .filter(Boolean)
      .join(' ');
    return `aim ${Number(yaw).toFixed(0)}° ${Number(pitch).toFixed(0)}°  ${held || '—'}  ${Math.round((outputs.fraction || 0) * 100)} %`;
  },

  create({ html, nothing, params, zone }) {
    const orientation = orientationSource();
    const fingers = new Map(); // pointerId -> control
    const info = typeof zone === 'function' ? zone() : { name: 'default', index: -1 };
    const colour = info.index >= 0 ? TEAM_COLOURS[info.index % TEAM_COLOURS.length] : '#c8cdd6';
    let fraction = Number(params().fraction) / 100 || 0.5;

    const held = name => [...fingers.values()].includes(name);
    let painted = null;
    const hideWarning = () => {
      painted?.querySelectorAll('.cst-warn').forEach(el => {
        el.style.display = 'none';
      });
    };
    orientation.onSeen = hideWarning;

    return {
      render({ params: p, feedback }) {
        const pressed = name => feedback && held(name);
        const language = p.language || 'fr+en';
        const title = key => {
          const [main, second] = wordsFor(key, language);
          return html`<strong>${main}</strong>${second ? html`<span class="cst-sub">${second}</span>` : nothing}`;
        };
        const lines = (key, cls) => {
          const [main, second] = wordsFor(key, language);
          return html`<span class="${cls}">${main}</span>${second ? html`<span class="${cls} cst-second">${second}</span>` : nothing}`;
        };
        const hint = key => (p.hints ? lines(key, 'cst-hint') : nothing);
        return html`
          <div class="cst cst-${language === 'fr+en' ? 'both' : 'one'}" style="--team:${colour}; opacity:${p.dim};">
            <div class="cst-align ${pressed('align') ? 'is-down' : ''}" style="height:${TOP * 100}%;">
              ${title('align')}${hint('alignHint')}
            </div>
            <div class="cst-centre ${pressed('centre') ? 'is-down' : ''}" style="height:${TOP * 100}%;">
              ${title('centre')}${hint('centreHint')}
            </div>
            <div class="cst-grab ${pressed('grab') ? 'is-down' : ''}" style="top:${TOP * 100}%; bottom:${(1 - BOTTOM) * 100}%;">
              <div class="cst-reticle"></div>
              ${info.index >= 0 ? html`<strong>${info.name}</strong>` : title('grab')}
              ${hint('grabHint')}
              ${orientation.seen ? nothing : lines(window.isSecureContext ? 'noSensor' : 'needsHttps', 'cst-warn')}
            </div>
            <div class="cst-fractions" style="height:${(1 - BOTTOM) * 100}%;">
              ${FRACTIONS.map((f, k) => html`
                <div class="cst-fraction ${Math.abs(f - fraction) < 0.01 ? 'is-on' : ''}" style="left:${k * 25}%;">
                  ${Math.round(f * 100)}${NBSP}%
                </div>`)}
            </div>
          </div>`;
      },

      down(pointerId, x, y, width, height) {
        const control = controlAt(x, y, width, height);
        fingers.set(pointerId, control);
        if (control.startsWith('fraction-')) {
          fraction = FRACTIONS[Number(control.slice(9))];
        }
      },

      move() {},

      up(pointerId) {
        fingers.delete(pointerId);
      },

      clear() {
        fingers.clear();
      },

      // the fraction is a value, so choosing one does not re-render: flip the
      // highlight here instead, and drop the sensor warning once it answers
      paint(root) {
        painted = root;
        if (orientation.seen) {
          hideWarning();
        }
        root.querySelectorAll('.cst-fraction').forEach((el, k) => {
          el.classList.toggle('is-on', Math.abs(FRACTIONS[k] - fraction) < 0.01);
        });
      },

      read() {
        return {
          aim: aimOf(orientation),
          grab: held('grab') ? 1 : 0,
          centre: held('centre') ? 1 : 0,
          align: held('align') ? 1 : 0,
          fraction,
        };
      },
    };
  },
};
