/*
 * junction.js -- the hero view: a bird's-eye crossroads that mirrors the
 * physical layout on the desk (N top, E right, S bottom, W left).
 *
 * Built as one inline SVG, created once and then mutated. Nothing is
 * re-created per frame: the render loop only writes attributes on nodes that
 * already exist, which is what keeps it smooth on a laptop driving a
 * projector.
 *
 * Geometry: 1000x1000 user units, junction box 400..600 on both axes, so the
 * four quadrants outside the roads are free for the HUD, the advisory and the
 * learning readout.
 *
 * Ireland drives on the LEFT, so the northbound car (our car board, parked on
 * the southern approach) sits in the western half of the vertical road.
 */

(function (global) {
  'use strict';

  const NS = 'http://www.w3.org/2000/svg';

  // --- geometry ---------------------------------------------------------
  const C = 500;             // junction centre
  const HALF = 100;          // half road width -> roads span 400..600
  const R0 = C - HALF;       // 400, the near edge of the junction box
  const R1 = C + HALF;       // 600

  const STOP_S = R1 + 6;     // southern approach stop line
  const CAR_X = C - 50;      // northbound lane (drive-on-the-left)
  const CAR_WAIT_Y = 686;    // where the car sits at the line
  const CAR_GONE_Y = -140;   // off the top of the map
  const CAR_SPAWN_Y = 1140;  // where the next one appears

  // Light head positions: each sits just outside the carriageway, beside its
  // own stop line, at the four corners of the junction box.
  const HEADS = {
    N: { x: R1 + 26, y: R0 - 148, rot: 0 },
    E: { x: R1 + 26, y: R1 + 26,  rot: 0 },
    S: { x: R0 - 86, y: R1 + 26,  rot: 0 },
    W: { x: R0 - 86, y: R0 - 148, rot: 0 }
  };

  const LAMP_COLOUR = { RED: '#ff3b30', AMBER: '#ffb020', GREEN: '#27d17c' };

  function el(name, attrs, parent) {
    const n = document.createElementNS(NS, name);
    if (attrs) {
      for (const k in attrs) n.setAttribute(k, attrs[k]);
    }
    if (parent) parent.appendChild(n);
    return n;
  }

  function text(parent, x, y, str, attrs) {
    const t = el('text', Object.assign({ x: x, y: y }, attrs || {}), parent);
    t.textContent = str;
    return t;
  }

  // =====================================================================
  //  construction
  // =====================================================================

  function JunctionView(svg) {
    this.svg = svg;
    this.nodes = {};
    this.car = {
      y: CAR_WAIT_Y,
      state: 'waiting',     // waiting | driving | arriving
      t: 0
    };
    this.linkPhase = 0;
    this.pedPhase = 0;
    this.build();
  }

  JunctionView.prototype.build = function () {
    const svg = this.svg;
    svg.textContent = '';

    // ---- defs: glow filters for the lamps -----------------------------
    const defs = el('defs', null, svg);
    ['RED', 'AMBER', 'GREEN', 'CYAN'].forEach(function (name) {
      const f = el('filter', {
        id: 'glow' + name, x: '-120%', y: '-120%', width: '340%', height: '340%'
      }, defs);
      el('feGaussianBlur', { stdDeviation: 9, result: 'b' }, f);
      const m = el('feMerge', null, f);
      el('feMergeNode', { in: 'b' }, m);
      el('feMergeNode', { in: 'b' }, m);
      el('feMergeNode', { in: 'SourceGraphic' }, m);
    });

    // ---- ground --------------------------------------------------------
    el('rect', { x: 0, y: 0, width: 1000, height: 1000, fill: '#0a0d13' }, svg);

    // A few city blocks, purely so the roads read as roads.
    const blocks = el('g', { opacity: '.55' }, svg);
    [[0, 0], [1, 0], [0, 1], [1, 1]].forEach(function (q) {
      const bx = q[0] ? R1 + 18 : 18;
      const by = q[1] ? R1 + 18 : 18;
      el('rect', {
        x: bx, y: by, width: R0 - 36, height: R0 - 36, rx: 10,
        fill: '#0f131b', stroke: '#171d28'
      }, blocks);
    });

    // ---- arms (each a group so it can be greyed when inactive) ---------
    this.arms = {};
    const armDefs = {
      N: { x: R0, y: 0, w: 2 * HALF, h: R0 },
      S: { x: R0, y: R1, w: 2 * HALF, h: 1000 - R1 },
      W: { x: 0, y: R0, w: R0, h: 2 * HALF },
      E: { x: R1, y: R0, w: 1000 - R1, h: 2 * HALF }
    };
    for (const k in armDefs) {
      const d = armDefs[k];
      const g = el('g', { 'data-arm': k }, svg);
      el('rect', Object.assign({ fill: '#16181d' }, d), g);
      this.arms[k] = g;
    }
    // the junction box itself
    el('rect', {
      x: R0, y: R0, width: 2 * HALF, height: 2 * HALF, fill: '#1b1e25'
    }, svg);

    // kerb lines
    const kerb = el('g', {
      stroke: '#272c36', 'stroke-width': 3, fill: 'none'
    }, svg);
    el('path', { d: `M${R0} 0 L${R0} ${R0} L0 ${R0}` }, kerb);
    el('path', { d: `M${R1} 0 L${R1} ${R0} L1000 ${R0}` }, kerb);
    el('path', { d: `M${R0} 1000 L${R0} ${R1} L0 ${R1}` }, kerb);
    el('path', { d: `M${R1} 1000 L${R1} ${R1} L1000 ${R1}` }, kerb);

    // lane centre markings
    const paint = el('g', {
      stroke: '#c9d3e4', 'stroke-width': 4, opacity: '.3',
      'stroke-dasharray': '26 22'
    }, svg);
    el('line', { x1: C, y1: 0, x2: C, y2: R0 - 60 }, paint);
    el('line', { x1: C, y1: R1 + 60, x2: C, y2: 1000 }, paint);
    el('line', { x1: 0, y1: C, x2: R0, y2: C }, paint);
    el('line', { x1: R1, y1: C, x2: 1000, y2: C }, paint);

    // stop lines
    const stops = el('g', { stroke: '#c9d3e4', 'stroke-width': 7, opacity: '.5' }, svg);
    el('line', { x1: C, y1: R0 - 4, x2: R1 - 6, y2: R0 - 4 }, stops);      // N
    el('line', { x1: R0 + 6, y1: R1 + 4, x2: C, y2: R1 + 4 }, stops);      // S
    el('line', { x1: R0 - 4, y1: R0 + 6, x2: R0 - 4, y2: C }, stops);      // W
    el('line', { x1: R1 + 4, y1: C, x2: R1 + 4, y2: R1 - 6 }, stops);      // E

    // ---- zebra crossing on the north arm ------------------------------
    const zebra = el('g', null, svg);
    for (let i = 0; i < 7; i++) {
      el('rect', {
        x: R0 + 10 + i * 26, y: R0 - 128, width: 15, height: 74,
        fill: '#c9d3e4', opacity: '.68', rx: 2
      }, zebra);
    }

    // ---- light heads ---------------------------------------------------
    this.nodes.lamps = {};
    for (const k in HEADS) {
      const h = HEADS[k];
      const g = el('g', { transform: `translate(${h.x} ${h.y})` }, svg);
      el('rect', {
        x: 0, y: 0, width: 60, height: 148, rx: 11,
        fill: '#0c0f15', stroke: '#2a3240', 'stroke-width': 3
      }, g);
      const set = {};
      ['RED', 'AMBER', 'GREEN'].forEach(function (col, i) {
        set[col] = el('circle', {
          cx: 30, cy: 30 + i * 44, r: 17,
          fill: '#1b2028'
        }, g);
      });
      this.nodes.lamps[k] = set;
      text(g, 30, 170, k, {
        fill: '#93a0b8', 'font-size': 26, 'font-weight': 700,
        'text-anchor': 'middle', 'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
      });
    }

    // ---- pedestrian signal beside the zebra ----------------------------
    const pg = el('g', { transform: `translate(${R0 - 86} ${R0 - 128})` }, svg);
    el('rect', {
      x: 0, y: 0, width: 60, height: 74, rx: 9,
      fill: '#0c0f15', stroke: '#2a3240', 'stroke-width': 3
    }, pg);
    this.nodes.pedLamp = el('circle', { cx: 30, cy: 24, r: 15, fill: '#1b2028' }, pg);
    // a walking figure, shown only while the crossing is green
    this.nodes.pedWalk = el('g', { opacity: 0 }, pg);
    el('circle', { cx: 30, cy: 48, r: 5, fill: '#0a0d13' }, this.nodes.pedWalk);
    el('path', {
      d: 'M30 53 L30 62 M30 56 L24 60 M30 56 L36 59 M30 62 L25 70 M30 62 L36 69',
      stroke: '#0a0d13', 'stroke-width': 3.2, fill: 'none', 'stroke-linecap': 'round'
    }, this.nodes.pedWalk);
    text(pg, 30, 96, 'PED', {
      fill: '#5d6a80', 'font-size': 18, 'text-anchor': 'middle',
      'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
    });

    // ---- the ESP-NOW signal link (junction -> car) ---------------------
    // Drawn before the car so the car sits on top of it.
    this.nodes.link = el('g', { opacity: 0 }, svg);
    const linkPath = `M${R1 - 30} ${R1 - 10} Q${R1 + 20} ${CAR_WAIT_Y - 90} ${CAR_X + 34} ${CAR_WAIT_Y - 26}`;
    this.nodes.linkLine = el('path', {
      d: linkPath, fill: 'none', stroke: '#27c4f5', 'stroke-width': 4,
      'stroke-dasharray': '14 12', opacity: '.75', filter: 'url(#glowCYAN)'
    }, this.nodes.link);
    this.nodes.linkDots = [];
    for (let i = 0; i < 3; i++) {
      const dot = el('circle', { r: 7, fill: '#27c4f5', filter: 'url(#glowCYAN)' },
                     this.nodes.link);
      this.nodes.linkDots.push(dot);
    }

    // ---- the car -------------------------------------------------------
    this.nodes.carG = el('g', null, svg);
    const body = el('g', null, this.nodes.carG);
    el('rect', { x: -26, y: -46, width: 52, height: 92, rx: 13,
                 fill: '#2b6cf6', stroke: '#8fb6ff', 'stroke-width': 2.5 }, body);
    el('rect', { x: -19, y: -34, width: 38, height: 26, rx: 6, fill: '#0e1626', opacity: '.85' }, body);
    el('rect', { x: -19, y: 8, width: 38, height: 22, rx: 6, fill: '#0e1626', opacity: '.6' }, body);
    el('rect', { x: -21, y: -48, width: 10, height: 5, rx: 2, fill: '#fff6d8' }, body);
    el('rect', { x: 11, y: -48, width: 10, height: 5, rx: 2, fill: '#fff6d8' }, body);
    // "OUR CAR" tag so nobody has to ask which vehicle is the board
    text(this.nodes.carG, 0, 70, 'OUR CAR', {
      fill: '#8fb6ff', 'font-size': 17, 'font-weight': 700, 'text-anchor': 'middle',
      'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace", 'letter-spacing': '1'
    });

    // ---- HUD: the countdown bubble (SE quadrant) -----------------------
    this.buildHud(svg);

    // ---- GLOSA advisory (SW quadrant, under the car) -------------------
    this.buildAdvisory(svg);

    // ---- learning + sensors (NW quadrant) ------------------------------
    this.buildLearning(svg);

    // ---- mode / approach notices ---------------------------------------
    this.nodes.rushTag = el('g', { opacity: 0 }, svg);
    el('rect', { x: C - 92, y: 20, width: 184, height: 42, rx: 9,
                 fill: 'rgba(255,176,32,.14)', stroke: '#ffb020', 'stroke-width': 2 },
       this.nodes.rushTag);
    text(this.nodes.rushTag, C, 49, 'RUSH MODE', {
      fill: '#ffb020', 'font-size': 24, 'font-weight': 700,
      'text-anchor': 'middle', 'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace", 'letter-spacing': '2'
    });

    this.nodes.stoppedTag = el('g', { opacity: 0 }, svg);
    el('rect', { x: C - 150, y: C - 34, width: 300, height: 68, rx: 11,
                 fill: 'rgba(255,59,48,.16)', stroke: '#ff3b30', 'stroke-width': 3 },
       this.nodes.stoppedTag);
    text(this.nodes.stoppedTag, C, C + 14, 'STOPPED', {
      fill: '#ff8e86', 'font-size': 38, 'font-weight': 700,
      'text-anchor': 'middle', 'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace", 'letter-spacing': '3'
    });
  };

  // --- HUD ---------------------------------------------------------------

  JunctionView.prototype.buildHud = function (svg) {
    const g = el('g', { transform: `translate(${R1 + 40} ${R1 + 70})` }, svg);
    el('rect', {
      x: 0, y: 0, width: 318, height: 250, rx: 16,
      fill: 'rgba(12,16,24,.9)', stroke: '#2a3344', 'stroke-width': 2.5
    }, g);

    text(g, 20, 34, 'TIME TO SOUTH GREEN', {
      fill: '#5d6a80', 'font-size': 16, 'letter-spacing': '1.6',
      'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
    });

    this.nodes.eta = text(g, 20, 118, '--', {
      fill: '#e8edf7', 'font-size': 92, 'font-weight': 700,
      'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
    });
    this.nodes.etaUnit = text(g, 206, 118, 's', {
      fill: '#5d6a80', 'font-size': 34, 'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
    });

    // confidence ring
    const ringG = el('g', { transform: 'translate(252 92)' }, g);
    el('circle', { r: 42, fill: 'none', stroke: '#1d2432', 'stroke-width': 11 }, ringG);
    this.nodes.confRing = el('circle', {
      r: 42, fill: 'none', stroke: '#27d17c', 'stroke-width': 11,
      'stroke-linecap': 'round', transform: 'rotate(-90)',
      'stroke-dasharray': 2 * Math.PI * 42, 'stroke-dashoffset': 2 * Math.PI * 42
    }, ringG);
    this.nodes.confTxt = text(ringG, 0, 8, '0%', {
      fill: '#93a0b8', 'font-size': 23, 'text-anchor': 'middle',
      'font-weight': 700, 'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
    });

    // source badge: the key demo indicator
    this.nodes.badge = el('g', { transform: 'translate(20 150)' }, g);
    this.nodes.badgeBox = el('rect', {
      x: 0, y: 0, width: 200, height: 46, rx: 9,
      fill: 'rgba(39,196,245,.16)', stroke: '#27c4f5', 'stroke-width': 2.5
    }, this.nodes.badge);
    this.nodes.badgeTxt = text(this.nodes.badge, 100, 32, 'LEARNED', {
      fill: '#27c4f5', 'font-size': 25, 'font-weight': 700,
      'text-anchor': 'middle', 'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace", 'letter-spacing': '2'
    });

    this.nodes.lightTxt = text(g, 20, 228, 'light --', {
      fill: '#5d6a80', 'font-size': 19, 'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
    });
  };

  // --- GLOSA advisory ----------------------------------------------------

  JunctionView.prototype.buildAdvisory = function (svg) {
    const g = el('g', { transform: `translate(24 ${R1 + 70})` }, svg);
    el('rect', {
      x: 0, y: 0, width: 330, height: 150, rx: 14,
      fill: 'rgba(12,16,24,.86)', stroke: '#2a3344', 'stroke-width': 2
    }, g);
    text(g, 18, 32, 'SPEED ADVISORY', {
      fill: '#5d6a80', 'font-size': 15, 'letter-spacing': '1.6',
      'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
    });
    this.nodes.advice = text(g, 18, 78, 'waiting for a prediction', {
      fill: '#e8edf7', 'font-size': 26, 'font-weight': 700,
      'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
    });
    this.nodes.adviceSub = text(g, 18, 108, '', {
      fill: '#27d17c', 'font-size': 22, 'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
    });
    // The assumption is labelled, because an advisory speed means nothing
    // without the distance it was computed from.
    text(g, 18, 136, 'assumes 150 m to the stop line', {
      fill: '#5d6a80', 'font-size': 14, 'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
    });
  };

  // --- learning + sensors ------------------------------------------------

  JunctionView.prototype.buildLearning = function (svg) {
    const g = el('g', { transform: 'translate(24 26)' }, svg);
    el('rect', {
      x: 0, y: 0, width: 330, height: 196, rx: 14,
      fill: 'rgba(12,16,24,.86)', stroke: '#2a3344', 'stroke-width': 2
    }, g);
    text(g, 18, 32, 'LEARNING', {
      fill: '#5d6a80', 'font-size': 15, 'letter-spacing': '1.6',
      'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
    });

    this.nodes.cycles = text(g, 18, 72, 'cycles 0', {
      fill: '#e8edf7', 'font-size': 27, 'font-weight': 700, 'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
    });
    this.nodes.cycleLen = text(g, 18, 102, 'cycle --', {
      fill: '#93a0b8', 'font-size': 21, 'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
    });

    // three pips showing progress to a usable model (2 cycles) and a
    // confident one (3+)
    this.nodes.pips = [];
    for (let i = 0; i < 3; i++) {
      this.nodes.pips.push(el('circle', {
        cx: 210 + i * 32, cy: 64, r: 11, fill: '#1d2432',
        stroke: '#2a3344', 'stroke-width': 2
      }, g));
    }

    // LDR bars
    text(g, 18, 138, 'LDR', {
      fill: '#5d6a80', 'font-size': 14, 'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
    });
    this.nodes.ldr = [];
    const self = this;
    [0, 1].forEach(function (i) {
      const y = 126 + i * 30;
      el('rect', { x: 62, y: y, width: 190, height: 18, rx: 4, fill: '#131822' }, g);
      const bar = el('rect', {
        x: 62, y: y, width: 0, height: 18, rx: 4,
        fill: i === 0 ? '#ff3b30' : '#27d17c', opacity: '.85'
      }, g);
      const thr = el('line', {
        x1: 62, y1: y - 3, x2: 62, y2: y + 21,
        stroke: '#c9d3e4', 'stroke-width': 2.5, opacity: '.8'
      }, g);
      const val = text(g, 258, y + 14, '0', {
        fill: '#93a0b8', 'font-size': 15, 'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
      });
      text(g, 18, y + 14, i === 0 ? 'red' : 'grn', {
        fill: '#5d6a80', 'font-size': 14, 'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
      });
      self.nodes.ldr.push({ bar: bar, thr: thr, val: val, y: y });
    });
  };

  // =====================================================================
  //  update from live state
  // =====================================================================

  JunctionView.prototype.setState = function (s) {
    if (!s) return;
    const self = this;

    // lamps
    ['N', 'E', 'S', 'W'].forEach(function (k) {
      const lit = (k === s.approach) ? s.light : 'RED';
      const set = self.nodes.lamps[k];
      ['RED', 'AMBER', 'GREEN'].forEach(function (col) {
        const on = (col === lit);
        set[col].setAttribute('fill', on ? LAMP_COLOUR[col] : '#1b2028');
        if (on) set[col].setAttribute('filter', 'url(#glow' + col + ')');
        else set[col].removeAttribute('filter');
      });
    });

    // inactive arms greyed out: 2 = N,E   3 = N,E,S   4 = all
    const n = s.n_active || 4;
    const activeFor = { N: 1, E: 2, S: 3, W: 4 };
    ['N', 'E', 'S', 'W'].forEach(function (k) {
      const active = activeFor[k] <= n;
      self.arms[k].setAttribute('opacity', active ? '1' : '.26');
      self.nodes.lamps[k].RED.parentNode.setAttribute('opacity', active ? '1' : '.3');
    });

    // pedestrian
    const pedGreen = (s.ped === 'GREEN');
    this.nodes.pedLamp.setAttribute('fill', pedGreen ? LAMP_COLOUR.GREEN : LAMP_COLOUR.RED);
    this.nodes.pedLamp.setAttribute('filter', 'url(#glow' + (pedGreen ? 'GREEN' : 'RED') + ')');
    this.nodes.pedWalk.setAttribute('opacity', pedGreen ? 1 : 0);

    this.nodes.rushTag.setAttribute('opacity', s.mode === 'rush' ? 1 : 0);
    this.nodes.stoppedTag.setAttribute('opacity', s.running === false ? 1 : 0);
    this.broadcastOn = (s.broadcast !== false);
  };

  JunctionView.prototype.setPred = function (p) {
    if (!p) return;

    const eta = (p.eta_green_ms === null || p.eta_green_ms === undefined)
      ? null : p.eta_green_ms;

    // countdown
    if (eta === null) {
      this.nodes.eta.textContent = '--';
      this.nodes.eta.setAttribute('fill', '#5d6a80');
      this.nodes.etaUnit.setAttribute('opacity', 0);
    } else {
      const secs = eta / 1000;
      this.nodes.eta.textContent = secs >= 10 ? secs.toFixed(0) : secs.toFixed(1);
      this.nodes.eta.setAttribute('fill',
        p.light === 'GREEN' ? '#27d17c' : (eta <= 3000 ? '#ffb020' : '#e8edf7'));
      this.nodes.etaUnit.setAttribute('opacity', 1);
    }

    // confidence ring
    const conf = Math.max(0, Math.min(1, p.conf || 0));
    const circ = 2 * Math.PI * 42;
    this.nodes.confRing.setAttribute('stroke-dashoffset', circ * (1 - conf));
    this.nodes.confRing.setAttribute('stroke',
      conf >= 0.6 ? '#27d17c' : (conf > 0 ? '#ffb020' : '#2a3344'));
    this.nodes.confTxt.textContent = Math.round(conf * 100) + '%';

    // source badge -- the key demo indicator
    const connected = (p.src === 'broadcast');
    this.nodes.badgeTxt.textContent = connected ? 'CONNECTED' : 'LEARNED';
    this.nodes.badgeTxt.setAttribute('fill', connected ? '#27c4f5' : '#9b7bff');
    this.nodes.badgeBox.setAttribute('stroke', connected ? '#27c4f5' : '#9b7bff');
    this.nodes.badgeBox.setAttribute('fill',
      connected ? 'rgba(39,196,245,.16)' : 'rgba(155,123,255,.16)');
    this.linkWanted = connected;

    this.nodes.lightTxt.textContent = 'light ' + (p.light || '--');

    // learning progress
    this.nodes.cycles.textContent = 'cycles ' + (p.cycles || 0);
    this.nodes.cycleLen.textContent = p.cycle_ms
      ? 'cycle ' + (p.cycle_ms / 1000).toFixed(1) + ' s'
      : 'cycle --';
    for (let i = 0; i < 3; i++) {
      const done = (p.cycles || 0) > i;
      this.nodes.pips[i].setAttribute('fill', done ? '#27d17c' : '#1d2432');
      this.nodes.pips[i].setAttribute('stroke', done ? '#27d17c' : '#2a3344');
    }

    // LDR bars, scaled to the 12-bit ADC range
    const raw = p.raw || [0, 0];
    for (let i = 0; i < 2; i++) {
      const frac = Math.max(0, Math.min(1, (raw[i] || 0) / 4095));
      this.nodes.ldr[i].bar.setAttribute('width', 190 * frac);
      this.nodes.ldr[i].val.textContent = raw[i] || 0;
    }

    // GLOSA advisory
    this.setAdvice(eta, p.light, p.conf || 0);

    // the car drives off on green
    if (p.light === 'GREEN' && this.car.state === 'waiting') {
      this.car.state = 'driving';
      this.car.t = 0;
    }
  };

  /*
   * Threshold markers on the LDR bars. The device does not transmit its
   * self-calibrated threshold, so this draws the midpoint of the range each
   * channel has actually been seen to cover -- which is the same rule the
   * firmware uses, computed from the same data the dashboard has.
   */
  JunctionView.prototype.noteLdrRange = function (raw) {
    if (!raw) return;
    this._ldrSeen = this._ldrSeen || [null, null];
    for (let i = 0; i < 2; i++) {
      const v = raw[i];
      if (typeof v !== 'number') continue;
      const s = this._ldrSeen[i] || { lo: v, hi: v };
      s.lo = Math.min(s.lo, v);
      s.hi = Math.max(s.hi, v);
      this._ldrSeen[i] = s;
      if (s.hi - s.lo > 200) {
        const mid = (s.lo + s.hi) / 2;
        const x = 62 + 190 * Math.max(0, Math.min(1, mid / 4095));
        this.nodes.ldr[i].thr.setAttribute('x1', x);
        this.nodes.ldr[i].thr.setAttribute('x2', x);
      }
    }
  };

  /*
   * The speed advisory: arrive as it turns green.
   *
   * v = distance / time, over an assumed 150 m to the stop line. The
   * assumption is printed on screen, because an advisory speed without the
   * distance behind it is meaningless -- and because a real GLOSA unit gets
   * that distance from GPS and a map, which is exactly the part we are
   * standing in for.
   */
  JunctionView.prototype.setAdvice = function (eta, light, conf) {
    const DIST_M = 150;

    if (light === 'GREEN') {
      this.nodes.advice.textContent = 'Green now';
      this.nodes.advice.setAttribute('fill', '#27d17c');
      this.nodes.adviceSub.textContent = 'go';
      return;
    }
    if (eta === null || conf <= 0) {
      this.nodes.advice.textContent = 'No prediction yet';
      this.nodes.advice.setAttribute('fill', '#5d6a80');
      this.nodes.adviceSub.textContent = 'still learning the junction';
      return;
    }
    if (eta < 1500) {
      this.nodes.advice.textContent = 'Green imminent';
      this.nodes.advice.setAttribute('fill', '#ffb020');
      this.nodes.adviceSub.textContent = 'hold your speed';
      return;
    }

    const kmh = (DIST_M / (eta / 1000)) * 3.6;
    const LIMIT_KMH = 50;     // urban limit; above this there is no advice to give
    const MIN_KMH = 20;       // below this, coasting is not a realistic option

    if (kmh > LIMIT_KMH) {
      // Arriving on green would mean breaking the limit, so the honest
      // advice is that this one is not catchable.
      this.nodes.advice.textContent = 'Cannot make it';
      this.nodes.advice.setAttribute('fill', '#93a0b8');
      this.nodes.adviceSub.textContent = 'ease off for the next green';
    } else if (kmh < MIN_KMH) {
      // The maths says 14 km/h, which is not advice anyone can act on. A red
      // this long means you are stopping, and saying so is more useful than
      // a number that looks precise and is useless.
      this.nodes.advice.textContent = 'Expect to stop';
      this.nodes.advice.setAttribute('fill', '#93a0b8');
      this.nodes.adviceSub.textContent = 'green in ' + (eta / 1000).toFixed(0) + ' s';
    } else {
      this.nodes.advice.textContent = 'Arrive on green';
      this.nodes.advice.setAttribute('fill', '#e8edf7');
      this.nodes.adviceSub.textContent = 'ease to ' + Math.round(kmh) + ' km/h';
    }
  };

  // =====================================================================
  //  animation
  // =====================================================================

  JunctionView.prototype.frame = function (dt) {
    const car = this.car;

    // --- car motion ----------------------------------------------------
    if (car.state === 'driving') {
      car.t += dt;
      // ease-in: pulls away from the line rather than teleporting
      const k = Math.min(1, car.t / 1700);
      car.y = CAR_WAIT_Y + (CAR_GONE_Y - CAR_WAIT_Y) * (k * k * (3 - 2 * k));
      if (k >= 1) { car.state = 'arriving'; car.t = 0; car.y = CAR_SPAWN_Y; }
    } else if (car.state === 'arriving') {
      car.t += dt;
      const k = Math.min(1, car.t / 1400);
      // ease-out: rolls up and stops at the line
      car.y = CAR_SPAWN_Y + (CAR_WAIT_Y - CAR_SPAWN_Y) * (1 - (1 - k) * (1 - k));
      if (k >= 1) { car.state = 'waiting'; car.y = CAR_WAIT_Y; }
    }
    this.nodes.carG.setAttribute('transform', `translate(${CAR_X} ${car.y})`);

    // --- the signal link ------------------------------------------------
    const want = this.linkWanted && this.broadcastOn !== false;
    const cur = parseFloat(this.nodes.link.getAttribute('opacity')) || 0;
    // Fades rather than blinks out, so the moment the broadcast stops reads
    // as a link dropping rather than a rendering glitch.
    const target = want ? 1 : 0;
    const next = cur + (target - cur) * Math.min(1, dt / 160);
    this.nodes.link.setAttribute('opacity', next.toFixed(3));

    if (next > 0.02) {
      this.linkPhase = (this.linkPhase + dt * 0.06) % 26;
      this.nodes.linkLine.setAttribute('stroke-dashoffset', -this.linkPhase);

      const path = this.nodes.linkLine;
      const len = path.getTotalLength();
      for (let i = 0; i < this.nodes.linkDots.length; i++) {
        const frac = ((this.linkPhase / 26) + i / this.nodes.linkDots.length) % 1;
        const pt = path.getPointAtLength(len * frac);
        this.nodes.linkDots[i].setAttribute('cx', pt.x);
        this.nodes.linkDots[i].setAttribute('cy', pt.y);
      }
    }

    // --- the walking figure paces while the crossing is green -----------
    if (parseFloat(this.nodes.pedWalk.getAttribute('opacity')) > 0) {
      this.pedPhase += dt * 0.006;
      const sway = Math.sin(this.pedPhase) * 3;
      this.nodes.pedWalk.setAttribute('transform', `translate(${sway} 0)`);
    }
  };

  global.JunctionView = JunctionView;
})(window);
