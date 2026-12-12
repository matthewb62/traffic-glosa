/*
 * history.js -- the History tab, read from /api/history.
 *
 * Laid out like Engineering's Timing card. Four figures on top answer the
 * four questions (countdown error, missed deadlines, connection drops, the
 * car's confidence); the evidence behind each sits in its (i) pop-up.
 * Under them one main chart, countdown accuracy, and a timeline of
 * everything else on the same time axis: each board's link, broadcast,
 * stress test, missed deadlines and the car's confidence. One crosshair
 * runs through both.
 *
 * Hand-rolled SVG like charts.js: no library, the room may be offline.
 * Every label goes in with textContent, never innerHTML.
 */

(function (global) {
  'use strict';

  const NS = 'http://www.w3.org/2000/svg';
  // Colours come from the CSS tokens, so the stylesheet is the only palette.
  const css = getComputedStyle(document.documentElement);
  const tok = function (name) { return css.getPropertyValue(name).trim(); };
  const C = {
    accent: tok('--accent'), grid: tok('--line'), ink2: tok('--ink-2'), ink3: tok('--ink-3'),
    surface: tok('--surface'),
    // Link states. Blue rather than green for "online": green next to
    // amber is too close for red-green colour blindness.
    online: tok('--accent'), wifi: tok('--amber'), offline: tok('--red'), not_set_up: tok('--ink-3')
  };
  const LINK_NAMES = {
    online: 'online', wifi: 'WiFi only, no broker', offline: 'offline',
    not_set_up: 'WiFi not set up', no_data: 'no data'
  };
  const ALL_MIN = 60 * 24 * 365;
  const RANGES = { start: ALL_MIN, '15m': 15, '1h': 60, '6h': 360, all: ALL_MIN };
  const RUN_GAP_S = 300;               // a quiet gap this long ends a run
  const REFRESH_MS = 5000;
  const DEADLINE_US = 11000;           // the control loop's deadline
  const PAD_L = 84, PAD_R = 16;        // plot inset, the same in every row

  const $ = function (id) { return document.getElementById(id); };

  function el(name, attrs, parent) {
    const n = document.createElementNS(NS, name);
    for (const k in attrs) n.setAttribute(k, attrs[k]);
    if (parent) parent.appendChild(n);
    return n;
  }

  function text(parent, x, y, str, attrs) {
    const t = el('text', Object.assign({ x: x, y: y, fill: C.ink3, 'font-size': 12 }, attrs || {}), parent);
    t.textContent = str;
    return t;
  }

  function clock(ts, withDay) {
    const d = new Date(ts * 1000);
    const hm = String(d.getHours()).padStart(2, '0') + ':' + String(d.getMinutes()).padStart(2, '0');
    if (!withDay) return hm;
    return d.getDate() + ' ' + d.toLocaleString('en', { month: 'short' }) + ' ' + hm;
  }

  // error_ms > 0: the car expected green later than it came, i.e. green
  // came EARLY. Said in words, never as a sign.
  function earlyLate(ms) {
    const s = Math.abs(ms) / 1000;
    if (s < 0.05) return 'on time';
    return s.toFixed(1) + ' s ' + (ms > 0 ? 'early' : 'late');
  }

  function duration(sec) {
    if (sec < 90) return Math.round(sec) + ' s';
    if (sec < 5400) return Math.round(sec / 60) + ' min';
    return (sec / 3600).toFixed(1) + ' h';
  }

  // ------------------------------------------------------------ state ---

  const st = {
    source: 'real',
    range: 'start',
    data: null,            // last /api/history response
    t0: 0, t1: 1,          // shared x domain (unix seconds)
    timer: null,
    active: false,
    hoverTs: null
  };

  // Every row's SVG is drawn at its real pixel size (viewBox = size), so
  // text never stretches.
  function sizeOf(svg) {
    const r = svg.getBoundingClientRect();
    return { w: Math.max(200, Math.round(r.width)), h: Math.round(r.height) };
  }

  function xOf(ts, w) {
    return PAD_L + (w - PAD_L - PAD_R) * (ts - st.t0) / Math.max(1, st.t1 - st.t0);
  }

  function tsOf(x, w) {
    return st.t0 + (x - PAD_L) / Math.max(1, w - PAD_L - PAD_R) * (st.t1 - st.t0);
  }

  function prep(svg) {
    const s = sizeOf(svg);
    svg.setAttribute('viewBox', '0 0 ' + s.w + ' ' + s.h);
    svg.textContent = '';
    return s;
  }

  // Hairline grid at the time ticks, so every row reads against the axis.
  function timeGrid(svg, w, top, bottom) {
    const g = el('g', { stroke: C.grid, 'stroke-width': 1 }, svg);
    for (const t of ticks()) {
      const x = Math.round(xOf(t, w)) + 0.5;
      el('line', { x1: x, x2: x, y1: top, y2: bottom }, g);
    }
  }

  function empty(svg, s, msg) {
    text(svg, PAD_L + (s.w - PAD_L - PAD_R) / 2, s.h / 2 + 4, msg, { 'text-anchor': 'middle' });
  }

  // Nice tick spacing for the shared axis.
  function ticks() {
    const span = st.t1 - st.t0;
    const steps = [60, 120, 300, 600, 900, 1800, 3600, 7200, 10800, 21600, 43200, 86400];
    let step = steps[steps.length - 1];
    for (const s of steps) { if (span / s <= 7) { step = s; break; } }
    const off = new Date().getTimezoneOffset() * 60;   // ticks on local hours
    const out = [];
    for (let t = Math.ceil((st.t0 - off) / step) * step + off; t <= st.t1; t += step) out.push(t);
    return out;
  }

  // ------------------------------------------------------ the figures ---
  //
  // Each returns { value, unit, bad, info }: the figure, and the lines for
  // its (i) pop-up, the first being the plain question it answers.

  function figCountdown(pts) {
    const q = 'How close was the car’s countdown to the real green?';
    if (!pts.length) return { value: '–', info: [q, 'No South greens recorded yet.'] };
    const avg = function (list) {
      let sum = 0;
      for (const p of list) sum += Math.abs(p.error_ms);
      return sum / list.length / 1000;
    };
    const learned = pts.filter(function (p) { return p.src === 'learned'; });
    const told = pts.filter(function (p) { return p.src !== 'learned'; });
    const lines = [q, 'Average over ' + pts.length + (pts.length === 1 ? ' South green.' : ' South greens.')];
    if (learned.length) lines.push('Car’s own guess: ' + avg(learned).toFixed(1) + ' s off (' + learned.length + ').');
    if (told.length) lines.push('Told by the junction: ' + avg(told).toFixed(1) + ' s off (' + told.length + ').');
    return { value: avg(pts).toFixed(1), unit: 's', info: lines };
  }

  function figDeadlines(rows) {
    const q = 'Did the traffic lights ever run late?';
    const all = rows.junction.concat(rows.car);
    const how = 'A deadline is missed when the 10 ms control loop takes longer than ' + DEADLINE_US / 1000 + ' ms.';
    if (!all.length) return { value: '–', info: [q, how, 'No timing stats recorded yet.'] };
    let n = 0, worst = 0, loadMin = 0;
    for (const r of all) { n += r.misses; worst = Math.max(worst, r.max_period_us); }
    for (const r of rows.junction) if (r.load) loadMin++;
    const lines = [q, how, 'Slowest loop: ' + (worst / 1000).toFixed(2) + ' ms.'];
    if (loadMin) lines.push('Includes ' + loadMin + ' min with the stress test on.');
    return { value: String(n), bad: n > 0, info: lines };
  }

  // A drop is the board itself reporting it lost the link (offline or WiFi
  // only), counted from its last moment online to its next. A gap with no
  // data is not one on its own: that is usually the laptop not listening.
  function outages(list) {
    const out = [];
    let lastUp = null, down = false;
    for (const sp of list) {
      if (sp.state === 'online') {
        if (down && lastUp !== null) out.push(sp.start - lastUp);
        lastUp = sp.end;
        down = false;
      } else if (sp.state === 'offline' || sp.state === 'wifi') {
        down = true;
      }
    }
    if (down && lastUp !== null) out.push(st.t1 - lastUp);    // still down
    return out;
  }

  function figOnline(spans) {
    const q = 'Did the boards stay connected?';
    const how = 'A drop is a board reporting it lost WiFi or the broker.';
    const devs = ['junction', 'car'].filter(function (d) { return spans[d].length; });
    if (!devs.length) return { value: '–', info: [q, how, 'No heartbeats recorded yet.'] };
    if (devs.every(function (d) {
      return spans[d].every(function (sp) { return sp.state === 'not_set_up' || sp.state === 'no_data'; });
    })) {
      return { value: '–', info: [q, 'WiFi is not set up on the boards: set the SSID in menuconfig.'] };
    }
    let drops = 0, longest = 0;
    const per = [];
    for (const d of devs) {
      const o = outages(spans[d]);
      drops += o.length;
      for (const x of o) longest = Math.max(longest, x);
      per.push(d + ': ' + o.length);
    }
    const lines = [q, how];
    if (!drops) lines.push('Junction and car stayed connected.');
    else lines.push(per.join(', ') + '. Longest offline: ' + duration(longest) + '.');
    return { value: String(drops), bad: drops > 0, info: lines };
  }

  function figLearning(pts) {
    const q = 'How sure is the car of its countdown right now?';
    if (!pts.length) return { value: '–', info: [q, 'No car predictions recorded yet.'] };
    const last = pts[pts.length - 1];
    const cycle = last.cycle_ms > 0 ? (last.cycle_ms / 1000).toFixed(1) + ' s cycle' : null;
    const seen = typeof last.cycles === 'number'
      ? last.cycles + (last.cycles === 1 ? ' cycle' : ' cycles') : null;
    if (last.src === 'broadcast') {
      return {
        value: 'Told',
        info: [q, 'The junction is broadcasting, so the car is told the answer instead of guessing.',
          cycle ? 'Its own guess so far: a ' + cycle + '.' : 'It has not learned the cycle yet.']
      };
    }
    return {
      value: String(Math.round((last.conf || 0) * 100)), unit: '%',
      info: [q, cycle ? 'It learned a ' + cycle + (seen ? ' from ' + seen : '') + ' by watching the light.'
        : 'Still learning the cycle by watching the light.']
    };
  }

  function setFig(id, f) {
    const k = $('f' + id);
    k.textContent = f.value;
    k.classList.toggle('bad', !!f.bad);
    if (f.unit) {
      const u = document.createElement('small');
      u.textContent = f.unit;
      k.appendChild(u);
    }
    const pop = $('i' + id);
    pop.textContent = '';
    f.info.forEach(function (line, i) {
      const n = document.createElement(i === 0 ? 'b' : 'span');
      n.textContent = line;
      pop.appendChild(n);
      pop.appendChild(document.createElement('br'));
    });
    pop.lastChild && pop.removeChild(pop.lastChild);
  }

  // ------------------------------------------------- chart: countdown ---

  function drawCountdown(svg, s, pts) {
    const top = 8, bot = s.h - 8;
    timeGrid(svg, s.w, top, bot);
    if (!pts.length) return empty(svg, s, 'No South greens recorded yet');

    // Symmetric range around "on time", at least 2 s each way so a perfect
    // run still looks perfect rather than zoomed into noise.
    let m = 2000;
    for (const p of pts) m = Math.max(m, Math.abs(p.error_ms));
    m = Math.ceil(m / 1000) * 1000;
    const yOf = function (v) { return top + (bot - top) * (1 - (v + m) / (2 * m)); };
    st.predY = yOf;

    text(svg, PAD_L - 12, yOf(m) + 8, (m / 1000) + ' s early', { 'text-anchor': 'end' });
    text(svg, PAD_L - 12, yOf(-m), (m / 1000) + ' s late', { 'text-anchor': 'end' });
    text(svg, PAD_L - 12, yOf(0) + 4, 'on time', { 'text-anchor': 'end', fill: C.ink2 });
    el('line', {
      x1: PAD_L, x2: s.w - PAD_R, y1: yOf(0), y2: yOf(0),
      stroke: C.ink3, 'stroke-width': 1, 'stroke-dasharray': '4 4'
    }, svg);

    for (const p of pts) {
      el('circle', {
        cx: xOf(p.ts, s.w), cy: yOf(p.error_ms), r: 5,
        fill: p.src === 'learned' ? C.accent : C.ink2,
        stroke: C.surface, 'stroke-width': 2
      }, svg);
    }
  }

  // --------------------------------------------------- chart: timeline ---

  // Merge timestamped pieces into spans, breaking where the gap is long.
  function spansOf(items, startOf, endOf, gap) {
    const out = [];
    for (const it of items) {
      const a = startOf(it), b = endOf(it);
      const last = out[out.length - 1];
      if (last && a - last.end <= gap) last.end = Math.max(last.end, b);
      else out.push({ start: a, end: b });
    }
    return out;
  }

  function bar(svg, s, a, b, y, h, fill, opacity) {
    a = Math.max(st.t0, a); b = Math.min(st.t1, b);
    if (b <= a) return;
    const x0 = xOf(a, s.w), x1 = xOf(b, s.w);
    el('rect', {
      x: x0, y: y, width: Math.max(2, x1 - x0 - 2), height: h, rx: 3,
      fill: fill, opacity: opacity === undefined ? 1 : opacity
    }, svg);
  }

  const LANE_H = 14, LANE_GAP = 12, CONF_H = 32;

  function drawLanes(svg, s, links, learn, miss) {
    const lanes = ['Junction', 'Car', 'Broadcast', 'Stress test', 'Missed', 'Car sure'];
    const ys = [];
    let y = 4;
    for (let i = 0; i < lanes.length; i++) { ys.push(y); y += (i === 5 ? CONF_H : LANE_H) + LANE_GAP; }
    timeGrid(svg, s.w, 0, s.h);

    lanes.forEach(function (name, i) {
      const h = i === 5 ? CONF_H : LANE_H;
      text(svg, PAD_L - 12, ys[i] + h / 2 + 4, name, { 'text-anchor': 'end' });
      if (i < 5) {
        el('rect', {
          x: PAD_L, y: ys[i], width: s.w - PAD_L - PAD_R, height: h, rx: 4,
          fill: 'none', stroke: C.grid
        }, svg);
      } else {
        el('line', { x1: PAD_L, x2: s.w - PAD_R, y1: ys[i] + h + 0.5, y2: ys[i] + h + 0.5, stroke: C.grid }, svg);
      }
    });

    // each board's link
    ['junction', 'car'].forEach(function (dev, i) {
      for (const sp of links[dev]) {
        if (sp.state === 'no_data') continue;
        bar(svg, s, sp.start, sp.end, ys[i], LANE_H, C[sp.state] || C.ink3);
      }
    });

    // broadcast: while the car was being told the answer
    const told = learn.filter(function (p) { return p.src === 'broadcast'; });
    for (const sp of spansOf(told, function (p) { return p.ts; }, function (p) { return p.ts + 1; }, 30)) {
      bar(svg, s, sp.start, sp.end, ys[2], LANE_H, C.accent);
    }

    // stress test: minutes with the load task on
    const loaded = miss.junction.filter(function (r) { return r.load; });
    for (const sp of spansOf(loaded, function (r) { return r.ts; }, function (r) { return r.ts + 60; }, 1)) {
      bar(svg, s, sp.start, sp.end, ys[3], LANE_H, C.ink2, 0.55);
    }

    // missed deadlines: any minute where either board ran late
    for (const r of miss.junction.concat(miss.car)) {
      if (r.misses) bar(svg, s, r.ts, r.ts + 60, ys[4], LANE_H, C.offline);
    }

    // the car's confidence: grey while told, blue for its own guess. A gap
    // over 30 s breaks the line rather than inventing values.
    const top = ys[5], bot = ys[5] + CONF_H;
    const yOf = function (v) { return bot - (bot - top) * v; };
    st.laneYs = ys;
    st.confY = yOf;
    let d = '', src = null, prev = null;
    const flush = function () {
      if (d) {
        el('path', {
          d: d, fill: 'none', stroke: src === 'learned' ? C.accent : C.ink2, 'stroke-width': 2,
          'stroke-linejoin': 'round', 'stroke-linecap': 'round'
        }, svg);
      }
      d = '';
    };
    for (const p of learn) {
      if (typeof p.conf !== 'number') { flush(); prev = null; continue; }
      const here = p.src === 'learned' ? 'learned' : 'broadcast';
      const x = xOf(p.ts, s.w).toFixed(1), yy = yOf(p.conf).toFixed(1);
      if (prev === null || p.ts - prev.ts > 30) {
        flush(); d = 'M' + x + ' ' + yy;
      } else if (here !== src) {
        flush(); d = 'M' + xOf(prev.ts, s.w).toFixed(1) + ' ' + yOf(prev.conf).toFixed(1) + 'L' + x + ' ' + yy;
      } else {
        d += 'L' + x + ' ' + yy;
      }
      src = here;
      prev = p;
    }
    flush();
  }

  // --------------------------------------------------------- the axis ---

  function drawAxis(svg) {
    const s = prep(svg);
    const withDay = (st.t1 - st.t0) > 20 * 3600;
    for (const t of ticks()) {
      text(svg, xOf(t, s.w), 14, clock(t, withDay), { 'text-anchor': 'middle' });
    }
  }

  // Where the latest run began: walk back from the newest record while the
  // records keep touching, and stop at the first quiet gap of RUN_GAP_S.
  function runStart(pe, learn, miss, links) {
    const iv = [];
    for (const p of pe) iv.push([p.ts, p.ts]);
    for (const p of learn) iv.push([p.ts, p.ts]);
    for (const dev of ['junction', 'car']) {
      for (const r of miss[dev]) iv.push([r.ts, r.ts + 60]);
      for (const sp of links[dev]) if (sp.state !== 'no_data') iv.push([sp.start, sp.end]);
    }
    if (!iv.length) return null;
    iv.sort(function (a, b) { return b[1] - a[1]; });
    let cur = iv[0][0];
    for (const v of iv) {
      if (v[1] < cur - RUN_GAP_S) break;
      cur = Math.min(cur, v[0]);
    }
    return cur;
  }

  // ------------------------------------------------------------ render ---

  function render() {
    const d = st.data;
    // A fetch can land after the tab was left; a hidden SVG has no size.
    if (!d || !st.active || !$('hPred').getBoundingClientRect().height) return;
    const se = d.series || {};
    // Sorted here as well as on the server: history recorded before the
    // server-restart fix can hold two runs under one boot number.
    const byTs = function (a, b) { return a.ts - b.ts; };
    const pe = (se.prediction_error || []).slice().sort(byTs);
    const learn = (se.learning || []).slice().sort(byTs);
    const miss = se.misses || { junction: [], car: [] };
    const links = se.links || { junction: [], car: [] };

    // Shared x domain. "This run" fits the latest recording; "All" starts
    // at the first thing recorded, not a year ago.
    st.t1 = d.now;
    st.t0 = d.since;
    if (st.range === 'start' || st.range === 'all') {
      let first = Infinity;
      if (st.range === 'start') {
        const r = runStart(pe, learn, miss, links);
        if (r !== null) first = r;
      } else {
        for (const p of pe) first = Math.min(first, p.ts);
        for (const p of learn) first = Math.min(first, p.ts);
        for (const dev of ['junction', 'car']) {
          for (const r of miss[dev] || []) first = Math.min(first, r.ts);
          for (const r of links[dev] || []) first = Math.min(first, r.start);
        }
      }
      st.t0 = first === Infinity ? d.now - 3600 : first;
      if (st.t1 - st.t0 < 120) st.t0 = st.t1 - 120;
    }

    // Figures count only what is on screen.
    const inRange = function (p) { return p.ts >= st.t0; };
    const pe2 = pe.filter(inRange), learn2 = learn.filter(inRange);
    const miss2 = { junction: miss.junction.filter(inRange), car: miss.car.filter(inRange) };
    const links2 = {};
    for (const dev of ['junction', 'car']) {
      links2[dev] = links[dev].filter(function (sp) { return sp.end > st.t0; });
    }

    setFig('Count', figCountdown(pe2));
    setFig('Miss', figDeadlines(miss2));
    setFig('Drops', figOnline(links2));
    setFig('Conf', figLearning(learn2));

    drawCountdown($('hPred'), prep($('hPred')), pe2);
    drawLanes($('hLanes'), prep($('hLanes')), links2, learn2, miss2);
    drawAxis($('hAxis'));

    const any = pe2.length || learn2.length || miss2.junction.length || miss2.car.length ||
      links2.junction.length || links2.car.length;
    const rec = d.mqtt && d.mqtt.enabled
      ? (d.mqtt.connected ? 'Recording from the broker' : 'Connecting to the broker')
      : 'Not recording: start the server with --mqtt';
    $('hStatus').textContent = any ? rec
      : (st.source === 'real' ? 'No real history in this range yet. ' : 'No simulated history in this range. ') + rec;

    if (st.hoverTs !== null) hover(st.hoverTs);
  }

  // ------------------------------------------------------- hover layer ---

  // One crosshair through every chart; one readout with every chart's value
  // at that moment. Values lead, names follow.
  // What one moment looks like in every row, top to bottom as on screen.
  // Each item: the row's own label, its value, a note, and the colour and
  // shape of its mark, so a readout line can be matched to its row. kind:
  // 'dot' (countdown), 'bar' (a lane), 'line' (confidence); off = hollow.
  function moment(ts, w, x) {
    const se = (st.data && st.data.series) || {};
    const out = { pred: null, lanes: [] };

    let best = null;
    for (const p of se.prediction_error || []) {
      const dx = Math.abs(xOf(p.ts, w) - x);
      if (dx <= 12 && (!best || dx < best.dx)) best = { dx: dx, p: p };
    }
    if (best) {
      const learned = best.p.src === 'learned';
      out.pred = {
        p: best.p, label: 'Countdown', value: earlyLate(best.p.error_ms),
        note: learned ? "car's own guess" : 'told by the junction',
        colour: learned ? C.accent : C.ink2, kind: 'dot'
      };
    }

    for (const dev of ['junction', 'car']) {
      const sp = ((se.links || {})[dev] || []).find(function (r) { return ts >= r.start && ts < r.end; });
      const state = sp ? sp.state : 'no_data';
      out.lanes.push({
        label: dev === 'junction' ? 'Junction' : 'Car', value: LINK_NAMES[state],
        colour: C[state] || C.ink3, kind: 'bar', off: state === 'no_data'
      });
    }

    let lp = null;
    for (const p of se.learning || []) {
      if (p.ts <= ts && ts - p.ts < 30 && (!lp || p.ts > lp.ts)) lp = p;
    }
    const told = !!lp && lp.src === 'broadcast';
    out.lanes.push({
      label: 'Broadcast', value: lp ? (told ? 'on' : 'off') : 'no data',
      colour: C.accent, kind: 'bar', off: !told
    });

    const minute = function (dev) {
      return ((se.misses || {})[dev] || []).find(function (r) { return ts >= r.ts && ts < r.ts + 60; });
    };
    const mj = minute('junction'), mc = minute('car');
    out.lanes.push({
      label: 'Stress test', value: mj ? (mj.load ? 'on' : 'off') : 'no data',
      colour: C.ink2, kind: 'bar', off: !(mj && mj.load), fade: true
    });
    const nMiss = (mj ? mj.misses : 0) + (mc ? mc.misses : 0);
    out.lanes.push({
      label: 'Missed', value: (mj || mc) ? String(nMiss) : 'no data',
      note: (mj || mc) ? 'junction ' + (mj ? mj.misses : '–') + ', car ' + (mc ? mc.misses : '–') + ' that minute' : '',
      colour: C.offline, kind: 'bar', off: !nMiss
    });

    out.lanes.push(lp ? {
      label: 'Car sure', value: Math.round((lp.conf || 0) * 100) + '%',
      note: told ? 'told by the junction'
        : (lp.cycle_ms > 0 ? 'learned a ' + (lp.cycle_ms / 1000).toFixed(1) + ' s cycle' : 'still learning'),
      colour: told ? C.ink2 : C.accent, kind: 'line', conf: lp.conf || 0
    } : { label: 'Car sure', value: 'no data', colour: C.ink3, kind: 'line', off: true });
    return out;
  }

  function line(label, value, note, colour, kind, off, fade) {
    const div = document.createElement('div');
    div.className = 'r';
    const sw = document.createElement('i');
    sw.className = 'sw ' + kind + (off ? ' off' : '');
    sw.style.setProperty('--c', colour);
    if (fade && !off) sw.style.opacity = '0.55';     // as drawn in its lane
    div.appendChild(sw);
    const l = document.createElement('span');
    l.className = 'l';
    l.textContent = label;
    div.appendChild(l);
    const b = document.createElement('b');
    b.textContent = value;
    div.appendChild(b);
    if (note) {
      const n = document.createElement('span');
      n.textContent = note;
      div.appendChild(n);
    }
    return div;
  }

  // Markers where the crosshair crosses each row: a ring on the countdown
  // dot being read, and a dot on every lane in that lane's colour.
  function markers(m, x) {
    for (const old of document.querySelectorAll('#hStack .hmark')) old.remove();
    if (m.pred && st.predY) {
      const g = el('g', { class: 'hmark' }, $('hPred'));
      el('circle', {
        cx: xOf(m.pred.p.ts, sizeOf($('hPred')).w), cy: st.predY(m.pred.p.error_ms), r: 9,
        fill: 'none', stroke: C.ink2, 'stroke-width': 1.5
      }, g);
    }
    if (!st.laneYs) return;
    const g = el('g', { class: 'hmark' }, $('hLanes'));
    m.lanes.forEach(function (ln, i) {
      const cy = ln.kind === 'line'
        ? (ln.off ? st.laneYs[5] + CONF_H : st.confY(ln.conf))
        : st.laneYs[i] + LANE_H / 2;
      el('circle', {
        cx: x, cy: cy, r: 4.5,
        fill: ln.off ? C.surface : ln.colour,
        stroke: ln.off ? C.ink3 : C.surface, 'stroke-width': ln.off ? 1.5 : 2
      }, g);
    });
  }

  // One crosshair through both charts; one readout with every row's value
  // at that moment, in the rows' own words and order.
  function hover(ts) {
    const d = st.data;
    if (!d) return;
    const stack = $('hStack');
    const svg = $('hPred');
    const w = sizeOf(svg).w;
    const x = xOf(ts, w);
    const off = svg.getBoundingClientRect().left - stack.getBoundingClientRect().left;
    const cross = $('hCross');
    cross.hidden = false;
    cross.style.left = (off + x) + 'px';
    st.hoverTs = ts;

    const m = moment(ts, w, x);
    markers(m, x);

    const tip = $('hTip');
    tip.textContent = '';
    const head = document.createElement('div');
    head.className = 'when';
    head.textContent = clock(ts, (st.t1 - st.t0) > 20 * 3600);
    tip.appendChild(head);

    const g1 = document.createElement('div');
    g1.className = 'grp';
    g1.dataset.title = 'Countdown accuracy';
    if (m.pred) g1.appendChild(line(m.pred.label, m.pred.value, m.pred.note, m.pred.colour, 'dot'));
    else g1.appendChild(line('Countdown', 'no green here', '', C.ink3, 'dot', true));
    tip.appendChild(g1);

    const g2 = document.createElement('div');
    g2.className = 'grp';
    g2.dataset.title = 'Timeline';
    for (const ln of m.lanes) g2.appendChild(line(ln.label, ln.value, ln.note, ln.colour, ln.kind, ln.off, ln.fade));
    tip.appendChild(g2);

    tip.hidden = false;
    const sw = stack.getBoundingClientRect().width;
    const tw = tip.getBoundingClientRect().width;
    // Right of the cursor, or flipped to its left when there is no room,
    // so it never covers the point being read.
    const right = off + x + 14;
    tip.style.left = Math.max(4, right + tw <= sw - 4 ? right : off + x - 14 - tw) + 'px';
  }

  function unhover() {
    st.hoverTs = null;
    $('hCross').hidden = true;
    $('hTip').hidden = true;
    for (const old of document.querySelectorAll('#hStack .hmark')) old.remove();
  }

  function wireHover() {
    const stack = $('hStack');
    stack.addEventListener('pointermove', function (ev) {
      const svg = $('hPred');
      const r = svg.getBoundingClientRect();
      const w = r.width;
      const x = ev.clientX - r.left;
      if (x < PAD_L || x > w - PAD_R) return unhover();
      hover(tsOf(x, w));
    });
    stack.addEventListener('pointerleave', unhover);
    // Keyboard: arrows walk the crosshair, so nothing is mouse-only.
    stack.addEventListener('keydown', function (ev) {
      if (ev.key !== 'ArrowLeft' && ev.key !== 'ArrowRight') return;
      ev.preventDefault();
      const step = (st.t1 - st.t0) / 60;
      const now = st.hoverTs === null ? st.t1 : st.hoverTs;
      hover(Math.max(st.t0, Math.min(st.t1, now + (ev.key === 'ArrowLeft' ? -step : step))));
    });
    stack.addEventListener('blur', unhover);
  }

  // ------------------------------------------------------------ fetch ---

  // Every request gets a number; only the newest one may draw. Switching
  // source or range mid-fetch must never show the old answer under the new
  // label.
  let latest = 0;
  async function load(dim) {
    const mine = ++latest;
    const page = $('viewHistory');
    if (dim) page.classList.add('loading');     // keep the old frame, dimmed
    try {
      const r = await fetch('/api/history?source=' + st.source + '&minutes=' + RANGES[st.range]);
      const data = r.ok ? await r.json() : null;
      if (mine !== latest) return;
      if (data) {
        st.data = data;
        render();
      }
    } catch (e) {
      if (mine === latest) $('hStatus').textContent = 'Could not reach the server';
    } finally {
      if (mine === latest) page.classList.remove('loading');
    }
  }

  function setActive(on) {
    st.active = on;
    clearInterval(st.timer);
    st.timer = null;
    if (on) {
      load(false);
      st.timer = setInterval(function () { load(false); }, REFRESH_MS);
    }
  }

  function wireControls() {
    for (const b of document.querySelectorAll('#hSource button')) {
      b.addEventListener('click', function () {
        st.source = this.dataset.source;
        for (const o of document.querySelectorAll('#hSource button')) {
          o.setAttribute('aria-pressed', String(o === this));
        }
        load(true);
      });
    }
    for (const b of document.querySelectorAll('#hRange button')) {
      b.addEventListener('click', function () {
        st.range = this.dataset.range;
        for (const o of document.querySelectorAll('#hRange button')) {
          o.setAttribute('aria-pressed', String(o === this));
        }
        load(true);
      });
    }
    let t = null;
    window.addEventListener('resize', function () {
      clearTimeout(t);
      t = setTimeout(function () { if (st.active) render(); }, 120);
    });
  }

  wireControls();
  wireHover();

  global.HistoryTab = { setActive: setActive };
})(window);
