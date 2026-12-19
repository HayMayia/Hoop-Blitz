/* =========================================================================
 * OVERDRIVE — HOOP BLITZ  |  server_dashboard/server.js
 * =========================================================================
 * Single-file home server: Node.js + Express.
 *   POST /api/event     - ingest JSON telemetry from Node A (38-pin)
 *   GET  /api/state     - full live state (polled by the dashboard, 1 s)
 *   POST /api/admin/wipe - operator "new shift" high-score wipe
 *   GET  /              - live OVERDRIVE retro-arcade dashboard
 *
 * Run:  node server.js        (PORT env var overrides 8080)
 * Persists high score + leaderboard to ./data.json
 * ========================================================================= */
'use strict';

const express = require('express');
const fs = require('fs');
const path = require('path');

const app = express();
const PORT = parseInt(process.env.PORT || '8080', 10);
const DATA_FILE = path.join(__dirname, 'data.json');

app.use(express.json({ limit: '256kb' }));
app.use((req, res, next) => {
  res.setHeader('Access-Control-Allow-Origin', '*');
  res.setHeader('Access-Control-Allow-Headers', 'Content-Type');
  if (req.method === 'OPTIONS') return res.sendStatus(204);
  next();
});

/* ------------------------------------------------------------------ state */
const state = {
  live: {
    state: 'IDLE',            // IDLE | COUNTDOWN | ACTIVE | SUDDEN_DEATH | GAME_OVER
    mode: 'standard',         // standard | sudden_death
    score: 0,
    streak: 0,
    timer_sec: 0,
    round_ms: 30000,
    started_at: 0
  },
  highScore: 0,
  leaderboard: [],            // [{ score, ts, mode }]
  nodes: {
    a: { online: false, last_seen: 0, rssi: 0, uptime_ms: 0, post_fails: 0, post_drops: 0 },
    b: { online: false, last_seen: 0, uptime_ms: 0, lidar_cm: 0, lidar_ok: false }
  },
  events: []                  // [{ ts, type, text }]
};

function loadPersist() {
  try {
    const d = JSON.parse(fs.readFileSync(DATA_FILE, 'utf8'));
    if (typeof d.highScore === 'number') state.highScore = d.highScore;
    if (Array.isArray(d.leaderboard)) state.leaderboard = d.leaderboard;
    console.log('[DATA] Loaded high score %d from data.json', state.highScore);
  } catch (_) { /* first run */ }
}

let saveTimer = null;
function persist() {
  if (saveTimer) return;
  saveTimer = setTimeout(() => {
    saveTimer = null;
    try {
      fs.writeFileSync(DATA_FILE, JSON.stringify({
        highScore: state.highScore,
        leaderboard: state.leaderboard
      }, null, 2));
    } catch (e) { console.error('[DATA] persist failed:', e.message); }
  }, 250);
}

function logEvent(type, text) {
  state.events.unshift({ ts: Date.now(), type, text });
  if (state.events.length > 200) state.events.length = 200;
  console.log('[EVENT] %-12s %s', type, text);
}

const NODE_ONLINE_MS = 15000;

function nodeOnline(which) {
  return (Date.now() - state.nodes[which].last_seen) < NODE_ONLINE_MS;
}

/* ------------------------------------------------------------- ingest API */
app.post('/api/event', (req, res) => {
  const ev = req.body || {};
  const now = Date.now();
  const a = state.nodes.a;
  a.last_seen = now;
  a.online = true;

  switch (ev.type) {
    case 'game_start': {
      state.live.mode = ev.mode === 'sudden_death' ? 'sudden_death' : 'standard';
      state.live.state = 'COUNTDOWN';
      state.live.score = 0;
      state.live.streak = 0;
      state.live.round_ms = ev.round_ms || 30000;
      state.live.timer_sec = Math.round(state.live.round_ms / 1000) + 3;
      state.live.started_at = now;
      logEvent('game', (state.live.mode === 'sudden_death'
        ? 'SUDDEN DEATH round armed - one shot decides it'
        : 'Round started (' + Math.round(state.live.round_ms / 1000) + 's)'));
      break;
    }
    case 'score': {
      state.live.score = ev.score || 0;
      state.live.streak = ev.streak || 1;
      logEvent('basket', 'Basket! score ' + state.live.score
        + (state.live.streak >= 2 ? ' - COMBO x' + state.live.streak : '')
        + (ev.dist_cm ? ' (' + ev.dist_cm + 'cm)' : ''));
      break;
    }
    case 'game_over': {
      state.live.state = 'GAME_OVER';
      state.live.score = ev.final_score || 0;
      const sc = ev.final_score || 0;
      if (sc > state.highScore) state.highScore = sc;
      if (sc > 0) {
        state.leaderboard.push({ score: sc, ts: now, mode: ev.mode || 'standard' });
        state.leaderboard.sort((x, y) => y.score - x.score);
        if (state.leaderboard.length > 10) state.leaderboard.length = 10;
      }
      persist();
      logEvent(ev.new_high ? 'high' : 'game',
        'Game over - ' + sc + ' pts'
        + (ev.new_high ? ' - NEW HIGH SCORE!' : '')
        + (ev.duration_ms ? ' (' + Math.round(ev.duration_ms / 1000) + 's)' : ''));
      break;
    }
    case 'heartbeat': {
      a.rssi = ev.wifi_rssi || 0;
      a.uptime_ms = ev.uptime_ms || 0;
      a.post_fails = ev.post_fails || 0;
      a.post_drops = ev.post_drops || 0;
      if (typeof ev.score === 'number') state.live.score = ev.score;
      if (typeof ev.state === 'string') {
        const s = ev.state.toUpperCase();
        if (s === 'IDLE' || s === 'COUNTDOWN' || s === 'ACTIVE' ||
            s === 'SUDDEN_DEATH' || s === 'GAME_OVER') state.live.state = s;
      }
      if (typeof ev.timer_sec === 'number') state.live.timer_sec = ev.timer_sec;

      const b = state.nodes.b;
      const wasOnline = nodeOnline('b');
      if (ev.node_b_online === true) {
        b.last_seen = now;
        b.uptime_ms = ev.node_b_uptime_ms || 0;
        b.lidar_cm = ev.node_b_lidar_cm || 0;
        if (!wasOnline) logEvent('node', 'Node B (30-pin hoop) is ONLINE');
      } else if (wasOnline) {
        b.last_seen = 0;
        logEvent('node', 'Node B (30-pin hoop) went offline');
      }
      break;
    }
    case 'mode_change': {
      state.live.round_ms = ev.round_ms || state.live.round_ms;
      logEvent('game', 'Round length set to ' + Math.round(state.live.round_ms / 1000) + 's');
      break;
    }
    case 'high_score_wipe': {
      state.highScore = 0;
      state.leaderboard = [];
      persist();
      logEvent('high', 'HIGH SCORE WIPED - fresh board for the new shift');
      break;
    }
    default:
      logEvent('sys', 'Unknown event: ' + (ev.type || '?'));
  }

  res.json({ ok: true });
});

app.get('/api/state', (req, res) => {
  const live = Object.assign({}, state.live);
  // derive remaining seconds when Node A is not streaming timer_sec
  if (live.state === 'ACTIVE' && live.started_at) {
    const elapsed = Date.now() - live.started_at - 3000;
    live.timer_sec = Math.max(0, Math.round((live.round_ms - elapsed) / 1000));
  } else if (live.state === 'SUDDEN_DEATH' && live.started_at) {
    const elapsed = Date.now() - live.started_at - 3000;
    live.timer_sec = Math.max(0, Math.round((20000 - elapsed) / 1000));
  }
  res.json({
    live,
    highScore: state.highScore,
    leaderboard: state.leaderboard,
    nodes: {
      a: Object.assign({}, state.nodes.a, { online: nodeOnline('a') }),
      b: Object.assign({}, state.nodes.b, { online: nodeOnline('b') })
    },
    events: state.events.slice(0, 60),
    server_uptime_ms: Math.round(process.uptime() * 1000)
  });
});

app.post('/api/admin/wipe', (req, res) => {
  state.highScore = 0;
  state.leaderboard = [];
  persist();
  logEvent('high', 'HIGH SCORE WIPED from dashboard - fresh board');
  res.json({ ok: true });
});

/* ------------------------------------------------------------- dashboard */
app.get('/', (req, res) => {
  res.type('html').send(DASHBOARD_HTML);
});

const DASHBOARD_HTML = `<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>OVERDRIVE - HOOP BLITZ</title>
<style>
  :root {
    --charcoal: #141416;
    --charcoal2: #1d1d21;
    --panel: #232329;
    --wood: #8b5a2b;
    --wood2: #a9743f;
    --evergreen: #0f3d2e;
    --cyan: #00e5ff;
    --orange: #ff7a1a;
    --magenta: #ff2d95;
    --gold: #ffc400;
    --grey: #8f8fa3;
  }
  * { box-sizing: border-box; margin: 0; padding: 0; }
  body {
    background: var(--charcoal);
    background-image:
      repeating-linear-gradient(0deg, rgba(255,255,255,0.012) 0 2px, transparent 2px 4px);
    color: #eee;
    font-family: "Lucida Console", Monaco, "Courier New", monospace;
    min-height: 100vh;
    padding-bottom: 30px;
  }
  header {
    background: linear-gradient(180deg, var(--wood2), var(--wood) 45%, #5f3c1a);
    border-bottom: 5px solid var(--evergreen);
    box-shadow: 0 4px 0 var(--gold), 0 8px 24px rgba(0,0,0,.6);
    padding: 18px 22px 14px;
    text-align: center;
  }
  header h1 {
    font-size: clamp(22px, 5vw, 44px);
    letter-spacing: 6px;
    color: var(--gold);
    text-shadow: 3px 3px 0 #000, 0 0 18px rgba(255,196,0,.5);
    font-weight: 900;
  }
  header .tag {
    margin-top: 6px;
    font-size: clamp(10px, 2.2vw, 16px);
    letter-spacing: 2px;
    color: #ffe9c9;
    text-transform: uppercase;
  }
  header .high-banner {
    margin: 12px auto 2px;
    display: inline-block;
    background: var(--charcoal2);
    border: 3px solid var(--gold);
    border-radius: 10px;
    padding: 8px 26px;
    box-shadow: 0 0 16px rgba(255,196,0,.35);
  }
  header .high-banner .lbl { color: var(--magenta); letter-spacing: 3px; font-size: 12px; }
  header .high-banner .val { color: var(--gold); font-size: 34px; font-weight: 900; }
  .wrap { max-width: 1180px; margin: 22px auto; padding: 0 16px;
          display: grid; grid-template-columns: 1.15fr 1fr; gap: 18px; }
  @media (max-width: 900px) { .wrap { grid-template-columns: 1fr; } }
  .panel {
    background: var(--panel);
    border: 3px solid var(--evergreen);
    border-radius: 12px;
    box-shadow: 0 6px 0 rgba(0,0,0,.45);
    overflow: hidden;
  }
  .panel h2 {
    background: var(--charcoal2);
    color: var(--cyan);
    font-size: 13px;
    letter-spacing: 3px;
    padding: 10px 14px;
    border-bottom: 2px solid var(--evergreen);
    text-transform: uppercase;
  }
  .live { display: flex; flex-wrap: wrap; gap: 14px; padding: 18px; align-items: stretch; }
  .scorebox {
    flex: 1 1 180px;
    background: var(--charcoal2);
    border: 3px solid var(--cyan);
    border-radius: 10px;
    text-align: center;
    padding: 16px 8px 10px;
    box-shadow: inset 0 0 26px rgba(0,229,255,.14);
  }
  .scorebox .lbl { color: var(--orange); letter-spacing: 3px; font-size: 11px; }
  .scorebox .big { color: var(--cyan); font-size: 64px; font-weight: 900;
                   text-shadow: 0 0 22px rgba(0,229,255,.55); line-height: 1.1; }
  .side { flex: 1 1 150px; display: flex; flex-direction: column; gap: 10px; }
  .pill {
    text-align: center; padding: 10px 6px; border-radius: 8px;
    font-size: 13px; letter-spacing: 2px; border: 2px solid var(--grey);
  }
  .pill.idle { color: var(--grey); }
  .pill.countdown { color: var(--gold); border-color: var(--gold); }
  .pill.active { color: var(--cyan); border-color: var(--cyan);
                 box-shadow: 0 0 14px rgba(0,229,255,.35); }
  .pill.sudden_death { color: var(--magenta); border-color: var(--magenta);
                       box-shadow: 0 0 14px rgba(255,45,149,.45);
                       animation: pulse 1s infinite; }
  .pill.game_over { color: var(--orange); border-color: var(--orange); }
  @keyframes pulse { 50% { opacity: .55; } }
  .timer { font-size: 26px; }
  .meta { color: var(--grey); font-size: 11px; letter-spacing: 1px; }
  table.lb { width: 100%; border-collapse: collapse; }
  table.lb td, table.lb th { padding: 8px 12px; font-size: 13px; text-align: left;
                             border-bottom: 1px solid #2e2e36; }
  table.lb th { color: var(--orange); letter-spacing: 2px; font-size: 11px; }
  .rank1 { color: var(--gold); font-weight: 900; }
  .rank2 { color: #cfd3dd; font-weight: 900; }
  .rank3 { color: var(--wood2); font-weight: 900; }
  .nodes { display: flex; gap: 14px; padding: 16px; flex-wrap: wrap; }
  .nodecard {
    flex: 1 1 220px; background: var(--charcoal2); border-radius: 10px;
    border: 2px solid var(--evergreen); padding: 12px 14px;
  }
  .nodecard .name { font-size: 12px; letter-spacing: 2px; color: var(--gold); }
  .dot { display: inline-block; width: 12px; height: 12px; border-radius: 50%;
         margin-right: 8px; vertical-align: middle; }
  .dot.on { background: #29e07a; box-shadow: 0 0 10px #29e07a; }
  .dot.off { background: #ff4757; box-shadow: 0 0 10px #ff4757; }
  .nodecard .st { font-size: 15px; margin: 8px 0 4px; }
  .logwrap { max-height: 420px; padding: 0; overflow-y: auto; }
  .logrow { display: flex; gap: 10px; padding: 8px 14px; font-size: 12px;
            border-bottom: 1px solid #2b2b33; }
  .logrow .t { color: var(--grey); white-space: nowrap; }
  .badge { padding: 1px 8px; border-radius: 5px; font-size: 10px; letter-spacing: 1px;
           white-space: nowrap; }
  .b-basket { background: rgba(0,229,255,.15); color: var(--cyan); }
  .b-game   { background: rgba(255,122,26,.15); color: var(--orange); }
  .b-high   { background: rgba(255,196,0,.15); color: var(--gold); }
  .b-node   { background: rgba(255,45,149,.15); color: var(--magenta); }
  .b-sys    { background: rgba(143,143,163,.15); color: var(--grey); }
  .wipebtn {
    margin: 0 16px 16px; background: transparent; color: var(--gold);
    border: 2px solid var(--gold); border-radius: 8px; padding: 8px 18px;
    font-family: inherit; letter-spacing: 2px; font-size: 11px; cursor: pointer;
  }
  .wipebtn:hover { background: var(--gold); color: #111; }
  footer { text-align: center; color: var(--grey); font-size: 10px;
           letter-spacing: 2px; padding: 18px; }
</style>
</head>
<body>
<header>
  <h1>OVERDRIVE</h1>
  <div class="tag">THE BEST OF THE BEST &nbsp;&mdash;&nbsp; FOOD, GAMES AND A WHOLE LOT OF FUN</div>
  <div class="high-banner">
    <div class="lbl">BEAT THE HIGH SCORE</div>
    <div class="val" id="hsVal">0</div>
  </div>
</header>

<div class="wrap">
  <div>
    <div class="panel" style="margin-bottom:18px">
      <h2>Live &mdash; HOOP BLITZ</h2>
      <div class="live">
        <div class="scorebox">
          <div class="lbl">SCORE</div>
          <div class="big" id="liveScore">0</div>
          <div class="meta" id="streak">streak &mdash;</div>
        </div>
        <div class="side">
          <div class="pill idle" id="statePill">IDLE</div>
          <div class="pill timer" id="timerPill">--:--</div>
          <div class="pill" id="modePill" style="border-color:var(--evergreen); color:var(--gold)">STANDARD ROUND</div>
        </div>
      </div>
    </div>

    <div class="panel">
      <h2>Node Status</h2>
      <div class="nodes">
        <div class="nodecard">
          <div class="name">NODE A &mdash; 38-PIN CONTROL + TFT + WI-FI</div>
          <div class="st"><span class="dot off" id="dotA"></span><span id="stA">OFFLINE</span></div>
          <div class="meta" id="metaA">last seen &mdash;</div>
        </div>
        <div class="nodecard">
          <div class="name">NODE B &mdash; 30-PIN HOOP LIDAR + 7-SEG</div>
          <div class="st"><span class="dot off" id="dotB"></span><span id="stB">OFFLINE</span></div>
          <div class="meta" id="metaB">last seen &mdash;</div>
        </div>
      </div>
      <button class="wipebtn" onclick="wipe()">NEW SHIFT &mdash; WIPE HIGH SCORE</button>
    </div>
  </div>

  <div>
    <div class="panel" style="margin-bottom:18px">
      <h2>Session Leaderboard</h2>
      <table class="lb">
        <thead><tr><th>#</th><th>SCORE</th><th>MODE</th><th>WHEN</th></tr></thead>
        <tbody id="lbBody"><tr><td colspan="4" class="meta">No rounds played yet</td></tr></tbody>
      </table>
    </div>

    <div class="panel">
      <h2>Real-Time Event Log</h2>
      <div class="logwrap" id="logWrap"></div>
    </div>
  </div>
</div>

<footer>OVERDRIVE HOOP BLITZ TELEMETRY &mdash; ESP-NOW + WI-FI &mdash; SESSION BOARD</footer>

<script>
function fmtAgo(ms) {
  if (!ms) return 'never';
  var s = Math.max(0, Math.round((Date.now() - ms) / 1000));
  if (s < 60) return s + 's ago';
  var m = Math.floor(s / 60);
  if (m < 60) return m + 'm ago';
  return Math.floor(m / 60) + 'h ago';
}
function fmtClock(ms) {
  if (!ms) return '--:--';
  var d = new Date(ms);
  return d.toLocaleTimeString();
}
function mmss(sec) {
  sec = Math.max(0, sec | 0);
  var m = Math.floor(sec / 60), s = sec % 60;
  return (m < 10 ? '0' : '') + m + ':' + (s < 10 ? '0' : '') + s;
}
function el(id) { return document.getElementById(id); }

function render(st) {
  el('hsVal').textContent = st.highScore;
  el('liveScore').textContent = st.live.score;
  el('streak').textContent = st.live.streak >= 2
    ? 'COMBO x' + st.live.streak + '!' : 'streak ' + (st.live.streak || 0);

  var p = el('statePill');
  p.className = 'pill ' + st.live.state.toLowerCase();
  p.textContent = st.live.state.replace('_', ' ');

  el('timerPill').textContent =
    (st.live.state === 'ACTIVE' || st.live.state === 'SUDDEN_DEATH' || st.live.state === 'COUNTDOWN')
      ? mmss(st.live.timer_sec) : '--:--';
  el('modePill').textContent =
    st.live.mode === 'sudden_death' ? 'SUDDEN DEATH - ONE SHOT' : 'STANDARD ROUND';

  el('dotA').className = 'dot ' + (st.nodes.a.online ? 'on' : 'off');
  el('stA').textContent = st.nodes.a.online ? 'ONLINE' : 'OFFLINE';
  el('metaA').textContent = 'last seen ' + fmtAgo(st.nodes.a.last_seen)
    + (st.nodes.a.rssi ? ' | rssi ' + st.nodes.a.rssi + ' dBm' : '')
    + ' | up ' + fmtAgo(Date.now() - st.nodes.a.uptime_ms);

  el('dotB').className = 'dot ' + (st.nodes.b.online ? 'on' : 'off');
  el('stB').textContent = st.nodes.b.online ? 'ONLINE' : 'OFFLINE';
  el('metaB').textContent = 'last seen ' + fmtAgo(st.nodes.b.last_seen)
    + (st.nodes.b.lidar_cm ? ' | lidar ' + st.nodes.b.lidar_cm + ' cm' : '');

  var lb = el('lbBody');
  lb.innerHTML = '';
  if (!st.leaderboard.length) {
    lb.innerHTML = '<tr><td colspan="4" class="meta">No rounds played yet</td></tr>';
  } else {
    st.leaderboard.forEach(function (row, i) {
      var tr = document.createElement('tr');
      var cls = i === 0 ? 'rank1' : (i === 1 ? 'rank2' : (i === 2 ? 'rank3' : ''));
      tr.innerHTML = '<td class="' + cls + '">' + (i + 1) + '</td>'
        + '<td class="' + cls + '">' + row.score + '</td>'
        + '<td>' + (row.mode === 'sudden_death' ? 'SUDDEN DEATH' : 'STANDARD') + '</td>'
        + '<td class="meta">' + fmtClock(row.ts) + '</td>';
      lb.appendChild(tr);
    });
  }

  var log = el('logWrap');
  log.innerHTML = '';
  st.events.forEach(function (e) {
    var div = document.createElement('div');
    div.className = 'logrow';
    var badgeClass = 'b-sys';
    if (e.type === 'basket') badgeClass = 'b-basket';
    else if (e.type === 'game') badgeClass = 'b-game';
    else if (e.type === 'high') badgeClass = 'b-high';
    else if (e.type === 'node') badgeClass = 'b-node';
    var t = document.createElement('span');
    t.className = 't';
    t.textContent = fmtClock(e.ts);
    var b = document.createElement('span');
    b.className = 'badge ' + badgeClass;
    b.textContent = e.type.toUpperCase();
    var m = document.createElement('span');
    m.textContent = e.text;
    div.appendChild(t); div.appendChild(b); div.appendChild(m);
    log.appendChild(div);
  });
}

function refresh() {
  fetch('/api/state').then(function (r) { return r.json(); })
    .then(render)
    .catch(function () { /* server briefly down - keep last frame */ });
}
function wipe() {
  if (confirm('Wipe the session high score and leaderboard for a new shift?')) {
    fetch('/api/admin/wipe', { method: 'POST' }).then(refresh);
  }
}
refresh();
setInterval(refresh, 1000);
</script>
</body>
</html>`;

/* ------------------------------------------------------------------ start */
loadPersist();
app.listen(PORT, '0.0.0.0', () => {
  console.log('======================================================');
  console.log(' OVERDRIVE : HOOP BLITZ   telemetry server');
  console.log(' Dashboard : http://localhost:' + PORT + '/');
  console.log(' Ingest    : POST http://<this-pc-lan-ip>:' + PORT + '/api/event');
  console.log(' (set SERVER_URL in config.h to this PC LAN IP, then flash Node A)');
  console.log('======================================================');
});
