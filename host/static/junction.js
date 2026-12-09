/*
 * junction.js -- the bird's-eye map.
 *
 * Flat shapes only: no gradients, no glows, no shadows. Built once as inline
 * SVG and then mutated; nothing is recreated per frame.
 *
 * Three things animate and nothing else:
 *   1. the signal dots changing colour
 *   2. the car pulling away when its light goes green
 *   3. the broadcast link fading in and out
 *
 * Orientation matches the boards on the desk: north up, east right, south
 * down, west left. Each signal dot sits where a driver on that approach
 * would see it -- near side, left-hand side, because traffic here drives on
 * the left.
 */

(function (global) {
  'use strict';

  const NS = 'http://www.w3.org/2000/svg';

  // --- geometry (viewBox 1600 x 900) -----------------------------------
  // The junction sits left of centre so the one card has clear space on the
  // right, beside the waiting car.
  const CX = 620, CY = 450;         // junction centre
  const HW = 115;                   // half road width
  const L = CX - HW, R = CX + HW;   // 505, 735
  const T = CY - HW, B = CY + HW;   // 335, 565

  const CAR_X = CX - 57;            // northbound keeps left
  const CAR_WAIT = 648;
  const CAR_GONE = -140;
  const CAR_BACK = 1050;

  // Signal dots: near side, left of the approaching driver.
  const DOTS = {
    N: { x: R + 42, y: T - 42 },
    E: { x: R + 42, y: B + 42 },
    S: { x: L - 42, y: B + 42 },
    W: { x: L - 42, y: T - 42 }
  };

  const COLOUR = { RED: '#e5484d', AMBER: '#f5a623', GREEN: '#30c66a' };
  const ROAD = '#2c2f33';
  const PAINT = '#d6d9dd';
  const ACCENT = '#4a90e2';

  function el(name, attrs, parent) {
    const n = document.createElementNS(NS, name);
    for (const k in attrs) n.setAttribute(k, attrs[k]);
    if (parent) parent.appendChild(n);
    return n;
  }

  function JunctionView(svg) {
    this.svg = svg;
    this.n = {};
    this.car = { y: CAR_WAIT, state: 'waiting', t: 0 };
    this.linkWanted = false;
    this.linkOpacity = 0;
    this.broadcastOn = true;
    this.build();
  }

  JunctionView.prototype.build = function () {
    const svg = this.svg;
    svg.textContent = '';

    el('rect', { x: 0, y: 0, width: 1600, height: 900, fill: '#121315' }, svg);

    // --- arms, each its own group so it can dim when not in the rotation
    this.arms = {};
    const arms = {
      N: { x: L, y: 0, width: 2 * HW, height: T },
      S: { x: L, y: B, width: 2 * HW, height: 900 - B },
      W: { x: 0, y: T, width: L, height: 2 * HW },
      E: { x: R, y: T, width: 1600 - R, height: 2 * HW }
    };
    for (const k in arms) {
      const g = el('g', {}, svg);
      el('rect', Object.assign({ fill: ROAD }, arms[k]), g);
      this.arms[k] = g;
    }
    el('rect', { x: L, y: T, width: 2 * HW, height: 2 * HW, fill: ROAD }, svg);

    // --- lane centre lines
    const dash = el('g', {
      stroke: PAINT, 'stroke-width': 3, opacity: '.3', 'stroke-dasharray': '30 26'
    }, svg);
    el('line', { x1: CX, y1: 0, x2: CX, y2: T - 110 }, dash);
    el('line', { x1: CX, y1: B, x2: CX, y2: 900 }, dash);
    el('line', { x1: 0, y1: CY, x2: L, y2: CY }, dash);
    el('line', { x1: R, y1: CY, x2: 1600, y2: CY }, dash);

    // --- stop lines
    const stop = el('g', { stroke: PAINT, 'stroke-width': 6, opacity: '.55' }, svg);
    el('line', { x1: CX, y1: T - 3, x2: R, y2: T - 3 }, stop);
    el('line', { x1: L, y1: B + 3, x2: CX, y2: B + 3 }, stop);
    el('line', { x1: L - 3, y1: T, x2: L - 3, y2: CY }, stop);
    el('line', { x1: R + 3, y1: CY, x2: R + 3, y2: B }, stop);

    // --- zebra crossing on the north arm
    const zebra = el('g', { fill: PAINT, opacity: '.5' }, svg);
    for (let i = 0; i < 6; i++) {
      el('rect', { x: L + 16 + i * 35, y: T - 96, width: 17, height: 72, rx: 1 }, zebra);
    }
    // the pedestrian signal, drawn as one dot like the others
    this.n.ped = el('circle', { cx: L - 42, cy: T - 60, r: 13, fill: COLOUR.RED }, svg);

    // --- broadcast link: a plain line, under the car
    this.n.link = el('path', {
      d: 'M' + (R - 40) + ' ' + (B - 20) +
         ' Q' + (CX + 40) + ' ' + (CAR_WAIT - 90) +
         ' ' + (CAR_X + 30) + ' ' + (CAR_WAIT - 40),
      fill: 'none', stroke: ACCENT, 'stroke-width': 5, opacity: 0
    }, svg);

    // --- signal dots
    this.n.dots = {};
    for (const k in DOTS) {
      this.n.dots[k] = el('circle', {
        cx: DOTS[k].x, cy: DOTS[k].y, r: 22, fill: COLOUR.RED
      }, svg);
    }

    // --- the car: a flat top-down shape
    this.n.car = el('g', {}, svg);
    el('rect', { x: -30, y: -52, width: 60, height: 104, rx: 14, fill: ACCENT },
       this.n.car);
    el('rect', { x: -21, y: -34, width: 42, height: 30, rx: 7,
                 fill: '#121315', opacity: '.5' }, this.n.car);

    this.place();
  };

  JunctionView.prototype.place = function () {
    this.n.car.setAttribute('transform', 'translate(' + CAR_X + ' ' + this.car.y + ')');
  };

  // --- live state -------------------------------------------------------

  JunctionView.prototype.setState = function (s) {
    if (!s) return;

    for (const k in this.n.dots) {
      const lit = (k === s.approach) ? (s.light || 'RED') : 'RED';
      this.n.dots[k].setAttribute('fill', COLOUR[lit] || COLOUR.RED);
    }

    this.n.ped.setAttribute('fill', s.ped === 'GREEN' ? COLOUR.GREEN : COLOUR.RED);

    // Approaches not in the rotation are dimmed. Silent: no label.
    const n = s.n_active || 4;
    const rank = { N: 1, E: 2, S: 3, W: 4 };
    for (const k in this.arms) {
      const active = rank[k] <= n;
      this.arms[k].setAttribute('opacity', active ? '1' : '.45');
      this.n.dots[k].setAttribute('opacity', active ? '1' : '.35');
    }

    this.broadcastOn = (s.broadcast !== false);
  };

  JunctionView.prototype.setPred = function (p) {
    if (!p) return;
    this.linkWanted = (p.src === 'broadcast');
    if (p.light === 'GREEN' && this.car.state === 'waiting') {
      this.car.state = 'driving';
      this.car.t = 0;
    }
  };

  // --- animation --------------------------------------------------------

  JunctionView.prototype.frame = function (dt) {
    const car = this.car;

    if (car.state === 'driving') {
      car.t += dt;
      const k = Math.min(1, car.t / 1700);
      car.y = CAR_WAIT + (CAR_GONE - CAR_WAIT) * (k * k * (3 - 2 * k));
      if (k >= 1) { car.state = 'returning'; car.t = 0; car.y = CAR_BACK; }
      this.place();
    } else if (car.state === 'returning') {
      car.t += dt;
      const k = Math.min(1, car.t / 1400);
      car.y = CAR_BACK + (CAR_WAIT - CAR_BACK) * (1 - (1 - k) * (1 - k));
      if (k >= 1) { car.state = 'waiting'; car.y = CAR_WAIT; }
      this.place();
    }

    // The link fades rather than blinking out, so switching the broadcast
    // off reads as a link dropping and not as a rendering glitch.
    const target = (this.linkWanted && this.broadcastOn !== false) ? 1 : 0;
    if (Math.abs(target - this.linkOpacity) > 0.002) {
      this.linkOpacity += (target - this.linkOpacity) * Math.min(1, dt / 220);
      this.n.link.setAttribute('opacity', this.linkOpacity.toFixed(3));
    }
  };

  global.JunctionView = JunctionView;
})(window);
