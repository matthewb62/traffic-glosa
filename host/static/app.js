/*
 * app.js -- the dashboard's wiring: WebSocket, state, controls, log.
 *
 * Responsibilities, deliberately kept apart from the drawing code:
 *   - one WebSocket to the server, reconnecting for ever
 *   - route each message to the hero view, the charts or the log
 *   - send commands, and show each control's ack
 *   - connection badges, with 3 s of silence counting as disconnected
 *     (the host rule from DESIGN.md section 7)
 *   - presentation mode
 *
 * One render loop on requestAnimationFrame drives all animation. Incoming
 * messages only update state; nothing draws from a socket callback, so a
 * burst of telemetry cannot cause a burst of layout work.
 */

(function () {
  'use strict';

  const $ = function (id) { return document.getElementById(id); };

  // ------------------------------------------------------------- state ---

  const state = {
    junction: { state: null, stats: null, rt: null },
    car: { pred: null, stats: null, rt: null },
    conn: null,
    pending: new Map()      // command id -> button element
  };

  const view = new JunctionView($('junctionSvg'));
  const periodChart = new PeriodChart($('periodChart'), { deadlineUs: 11000 });
  const histogram = new Histogram($('histChart'));

  // ------------------------------------------------------------- toast ---

  let toastTimer = null;
  function toast(text, bad) {
    const t = $('toast');
    t.textContent = text;
    t.classList.toggle('bad', !!bad);
    t.hidden = false;
    clearTimeout(toastTimer);
    toastTimer = setTimeout(function () { t.hidden = true; }, 2600);
  }

  // --------------------------------------------------------------- log ---

  const LOG_CAP = 400;
  const logRows = [];

  function logAdd(cls, text) {
    logRows.push({ cls: cls, text: text });
    while (logRows.length > LOG_CAP) logRows.shift();
    renderLog();
  }

  let logDirty = false;
  function renderLog() {
    // Coalesced: at 5 pred/s plus state and stats, re-rendering per message
    // would dominate the frame budget for no benefit.
    if (logDirty) return;
    logDirty = true;
    requestAnimationFrame(function () {
      logDirty = false;
      const body = $('logBody');
      const filter = $('logFilter').value.trim().toLowerCase();
      const atBottom = body.scrollTop + body.clientHeight >= body.scrollHeight - 30;

      const frag = document.createDocumentFragment();
      for (const row of logRows) {
        if (filter && row.text.toLowerCase().indexOf(filter) < 0) continue;
        const d = document.createElement('div');
        d.className = 'row ' + row.cls;
        d.textContent = row.text;
        frag.appendChild(d);
      }
      body.textContent = '';
      body.appendChild(frag);
      if (atBottom) body.scrollTop = body.scrollHeight;
    });
  }

  $('logFilter').addEventListener('input', renderLog);

  $('logToggle').addEventListener('click', function () {
    const body = $('logBody');
    const hidden = body.style.display === 'none';
    body.style.display = hidden ? '' : 'none';
    this.textContent = hidden ? 'hide' : 'show';
    this.setAttribute('aria-expanded', String(hidden));
  });

  function shouldLog(dev, msg) {
    // Heartbeats and the 5 Hz pred stream are hidden unless asked for,
    // otherwise the log is useless for spotting the thing you care about.
    if ($('logShowAll').checked) return true;
    const t = msg.t;
    if (t === 'hb' || t === 'pred') return false;
    if (t === 'stats') return (msg.misses || 0) > 0;
    return true;
  }

  // ---------------------------------------------------------- messages ---

  function onDeviceMessage(dev, msg) {
    const t = msg.t;

    if (dev === 'junction') {
      if (t === 'state') {
        state.junction.state = msg;
        view.setState(msg);
        syncSliders(msg);
      } else if (t === 'stats') {
        state.junction.stats = msg;
        periodChart.push(msg);
        histogram.set(msg.hist);
        updateTimingPanel(msg);
      } else if (t === 'rt') {
        state.junction.rt = msg;
        renderRt('junction', msg);
      }
    } else if (dev === 'car') {
      if (t === 'pred') {
        state.car.pred = msg;
        view.noteLdrRange(msg.raw);
        view.setPred(msg);
      } else if (t === 'stats') {
        state.car.stats = msg;
      } else if (t === 'rt') {
        state.car.rt = msg;
        renderRt('car', msg);
      }
    }

    if (t === 'ack') {
      resolveAck(msg);
    }

    if (shouldLog(dev, msg)) {
      const cls = (dev === 'junction' ? 'j' : 'c') +
        (msg.ok === false ? ' err' : '');
      logAdd(cls, JSON.stringify(msg));
    }
  }

  // ------------------------------------------------------ timing panel ---

  function updateTimingPanel(s) {
    const misses = s.misses || 0;
    const el = $('missCount');
    el.textContent = misses;
    el.className = 'num ' + (misses ? 'bad' : 'ok');

    $('pMin').textContent = fmtUs(s.period_us && s.period_us.min);
    $('pAvg').textContent = fmtUs(s.period_us && s.period_us.avg);
    $('pMax').textContent = fmtUs(s.period_us && s.period_us.max);
    $('pExec').textContent = fmtUs(s.exec_us && s.exec_us.max);

    const loaded = !!s.load;
    $('loadFlag').hidden = !loaded;
    $('cardTiming').classList.toggle('loaded', loaded);
  }

  function fmtUs(v) {
    return (typeof v === 'number') ? (v / 1000).toFixed(2) + ' ms' : '--';
  }

  // --------------------------------------------------------- resources ---

  function renderRt(dev, msg) {
    $('rtTag').textContent = dev;
    const tbody = $('rtTable').querySelector('tbody');
    tbody.textContent = '';

    const tasks = (msg.tasks || []).slice().sort(function (a, b) {
      return (b.prio || 0) - (a.prio || 0);
    });

    for (const task of tasks) {
      const tr = document.createElement('tr');
      const name = task.name || '?';
      // Our own real-time tasks, the hog and the idle tasks are coloured
      // differently: the point of this table is that priority 10 uses almost
      // nothing while priority 1 eats the rest.
      if (/^(lights|sensor|predict|pedestrian|indicator)$/.test(name)) tr.className = 'rt';
      else if (name === 'load') tr.className = 'hog';
      else if (/^IDLE/.test(name)) tr.className = 'idle';

      const cpu = typeof task.cpu === 'number' ? task.cpu : 0;
      tr.innerHTML =
        '<td>' + esc(name) + '</td>' +
        '<td class="n">' + (task.prio != null ? task.prio : '-') + '</td>' +
        '<td class="n">' + (task.core != null && task.core >= 0 ? task.core : '-') + '</td>' +
        '<td><span class="cpubar"><i style="width:' +
          Math.max(0, Math.min(100, cpu)).toFixed(1) + '%"></i>' +
          '<span>' + cpu.toFixed(1) + '</span></span></td>' +
        '<td class="n">' + (task.stack_free != null ? task.stack_free : '-') + '</td>';
      tbody.appendChild(tr);
    }
    if (!tasks.length) {
      tbody.innerHTML = '<tr><td colspan="5" class="muted">no tasks reported</td></tr>';
    }
  }

  function esc(s) {
    return String(s).replace(/[&<>"]/g, function (c) {
      return { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c];
    });
  }

  // ----------------------------------------------------------- badges ----

  function renderBadges(conn) {
    if (!conn) return;
    const host = $('badges');
    host.textContent = '';
    ['junction', 'car'].forEach(function (dev) {
      const c = conn[dev] || {};
      const b = document.createElement('div');
      b.className = 'bdg' + (c.stale ? ' stale' : '');
      const age = (c.hb_ms == null) ? '--' : (c.hb_ms / 1000).toFixed(1) + 's';
      b.innerHTML =
        '<span class="who">' + dev + '</span>' +
        '<span class="pip ' + (c.serial ? 'on' : 'bad') + '" title="serial"></span>ser' +
        '<span class="pip ' + (c.wifi ? 'on' : 'off') + '" title="wifi"></span>wifi' +
        '<span class="pip ' + (c.mqtt ? 'on' : 'off') + '" title="mqtt"></span>mqtt' +
        '<span class="age">' + age + '</span>';
      host.appendChild(b);
    });
  }

  // ---------------------------------------------------------- commands ---

  let ws = null;
  let wsUp = false;

  function send(dev, cmd, args, button) {
    if (!wsUp) {
      toast('not connected to the server', true);
      return;
    }
    ws.send(JSON.stringify({ dev: dev, cmd: cmd, args: args || {} }));
    if (button) {
      button.classList.remove('acked', 'failed');
      button.classList.add('pending');
      button._awaiting = { dev: dev, cmd: cmd };
    }
  }

  function noteSent(env) {
    // The server tells us which id it gave our command, so the ack that
    // comes back from the device can be matched to the button that sent it.
    for (const btn of document.querySelectorAll('button[data-cmd]')) {
      if (btn._awaiting && btn._awaiting.dev === env.dev &&
          btn._awaiting.cmd === env.cmd) {
        btn._awaiting = null;
        state.pending.set(env.id, btn);
        if (!env.ok) flagButton(btn, false, 'serial write failed');
        break;
      }
    }
  }

  function resolveAck(msg) {
    const btn = state.pending.get(msg.id);
    if (!btn) {
      // No button owns this id -- it came from a slider, or from console.py
      // on the same port. A failure still has to be visible.
      if (msg.ok === false) toast('rejected: ' + (msg.err || 'failed'), true);
      return;
    }
    state.pending.delete(msg.id);
    flagButton(btn, msg.ok !== false, msg.err);
  }

  function flagButton(btn, ok, err) {
    btn.classList.remove('pending');
    btn.classList.add(ok ? 'acked' : 'failed');
    if (!ok) toast('rejected: ' + (err || 'failed'), true);
    setTimeout(function () { btn.classList.remove('acked', 'failed'); }, 1400);
  }

  for (const btn of document.querySelectorAll('button[data-cmd]')) {
    btn.addEventListener('click', function () {
      let args = {};
      if (this.dataset.args) {
        try { args = JSON.parse(this.dataset.args); } catch (e) { args = {}; }
      }
      send(this.dataset.dev, this.dataset.cmd, args, this);
    });
  }

  // ----------------------------------------------------- green sliders ---

  const APPROACHES = ['N', 'E', 'S', 'W'];
  const sliders = [];

  (function buildSliders() {
    const host = $('sliders');
    APPROACHES.forEach(function (a, i) {
      const wrap = document.createElement('div');
      wrap.className = 'slider';
      wrap.innerHTML =
        '<div class="top"><span>' + a + ' green</span><span class="v">5.0 s</span></div>' +
        '<input type="range" min="2000" max="30000" step="500" value="5000">';
      host.appendChild(wrap);

      const input = wrap.querySelector('input');
      const label = wrap.querySelector('.v');
      const rec = { approach: a, input: input, label: label, userHeld: false };
      sliders.push(rec);

      input.addEventListener('input', function () {
        label.textContent = (input.value / 1000).toFixed(1) + ' s';
        rec.userHeld = true;
      });
      // Sent on release, not on every drag step: a slider dragged across its
      // range would otherwise fire 50 commands at a board whose cmd_q is 8
      // deep, and most of them would be acked "busy".
      const commit = function () {
        rec.userHeld = false;
        send('junction', 'set_timing',
             { approach: a, green_ms: parseInt(input.value, 10) }, null);
        toast(a + ' green -> ' + (input.value / 1000).toFixed(1) + ' s, from its next green');
      };
      input.addEventListener('change', commit);
    });
  })();

  function syncSliders(st) {
    // Follow the device, except while someone is dragging.
    if (!st || !st.green_ms) return;
    sliders.forEach(function (rec, i) {
      const v = st.green_ms[i];
      if (typeof v !== 'number' || rec.userHeld) return;
      if (parseInt(rec.input.value, 10) !== v) {
        rec.input.value = v;
        rec.label.textContent = (v / 1000).toFixed(1) + ' s';
      }
    });
  }

  // --------------------------------------------------------- websocket ---

  function connect() {
    const proto = location.protocol === 'https:' ? 'wss' : 'ws';
    ws = new WebSocket(proto + '://' + location.host + '/ws');

    ws.onopen = function () {
      wsUp = true;
      $('wsDot').className = 'dot-live up';
      logAdd('tx', 'dashboard connected');
    };

    ws.onclose = function () {
      wsUp = false;
      $('wsDot').className = 'dot-live down';
      // Reconnect for ever: the server may be restarted mid-session and the
      // page should pick it back up without anyone touching the browser.
      setTimeout(connect, 1200);
    };

    ws.onerror = function () { /* onclose always follows; nothing to do */ };

    ws.onmessage = function (ev) {
      let env;
      try { env = JSON.parse(ev.data); } catch (e) { return; }

      switch (env.ch) {
        case 'hello':
          state.conn = env.conn;
          renderBadges(env.conn);
          // Catch up on everything the server already knew.
          for (const key in env.snapshot || {}) {
            const sep = key.indexOf(':');
            onDeviceMessage(key.slice(0, sep), env.snapshot[key]);
          }
          break;
        case 'conn':
          state.conn = env.conn;
          renderBadges(env.conn);
          break;
        case 'junction':
        case 'car':
          onDeviceMessage(env.ch, env.msg);
          break;
        case 'sent':
          noteSent(env);
          logAdd('tx', '> ' + env.line);
          break;
        case 'rejected':
          toast(env.err, true);
          logAdd('err', 'rejected: ' + env.cmd + ' -- ' + env.err);
          break;
        case 'log':
          logAdd((env.dev === 'junction' ? 'j' : 'c'), env.text);
          break;
        default:
          break;
      }
    };
  }

  // -------------------------------------------------- presentation mode --

  document.addEventListener('keydown', function (e) {
    if (e.target && /^(INPUT|TEXTAREA)$/.test(e.target.tagName)) return;
    const k = e.key.toLowerCase();
    if (k === 'p') {
      document.body.classList.toggle('present');
      toast(document.body.classList.contains('present')
        ? 'presentation mode -- P to exit' : 'panels back');
    } else if (k === 'f') {
      // Handy on a projector: real full-screen on top of presentation mode.
      if (document.fullscreenElement) document.exitFullscreen();
      else document.documentElement.requestFullscreen().catch(function () {});
    }
  });

  // ------------------------------------------------------- render loop ---

  let lastFrame = performance.now();
  function frame(now) {
    const dt = Math.min(80, now - lastFrame);   // clamp after a tab switch
    lastFrame = now;
    view.frame(dt);
    requestAnimationFrame(frame);
  }

  connect();
  requestAnimationFrame(frame);
})();
