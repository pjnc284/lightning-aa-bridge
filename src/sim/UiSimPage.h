#pragma once
// The browser page of ui-sim: the truck screen (the bridge's real overlay over a mock Android Auto picture) and the simulated truck's controls.
// Plain HTML + JS, no libraries; served from memory by ui-sim.
static const char* kUiSimPage = R"PAGE(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Lightning AA Bridge - UI simulator</title>
<style>
  :root { --bg:#0e1116; --panel:#171b22; --line:#2a313c; --text:#e6e9ee; --dim:#8b95a5; --accent:#2f81f7; --warm:#e3a008; }
  * { box-sizing: border-box; }
  body { margin:0; background:var(--bg); color:var(--text); font:14px/1.4 system-ui, -apple-system, "Segoe UI", sans-serif; display:flex; height:100vh; overflow:hidden; }
  #stage { flex:1; display:flex; align-items:center; justify-content:center; padding:16px; min-width:0; overflow:auto; }
  #bezel { background:#000; padding:14px; border-radius:18px; box-shadow:0 0 0 1px #222, 0 12px 40px rgba(0,0,0,.6); line-height:0; }
  #screen { display:block; touch-action:none; cursor:pointer; border-radius:4px; }
  #side { width:330px; flex:none; background:var(--panel); border-left:1px solid var(--line); overflow-y:auto; padding:14px 16px 24px; }
  h1 { font-size:15px; margin:0 0 2px; }
  .sub { color:var(--dim); font-size:12px; margin-bottom:12px; }
  h2 { font-size:11px; text-transform:uppercase; letter-spacing:.08em; color:var(--dim); margin:18px 0 8px; font-weight:600; }
  .seg { display:flex; flex-wrap:wrap; gap:4px; }
  .seg button { flex:1 1 auto; }
  button { background:#232a35; color:var(--text); border:1px solid var(--line); border-radius:7px; padding:6px 9px; font:inherit; cursor:pointer; }
  button:hover { border-color:#3c4655; }
  button.on { background:var(--accent); border-color:var(--accent); color:#fff; }
  .row { display:grid; grid-template-columns: 92px 1fr 54px; align-items:center; gap:8px; margin:6px 0; }
  .row label { color:var(--dim); }
  .row output { text-align:right; font-variant-numeric:tabular-nums; }
  input[type=range] { width:100%; accent-color:var(--accent); }
  .checks { display:flex; gap:16px; margin:6px 0; }
  .checks label { display:flex; align-items:center; gap:6px; cursor:pointer; }
  #readout { display:grid; grid-template-columns:1fr 1fr; gap:6px; }
  .tile { background:#11151b; border:1px solid var(--line); border-radius:8px; padding:6px 8px; }
  .tile .k { color:var(--dim); font-size:11px; }
  .tile .v { font-size:16px; font-variant-numeric:tabular-nums; }
  #cmd { width:100%; background:#11151b; color:var(--text); border:1px solid var(--line); border-radius:7px; padding:6px 8px; font:12px ui-monospace, monospace; }
  .hint { color:var(--dim); font-size:12px; margin-top:6px; }
  #conn { font-size:12px; }
  #conn.bad { color:#f85149; }
  select { background:#232a35; color:var(--text); border:1px solid var(--line); border-radius:7px; padding:5px; font:inherit; }
</style>
</head>
<body>
<div id="stage"><div id="bezel"><canvas id="screen" width="1042" height="1080"></canvas></div></div>
<div id="side">
  <h1>Lightning AA Bridge &middot; UI simulator</h1>
  <div class="sub">The real bridge UI, driven by a simulated truck. <span id="conn">connecting&hellip;</span></div>

  <div id="readout">
    <div class="tile"><div class="k">Speed</div><div class="v" id="r_mph">&ndash;</div></div>
    <div class="tile"><div class="k">Pack power</div><div class="v" id="r_kw">&ndash;</div></div>
    <div class="tile"><div class="k">Battery (displayed)</div><div class="v" id="r_soc">&ndash;</div></div>
    <div class="tile"><div class="k">Trip log</div><div class="v" id="r_trip">&ndash;</div></div>
  </div>

  <h2>Scenario</h2>
  <div class="seg" id="scene">
    <button data-v="park">Parked</button><button data-v="drive">Driving</button><button data-v="charge_ac">AC charge</button><button data-v="charge_dc">DC fast</button><button data-v="asleep">Asleep</button>
  </div>
  <div class="hint">A trip starts after 3 s of driving and ends when plugged in, or 60 s after the truck sleeps (the sensor data also has to go stale, so allow about 2 min).</div>

  <h2>Gear</h2>
  <div class="seg" id="gear"><button data-v="101">P</button><button data-v="102">R</button><button data-v="0">N</button><button data-v="100">D</button></div>

  <h2>Truck</h2>
  <div class="row"><label>Target speed</label><input type="range" id="target_mph" min="0" max="85" step="1"><output id="o_target_mph"></output></div>
  <div class="row"><label>Battery %</label><input type="range" id="soc" min="0" max="100" step="0.5"><output id="o_soc"></output></div>
  <div class="row"><label>Charge target</label><input type="range" id="soc_target" min="50" max="100" step="5"><output id="o_soc_target"></output></div>
  <div class="row"><label>AC charger kW</label><input type="range" id="ac_kw" min="1" max="19.2" step="0.1"><output id="o_ac_kw"></output></div>
  <div class="row"><label>DC charger kW</label><input type="range" id="dc_kw" min="10" max="155" step="5"><output id="o_dc_kw"></output></div>
  <div class="row"><label>Charger gives</label><input type="range" id="deliver" min="10" max="100" step="5"><output id="o_deliver"></output></div>
  <div class="row"><label>Outside &deg;F</label><input type="range" id="out_f" min="-20" max="115" step="1"><output id="o_out_f"></output></div>
  <div class="row"><label>Pack &deg;C</label><input type="range" id="pack_c" min="-10" max="55" step="0.5"><output id="o_pack_c"></output></div>
  <div class="row"><label>12 V battery</label><input type="range" id="lv_v" min="11" max="14.5" step="0.05"><output id="o_lv_v"></output></div>
  <div class="checks">
    <label><input type="checkbox" id="night"> Night</label>
    <label><input type="checkbox" id="phone"> Phone connected</label>
  </div>

  <h2>Toasts</h2>
  <div class="seg">
    <button data-toast="0,1,Charging started  11.5 kW">Info</button>
    <button data-toast="1,3,12 V battery low  11.7 V">Warning</button>
    <button data-toast="2,3,Charging fault">Fault</button>
  </div>

  <h2>Bridge command</h2>
  <input id="cmd" placeholder="e.g. mode energy, mode pip, menu settings" autocomplete="off">
  <div class="hint">Sent to the UI like the control FIFO (Enter to send).</div>

  <h2>View</h2>
  <div class="seg" style="align-items:center">
    <select id="zoom"><option value="fit">Fit</option><option value="0.5">50%</option><option value="0.75">75%</option><option value="1">100%</option></select>
    <button id="shot">Save screenshot</button>
  </div>
  <div class="hint">Click = tap, drag = finger drag. The picture behind the bridge's UI is a mock of Android Auto; everything else is the bridge's own drawing at the truck's window size.</div>
</div>

<script>
const cv = document.getElementById('screen'), ctx = cv.getContext('2d');
let W = 1042, H = 1080, seq = '', overlay = null, st = {}, aa = null, aaKey = '', ok = null;

// ---- the mock Android Auto picture (only shows where the bridge's overlay is transparent) ----
function drawAA(night) {
  const key = W + 'x' + H + (night ? 'n' : 'd'); if (aa && aaKey === key) return aa;
  const c = document.createElement('canvas'); c.width = W; c.height = H; const g = c.getContext('2d');
  const bg = night ? '#1b2530' : '#e8ecef', road = night ? '#34414f' : '#ffffff', minor = night ? '#26313d' : '#d6dbe0', park = night ? '#1f3a2c' : '#c9e7cf', water = night ? '#16324a' : '#aad3f2';
  g.fillStyle = bg; g.fillRect(0, 0, W, H);
  g.fillStyle = park; g.fillRect(W * .58, H * .12, W * .3, H * .18); g.fillStyle = water; g.beginPath(); g.ellipse(W * .18, H * .78, W * .2, H * .09, -.3, 0, 7); g.fill();
  g.strokeStyle = minor; g.lineWidth = 6; for (let x = 40; x < W; x += 110) { g.beginPath(); g.moveTo(x, 0); g.lineTo(x + 60, H); g.stroke(); } for (let y = 30; y < H; y += 120) { g.beginPath(); g.moveTo(0, y); g.lineTo(W, y - 40); g.stroke(); }
  g.strokeStyle = road; g.lineWidth = 18; g.beginPath(); g.moveTo(0, H * .55); g.bezierCurveTo(W * .3, H * .5, W * .6, H * .62, W, H * .4); g.stroke(); g.beginPath(); g.moveTo(W * .45, H); g.lineTo(W * .52, 0); g.stroke();
  g.strokeStyle = '#4c8df6'; g.lineWidth = 14; g.lineCap = 'round'; g.beginPath(); g.moveTo(W * .48, H * .9); g.lineTo(W * .5, H * .56); g.bezierCurveTo(W * .62, H * .58, W * .8, H * .5, W * .95, H * .42); g.stroke();
  g.fillStyle = '#4c8df6'; g.beginPath(); g.arc(W * .48, H * .78, 16, 0, 7); g.fill(); g.strokeStyle = '#fff'; g.lineWidth = 4; g.stroke();
  // maneuver card
  g.fillStyle = '#0f6d3a'; roundRect(g, 24, 24, Math.min(420, W * .45), 120, 16); g.fill();
  g.fillStyle = '#fff'; g.font = 'bold 44px system-ui, sans-serif'; g.fillText('\u21b1 0.4 mi', 48, 86); g.font = '26px system-ui, sans-serif'; g.fillText('Main St', 50, 124);
  // the AA rail along the bottom
  g.fillStyle = night ? 'rgba(0,0,0,.85)' : 'rgba(255,255,255,.92)'; g.fillRect(0, H - 96, W, 96);
  const ic = ['#4285f4', '#ea4335', '#fbbc05', '#34a853']; for (let i = 0; i < 4; i++) { g.fillStyle = ic[i]; g.beginPath(); g.arc(70 + i * 96, H - 48, 26, 0, 7); g.fill(); }
  g.fillStyle = night ? '#ccc' : '#333'; g.font = '30px system-ui, sans-serif'; g.fillText(new Date().toTimeString().slice(0, 5), W - 120, H - 38);
  g.fillStyle = night ? 'rgba(255,255,255,.18)' : 'rgba(0,0,0,.18)'; g.font = 'bold 28px system-ui, sans-serif'; g.textAlign = 'center'; g.fillText('Android Auto (simulated)', W / 2, H * .66);
  aa = c; aaKey = key; return c;
}
function roundRect(g, x, y, w, h, r) { g.beginPath(); g.moveTo(x + r, y); g.arcTo(x + w, y, x + w, y + h, r); g.arcTo(x + w, y + h, x, y + h, r); g.arcTo(x, y + h, x, y, r); g.arcTo(x, y, x + w, y, r); g.closePath(); }

function draw() {
  if (cv.width !== W || cv.height !== H) { cv.width = W; cv.height = H; fit(); }
  ctx.clearRect(0, 0, W, H); ctx.drawImage(drawAA(!!st.night), 0, 0);
  if (overlay) ctx.drawImage(overlay, 0, 0);
}
function fit() {
  const z = document.getElementById('zoom').value, stage = document.getElementById('stage');
  let s = z === 'fit' ? Math.min((stage.clientWidth - 60) / W, (stage.clientHeight - 60) / H) : parseFloat(z);
  s = Math.max(.2, s); cv.style.width = Math.round(W * s) + 'px'; cv.style.height = Math.round(H * s) + 'px';
}
addEventListener('resize', fit); document.getElementById('zoom').onchange = fit;

// ---- the overlay: polled, only re-sent when the bridge redrew it ----
async function poll() {
  try {
    const r = await fetch('/frame?since=' + seq, { cache: 'no-store' });
    if (r.status === 200) {
      seq = r.headers.get('X-Seq') || ''; const bmp = await createImageBitmap(await r.blob());
      if (bmp.width !== W || bmp.height !== H) { W = bmp.width; H = bmp.height; aa = null; }
      overlay = bmp; draw();
    }
    setConn(true);
  } catch (e) { setConn(false); }
  setTimeout(poll, 90);
}
function setConn(good) { if (good === ok) return; ok = good; const c = document.getElementById('conn'); c.textContent = good ? 'connected' : 'not connected: is ui-sim running?'; c.className = good ? '' : 'bad'; }

// ---- touch ----
let down = false, lastMove = 0;
function pt(e) { const r = cv.getBoundingClientRect(); return [Math.round((e.clientX - r.left) * W / r.width), Math.round((e.clientY - r.top) * H / r.height)]; }
function touch(a, e) { const [x, y] = pt(e); fetch(`/touch?a=${a}&x=${x}&y=${y}`, { method: 'POST' }); }
cv.addEventListener('pointerdown', e => { down = true; cv.setPointerCapture(e.pointerId); touch(0, e); });
cv.addEventListener('pointermove', e => { if (!down) return; const t = performance.now(); if (t - lastMove < 33) return; lastMove = t; touch(2, e); });
cv.addEventListener('pointerup', e => { if (!down) return; down = false; touch(1, e); });
cv.addEventListener('pointercancel', e => { if (!down) return; down = false; touch(1, e); });

// ---- controls ----
const set = q => fetch('/set?' + q, { method: 'POST' }).then(r => r.json()).then(apply).catch(() => {});
document.querySelectorAll('#scene button').forEach(b => b.onclick = () => set('scene=' + b.dataset.v));
document.querySelectorAll('#gear button').forEach(b => b.onclick = () => set('gear=' + b.dataset.v));
const sliders = ['target_mph', 'soc', 'soc_target', 'ac_kw', 'dc_kw', 'deliver', 'out_f', 'pack_c', 'lv_v'];
let active = null;
for (const id of sliders) {
  const el = document.getElementById(id);
  el.addEventListener('pointerdown', () => active = id); el.addEventListener('pointerup', () => setTimeout(() => active = null, 1500));
  el.addEventListener('input', () => { active = id; document.getElementById('o_' + id).textContent = fmt(id, +el.value); set(id + '=' + el.value); });
}
for (const id of ['night', 'phone']) document.getElementById(id).onchange = e => set(id + '=' + (e.target.checked ? 1 : 0));
document.querySelectorAll('[data-toast]').forEach(b => b.onclick = () => { const [lv, ic, ...t] = b.dataset.toast.split(','); fetch(`/toast?level=${lv}&icon=${ic}&text=${encodeURIComponent(t.join(','))}`, { method: 'POST' }); });
document.getElementById('cmd').addEventListener('keydown', e => { if (e.key === 'Enter' && e.target.value.trim()) { fetch('/cmd?line=' + encodeURIComponent(e.target.value.trim()), { method: 'POST' }); e.target.select(); } });
document.getElementById('shot').onclick = () => cv.toBlob(b => { const a = document.createElement('a'); a.href = URL.createObjectURL(b); a.download = 'aa-bridge-ui-' + new Date().toISOString().replace(/[:.]/g, '-') + '.png'; a.click(); });

function fmt(id, v) {
  return id === 'target_mph' ? v + ' mph' : id === 'soc' || id === 'soc_target' || id === 'deliver' ? v + '%' : id.endsWith('kw') ? v + ' kW' : id === 'out_f' ? v + '\u00b0F' : id === 'pack_c' ? v + '\u00b0C' : id === 'lv_v' ? (+v).toFixed(2) + ' V' : v;
}
function apply(s) {
  const nightChanged = s.night !== st.night; st = s;
  document.querySelectorAll('#scene button').forEach(b => b.classList.toggle('on', b.dataset.v === s.scene));
  document.querySelectorAll('#gear button').forEach(b => b.classList.toggle('on', +b.dataset.v === s.gear));
  for (const id of sliders) if (active !== id) { const el = document.getElementById(id); el.value = s[id]; document.getElementById('o_' + id).textContent = fmt(id, +(+s[id]).toFixed(id === 'lv_v' ? 2 : 1)); }
  document.getElementById('night').checked = s.night; document.getElementById('phone').checked = s.phone;
  document.getElementById('r_mph').textContent = s.mph.toFixed(0) + ' mph';
  document.getElementById('r_kw').textContent = (s.kw < 0 ? '+' + (-s.kw).toFixed(1) + ' kW in' : s.kw.toFixed(1) + ' kW');
  document.getElementById('r_soc').textContent = s.soc.toFixed(1) + '%' + (s.precond ? '  \u2668' : '');
  document.getElementById('r_trip').textContent = s.trip;
  if (nightChanged) draw();
}
async function state() { try { apply(await (await fetch('/state', { cache: 'no-store' })).json()); } catch (e) {} setTimeout(state, 1000); }
fit(); draw(); poll(); state();
</script>
</body>
</html>
)PAGE";
