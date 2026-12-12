/*
 * charts.js -- two small SVG charts for the Engineering tab.
 *
 * Hand-rolled rather than a library, because nothing here may need the
 * internet at runtime and the two shapes we want are a rolling line and a
 * bar. Flat: one accent colour, hairline grid, no fills under the lines.
 *
 * The average is the one line in the accent; min and max are quiet grey
 * around it. Both charts are drawn at their real pixel size (viewBox =
 * size), so labels never stretch, and redrawn when that size changes.
 * Colours come from the CSS tokens.
 */

(function (global) {
  'use strict';

  const NS = 'http://www.w3.org/2000/svg';
  const css = getComputedStyle(document.documentElement);
  const tok = function (name) { return css.getPropertyValue(name).trim(); };
  const ACCENT = tok('--accent');
  const LINE = tok('--line');
  const INK2 = tok('--ink-2');
  const INK3 = tok('--ink-3');
  const FS = 13;

  // Match an SVG's coordinate system to its size on screen. Returns true
  // when the size changed, so the caller rebuilds. A hidden SVG has no size
  // and keeps its old one.
  function fit(obj) {
    const r = obj.svg.getBoundingClientRect();
    const w = Math.round(r.width), h = Math.round(r.height);
    if (!w || !h || (w === obj.w && h === obj.h)) return false;
    obj.w = w; obj.h = h;
    obj.svg.setAttribute('viewBox', '0 0 ' + w + ' ' + h);
    return true;
  }

  function el(name, attrs, parent) {
    const n = document.createElementNS(NS, name);
    for (const k in attrs) n.setAttribute(k, attrs[k]);
    if (parent) parent.appendChild(n);
    return n;
  }

  // =====================================================================
  //  rolling period chart
  // =====================================================================

  function PeriodChart(svg, opts) {
    this.svg = svg;
    this.w = 420;
    this.h = 150;
    this.pad = { l: 44, r: 8, t: 24, b: 8 };
    this.cap = (opts && opts.cap) || 120;
    this.deadlineUs = (opts && opts.deadlineUs) || 11000;
    this.series = { min: [], avg: [], max: [] };
    this.build();
  }

  PeriodChart.prototype.build = function () {
    const svg = this.svg;
    svg.textContent = '';

    this.grid = el('g', { stroke: LINE, 'stroke-width': 1 }, svg);
    for (let i = 0; i <= 3; i++) {
      el('line', {
        x1: this.pad.l, x2: this.w - this.pad.r,
        y1: this.pad.t + i * (this.h - this.pad.t - this.pad.b) / 3,
        y2: this.pad.t + i * (this.h - this.pad.t - this.pad.b) / 3
      }, this.grid);
    }

    // The deadline. Neutral, not red: red belongs to the signal heads.
    this.deadline = el('line', {
      x1: this.pad.l, x2: this.w - this.pad.r,
      stroke: INK2, 'stroke-width': 1, 'stroke-dasharray': '5 4'
    }, svg);
    this.deadlineLbl = el('text', {
      x: this.w - this.pad.r, 'text-anchor': 'end', fill: INK3, 'font-size': FS
    }, svg);
    this.deadlineLbl.textContent = '11 ms deadline';

    this.paths = {
      max: el('path', { fill: 'none', stroke: INK3, 'stroke-width': 1 }, svg),
      min: el('path', { fill: 'none', stroke: INK3, 'stroke-width': 1 }, svg),
      avg: el('path', { fill: 'none', stroke: ACCENT, 'stroke-width': 2, 'stroke-linejoin': 'round' }, svg)
    };

    this.labels = el('g', { fill: INK3, 'font-size': FS }, svg);
  };

  PeriodChart.prototype.push = function (stats) {
    if (!stats || !stats.period_us) return;
    const p = stats.period_us;
    this.series.min.push(p.min || 0);
    this.series.avg.push(p.avg || 0);
    this.series.max.push(p.max || 0);
    for (const k in this.series) {
      while (this.series[k].length > this.cap) this.series[k].shift();
    }
    this.draw();
  };

  PeriodChart.prototype.draw = function () {
    if (fit(this)) this.build();
    const s = this.series;
    const n = s.avg.length;
    const iw = this.w - this.pad.l - this.pad.r;
    const ih = this.h - this.pad.t - this.pad.b;

    // Always include the deadline in the range, so the headroom is visible
    // even when every sample sits on 10 ms. Auto-scaling to the noise would
    // make a perfectly healthy loop look alarming.
    let lo = 9200, hi = this.deadlineUs + 400;
    for (let i = 0; i < n; i++) {
      lo = Math.min(lo, s.min[i]);
      hi = Math.max(hi, s.max[i]);
    }
    const span = Math.max(500, hi - lo);
    lo -= span * 0.1;
    hi += span * 0.1;

    const self = this;
    const yOf = function (us) {
      const k = (us - lo) / (hi - lo);
      return self.pad.t + ih * (1 - Math.max(0, Math.min(1, k)));
    };
    const xOf = function (i) {
      return self.pad.l + (n <= 1 ? iw : iw * i / (n - 1));
    };

    const dy = yOf(this.deadlineUs);
    this.deadline.setAttribute('y1', dy);
    this.deadline.setAttribute('y2', dy);
    this.deadlineLbl.setAttribute('y', Math.max(FS + 2, dy - 6));

    ['min', 'avg', 'max'].forEach(function (k) {
      const a = s[k];
      let d = '';
      for (let i = 0; i < a.length; i++) {
        d += (i ? 'L' : 'M') + xOf(i).toFixed(1) + ' ' + yOf(a[i]).toFixed(1);
      }
      self.paths[k].setAttribute('d', d);
    });

    this.labels.textContent = '';
    for (let i = 0; i <= 3; i++) {
      const us = hi - (hi - lo) * i / 3;
      const t = el('text', {
        x: this.pad.l - 8, y: this.pad.t + ih * i / 3 + 4, 'text-anchor': 'end'
      }, this.labels);
      t.textContent = (us / 1000).toFixed(1);
    }
    const unit = el('text', { x: 0, y: FS }, this.labels);
    unit.textContent = 'Period, ms';
  };

  // =====================================================================
  //  period histogram
  // =====================================================================

  // Bucket upper bounds from config.h (CFG_TIMING_BUCKETS_US), in ms.
  const BUCKETS = ['9.0', '9.9', '10.0', '10.1', '10.5', '11.0', '20', '20+'];

  function Histogram(svg) {
    this.svg = svg;
    this.w = 420;
    this.h = 96;
    this.pad = { l: 44, r: 8, t: 4, b: 20 };
    this.last = null;
    this.build();
  }

  Histogram.prototype.build = function () {
    const svg = this.svg;
    svg.textContent = '';
    const iw = this.w - this.pad.l - this.pad.r;
    const bw = iw / 8;
    this.bars = [];

    for (let i = 0; i < 8; i++) {
      const x = this.pad.l + i * bw;
      this.bars.push(el('rect', {
        x: x + 4, width: Math.max(2, bw - 8), y: this.h - this.pad.b, height: 0, rx: 2,
        fill: i === 2 ? INK2 : INK3
      }, svg));
      const lab = el('text', {
        x: x + bw / 2, y: this.h - 4, 'text-anchor': 'middle',
        fill: INK3, 'font-size': FS
      }, svg);
      lab.textContent = BUCKETS[i];
    }
    el('line', {
      x1: this.pad.l, x2: this.w - this.pad.r,
      y1: this.h - this.pad.b, y2: this.h - this.pad.b,
      stroke: LINE, 'stroke-width': 1
    }, svg);
  };

  Histogram.prototype.set = function (hist) {
    if (fit(this)) this.build();
    if (!hist || !hist.length) return;
    this.last = hist;
    // Log scale: the on-target bucket holds thousands and the outliers hold
    // single digits, so on a linear scale the interesting bars are invisible.
    const max = Math.max.apply(null, hist);
    const ih = this.h - this.pad.t - this.pad.b;
    const denom = Math.log10(max + 1) || 1;

    for (let i = 0; i < 8; i++) {
      const v = hist[i] || 0;
      const k = v > 0 ? Math.log10(v + 1) / denom : 0;
      const h = v > 0 ? Math.max(2, ih * k) : 0;
      this.bars[i].setAttribute('height', h);
      this.bars[i].setAttribute('y', this.pad.t + ih - h);
    }
  };

  // Redraw at the current size, e.g. when the Engineering tab is shown.
  PeriodChart.prototype.refresh = function () { this.draw(); };
  Histogram.prototype.refresh = function () { this.set(this.last); };

  global.PeriodChart = PeriodChart;
  global.Histogram = Histogram;
})(window);
