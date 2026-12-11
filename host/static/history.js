/*
 * history.js -- the History tab: four rows of recorded data on one shared
 * time axis, read from /api/history.
 *
 *   Prediction error  one dot per South green: how far off the car's
 *                     countdown was 10 s earlier (learned in accent,
 *                     broadcast in grey)
 *   Deadline misses   misses per minute per board, minutes with load on
 *                     shaded
 *   WiFi / MQTT       each board's link state as spans of time
 *   Learning          the car's confidence, and its learned cycle length
 *                     (two plots: different units never share an axis)
 *
 * The rows share one x scale, so a WiFi drop lines up with whatever else
 * happened at that moment, and one crosshair runs through all of them.
 * Hand-rolled SVG like charts.js: no library, the room may be offline.
 * Every label goes in with textContent, never innerHTML.
 */

(function (global) {
  'use strict';

  const NS = 'http://www.w3.org/2000/svg';
  const C = {
    accent: '#4a90e2', grid: '#2a2d32', ink2: '#9aa0a8', ink3: '#6b7177',
    surface: '#1b1d20',
    // Link states. Blue rather than green for "online": green next to
    // amber is too close for red-green colour blindness.
    online: '#4a90e2', wifi: '#f5a623', offline: '#e5484d', not_set_up: '#6b7177'
  };
  const LINK_NAMES = {
    online: 'online', wifi: 'WiFi only', offline: 'offline',
    not_set_up: 'WiFi not set up', no_data: 'no data'
  };
  const RANGES = { '15m': 15, '1h': 60, '6h': 360, all: 60 * 24 * 365 };
  const REFRESH_MS = 5000;
  const PAD_L = 52, PAD_R = 16;        // plot inset, the same in every row

  const $ = function (id) { return document.getElementById(id); };

  function el(name, attrs, parent) {
    const n = document.createElementNS(NS, name);
    for (const k in attrs) n.setAttribute(k, attrs[k]);
    if (parent) parent.appendChild(n);
    return n;
  }

  function text(parent, x, y, str, attrs) {
    const t = el('text', Object.assign({ x: x, y: y, fill: C.ink3, 'font-size': 11 }, attrs || {}), parent);
    t.textContent = str;
    return t;
  }

  function clock(ts, withDay) {
    const d = new Date(ts * 1000);
    const hm = String(d.getHours()).padStart(2, '0') + ':' + String(d.getMinutes()).padStart(2, '0');
    if (!withDay) return hm;
    return d.getDate() + ' ' + d.toLocaleString('en', { month: 'short' }) + ' ' + hm;
  }

  function secs(ms) {
    const s = ms / 1000;
    return (s > 0 ? '+' : '') + s.toFixed(1) + ' s';
  }

  // ------------------------------------------------------------ state ---

  const st = {
    source: 'real',
    range: '1h',
    data: null,            // last /api/history response
    t0: 0, t1: 1,          // shared x domain (unix seconds)
    timer: null,
    active: false,
    hoverTs: null
  };

  // Plot width in px for the current layout. Every row's SVG is drawn at its
  // real pixel size (viewBox = size), so text never stretches.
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

  // ------------------------------------------------- row 1: pred error ---

  function drawPred(svg, s, pts) {
    const top = 8, bot = s.h - 6;
    timeGrid(svg, s.w, top, bot);
    if (!pts.length) return empty(svg, s, 'No South greens recorded in this range');

    // Symmetric range around zero, at least +-2 s so a perfect run still
    // looks perfect rather than zoomed into noise.
    let m = 2000;
    for (const p of pts) m = Math.max(m, Math.abs(p.error_ms));
    m = Math.ceil(m / 1000) * 1000;
    const yOf = function (v) { return top + (bot - top) * (1 - (v + m) / (2 * m)); };

    for (const v of [m, 0, -m]) {
      text(svg, PAD_L - 8, yOf(v) + 4, (v / 1000 > 0 ? '+' : '') + (v / 1000) + ' s', { 'text-anchor': 'end' });
    }
    // The zero line is a reference line: dashed, secondary ink, named.
    el('line', {
      x1: PAD_L, x2: s.w - PAD_R, y1: yOf(0), y2: yOf(0),
      stroke: C.ink2, 'stroke-width': 1.5, 'stroke-dasharray': '6 4'
    }, svg);
    // named at the left end: the newest dots sit at the right
    text(svg, PAD_L + 6, yOf(0) - 5, 'on time');

    for (const p of pts) {
      el('circle', {
        cx: xOf(p.ts, s.w), cy: yOf(p.error_ms), r: 4.5,
        fill: p.src === 'learned' ? C.accent : C.ink2,
        stroke: C.surface, 'stroke-width': 2
      }, svg);
    }
  }

  function sumPred(pts) {
    if (!pts.length) return '';
    let worst = pts[0];
    let sum = 0;
    for (const p of pts) {
      sum += Math.abs(p.error_ms);
      if (Math.abs(p.error_ms) > Math.abs(worst.error_ms)) worst = p;
    }
    return pts.length + (pts.length === 1 ? ' green' : ' greens') +
      ', average ' + (sum / pts.length / 1000).toFixed(1) + ' s off, worst ' + secs(worst.error_ms);
  }

  // ---------------------------------------------- row 2: deadline misses -

  function drawMisses(svg, s, rows) {
    const top = 8, bot = s.h - 6;
    const devs = ['junction', 'car'];
    const all = rows.junction.concat(rows.car);

    // Load-on minutes: a quiet wash behind everything, so the claim
    // "load does not cause misses" can be read straight off the row.
    const per = (s.w - PAD_L - PAD_R) / Math.max(1, (st.t1 - st.t0) / 60);
    for (const r of rows.junction) {
      if (!r.load) continue;
      el('rect', {
        x: xOf(r.ts, s.w), y: top, width: Math.max(1, per), height: bot - top,
        fill: C.ink2, opacity: 0.12
      }, svg);
    }
    timeGrid(svg, s.w, top, bot);
    if (!all.length) return empty(svg, s, 'No timing stats recorded in this range');

    let max = 0;
    for (const r of all) max = Math.max(max, r.misses);
    const hi = Math.max(1, max);
    const yOf = function (v) { return bot - (bot - top) * v / hi; };
    el('line', { x1: PAD_L, x2: s.w - PAD_R, y1: bot + 0.5, y2: bot + 0.5, stroke: C.grid }, svg);
    text(svg, PAD_L - 8, yOf(hi) + 4, String(hi), { 'text-anchor': 'end' });
    text(svg, PAD_L - 8, bot + 4, '0', { 'text-anchor': 'end' });

    if (max === 0) {
      text(svg, PAD_L + 8, top + 14, 'No misses', { fill: C.ink2 });
      return;
    }
    // Junction and car side by side inside each minute, capped thin.
    const bw = Math.max(2, Math.min(10, per / 2 - 2));
    devs.forEach(function (dev, i) {
      for (const r of rows[dev]) {
        if (!r.misses) continue;
        const x = xOf(r.ts, s.w) + per / 2 + (i ? 1 : -1 - bw);
        el('rect', {
          x: x, y: yOf(r.misses), width: bw, height: bot - yOf(r.misses), rx: 1.5,
          fill: dev === 'junction' ? C.accent : C.ink2
        }, svg);
      }
    });
  }

  function sumMisses(rows) {
    const parts = [];
    for (const dev of ['junction', 'car']) {
      if (!rows[dev].length) continue;
      let n = 0, worst = 0;
      for (const r of rows[dev]) { n += r.misses; worst = Math.max(worst, r.max_period_us); }
      parts.push(dev + ' ' + n + (n === 1 ? ' miss' : ' misses') +
        (worst ? ', worst period ' + (worst / 1000).toFixed(2) + ' ms' : ''));
    }
    return parts.join(' · ');
  }

  // ------------------------------------------------- row 3: link state ---

  function drawLinks(svg, s, spans) {
    const lanes = ['junction', 'car'];
    const laneH = 16, gap = 12, top = 6;
    timeGrid(svg, s.w, top, s.h - 4);
    lanes.forEach(function (dev, i) {
      const y = top + i * (laneH + gap);
      text(svg, PAD_L - 8, y + laneH - 4, dev, { 'text-anchor': 'end' });
      // the empty track: "no data" is the absence of a span
      el('rect', {
        x: PAD_L, y: y, width: s.w - PAD_L - PAD_R, height: laneH, rx: 4,
        fill: 'none', stroke: C.grid
      }, svg);
      for (const sp of spans[dev]) {
        if (sp.state === 'no_data') continue;
        const a = Math.max(st.t0, sp.start), b = Math.min(st.t1, sp.end);
        if (b <= a) continue;
        const x0 = xOf(a, s.w), x1 = xOf(b, s.w);
        el('rect', {
          x: x0, y: y, width: Math.max(1.5, x1 - x0 - 2), height: laneH, rx: 3,
          fill: C[sp.state] || C.ink3
        }, svg);
        // name the state inside the span where it fits
        const name = LINK_NAMES[sp.state];
        if (x1 - x0 > name.length * 6.5 + 16) {
          text(svg, x0 + 8, y + laneH - 4, name, {
            fill: sp.state === 'wifi' ? '#121315' : '#ffffff', 'font-size': 11
          });
        }
      }
    });
  }

  function sumLinks(spans) {
    const parts = [];
    for (const dev of ['junction', 'car']) {
      // A drop is the board itself reporting it lost the link (offline or
      // WiFi only). A gap with no data is not one: that is usually the
      // laptop not listening, e.g. the server was stopped.
      const down = function (sp) { return sp.state === 'offline' || sp.state === 'wifi'; };
      let drops = 0;
      const list = spans[dev];
      for (let i = 0; i < list.length; i++) {
        if (down(list[i]) && !(i > 0 && down(list[i - 1]))) drops++;
      }
      if (list.length) parts.push(dev + ' ' + drops + (drops === 1 ? ' drop' : ' drops'));
    }
    return parts.join(' · ');
  }

  // --------------------------------------------------- row 4: learning ---

  function drawLine(svg, s, pts, key, lo, hi, fmt, label) {
    const top = 8, bot = s.h - 6;
    timeGrid(svg, s.w, top, bot);
    const yOf = function (v) { return bot - (bot - top) * (v - lo) / Math.max(1e-9, hi - lo); };
    text(svg, PAD_L - 8, yOf(hi) + 4, fmt(hi), { 'text-anchor': 'end' });
    text(svg, PAD_L - 8, yOf(lo) + 4, fmt(lo), { 'text-anchor': 'end' });
    el('line', { x1: PAD_L, x2: s.w - PAD_R, y1: bot + 0.5, y2: bot + 0.5, stroke: C.grid }, svg);
    text(svg, PAD_L + 8, top + 12, label);

    // Break the line where the car went quiet (reboot, outage): joining
    // across a gap would invent values nobody measured.
    let d = '', prev = null;
    for (const p of pts) {
      const v = p[key];
      if (typeof v !== 'number') { prev = null; continue; }
      const cmd = (prev === null || p.ts - prev > 30) ? 'M' : 'L';
      d += cmd + xOf(p.ts, s.w).toFixed(1) + ' ' + yOf(v).toFixed(1);
      prev = p.ts;
    }
    el('path', {
      d: d, fill: 'none', stroke: C.accent, 'stroke-width': 2,
      'stroke-linejoin': 'round', 'stroke-linecap': 'round'
    }, svg);
  }

  function drawLearning(svgConf, svgCycle, pts) {
    const a = prep(svgConf), b = prep(svgCycle);
    if (!pts.length) {
      timeGrid(svgConf, a.w, 8, a.h - 6);
      timeGrid(svgCycle, b.w, 8, b.h - 6);
      empty(svgConf, a, 'No car predictions recorded in this range');
      return;
    }
    drawLine(svgConf, a, pts, 'conf', 0, 1,
      function (v) { return Math.round(v * 100) + '%'; }, 'confidence');

    let lo = Infinity, hi = -Infinity;
    for (const p of pts) {
      if (typeof p.cycle_ms === 'number' && p.cycle_ms > 0) {
        lo = Math.min(lo, p.cycle_ms); hi = Math.max(hi, p.cycle_ms);
      }
    }
    if (lo === Infinity) {
      timeGrid(svgCycle, b.w, 8, b.h - 6);
      empty(svgCycle, b, 'No cycle learned yet');
      return;
    }
    lo = Math.floor(lo / 5000) * 5000;
    hi = Math.max(lo + 5000, Math.ceil(hi / 5000) * 5000);
    const shown = pts.map(function (p) {
      return { ts: p.ts, cycle_ms: p.cycle_ms > 0 ? p.cycle_ms : null };
    });
    drawLine(svgCycle, b, shown, 'cycle_ms', lo, hi,
      function (v) { return (v / 1000) + ' s'; }, 'learned cycle length');
  }

  function sumLearning(pts) {
    if (!pts.length) return '';
    const last = pts[pts.length - 1];
    let out = 'now ' + Math.round((last.conf || 0) * 100) + '% confident';
    if (last.cycle_ms > 0) out += ', cycle ' + (last.cycle_ms / 1000).toFixed(1) + ' s';
    if (typeof last.cycles === 'number') out += ', ' + last.cycles + ' cycles seen';
    return out;
  }

  // --------------------------------------------------------- the axis ---

  function drawAxis(svg) {
    const s = prep(svg);
    const withDay = (st.t1 - st.t0) > 20 * 3600;
    for (const t of ticks()) {
      text(svg, xOf(t, s.w), 14, clock(t, withDay), { 'text-anchor': 'middle' });
    }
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

    // Shared x domain. "All" starts at the first thing recorded, not a year ago.
    st.t1 = d.now;
    st.t0 = d.since;
    if (st.range === 'all') {
      let first = Infinity;
      for (const p of pe) first = Math.min(first, p.ts);
      for (const p of learn) first = Math.min(first, p.ts);
      for (const dev of ['junction', 'car']) {
        for (const r of miss[dev] || []) first = Math.min(first, r.ts);
        for (const r of links[dev] || []) first = Math.min(first, r.start);
      }
      st.t0 = first === Infinity ? d.now - 3600 : first;
      if (st.t1 - st.t0 < 300) st.t0 = st.t1 - 300;
    }

    let s;
    s = prep($('hPred'));   drawPred($('hPred'), s, pe);
    s = prep($('hMiss'));   drawMisses($('hMiss'), s, miss);
    s = prep($('hLinks'));  drawLinks($('hLinks'), s, links);
    drawLearning($('hConf'), $('hCycle'), learn);
    drawAxis($('hAxis'));

    $('hPredSum').textContent = sumPred(pe);
    $('hMissSum').textContent = sumMisses(miss);
    $('hLinksSum').textContent = sumLinks(links);
    $('hLearnSum').textContent = sumLearning(learn);

    const any = pe.length || learn.length || miss.junction.length || miss.car.length ||
      links.junction.length || links.car.length;
    const rec = d.mqtt && d.mqtt.enabled
      ? (d.mqtt.connected ? 'Recording from the broker' : 'Connecting to the broker')
      : 'Not recording: start the server with --mqtt';
    $('hStatus').textContent = any ? rec
      : (st.source === 'real' ? 'No real history in this range yet. ' : 'No simulated history in this range. ') + rec;

    if (st.hoverTs !== null) hover(st.hoverTs);
  }

  // ------------------------------------------------------- hover layer ---

  // One crosshair through every row; one readout with every row's value at
  // that moment. Values lead, names follow.
  function hover(ts) {
    const d = st.data;
    if (!d) return;
    const stack = $('hStack');
    const svg = $('hPred');
    const w = sizeOf(svg).w;
    const x = xOf(ts, w);
    const off = svg.getBoundingClientRect().left - stack.getBoundingClientRect().left;
    const line = $('hCross');
    line.hidden = false;
    line.style.left = (off + x) + 'px';
    st.hoverTs = ts;

    const se = d.series || {};
    const rows = [];
    rows.push([clock(ts, (st.t1 - st.t0) > 20 * 3600), '']);

    // nearest prediction-error point within 12 px
    let best = null;
    for (const p of se.prediction_error || []) {
      const dx = Math.abs(xOf(p.ts, w) - x);
      if (dx <= 12 && (!best || dx < best.dx)) best = { dx: dx, p: p };
    }
    if (best) rows.push([secs(best.p.error_ms), 'prediction error (' + best.p.src + ')']);

    for (const dev of ['junction', 'car']) {
      const m = ((se.misses || {})[dev] || []).find(function (r) { return ts >= r.ts && ts < r.ts + 60; });
      if (m) rows.push([String(m.misses), dev + ' misses that minute' + (m.load ? ', load on' : '')]);
    }
    for (const dev of ['junction', 'car']) {
      const sp = ((se.links || {})[dev] || []).find(function (r) { return ts >= r.start && ts < r.end; });
      rows.push([sp ? LINK_NAMES[sp.state] : 'no data', dev + ' link']);
    }
    let lp = null;
    for (const p of se.learning || []) {
      if (p.ts <= ts && ts - p.ts < 30) lp = p;
    }
    if (lp) {
      rows.push([Math.round((lp.conf || 0) * 100) + '%', 'confidence']);
      if (lp.cycle_ms > 0) rows.push([(lp.cycle_ms / 1000).toFixed(1) + ' s', 'learned cycle']);
    }

    const tip = $('hTip');
    tip.textContent = '';
    for (const r of rows) {
      const div = document.createElement('div');
      const b = document.createElement('b');
      b.textContent = r[0];
      div.appendChild(b);
      if (r[1]) {
        const span = document.createElement('span');
        span.textContent = r[1];
        div.appendChild(span);
      }
      tip.appendChild(div);
    }
    tip.hidden = false;
    const sw = stack.getBoundingClientRect().width;
    const tw = tip.getBoundingClientRect().width;
    tip.style.left = Math.min(sw - tw - 4, Math.max(4, off + x + 14)) + 'px';
  }

  function unhover() {
    st.hoverTs = null;
    $('hCross').hidden = true;
    $('hTip').hidden = true;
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
    const stack = $('hStack');
    if (dim) stack.classList.add('loading');    // keep the old frame, dimmed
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
      if (mine === latest) stack.classList.remove('loading');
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
