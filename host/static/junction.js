/*
 * junction.js -- the bird's-eye map.
 *
 * The one rich thing on the Junction tab: a night road from above, with
 * real three-lamp signal heads and a car you can recognise. Flat fills, no
 * gradients or glows; the car has one soft shadow so it reads as an object.
 * Built once as inline SVG and then mutated; nothing is recreated per frame.
 * Colours come from the CSS tokens, so the stylesheet is the only palette.
 *
 * Four things animate and nothing else:
 *   1. the lit lamp in each signal head
 *   2. the car: it approaches the south stop line drawn where a driver
 *      following the speed advice would be, and pulls away on green
 *   3. the broadcast link fading in and out
 *   4. pulses running along the link, junction to car, while it broadcasts
 *
 * Orientation matches the boards on the desk: north up, east right, south
 * down, west left. Each signal head sits where a driver on that approach
 * would see it -- near side, left-hand side, because traffic here drives on
 * the left.
 */

(function (global) {
  'use strict';

  const NS = 'http://www.w3.org/2000/svg';

  // --- geometry (viewBox 1600 x 900) -----------------------------------
  // The junction sits left of centre and a little high, so the one card
  // has a clear corner below the east road, beside the waiting car.
  const CX = 620, CY = 330;         // junction centre, high so the south road is long
  const HW = 110;                   // half road width
  const L = CX - HW, R = CX + HW;   // 510, 730
  const T = CY - HW, B = CY + HW;   // 290, 510

  const CAR_X = CX - 55;            // northbound keeps left
  const CAR_WAIT = B + 84;          // car centre when its nose is at the line
  const CAR_GONE = -140;
  const FAR = 3000;                 // roads run this far past the viewBox,
                                    // so they leave every edge of any window

  // The approach. A real unit gets its distance to the stop line from GPS
  // and a map; we stand in for that by drawing the car where a driver
  // following the advice would be: at a steady 30 km/h it reaches the line
  // just as South turns green, so its distance is 30 km/h x time to green.
  // Each new car noses in from the bottom edge as soon as the countdown
  // starts and covers the visible road at a steady pace; the label beside
  // it gives the real distance in metres.
  const GLIDE_MS = 30 / 3.6;        // 30 km/h in m/s
  const PLAIN_M = 150;              // with no countdown: drive in from 150 m

  // The junction's controller: a cabinet on the corner the broadcast comes from.
  const CTRL = { x: R + 112, y: T - 44 };

  // The card's corner, in map units: below the east road, right of the
  // south arm's signal head, clear of every road.
  const CARD = { x0: R + 64, y0: B + 48, x1: 1600 - 48, y1: 900 - 32 };

  // Signal heads: near side, left of the approaching driver.
  const HEADS = {
    N: { x: R + 44, y: T - 56 },
    E: { x: R + 44, y: B + 56 },
    S: { x: L - 44, y: B + 56 },
    W: { x: L - 44, y: T - 56 }
  };
  // Read the palette from the stylesheet's tokens.
  const css = getComputedStyle(document.documentElement);
  const tok = function (name) { return css.getPropertyValue(name).trim(); };
  const COLOUR = { RED: tok('--red'), AMBER: tok('--amber'), GREEN: tok('--green') };
  const LAMP_OFF = tok('--lamp-off');
  const HOUSING = tok('--housing');
  const ROAD = tok('--road');
  const PAINT = tok('--paint');
  const CAR = tok('--car');
  const BG = tok('--bg');
  const ACCENT = tok('--accent');
  const INK2 = tok('--ink-2');
  const INK3 = tok('--ink-3');

  function el(name, attrs, parent) {
    const n = document.createElementNS(NS, name);
    for (const k in attrs) n.setAttribute(k, attrs[k]);
    if (parent) parent.appendChild(n);
    return n;
  }

  // A signal head: a dark rounded housing holding one lamp per colour.
  // Returns { RED: circle, AMBER: circle, GREEN: circle } (whichever exist).
  function head(svg, x, y, colours) {
    const h = colours.length * 24 + 6;
    const g = el('g', { transform: 'translate(' + x + ' ' + y + ')', filter: 'url(#lift)' }, svg);
    el('rect', { x: -16, y: -h / 2, width: 32, height: h, rx: 10,
                 fill: HOUSING, stroke: PAINT, 'stroke-opacity': '.12' }, g);
    const out = { g: g };
    colours.forEach(function (c, i) {
      const cy = (i - (colours.length - 1) / 2) * 24;
      out[c] = el('circle', { cx: 0, cy: cy, r: 9, fill: LAMP_OFF }, g);
    });
    return out;
  }

  function light(hd, lit) {
    for (const c of ['RED', 'AMBER', 'GREEN']) {
      if (hd[c]) hd[c].setAttribute('fill', c === lit ? COLOUR[c] : LAMP_OFF);
    }
  }

  function JunctionView(svg) {
    this.svg = svg;
    this.n = {};
    // state: 'approaching' (d = metres to the line) or 'driving' (through
    // the junction and away). Every car, the first one too, starts fresh:
    // bonnet showing at the bottom edge until a countdown arrives.
    this.car = { y: 2000, d: Infinity, d0: 1, fresh: true, first: true, state: 'approaching', t: 0, y0: 2000 };
    this.eta = null;
    this.pulseT = 0;
    this.bottom = 900;            // bottom of the window, in map units
    this.linkWanted = false;
    this.linkOpacity = 0;
    this.broadcastOn = true;
    this.build();
  }

  JunctionView.prototype.build = function () {
    const svg = this.svg;
    svg.textContent = '';

    // Soft drop shadows for what stands on the road: signal heads, the
    // controller cabinet and the car. Neutral black, never coloured.
    const defs = el('defs', {}, svg);
    const lift = el('filter', { id: 'lift', x: '-50%', y: '-50%', width: '200%', height: '200%' }, defs);
    el('feDropShadow', { dx: 0, dy: 8, stdDeviation: 8, 'flood-color': '#000', 'flood-opacity': '.6' }, lift);

    // --- arms, each its own group so it can dim when not in the rotation
    this.arms = {};
    const arms = {
      N: { x: L, y: -FAR, width: 2 * HW, height: T + FAR },
      S: { x: L, y: B, width: 2 * HW, height: 900 - B + FAR },
      W: { x: -FAR, y: T, width: L + FAR, height: 2 * HW },
      E: { x: R, y: T, width: 1600 - R + FAR, height: 2 * HW }
    };
    for (const k in arms) {
      const g = el('g', {}, svg);
      el('rect', Object.assign({ fill: ROAD }, arms[k]), g);
      this.arms[k] = g;
    }
    el('rect', { x: L, y: T, width: 2 * HW, height: 2 * HW, fill: ROAD }, svg);

    // --- kerbs: a faint edge line along every road, so the asphalt has edges
    const kerb = el('g', { stroke: PAINT, 'stroke-width': 2, opacity: '.12' }, svg);
    [[L, -FAR, L, T], [R, -FAR, R, T], [L, B, L, 900 + FAR], [R, B, R, 900 + FAR],
     [-FAR, T, L, T], [-FAR, B, L, B], [R, T, 1600 + FAR, T], [R, B, 1600 + FAR, B]].forEach(function (c) {
      el('line', { x1: c[0], y1: c[1], x2: c[2], y2: c[3] }, kerb);
    });

    // --- lane centre lines
    const dash = el('g', {
      stroke: PAINT, 'stroke-width': 3, opacity: '.28', 'stroke-dasharray': '28 24'
    }, svg);
    el('line', { x1: CX, y1: T - 108, x2: CX, y2: -FAR }, dash);
    el('line', { x1: CX, y1: B, x2: CX, y2: 900 + FAR }, dash);
    el('line', { x1: L, y1: CY, x2: -FAR, y2: CY }, dash);
    el('line', { x1: R, y1: CY, x2: 1600 + FAR, y2: CY }, dash);

    // --- stop lines
    const stop = el('g', { stroke: PAINT, 'stroke-width': 6, opacity: '.55' }, svg);
    el('line', { x1: CX, y1: T - 3, x2: R, y2: T - 3 }, stop);
    el('line', { x1: L, y1: B + 3, x2: CX, y2: B + 3 }, stop);
    el('line', { x1: L - 3, y1: T, x2: L - 3, y2: CY }, stop);
    el('line', { x1: R + 3, y1: CY, x2: R + 3, y2: B }, stop);

    // --- zebra crossing on the north arm
    const zebra = el('g', { fill: PAINT, opacity: '.45' }, svg);
    for (let i = 0; i < 6; i++) {
      el('rect', { x: L + 16 + i * 34, y: T - 96, width: 16, height: 72, rx: 1 }, zebra);
    }

    // --- the junction controller, where the broadcast starts
    const ctrl = el('g', { transform: 'translate(' + CTRL.x + ' ' + CTRL.y + ')' }, svg);
    const box = el('g', { filter: 'url(#lift)' }, ctrl);
    el('rect', { x: -20, y: -14, width: 40, height: 28, rx: 6,
                 fill: HOUSING, stroke: PAINT, 'stroke-opacity': '.2' }, box);
    el('circle', { cx: 0, cy: 0, r: 4, fill: INK3 }, box);
    const cl = el('text', { x: 32, y: 6, fill: INK3, 'font-size': 16 }, ctrl);
    cl.textContent = 'Junction controller';

    // --- broadcast link: controller to car, redrawn as the car moves,
    //     with pulses running along it so the direction is visible
    this.n.link = el('g', { opacity: 0 }, svg);
    this.n.linkPath = el('path', {
      fill: 'none', stroke: ACCENT, 'stroke-width': 3, 'stroke-linecap': 'round'
    }, this.n.link);
    this.n.pulses = [0, 1, 2].map(function () {
      return el('circle', { r: 6, fill: ACCENT }, this.n.link);
    }, this);
    el('circle', { cx: CTRL.x, cy: CTRL.y, r: 6, fill: ACCENT }, this.n.link);
    const bl = el('text', { x: CTRL.x + 32, y: CTRL.y + 30, fill: ACCENT, 'font-size': 16 }, this.n.link);
    bl.textContent = 'Broadcasting timing to the car';

    // --- signal heads: a dark housing with three lamps, only one lit
    this.n.heads = {};
    for (const k in HEADS) this.n.heads[k] = head(svg, HEADS[k].x, HEADS[k].y, ['RED', 'AMBER', 'GREEN']);
    // the pedestrian signal: two lamps, beside the crossing
    this.n.ped = head(svg, L - 44, T - 152, ['RED', 'GREEN']);
    // Shown only while a button press is waiting for its turn: the visible
    // end of the ISR -> pedestrian task -> control loop chain.
    this.n.pedAsk = el('text', { x: L - 76, y: T - 147, 'text-anchor': 'end',
                                 fill: INK2, 'font-size': 16, opacity: 0 }, svg);
    this.n.pedAsk.textContent = 'Crossing requested';

    // --- the car, seen from above, nose to the north
    this.n.car = el('g', { filter: 'url(#lift)' }, svg);
    el('rect', { x: -32, y: -54, width: 64, height: 108, rx: 18, fill: CAR }, this.n.car);
    el('path', { d: 'M-24 -26 Q0 -36 24 -26 L20 -8 Q0 -12 -20 -8 Z',
                 fill: BG, opacity: '.85' }, this.n.car);              // windscreen
    el('path', { d: 'M-20 30 Q0 34 20 30 L22 42 Q0 48 -22 42 Z',
                 fill: BG, opacity: '.7' }, this.n.car);               // rear window
    el('rect', { x: -38, y: -24, width: 6, height: 10, rx: 2, fill: CAR }, this.n.car);
    el('rect', { x: 32, y: -24, width: 6, height: 10, rx: 2, fill: CAR }, this.n.car);

    // how far the car is from the line, beside it
    this.n.dist = el('text', { x: CAR_X - 56, 'text-anchor': 'end', fill: INK3, 'font-size': 16 }, svg);

    this.place();
  };

  JunctionView.prototype.place = function () {
    const y = this.car.y;
    this.n.car.setAttribute('transform', 'translate(' + CAR_X + ' ' + y + ')');
    // hidden until the first prediction says where it should be
    this.n.car.setAttribute('opacity', this.hadPred ? 1 : 0);
    const d = this.car.d;
    const show = this.car.state === 'approaching' && !this.car.fresh && d >= 1;
    this.n.dist.textContent = show ? Math.round(d) + ' m' : '';
    this.n.dist.setAttribute('y', y + 6);
  };

  // Metres from the car's nose to the stop line, for the speed advice.
  // Null once it has gone through.
  JunctionView.prototype.distanceM = function () {
    return (this.car.state === 'approaching' && !this.car.fresh) ? this.car.d : null;
  };

  // --- live state -------------------------------------------------------

  JunctionView.prototype.setState = function (s) {
    if (!s) return;

    for (const k in this.n.heads) {
      const lit = (k === s.approach) ? (s.light || 'RED') : 'RED';
      light(this.n.heads[k], COLOUR[lit] ? lit : 'RED');
    }

    light(this.n.ped, s.ped === 'GREEN' ? 'GREEN' : 'RED');
    this.n.pedAsk.setAttribute('opacity', (s.ped_waiting && s.ped !== 'GREEN') ? 1 : 0);

    // Approaches not in the rotation are dimmed. Silent: no label.
    const n = s.n_active || 4;
    const rank = { N: 1, E: 2, S: 3, W: 4 };
    for (const k in this.arms) {
      const active = rank[k] <= n;
      this.arms[k].setAttribute('opacity', active ? '1' : '.45');
      this.n.heads[k].g.setAttribute('opacity', active ? '1' : '.35');
    }

    this.broadcastOn = (s.broadcast !== false);
  };

  // One car leaves per green: it pulls away when South turns green, and the
  // next car waits at the line until South has gone red and green again.
  // (Checking "is it green?" instead of "did it just turn green?" sent the
  // next car off too, because the round trip is shorter than a green.)
  JunctionView.prototype.setPred = function (p) {
    if (!p) return;
    this.linkWanted = (p.src === 'broadcast');
    this.hadPred = true;
    this.green = (p.light === 'GREEN');
    this.eta = (p.eta_green_ms != null && !this.green) ? p.eta_green_ms : null;
    this.etaAt = performance.now();
    // A new car waits just above the dock until the first countdown after
    // the green, then takes its glide distance at once, so the first advice
    // already reads 30 km/h. That distance maps to the bottom of the road.
    if (this.car.fresh && this.eta !== null) {
      this.car.d = this.car.d0 = Math.max(1, GLIDE_MS * this.eta / 1000);
      this.car.fresh = false;
    }
    const turnedGreen = (p.light === 'GREEN' && this.lastLight !== 'GREEN');
    this.lastLight = p.light;
    if (turnedGreen && this.car.state === 'approaching') {
      this.car.state = 'driving';
      this.car.t = 0;
      this.car.y0 = this.car.y;
    }
  };

  // Put the HTML card in its corner of the map, in screen pixels, so it
  // follows the map as the window resizes and never covers a road.
  // The bottom edge of the window, in map units, so a new car can start
  // with only its bonnet showing.
  JunctionView.prototype.setFloor = function () {
    const m = this.svg.getScreenCTM();
    const box = this.svg.getBoundingClientRect();
    if (m && box.height) this.bottom = (box.bottom - m.f) / m.d;
  };

  JunctionView.prototype.anchorCard = function (card) {
    const m = this.svg.getScreenCTM();
    const box = this.svg.getBoundingClientRect();
    if (!m || !box.width) return;
    const x0 = m.a * CARD.x0 + m.e - box.left, y0 = m.d * CARD.y0 + m.f - box.top;
    const x1 = m.a * CARD.x1 + m.e - box.left;
    const w = Math.min(440, x1 - x0);
    card.style.width = Math.round(w) + 'px';
    card.style.left = Math.round(x1 - w) + 'px';
    card.style.top = Math.round(y0) + 'px';
    card.hidden = false;
  };

  // --- animation --------------------------------------------------------

  JunctionView.prototype.frame = function (dt) {
    const car = this.car;

    if (car.state === 'driving') {
      car.t += dt;
      const k = Math.min(1, car.t / 1700);
      car.y = car.y0 + (CAR_GONE - car.y0) * (k * k * (3 - 2 * k));
      if (k >= 1) {
        // the next car, still far back down the road
        car.state = 'approaching';
        car.fresh = true;
        car.d = Infinity;
      }
    } else {
      // Where a driver gliding at 30 km/h would be now. The car only ever
      // moves forward: if the countdown grows, it gets to the line early
      // and waits there, as a real driver would. While South is still green the next car
      // stays where it is, far back, until the countdown to the next green.
      // With no countdown (the car is still learning) it waits stopped at
      // the line: on page load it is simply there; a car that is on its way
      // drives up and stops. It never moves faster than 3x the glide, so a
      // sudden change reads as the car speeding up, not jumping.
      if (!this.green) {
        if (car.fresh && this.eta === null && this.hadPred) {
          car.fresh = false;
          car.d0 = PLAIN_M;
          car.d = car.first ? 0 : PLAIN_M;
        }
        if (!car.fresh) {
          car.first = false;
          const target = this.eta === null ? 0
            : GLIDE_MS * Math.max(0, this.eta - (performance.now() - this.etaAt)) / 1000;
          if (target < car.d) car.d = Math.max(target, car.d - 3 * GLIDE_MS * dt / 1000);
        }
      }
      // from the bottom edge, a quarter of the car showing (the car is 108
      // long, nose at -54), to the line
      const start = this.bottom + 27;
      car.y = car.fresh ? start
            : CAR_WAIT + (start - CAR_WAIT) * Math.min(1, car.d / car.d0);
    }
    this.place();

    // The link fades rather than blinking out, so switching the broadcast
    // off reads as a link dropping and not as a rendering glitch.
    const target = (this.linkWanted && this.broadcastOn !== false) ? 1 : 0;
    if (Math.abs(target - this.linkOpacity) > 0.002) {
      this.linkOpacity += (target - this.linkOpacity) * Math.min(1, dt / 220);
      this.n.link.setAttribute('opacity', this.linkOpacity.toFixed(3));
    }

    // The link follows the car, and three pulses run from the controller
    // to the car once a second, so it reads as the junction sending.
    if (this.linkOpacity > 0.01) {
      const ex = CAR_X + 20, ey = this.car.y - 50;
      this.n.linkPath.setAttribute('d',
        'M' + CTRL.x + ' ' + CTRL.y +
        ' Q' + (CX + 60) + ' ' + (CY - 20) + ' ' + ex + ' ' + ey);
      this.pulseT = (this.pulseT + dt / 1200) % 1;
      const len = this.n.linkPath.getTotalLength();
      this.n.pulses.forEach(function (c, i) {
        const k = (this.pulseT + i / 3) % 1;
        const pt = this.n.linkPath.getPointAtLength(len * k);
        c.setAttribute('cx', pt.x);
        c.setAttribute('cy', pt.y);
        c.setAttribute('opacity', (1 - k * 0.6).toFixed(2));
      }, this);
    }
  };

  global.JunctionView = JunctionView;
})(window);
