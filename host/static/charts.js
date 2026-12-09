/*
 * charts.js -- hand-rolled SVG charts.
 *
 * No charting library, by design: DESIGN.md section 11 allows a small CDN
 * library, but the interview room may be offline, and the two charts we
 * actually need are a rolling line chart and a bar chart. Writing them is
 * about 150 lines and removes a runtime dependency on the internet
 * altogether.
 *
 * Both draw by mutating a fixed set of SVG nodes rather than rebuilding the
 * DOM, so a chart updating once a second costs nothing.
 */

(function (global) {
  'use strict';

  const NS = 'http://www.w3.org/2000/svg';

  function el(name, attrs, parent) {
    const n = document.createElementNS(NS, name);
    for (const k in attrs) n.setAttribute(k, attrs[k]);
    if (parent) parent.appendChild(n);
    return n;
  }

  // =====================================================================
  //  rolling period chart: min / avg / max, with the deadline drawn
  // =====================================================================

  function PeriodChart(svg, opts) {
    this.svg = svg;
    this.w = 320;
    this.h = 130;
    this.pad = { l: 34, r: 4, t: 8, b: 14 };
    this.cap = opts && opts.cap ? opts.cap : 120;   // samples kept
    this.deadlineUs = (opts && opts.deadlineUs) || 11000;
    this.series = { min: [], avg: [], max: [] };
    this.build();
  }

  PeriodChart.prototype.build = function () {
    const svg = this.svg;
    svg.textContent = '';
    const g = el('g', {}, svg);

    this.grid = el('g', { stroke: '#1b2130', 'stroke-width': 1 }, g);
    for (let i = 0; i <= 4; i++) {
      el('line', {
        x1: this.pad.l, x2: this.w - this.pad.r,
        y1: this.pad.t + i * (this.h - this.pad.t - this.pad.b) / 4,
        y2: this.pad.t + i * (this.h - this.pad.t - this.pad.b) / 4
      }, this.grid);
    }

    this.labels = el('g', {
      fill: '#5d6a80', 'font-size': 8, 'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
    }, g);

    // The 11 ms deadline. Drawn as a solid red line and labelled, because
    // this chart is the real-time evidence and the claim is "we stay under
    // this" -- the viewer should not have to be told where the line is.
    this.deadline = el('line', {
      x1: this.pad.l, x2: this.w - this.pad.r,
      stroke: '#ff3b30', 'stroke-width': 1.5, 'stroke-dasharray': '4 3',
      opacity: '.9'
    }, g);
    this.deadlineLbl = el('text', {
      x: this.w - this.pad.r - 2, 'text-anchor': 'end',
      fill: '#ff6b63', 'font-size': 8, 'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
    }, g);
    this.deadlineLbl.textContent = '11 ms deadline';

    this.paths = {
      max: el('path', { fill: 'none', stroke: '#ffb020', 'stroke-width': 1.6 }, g),
      avg: el('path', { fill: 'none', stroke: '#27c4f5', 'stroke-width': 1.8 }, g),
      min: el('path', { fill: 'none', stroke: '#9b7bff', 'stroke-width': 1.6 }, g)
    };
  };

  PeriodChart.prototype.push = function (stats) {
    if (!stats || !stats.period_us) return;
    const p = stats.period_us;
    const s = this.series;
    s.min.push(p.min || 0);
    s.avg.push(p.avg || 0);
    s.max.push(p.max || 0);
    for (const k in s) {
      while (s[k].length > this.cap) s[k].shift();
    }
    this.draw();
  };

  PeriodChart.prototype.reset = function () {
    this.series = { min: [], avg: [], max: [] };
    this.draw();
  };

  PeriodChart.prototype.draw = function () {
    const s = this.series;
    const n = s.avg.length;
    const innerW = this.w - this.pad.l - this.pad.r;
    const innerH = this.h - this.pad.t - this.pad.b;

    // Y range: always include the deadline, so the headroom is visible even
    // when every sample is tightly clustered at 10 ms. Without this the
    // chart would auto-scale to the noise and look alarming.
    let lo = 9000, hi = this.deadlineUs + 600;
    for (let i = 0; i < n; i++) {
      lo = Math.min(lo, s.min[i]);
      hi = Math.max(hi, s.max[i]);
    }
    const span = Math.max(600, hi - lo);
    lo = lo - span * 0.08;
    hi = hi + span * 0.08;

    const self = this;
    function yOf(us) {
      const k = (us - lo) / (hi - lo);
      return self.pad.t + innerH * (1 - Math.max(0, Math.min(1, k)));
    }
    function xOf(i) {
      return self.pad.l + (n <= 1 ? innerW : innerW * i / (n - 1));
    }

    const dy = yOf(this.deadlineUs);
    this.deadline.setAttribute('y1', dy);
    this.deadline.setAttribute('y2', dy);
    this.deadlineLbl.setAttribute('y', Math.max(this.pad.t + 7, dy - 3));

    ['min', 'avg', 'max'].forEach(function (k) {
      const arr = s[k];
      let d = '';
      for (let i = 0; i < arr.length; i++) {
        d += (i ? 'L' : 'M') + xOf(i).toFixed(1) + ' ' + yOf(arr[i]).toFixed(1);
      }
      self.paths[k].setAttribute('d', d);
    });

    // y-axis labels in milliseconds, which is how the deadline is stated
    this.labels.textContent = '';
    for (let i = 0; i <= 4; i++) {
      const us = hi - (hi - lo) * i / 4;
      const t = el('text', {
        x: this.pad.l - 3, y: this.pad.t + innerH * i / 4 + 3,
        'text-anchor': 'end'
      }, this.labels);
      t.textContent = (us / 1000).toFixed(1);
    }
    const unit = el('text', { x: 2, y: this.h - 3 }, this.labels);
    unit.textContent = 'ms';
  };

  // =====================================================================
  //  histogram: the 8 period buckets
  // =====================================================================

  // Bucket bounds from config.h (CFG_TIMING_BUCKETS_US), as readable labels.
  const BUCKET_LABELS = [
    '<9.0', '9.9', '10.0', '10.1', '10.5', '11.0', '20', '20+'
  ];

  function Histogram(svg) {
    this.svg = svg;
    this.w = 320;
    this.h = 92;
    this.pad = { l: 6, r: 6, t: 8, b: 16 };
    this.build();
  }

  Histogram.prototype.build = function () {
    const svg = this.svg;
    svg.textContent = '';
    const g = el('g', {}, svg);
    this.bars = [];
    this.vals = [];
    const innerW = this.w - this.pad.l - this.pad.r;
    const bw = innerW / 8;

    for (let i = 0; i < 8; i++) {
      const x = this.pad.l + i * bw;
      el('rect', {
        x: x + 1.5, y: this.pad.t, width: bw - 3,
        height: this.h - this.pad.t - this.pad.b, rx: 2, fill: '#131822'
      }, g);
      // The last two buckets are over the deadline, so they are drawn red:
      // anything landing there is the thing we are claiming does not happen.
      this.bars.push(el('rect', {
        x: x + 1.5, width: bw - 3, height: 0, rx: 2,
        y: this.h - this.pad.b,
        fill: i >= 6 ? '#ff3b30' : (i === 5 ? '#ffb020' : '#27c4f5'),
        opacity: '.85'
      }, g));
      const lab = el('text', {
        x: x + bw / 2, y: this.h - 5, 'text-anchor': 'middle',
        fill: '#5d6a80', 'font-size': 7.5, 'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
      }, g);
      lab.textContent = BUCKET_LABELS[i];
      this.vals.push(el('text', {
        x: x + bw / 2, y: this.pad.t - 1, 'text-anchor': 'middle',
        fill: '#93a0b8', 'font-size': 7.5, 'font-family': "ui-monospace, 'Cascadia Mono', Menlo, Consolas, monospace"
      }, g));
    }
  };

  Histogram.prototype.set = function (hist) {
    if (!hist || !hist.length) return;
    // Log scale: the on-target bucket holds thousands of samples and the
    // outliers hold single digits. On a linear scale the interesting bars
    // would be invisible, which defeats the point of showing a histogram.
    const max = Math.max.apply(null, hist);
    const innerH = this.h - this.pad.t - this.pad.b;
    const denom = Math.log10(max + 1) || 1;

    for (let i = 0; i < 8; i++) {
      const v = hist[i] || 0;
      const k = v > 0 ? Math.log10(v + 1) / denom : 0;
      const h = Math.max(v > 0 ? 2 : 0, innerH * k);
      this.bars[i].setAttribute('height', h);
      this.bars[i].setAttribute('y', this.pad.t + innerH - h);
      this.vals[i].textContent = v ? String(v) : '';
    }
  };

  global.PeriodChart = PeriodChart;
  global.Histogram = Histogram;
})(window);
