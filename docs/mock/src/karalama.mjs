// Procedural karalama: the practice sheet a calligraphy student blackens in
// meşk, drilling one stroke across a row again and again, with the master's
// answers in red. A reed pen is a flat nib held at a fixed angle, so a stroke
// is that nib segment swept along a path: thick across the angle, hairline
// along it. Rows are drills of a single gesture, never letters or words: the
// vertical stroke measured against its ladder of rhombic dots (nokta, the
// unit calligraphers measure height in), the bowl, the baseline sweep, the
// loop. Every plate is one run of this file with a fixed seed, rendered once
// and inlined, the same way the guides render their ebru.

function rng(seed) {
  let s = seed >>> 0;
  return () => {
    s = (s + 0x6d2b79f5) >>> 0;
    let t = s;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

const NIB_ANGLE = (37 * Math.PI) / 180;

// Catmull-Rom through the control points.
function spline(pts, steps = 7) {
  const out = [];
  for (let i = 0; i < pts.length - 1; i++) {
    const p0 = pts[Math.max(0, i - 1)], p1 = pts[i], p2 = pts[i + 1], p3 = pts[Math.min(pts.length - 1, i + 2)];
    for (let s = 0; s < steps; s++) {
      const t = s / steps, t2 = t * t, t3 = t2 * t;
      const f = (a, b, c, d) => 0.5 * (2 * b + (-a + c) * t + (2 * a - 5 * b + 4 * c - d) * t2 + (-a + 3 * b - 3 * c + d) * t3);
      out.push([f(p0[0], p1[0], p2[0], p3[0]), f(p0[1], p1[1], p2[1], p3[1])]);
    }
  }
  out.push(pts[pts.length - 1]);
  return out;
}

let PREC = 1;
const fmt = (v) => (PREC ? v.toFixed(PREC) : Math.round(v).toString());

// The swept nib as one outline: one corner's track out, the other's back.
function nibOutline(path, width, taper = 0.2) {
  const ux = Math.cos(NIB_ANGLE), uy = -Math.sin(NIB_ANGLE);
  const a = [], b = [];
  const n = path.length;
  for (let i = 0; i < n; i++) {
    // The nib lands and lifts, so the ends are a little narrower.
    const t = n > 1 ? i / (n - 1) : 0.5;
    const w = (width * (1 - taper + taper * Math.sqrt(Math.sin(Math.PI * Math.min(1, t * 1.4 + 0.02))))) / 2;
    const [x, y] = path[i];
    a.push([x + ux * w, y + uy * w]);
    b.push([x - ux * w, y - uy * w]);
  }
  const pts = a.concat(b.reverse());
  return "M" + pts.map(([x, y]) => `${fmt(x)} ${fmt(y)}`).join("L") + "Z";
}

// A rhombic dot: the nib pulled its own width along the diagonal.
function nokta(x, y, nib) {
  const dx = Math.cos(NIB_ANGLE + Math.PI / 2) * nib * 0.95, dy = -Math.sin(NIB_ANGLE + Math.PI / 2) * nib * 0.95;
  return nibOutline([[x - dx / 2, y - dy / 2], [x, y], [x + dx / 2, y + dy / 2]], nib, 0);
}

// One drill: the gesture a row repeats, starting at x on the baseline and
// moving leftwards. Answers [paths, width used].
const DRILLS = {
  // A ladder of five staggered dots, then the vertical stroke they measure.
  alif(r, x, base, h, nib) {
    const p = [];
    const step = h / 5;
    for (let k = 0; k < 5; k++) p.push(nokta(x - (k % 2) * nib * 0.7, base - step * (k + 0.5), nib));
    const ax = x - nib * 2.6;
    const lean = (r() - 0.4) * h * 0.08;
    p.push(nibOutline(spline([[ax + lean, base - h], [ax + lean * 0.4, base - h * 0.5], [ax - nib * 0.15, base]]), nib));
    return [p, nib * 4.6];
  },
  bowl(r, x, base, h, nib) {
    const w = h * (0.75 + r() * 0.2);
    const path = spline([[x, base - h * 0.42], [x - w * 0.12, base + h * 0.05], [x - w * 0.5, base + h * 0.26], [x - w * 0.95, base + h * 0.06], [x - w, base - h * 0.22]]);
    return [[nibOutline(path, nib)], w * 0.78];
  },
  sweep(r, x, base, h, nib) {
    const len = h * (1.5 + r() * 0.3);
    const d = h * 0.42;
    const path = spline([[x, base - h * 0.3], [x - len * 0.3, base], [x - len * 0.7, base + d * 0.15], [x - len, base + d * 0.75], [x - len * 0.9, base + d * 1.25], [x - len * 0.6, base + d * 1.05]]);
    return [[nibOutline(path, nib)], len * 0.86];
  },
  loop(r, x, base, h, nib) {
    const s = h * 0.5;
    const path = spline([[x, base], [x - s * 0.55, base - s * 0.95], [x - s * 1.15, base - s * 0.45], [x - s * 0.6, base + s * 0.05], [x - s * 1.6, base]]);
    return [[nibOutline(path, nib)], s * 1.55];
  },
};
const DRILL_NAMES = Object.keys(DRILLS);

/**
 * plate({w, h, seed, ink, red, paper, rows}) answers an SVG string.
 * Each row drills one gesture, written over itself in two or three passes,
 * which is what blackens a practice sheet. The master's red marks a few.
 */
export function plate({ w, h, seed, ink, inkOpacity = 0.62, red, paper, rows = 4, corrections = 5, rule = null }) {
  const r = rng(seed);
  PREC = w >= 900 ? 0 : 1;
  const lineH = h / (rows + 0.45);
  const xH = lineH * 0.7;
  const nib = xH * 0.17;
  const paths = [];
  const reds = [];
  const marks = [];
  for (let row = 0; row < rows; row++) {
    const base = lineH * (row + 0.9);
    const drill = DRILL_NAMES[Math.floor(r() * DRILL_NAMES.length)];
    const passes = 2 + Math.floor(r() * 2);
    const lineSeed = Math.floor(r() * 1e9);
    for (let p = 0; p < passes; p++) {
      const lr = rng(lineSeed + p * 7);
      const dy = (r() - 0.5) * nib * 1.2;
      let x = w - lineH * 0.25 - r() * nib * 4;
      while (x > -lineH) {
        const [ps, used] = DRILLS[drill](lr, x, base + dy, xH * (0.92 + lr() * 0.16), nib * (0.92 + lr() * 0.16));
        paths.push(...ps);
        if (p === 0) marks.push([x - used * 0.45, base, row]);
        x -= used + xH * (0.32 + lr() * 0.25);
      }
    }
  }
  // The master's answers: a ring around one attempt, or a red dot beside it.
  for (let i = 0; i < corrections && marks.length; i++) {
    const [x, base] = marks[Math.floor(r() * marks.length)];
    if (r() < 0.6) {
      const rad = xH * 0.62;
      const ring = [];
      const start = r() * Math.PI * 2;
      for (let k = 0; k <= 36; k++) {
        const a = start + (k / 36) * Math.PI * 2.12;
        ring.push([x + Math.cos(a) * rad * 1.2, base - xH * 0.4 + Math.sin(a) * rad]);
      }
      reds.push(nibOutline(ring, nib * 0.45, 0.35));
    } else {
      reds.push(nokta(x, base - xH * 1.25, nib * 0.8));
    }
  }
  let ruleLines = "";
  if (rule) {
    for (let row = 0; row < rows; row++) {
      const y = fmt(lineH * (row + 0.9));
      ruleLines += `<path d="M0 ${y}H${w}" stroke="${rule}" stroke-width="1"/>`;
    }
  }
  return `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 ${w} ${h}" width="${w}" height="${h}" preserveAspectRatio="xMidYMid slice">` +
    (paper ? `<rect width="${w}" height="${h}" fill="${paper}"/>` : "") + ruleLines +
    `<g fill="${ink}" fill-opacity="${inkOpacity}">` + paths.map((d) => `<path d="${d}"/>`).join("") + `</g>` +
    `<g fill="${red}" fill-opacity="0.92">` + reds.map((d) => `<path d="${d}"/>`).join("") + `</g></svg>`;
}

// A single rhombic dot, the site's mark, and the mark for "you are here".
export function noktaSvg(size = 12) {
  PREC = 1;
  const d = nokta(size / 2, size / 2, size * 0.62);
  return `<svg class="nokta" viewBox="0 0 ${size} ${size}" width="${size}" height="${size}" aria-hidden="true" focusable="false"><path d="${d}"/></svg>`;
}
