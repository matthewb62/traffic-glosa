/*
 * app.js -- wiring: WebSocket, tabs, the one card, the four buttons, and the
 * Engineering panels.
 *
 * The server protocol is unchanged. Messages only update state; one
 * requestAnimationFrame loop does the drawing, so a burst of telemetry cannot
 * turn into a burst of layout work.
 */

(function () {
  'use strict';

  const $ = function (id) { return document.getElementById(id); };

  const view = new JunctionView($('map'));
  const chart = new PeriodChart($('periodChart'), { deadlineUs: 11000 });
  const hist = new Histogram($('histChart'));

  // The card sits in the map corner below the east road and is placed again
  // whenever the window changes size; on a short window it moves up so it
  // never sits under the floating dock.
  function placeCard() {
    if (document.body.dataset.tab !== 'junction') return;
    const card = $('card');
    view.anchorCard(card);
    const dock = $('bar').getBoundingClientRect().top;
    view.setFloor();
    const room = dock - 16;
    const r = card.getBoundingClientRect();
    if (r.bottom > room) {
      card.style.top = Math.max(16, parseFloat(card.style.top) - (r.bottom - room)) + 'px';
    }
  }
  function refreshEngineering() {
    if (document.body.dataset.tab !== 'engineering') return;
    chart.refresh();
    hist.refresh();
  }
  window.addEventListener('resize', function () { placeCard(); refreshEngineering(); });
  placeCard();

  // Mirrors of the junction's own flags, so the bottom bar shows real state
  // rather than what we last asked for.
  const ui = { running: false, broadcast: true, load: false };
  const pending = new Map();      // command id -> button

  // ----------------------------------------------------------- toast ----

  let toastTimer = null;
  function toast(msg, bad) {
    const t = $('toast');
    t.textContent = msg;
    t.classList.toggle('bad', !!bad);
    t.hidden = false;
    clearTimeout(toastTimer);
    toastTimer = setTimeout(function () { t.hidden = true; }, 2400);
  }

  // ------------------------------------------------------------ tabs ----

  for (const tab of document.querySelectorAll('.tab')) {
    tab.addEventListener('click', function () {
      document.body.dataset.tab = this.dataset.tab;
      for (const t of document.querySelectorAll('.tab')) {
        t.setAttribute('aria-current', String(t === this));
      }
      // History only polls the server while it is on screen.
      HistoryTab.setActive(this.dataset.tab === 'history');
      placeCard();
      refreshEngineering();
    });
  }

  // ------------------------------------------------------- the card -----

  // How long South's green has left, from the junction's own state message
  // (sent on every change and every 500 ms). Null unless South is green.
  let southState = null, southAt = 0;
  function greenLeftMs() {
    if (!southState) return null;
    return Math.max(0, southState.remaining_ms - (performance.now() - southAt));
  }

  function renderCard(p) {
    const eta = (p && p.eta_green_ms != null) ? p.eta_green_ms : null;
    const light = p ? p.light : null;
    const conf = p ? (p.conf || 0) : 0;
    const left = (light === 'GREEN') ? greenLeftMs() : null;

    // The number carries the card; its unit sits beside it, smaller.
    const big = $('countdown');
    const unit = $('cdUnit');
    if (light === 'GREEN' && left !== null) {
      // fills the pause while the car goes: the green counts down to red
      const s = left / 1000;
      big.textContent = s >= 10 ? s.toFixed(0) : s.toFixed(1);
      unit.textContent = 's of green left';
      big.classList.remove('unknown');
    } else if (light === 'GREEN') {
      big.textContent = 'Green';
      unit.textContent = '';
      big.classList.remove('unknown');
    } else if (eta === null) {
      big.textContent = '–';
      unit.textContent = '';
      big.classList.add('unknown');
    } else {
      const s = eta / 1000;
      big.textContent = s >= 10 ? s.toFixed(0) : s.toFixed(1);
      unit.textContent = 's to green';
      big.classList.remove('unknown');
    }

    // The lamp glyph shows the South light the car is watching.
    if (light) $('lamps').dataset.light = light;
    else delete $('lamps').dataset.light;

    const src = $('source');
    if (!p) src.textContent = 'Waiting for the car';
    else if (left !== null) src.textContent = 'Green time from the junction';
    else if (p.src === 'broadcast') src.textContent = 'Told by the junction';
    else if (conf > 0) src.textContent = 'Learned by the car';
    else src.textContent = 'Car is learning';

    const advice = adviceFor(eta, light, conf);
    if ($('advice').textContent !== advice) {
      $('advice').textContent = advice;
      placeCard();               // a longer line can make the card taller
    }
  }

  /*
   * One line of advice: the speed that gets the car to the stop line just as
   * South turns green. The distance is the car's on the map (junction.js):
   * a real unit gets it from GPS and a map, which is the part we stand in for.
   */
  function adviceFor(eta, light, conf) {
    if (light === 'GREEN') return 'Go';
    if (eta === null || conf <= 0) return 'Learning the junction';
    const d = view.distanceM();
    if (d !== null && d < 1) return 'Wait at the line';
    if (eta < 1500) return 'Hold your speed';

    const kmh = ((d === null ? 150 : d) / (eta / 1000)) * 3.6;
    if (kmh > 50) return 'Green before you arrive, keep your speed';
    if (kmh < 20) return 'Expect to stop';
    return 'Ease to ' + Math.round(kmh) + ' km/h to arrive on green';
  }

  // ------------------------------------------------- the four buttons ---

  function renderBar() {
    const run = $('btnRun');
    run.querySelector('b').textContent = ui.running ? 'Stop' : 'Start';
    run.querySelector('i').textContent = ui.running ? 'Running' : 'Stopped';
    run.classList.toggle('on', ui.running);

    const bc = $('btnBroadcast');
    bc.querySelector('i').textContent = ui.broadcast ? 'On' : 'Off';
    bc.classList.toggle('on', ui.broadcast);

    const ld = $('btnLoad');
    ld.querySelector('i').textContent = ui.load ? 'On' : 'Off';
    ld.classList.toggle('on', ui.load);
  }

  $('btnRun').addEventListener('click', function () {
    send('junction', ui.running ? 'stop' : 'start', {}, this);
  });
  $('btnBroadcast').addEventListener('click', function () {
    send('junction', 'broadcast', { broadcast: ui.broadcast ? 'off' : 'on' }, this);
  });
  $('btnLoad').addEventListener('click', function () {
    send('junction', 'load', { load: ui.load ? 'off' : 'on' }, this);
  });
  $('btnReset').addEventListener('click', function () {
    send('car', 'reset_model', {}, this);
  });

  // ----------------------------------------------- engineering panels ---

  function renderTiming(s) {
    const misses = s.misses || 0;
    const m = $('eMisses');
    m.textContent = misses;
    m.classList.toggle('bad', misses > 0);

    fig($('eAvg'), s.period_us && s.period_us.avg);
    fig($('eMax'), s.period_us && s.period_us.max);
    fig($('eExec'), s.exec_us && s.exec_us.max);

    const note = $('loadNote');
    note.textContent = s.load ? 'Load on' : 'Load off';
    note.classList.toggle('on', !!s.load);

    chart.push(s);
    hist.set(s.hist);
  }

  // A figure in milliseconds with its unit beside it, smaller.
  function fig(node, us) {
    node.textContent = (typeof us === 'number') ? (us / 1000).toFixed(2) : '–';
    if (typeof us === 'number') {
      const u = document.createElement('small');
      u.textContent = 'ms';
      node.appendChild(u);
    }
  }

  function renderRt(dev, msg) {
    const body = $('rtTable').querySelector('tbody');
    body.textContent = '';
    const tasks = (msg.tasks || []).slice().sort(function (a, b) {
      return (b.prio || 0) - (a.prio || 0);
    });
    for (const t of tasks) {
      const cpu = typeof t.cpu === 'number' ? t.cpu : 0;
      const tr = document.createElement('tr');
      tr.innerHTML =
        '<td>' + esc(t.name || '?') + '</td>' +
        '<td class="n">' + (t.prio != null ? t.prio : '–') + '</td>' +
        '<td class="n">' + (t.core != null && t.core >= 0 ? t.core : '–') + '</td>' +
        '<td><span class="cpu"><i style="width:' +
          (Math.max(0, Math.min(100, cpu)) * 0.6).toFixed(1) + 'px"></i>' +
          '<span>' + cpu.toFixed(1) + '</span></span></td>' +
        '<td class="n">' + (t.stack_free != null ? t.stack_free : '–') + '</td>';
      body.appendChild(tr);
    }
    if (!tasks.length) {
      body.innerHTML = '<tr><td colspan="5" class="dim">No tasks reported</td></tr>';
    }
  }

  function esc(s) {
    return String(s).replace(/[&<>"]/g, function (c) {
      return { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c];
    });
  }

  // -------------------------------------------------------------- log ---

  const LOG_CAP = 300;
  const rows = [];
  let logDirty = false;

  // Rendering is coalesced into one frame: at five predictions a second plus
  // state and stats, redrawing per message would dominate the frame budget.
  function renderLog() {
    if (logDirty) return;
    logDirty = true;
    requestAnimationFrame(function () {
      logDirty = false;
      const body = $('logBody');
      const filter = $('logFilter').value.trim().toLowerCase();
      const atEnd = body.scrollTop + body.clientHeight >= body.scrollHeight - 24;
      const frag = document.createDocumentFragment();
      for (const r of rows) {
        if (filter && r.text.toLowerCase().indexOf(filter) < 0) continue;
        const d = document.createElement('div');
        d.className = r.cls;
        d.textContent = r.text;
        frag.appendChild(d);
      }
      body.textContent = '';
      body.appendChild(frag);
      if (atEnd) body.scrollTop = body.scrollHeight;
    });
  }

  function logAdd(cls, text) {
    rows.push({ cls: cls, text: text });
    while (rows.length > LOG_CAP) rows.shift();
    renderLog();
  }

  $('logFilter').addEventListener('input', renderLog);
  $('logShowAll').addEventListener('change', renderLog);

  function shouldLog(msg) {
    if ($('logShowAll').checked) return true;
    if (msg.t === 'hb' || msg.t === 'pred') return false;
    if (msg.t === 'stats') return (msg.misses || 0) > 0;
    return true;
  }

  // --------------------------------------------------------- messages ---

  function onMessage(dev, msg) {
    if (dev === 'junction') {
      if (msg.t === 'state') {
        view.setState(msg);
        const southGreen = msg.approach === 'S' && msg.light === 'GREEN' && msg.running !== false;
        southState = southGreen ? msg : null;
        southAt = performance.now();
        ui.running = (msg.running !== false);
        ui.broadcast = (msg.broadcast !== false);
        ui.load = !!msg.load;
        renderBar();
        syncSliders(msg);
      } else if (msg.t === 'stats') {
        renderTiming(msg);
      } else if (msg.t === 'rt') {
        renderRt(dev, msg);
      }
    } else if (dev === 'car') {
      if (msg.t === 'pred') {
        view.setPred(msg);
        renderCard(msg);
      } else if (msg.t === 'rt') {
        renderRt(dev, msg);
      }
    }

    if (msg.t === 'ack') resolveAck(msg);
    if (shouldLog(msg)) {
      logAdd(msg.ok === false ? 'err' : '', JSON.stringify(msg));
    }
  }

  // ------------------------------------------------------- connection ---

  function renderConn(conn) {
    if (!conn) return;
    [['junction', 'connJunction'], ['car', 'connCar']].forEach(function (pair) {
      const c = conn[pair[0]] || {};
      const dot = $(pair[1]);
      const ok = c.serial && !c.stale;
      dot.className = 'cdot ' + (ok ? 'up' : 'down');
      const age = (c.hb_ms == null) ? 'no heartbeat' :
        (c.hb_ms / 1000).toFixed(1) + 's since heartbeat';
      // Details on hover only -- they are not worth screen space.
      // wifi_set false: no SSID in menuconfig, which is not a fault.
      const wifi = c.wifi_set === false ? 'WiFi not set up'
        : 'wifi ' + (c.wifi ? 'up' : 'down') + ', mqtt ' + (c.mqtt ? 'up' : 'down');
      dot.title = pair[0] + ': ' +
        (c.serial ? 'serial open' : 'serial closed') + ', ' + age + ', ' + wifi;
    });
  }

  // --------------------------------------------------------- commands ---

  let ws = null, wsUp = false;

  function send(dev, cmd, args, button) {
    if (!wsUp) { toast('Not connected to the server', true); return; }
    ws.send(JSON.stringify({ dev: dev, cmd: cmd, args: args || {} }));
    if (button) {
      button.classList.remove('ack', 'fail');
      button._await = dev + ':' + cmd;
    }
  }

  function noteSent(env) {
    const key = env.dev + ':' + env.cmd;
    for (const b of document.querySelectorAll('button')) {
      if (b._await === key) {
        b._await = null;
        pending.set(env.id, b);
        if (!env.ok) flag(b, false, 'serial write failed');
        break;
      }
    }
  }

  function resolveAck(msg) {
    const b = pending.get(msg.id);
    if (!b) {
      if (msg.ok === false) toast('Rejected: ' + (msg.err || 'failed'), true);
      return;
    }
    pending.delete(msg.id);
    flag(b, msg.ok !== false, msg.err);
  }

  function flag(b, ok, err) {
    b.classList.add(ok ? 'ack' : 'fail');
    if (!ok) toast('Rejected: ' + (err || 'failed'), true);
    setTimeout(function () { b.classList.remove('ack', 'fail'); }, 1100);
  }

  for (const b of document.querySelectorAll('button[data-cmd]')) {
    b.addEventListener('click', function () {
      let args = {};
      if (this.dataset.args) {
        try { args = JSON.parse(this.dataset.args); } catch (e) { args = {}; }
      }
      send(this.dataset.dev, this.dataset.cmd, args, this);
    });
  }

  // ---------------------------------------------------------- sliders ---

  const APPROACHES = ['N', 'E', 'S', 'W'];
  const NAMES = { N: 'North', E: 'East', S: 'South', W: 'West' };
  const sliders = [];

  (function () {
    const host = $('sliders');
    APPROACHES.forEach(function (a) {
      const wrap = document.createElement('div');
      wrap.className = 'slider';
      wrap.innerHTML =
        '<span>' + NAMES[a] + '</span>' +
        '<input type="range" min="2000" max="30000" step="500" value="5000" aria-label="' + NAMES[a] + ' green time">' +
        '<span class="v">5.0 s</span>';
      host.appendChild(wrap);

      const input = wrap.querySelector('input');
      const label = wrap.querySelector('.v');
      const rec = { input: input, label: label, held: false };
      sliders.push(rec);

      input.addEventListener('input', function () {
        label.textContent = (input.value / 1000).toFixed(1) + ' s';
        rec.held = true;
      });
      // On release, not per drag step: a dragged slider would otherwise fire
      // dozens of commands at a board whose queue is 8 deep.
      input.addEventListener('change', function () {
        rec.held = false;
        send('junction', 'set_timing',
             { approach: a, green_ms: parseInt(input.value, 10) }, null);
      });
    });
  })();

  function syncSliders(st) {
    if (!st || !st.green_ms) return;
    sliders.forEach(function (rec, i) {
      const v = st.green_ms[i];
      if (typeof v !== 'number' || rec.held) return;
      if (parseInt(rec.input.value, 10) !== v) {
        rec.input.value = v;
        rec.label.textContent = (v / 1000).toFixed(1) + ' s';
      }
    });
  }

  // -------------------------------------------------------- websocket ---

  function connect() {
    const proto = location.protocol === 'https:' ? 'wss' : 'ws';
    ws = new WebSocket(proto + '://' + location.host + '/ws');

    ws.onopen = function () { wsUp = true; };
    ws.onclose = function () {
      wsUp = false;
      renderConn({ junction: {}, car: {} });
      setTimeout(connect, 1200);     // the server may be restarted mid-demo
    };
    ws.onerror = function () { /* onclose always follows */ };

    ws.onmessage = function (ev) {
      let env;
      try { env = JSON.parse(ev.data); } catch (e) { return; }

      switch (env.ch) {
        case 'hello':
          renderConn(env.conn);
          for (const key in env.snapshot || {}) {
            const i = key.indexOf(':');
            onMessage(key.slice(0, i), env.snapshot[key]);
          }
          break;
        case 'conn':
          renderConn(env.conn);
          break;
        case 'junction':
        case 'car':
          onMessage(env.ch, env.msg);
          break;
        case 'sent':
          noteSent(env);
          logAdd('tx', env.line);
          break;
        case 'rejected':
          toast(env.err, true);
          logAdd('err', 'rejected: ' + env.cmd + ' - ' + env.err);
          break;
        case 'log':
          logAdd('', env.text);
          break;
        default:
          break;
      }
    };
  }

  // ------------------------------------------------------ render loop ---

  let last = performance.now();
  function frame(now) {
    const dt = Math.min(80, now - last);
    last = now;
    view.frame(dt);
    requestAnimationFrame(frame);
  }

  renderCard(null);
  renderBar();
  connect();
  requestAnimationFrame(frame);
})();
