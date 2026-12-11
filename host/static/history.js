/*
 * history.js -- the History tab, read from /api/history.
 *
 * Answers first, proof below. Four tiles at the top each ask one plain
 * question and answer it in a line:
 *
 *   How close was the countdown?   prediction error at each South green
 *   Did the lights ever run late?  deadline misses
 *   Did the boards stay online?    WiFi / MQTT drops and how long they lasted
 *   How sure is the car?           its confidence, and what it learned
 *
 * Under them, one chart per question on one shared time axis, so a WiFi
 * drop lines up with whatever else happened at that moment, and one
 * crosshair runs through all of them. Each chart says how to read it.
 *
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
    online: 'online', wifi: 'WiFi only, no broker', offline: 'offline',
    not_set_up: 'WiFi not set up', no_data: 'no data'
  };
  const RANGES = { '15m': 15, '1h': 60, '6h': 360, all: 60 * 24 * 365 };
  const REFRESH_MS = 5000;
  const DEADLINE_US = 11000;           // the control loop's deadline
  const PAD_L = 72, PAD_R = 16;        // plot inset, the same in every row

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
    range: '1h',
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

  // ------------------------------------------------------ the answers ---
  //
  // Each returns { value, detail } for one tile. value is the answer in a
  // few words; detail is the one line of evidence behind it.

  function answerCountdown(pts) {
    if (!pts.length) return { value: 'No data yet', detail: 'No South greens recorded in this range' };
    const avg = function (list) {
      let sum = 0;
      for (const p of list) sum += Math.abs(p.error_ms);
      return sum / list.length / 1000;
    };
    const learned = pts.filter(function (p) { return p.src === 'learned'; });
    const told = pts.filter(function (p) { return p.src !== 'learned'; });
    const parts = [];
    if (learned.length) parts.push("Car's own guess " + avg(learned).toFixed(1) + ' s off');
    if (told.length) parts.push('told by junction ' + avg(told).toFixed(1) + ' s off');
    return {
      value: avg(pts).toFixed(1) + ' s off on average',
      detail: pts.length + (pts.length === 1 ? ' green. ' : ' greens. ') + parts.join('; ')
    };
  }

  function answerDeadlines(rows) {
    const all = rows.junction.concat(rows.car);
    if (!all.length) return { value: 'No data yet', detail: 'No timing stats recorded in this range' };
    let n = 0, worst = 0, loadMin = 0;
    for (const r of all) { n += r.misses; worst = Math.max(worst, r.max_period_us); }
    for (const r of rows.junction) if (r.load) loadMin++;
    const value = n === 0 ? 'Never: 0 missed deadlines' : n + (n === 1 ? ' missed deadline' : ' missed deadlines');
    let detail = 'slowest loop ' + (worst / 1000).toFixed(2) + ' ms, limit ' + DEADLINE_US / 1000 + ' ms';
    if (loadMin) detail += ', incl. ' + loadMin + ' min of stress test';
    return { value: value, detail: detail };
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

  function answerOnline(spans) {
    const devs = ['junction', 'car'].filter(function (d) { return spans[d].length; });
    if (!devs.length) return { value: 'No data yet', detail: 'No heartbeats recorded in this range' };
    if (devs.every(function (d) {
      return spans[d].every(function (sp) { return sp.state === 'not_set_up' || sp.state === 'no_data'; });
    })) {
      return { value: 'WiFi not set up', detail: 'set the SSID in menuconfig to go online' };
    }
    let drops = 0, longest = 0;
    const per = [];
    for (const d of devs) {
      const o = outages(spans[d]);
      drops += o.length;
      for (const s of o) longest = Math.max(longest, s);
      per.push(d + ' ' + o.length);
    }
    if (!drops) return { value: 'Yes: no drops', detail: 'junction and car stayed connected' };
    return {
      value: drops + (drops === 1 ? ' drop' : ' drops'),
      detail: per.join(', ') + '; longest ' + duration(longest) + ' offline'
    };
  }

  function answerLearning(pts) {
    if (!pts.length) return { value: 'No data yet', detail: 'No car predictions recorded in this range' };
    const last = pts[pts.length - 1];
    const cycle = last.cycle_ms > 0 ? (last.cycle_ms / 1000).toFixed(1) + ' s cycle' : null;
    const seen = typeof last.cycles === 'number'
      ? last.cycles + (last.cycles === 1 ? ' cycle' : ' cycles') : null;
    if (last.src === 'broadcast') {
      return {
        value: 'Told by the junction',
        detail: 'broadcast on' + (cycle ? '; its own guess so far: ' + cycle : '')
      };
    }
    return {
      value: Math.round((last.conf || 0) * 100) + '% sure',
      detail: cycle ? 'learned a ' + cycle + (seen ? ' from ' + seen : '') : 'still learning the cycle'
    };
  }

  function setTile(id, a) {
    $(id + 'Val').textContent = a.value;
    $(id + 'Det').textContent = a.detail;
  }

  // ------------------------------------------------- chart: countdown ---

  function drawCountdown(svg, s, pts) {
    const top = 8, bot = s.h - 6;
    timeGrid(svg, s.w, top, bot);
    if (!pts.length) return empty(svg, s, 'No South greens recorded in this range');

    // Symmetric range around "on time", at least 2 s each way so a perfect
    // run still looks perfect rather than zoomed into noise.
    let m = 2000;
    for (const p of pts) m = Math.max(m, Math.abs(p.error_ms));
    m = Math.ceil(m / 1000) * 1000;
    const yOf = function (v) { return top + (bot - top) * (1 - (v + m) / (2 * m)); };

    text(svg, PAD_L - 8, yOf(m) + 8, (m / 1000) + ' s early', { 'text-anchor': 'end' });
    text(svg, PAD_L - 8, yOf(-m), (m / 1000) + ' s late', { 'text-anchor': 'end' });
    text(svg, PAD_L - 8, yOf(0) + 4, 'on time', { 'text-anchor': 'end' });
    // "on time" is a reference line: dashed, secondary ink.
    el('line', {
      x1: PAD_L, x2: s.w - PAD_R, y1: yOf(0), y2: yOf(0),
      stroke: C.ink2, 'stroke-width': 1.5, 'stroke-dasharray': '6 4'
    }, svg);

    for (const p of pts) {
      el('circle', {
        cx: xOf(p.ts, s.w), cy: yOf(p.error_ms), r: 4.5,
        fill: p.src === 'learned' ? C.accent : C.ink2,
        stroke: C.surface, 'stroke-width': 2
      }, svg);
    }
  }

  // -------------------------------------------------- chart: deadlines ---

  function drawDeadlines(svg, s, rows) {
    const top = 6, bot = s.h - 6;
    const all = rows.junction.concat(rows.car);

    // Stress-test minutes: a quiet wash behind everything, so "load does
    // not cause misses" can be read straight off the row.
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
    el('line', { x1: PAD_L, x2: s.w - PAD_R, y1: bot + 0.5, y2: bot + 0.5, stroke: C.grid }, svg);
    text(svg, PAD_L - 8, bot + 4, '0', { 'text-anchor': 'end' });
    if (max === 0) {
      text(svg, PAD_L + 8, (top + bot) / 2 + 4, 'None missed', { fill: C.ink2 });
      return;
    }
    const yOf = function (v) { return bot - (bot - top) * v / max; };
    text(svg, PAD_L - 8, yOf(max) + 8, String(max), { 'text-anchor': 'end' });
    // Junction and car side by side inside each minute, capped thin.
    const bw = Math.max(2, Math.min(10, per / 2 - 2));
    ['junction', 'car'].forEach(function (dev, i) {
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

  // ----------------------------------------------------- chart: online ---

  function drawOnline(svg, s, spans) {
    const laneH = 16, gap = 10, top = 4;
    timeGrid(svg, s.w, top, s.h - 4);
    ['junction', 'car'].forEach(function (dev, i) {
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
      }
    });
  }

  // --------------------------------------------------- chart: learning ---

  // Confidence only. While the junction broadcasts, the car reports 100%
  // because it is being told the answer, so those stretches are grey and
  // only the car's own learned guess is in the accent.
  function drawLearning(svg, s, pts) {
    const top = 6, bot = s.h - 6;
    timeGrid(svg, s.w, top, bot);
    if (!pts.length) return empty(svg, s, 'No car predictions recorded in this range');
    const yOf = function (v) { return bot - (bot - top) * v; };
    text(svg, PAD_L - 8, yOf(1) + 8, '100%', { 'text-anchor': 'end' });
    text(svg, PAD_L - 8, yOf(0), '0%', { 'text-anchor': 'end' });
    el('line', { x1: PAD_L, x2: s.w - PAD_R, y1: bot + 0.5, y2: bot + 0.5, stroke: C.grid }, svg);

    // One path per unbroken run of the same source. A gap over 30 s (the
    // car went quiet) breaks the line: joining across it would invent
    // values nobody measured.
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
    for (const p of pts) {
      if (typeof p.conf !== 'number') { flush(); prev = null; continue; }
      const here = p.src === 'learned' ? 'learned' : 'broadcast';
      const x = xOf(p.ts, s.w).toFixed(1), y = yOf(p.conf).toFixed(1);
      if (prev === null || p.ts - prev.ts > 30) {
        flush(); d = 'M' + x + ' ' + y;
      } else if (here !== src) {
        // switch colour at the join, so the line stays continuous
        flush(); d = 'M' + xOf(prev.ts, s.w).toFixed(1) + ' ' + yOf(prev.conf).toFixed(1) + 'L' + x + ' ' + y;
      } else {
        d += 'L' + x + ' ' + y;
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

    setTile('tCount', answerCountdown(pe));
    setTile('tDead', answerDeadlines(miss));
    setTile('tOnline', answerOnline(links));
    setTile('tLearn', answerLearning(learn));

    drawCountdown($('hPred'), prep($('hPred')), pe);
    drawDeadlines($('hMiss'), prep($('hMiss')), miss);
    drawOnline($('hLinks'), prep($('hLinks')), links);
    drawLearning($('hConf'), prep($('hConf')), learn);
    drawAxis($('hAxis'));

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

  // One crosshair through every chart; one readout with every chart's value
  // at that moment. Values lead, names follow.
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

    // nearest countdown dot within 12 px
    let best = null;
    for (const p of se.prediction_error || []) {
      const dx = Math.abs(xOf(p.ts, w) - x);
      if (dx <= 12 && (!best || dx < best.dx)) best = { dx: dx, p: p };
    }
    if (best) rows.push([earlyLate(best.p.error_ms), 'green vs countdown (' + best.p.src + ')']);

    for (const dev of ['junction', 'car']) {
      const m = ((se.misses || {})[dev] || []).find(function (r) { return ts >= r.ts && ts < r.ts + 60; });
      if (m) rows.push([String(m.misses), dev + ' missed deadlines that minute' + (m.load ? ', stress test on' : '')]);
    }
    for (const dev of ['junction', 'car']) {
      const sp = ((se.links || {})[dev] || []).find(function (r) { return ts >= r.start && ts < r.end; });
      rows.push([sp ? LINK_NAMES[sp.state] : 'no data', dev]);
    }
    let lp = null;
    for (const p of se.learning || []) {
      if (p.ts <= ts && ts - p.ts < 30 && (!lp || p.ts > lp.ts)) lp = p;
    }
    if (lp) {
      rows.push([Math.round((lp.conf || 0) * 100) + '%', 'car sure' + (lp.src === 'broadcast' ? ' (told by junction)' : '')]);
      if (lp.cycle_ms > 0) rows.push([(lp.cycle_ms / 1000).toFixed(1) + ' s', 'cycle it has learned']);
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
