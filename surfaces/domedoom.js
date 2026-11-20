// domedoom — the PlayStation controller cut down to what Domedoom plays with:
// the left stick, □ ✕ ○, L1, R1 and Start. Where the gamepad surface copies a
// real controller, this one tiles the whole screen with those seven controls:
// every pixel belongs to one of them, so a thumb finds its target without
// looking.
//
//   ┌───────────┬────────┬───────────┐
//   │    L1     │ START  │    R1     │
//   ├───────────┴────┬───┴─┬─────────┤
//   │                │  □  │    ○    │
//   │     stick      ├─────┴─────────┤
//   │                │       ✕       │
//   └────────────────┴───────────────┘
//
// The same map held upright or sideways, in different proportions. The face
// buttons keep their places on the pad (□ left, ○ right, ✕ below), with △'s
// spot shared out between □ and ○. The stick takes its whole area: by default
// it is centred wherever the thumb lands (`stick` param: floating), or fixed in
// the middle of the area.
//
// OSC (with the `surface` stream on) — the gamepad's names, so a patch written
// for one follows the other by changing the surface segment:
//   /puara/audience/<id>/domedoom/<button>     i   1 press, 0 release
//       south ✕   east ○   west □   l1   r1   start
//   /puara/audience/<id>/domedoom/stick/left   ff  -1..1, +y down
//
// Self-contained (no import from gamepad/), so it can be copied to
// surfaces/local/ as the start of another cut-down controller. The look is in
// domedoom/domedoom.css.

// Wire order: the audience counts come out in this order.
const BUTTONS = ['south', 'east', 'west', 'l1', 'r1', 'start'];
const BIT = Object.fromEntries(BUTTONS.map((name, bit) => [name, bit]));
const FACE = ['south', 'east', 'west'];
const LABELS = { south: '✕', east: '○', west: '□', l1: 'L1', r1: 'R1', start: 'START' };
const STICK_MODES = ['floating', 'fixed'];

// ## layout
// Fractions of the surface. `top` is the height of the strip holding L1, Start
// and R1; `start` is where Start sits across it (kept narrow: a pause pressed
// by a stray thumb costs more than a missed one); `split` is where the stick's
// area ends and the face buttons' begins.
const PROPORTIONS = {
  landscape: { top: 0.26, start: [0.4, 0.6], split: 0.5 },
  portrait: { top: 0.16, start: [0.38, 0.62], split: 0.5 },
};

function rect(x, y, w, h) {
  return { x, y, w, h };
}

// grows (negative `by`) or shrinks a rect on every side
function inset(r, by) {
  return rect(r.x + by, r.y + by, r.w - 2 * by, r.h - 2 * by);
}

function intersect(a, b) {
  const x = Math.max(a.x, b.x);
  const y = Math.max(a.y, b.y);
  return rect(x, y, Math.min(a.x + a.w, b.x + b.w) - x, Math.min(a.y + a.h, b.y + b.h) - y);
}

function inside(r, x, y) {
  return x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h;
}

// Element size in px → controls in px, origin at the element's top-left. Each
// button has a `cell` (its share of the screen: the cells tile it, so there is
// no dead space between them), a `draw` rect (the cell less a gap, so they read
// as separate buttons) and a `hit` rect (the cell — or, for a face button, the
// cell grown by one gap into its face neighbours, so a thumb on the line
// between two face buttons presses both, as on a real pad).
export function domedoomLayout(width, height) {
  const orientation = width >= height ? 'landscape' : 'portrait';
  const p = PROPORTIONS[orientation];
  const short = Math.min(width, height);
  const gap = Math.max(4, Math.round(short * 0.02));

  const top = height * p.top;
  const [start0, start1] = p.start.map(f => f * width);
  const split = width * p.split;
  const middle = top + (height - top) / 2;
  const quarter = split + (width - split) / 2;

  const faceZone = rect(split, top, width - split, height - top);
  const stickZone = rect(0, top, split, height - top);

  const cells = {
    l1: rect(0, 0, start0, top),
    start: rect(start0, 0, start1 - start0, top),
    r1: rect(start1, 0, width - start1, top),
    west: rect(split, top, quarter - split, middle - top),
    east: rect(quarter, top, width - quarter, middle - top),
    south: rect(split, middle, width - split, height - middle),
  };

  const buttons = BUTTONS.map(name => {
    const cell = cells[name];
    const face = FACE.includes(name);
    return {
      name,
      bit: BIT[name],
      face,
      cell,
      draw: inset(cell, gap / 2),
      hit: face ? intersect(inset(cell, -gap), faceZone) : cell,
    };
  });

  // one size for every glyph and every label, whatever its cell's shape
  const faceShort = Math.min(...FACE.map(name => Math.min(cells[name].w, cells[name].h)));
  const zoneShort = Math.min(stickZone.w, stickZone.h);

  return {
    width,
    height,
    orientation,
    gap,
    glyph: faceShort * 0.5,
    label: Math.min(top * 0.34, (start1 - start0) * 0.2),
    buttons,
    stick: {
      zone: stickZone,
      draw: inset(stickZone, gap / 2),
      x: stickZone.x + stickZone.w / 2,
      y: stickZone.y + stickZone.h / 2,
      // floating: a thumb's travel, the same wherever it lands; fixed: as
      // large as the area allows, since the thumb lands anywhere in it
      radius: {
        floating: Math.min(short * 0.17, zoneShort * 0.45),
        fixed: zoneShort * 0.4,
      },
    },
  };
}

// ## input
// radial dead zone, rescaled so the output still reaches 1 at the rim (as the
// gamepad's sticks)
const STICK_DEAD = 0.12;

function withDeadZone([vx, vy]) {
  const magnitude = Math.hypot(vx, vy);
  if (magnitude < STICK_DEAD) {
    return [0, 0];
  }
  const gain = (magnitude - STICK_DEAD) / (1 - STICK_DEAD) / magnitude;
  // three decimals: finer than a thumb, coarse enough that a resting finger's
  // jitter does not re-send the value every tick
  return [vx * gain, vy * gain].map(v => Math.round(v * 1000) / 1000 + 0);
}

// Mask of every button under a point.
export function buttonsAt(layout, x, y) {
  let mask = 0;
  for (const button of layout.buttons) {
    if (inside(button.hit, x, y)) {
      mask |= 1 << button.bit;
    }
  }
  return mask;
}

// Multi-touch state. The first finger to land in the stick's area holds the
// stick until it lifts, wherever it travels; every other finger presses
// buttons, re-tested on every move so a thumb slides from one to the next
// without lifting. Coordinates are px in the layout's frame.
function createInput() {
  const fingers = new Map(); // pointerId -> { x, y }, the button fingers
  let stick = null; // { id, origin: [x, y], radius, offset: [vx, vy] } while held
  let layout = null;

  function aim(x, y) {
    let vx = (x - stick.origin[0]) / stick.radius;
    let vy = (y - stick.origin[1]) / stick.radius;
    const magnitude = Math.hypot(vx, vy);
    if (magnitude > 1) {
      vx /= magnitude;
      vy /= magnitude;
    }
    stick.offset = [vx, vy];
  }

  return {
    down(nextLayout, id, x, y, mode) {
      layout = nextLayout;
      if (stick === null && inside(layout.stick.zone, x, y)) {
        const fixed = mode === 'fixed';
        stick = {
          id,
          origin: fixed ? [layout.stick.x, layout.stick.y] : [x, y],
          radius: layout.stick.radius[fixed ? 'fixed' : 'floating'],
          offset: [0, 0],
        };
        aim(x, y);
      } else {
        fingers.set(id, { x, y });
      }
    },

    move(nextLayout, id, x, y) {
      layout = nextLayout;
      if (stick !== null && stick.id === id) {
        aim(x, y);
        return;
      }
      const finger = fingers.get(id);
      if (finger !== undefined) {
        finger.x = x;
        finger.y = y;
      }
    },

    up(id) {
      if (stick !== null && stick.id === id) {
        stick = null;
      } else {
        fingers.delete(id);
      }
    },

    clear() {
      fingers.clear();
      stick = null;
    },

    // bitmask over BIT
    buttons() {
      if (layout === null) {
        return 0;
      }
      let mask = 0;
      for (const { x, y } of fingers.values()) {
        mask |= buttonsAt(layout, x, y);
      }
      return mask;
    },

    // what is sent: -1..1, dead zone applied
    value() {
      return stick === null ? [0, 0] : withDeadZone(stick.offset);
    },

    // what is drawn: where the base is and how far the thumb has pushed
    held() {
      return stick;
    },
  };
}

// ## drawing
function px(value) {
  return `${value.toFixed(1)}px`;
}

function box(r) {
  return `left:${px(r.x)};top:${px(r.y)};width:${px(r.w)};height:${px(r.h)};`;
}

function createView({ html, svg, nothing }) {
  // PlayStation glyphs as strokes rather than text: ✕○□ come out of every
  // phone font at a different weight and baseline. Drawn in a -1..1 box.
  const glyphs = {
    south: svg`<path d="M-0.42 -0.42 L0.42 0.42 M0.42 -0.42 L-0.42 0.42" />`,
    east: svg`<circle r="0.44" />`,
    west: svg`<rect x="-0.4" y="-0.4" width="0.8" height="0.8" />`,
  };

  function renderButton(layout, button, pressed) {
    const inner = button.face
      ? html`<svg viewBox="-1 -1 2 2" style="width:${px(layout.glyph)};height:${px(layout.glyph)}"
          >${glyphs[button.name]}</svg>`
      : html`<span style="font-size:${px(layout.label)}">${LABELS[button.name]}</span>`;
    return html`
      <div class="dd-button dd-${button.name} ${pressed ? 'pressed' : ''}" style="${box(button.draw)}"
      >${inner}</div>`;
  }

  // The base and knob are moved straight through the DOM by paint() (base to
  // where the thumb landed, knob to where it is now), never through this
  // template: they follow every pointermove. `data-x`/`data-y` are the base's
  // resting centre, which paint() measures from.
  function renderStick(layout, mode) {
    const { x, y, draw } = layout.stick;
    const r = layout.stick.radius[mode];
    const knob = r * 1.1;
    return html`
      <div class="dd-zone" style="${box(draw)}"></div>
      <div class="dd-stick" data-x="${x.toFixed(1)}" data-y="${y.toFixed(1)}"
        style="${box(rect(x - r, y - r, 2 * r, 2 * r))}"
      >
        <div class="dd-knob" style="width:${px(knob)};height:${px(knob)};margin:${px(-knob / 2)};"></div>
      </div>`;
  }

  return {
    render(layout, mode, mask) {
      if (layout === null) {
        return nothing;
      }
      return html`
        <div class="domedoom domedoom-${layout.orientation}" style="--dd-radius:${px(layout.gap * 2.5)}">
          ${renderStick(layout, mode)}
          ${layout.buttons.map(button => renderButton(layout, button, mask & (1 << button.bit)))}
        </div>`;
    },
  };
}

function formatNumber(value) {
  return value.toFixed(2);
}

export default {
  label: 'Domedoom',
  description: 'The controller for Domedoom: left stick, □ ✕ ○, L1, R1 and Start, '
    + 'tiled over the whole screen so every touch lands on something. Fingers '
    + 'slide from button to button; a thumb on the line between two face '
    + 'buttons presses both.',
  stylesheet: './domedoom/domedoom.css',

  params: {
    stick: { type: 'enum', list: STICK_MODES, default: 'floating', label: 'stick (floating: centred where the thumb lands)' },
  },

  outputs: {
    ...Object.fromEntries(BUTTONS.map(name => [name, { type: 'button' }])),
    'stick/left': { type: 'value', size: 2 },
  },

  // the Data tab's line: glyphs as drawn, then the stick
  format({ outputs }) {
    const names = BUTTONS.filter(name => outputs[name]).map(name => LABELS[name]);
    const [x, y] = outputs['stick/left'].map(formatNumber);
    return `${names.join(' ') || '—'}  L[${x} ${y}]`;
  },

  create({ html, svg, nothing, params }) {
    const view = createView({ html, svg, nothing });
    const input = createInput();
    // memoized: hit-tested on every pointermove, recomputed only on resize
    let cache = { key: '', layout: null };

    function layoutFor(width, height) {
      const key = `${width}x${height}`;
      if (cache.key !== key) {
        cache = { key, layout: width > 0 && height > 0 ? domedoomLayout(width, height) : null };
      }
      return cache.layout;
    }

    function mode(values) {
      return STICK_MODES.includes(values.stick) ? values.stick : 'floating';
    }

    return {
      render({ width, height, params: values, feedback }) {
        return view.render(layoutFor(width, height), mode(values), feedback ? input.buttons() : 0);
      },

      down(pointerId, x, y, width, height) {
        const layout = layoutFor(width, height);
        if (layout !== null) {
          input.down(layout, pointerId, x, y, mode(params()));
        }
      },

      move(pointerId, x, y, width, height) {
        const layout = layoutFor(width, height);
        if (layout !== null) {
          input.move(layout, pointerId, x, y);
        }
      },

      up(pointerId) {
        input.up(pointerId);
      },

      clear() {
        input.clear();
      },

      read() {
        const mask = input.buttons();
        return {
          ...Object.fromEntries(BUTTONS.map(name => [name, (mask >> BIT[name]) & 1])),
          'stick/left': input.value(),
        };
      },

      paint(root, { feedback }) {
        const $base = root.querySelector('.dd-stick');
        if ($base === null) {
          return;
        }
        const held = feedback ? input.held() : null;
        if (held === null) {
          $base.style.transform = '';
          $base.firstElementChild.style.transform = '';
          return;
        }
        const dx = held.origin[0] - Number($base.dataset.x);
        const dy = held.origin[1] - Number($base.dataset.y);
        $base.style.transform = `translate(${px(dx)}, ${px(dy)})`;
        $base.firstElementChild.style.transform = `translate(${px(held.offset[0] * held.radius)}, ${px(held.offset[1] * held.radius)})`;
      },
    };
  },
};
