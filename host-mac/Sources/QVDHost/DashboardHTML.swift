// GENERATED from shared/dashboard.html by tools/gen_dashboard.py — edit that file, not this one.
// Served at http://127.0.0.1:47801/.
let dashboardHTML = #"""
<!doctype html>
<html lang="ja">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Quest Virtual Display</title>
<style>
  :root { --bg:#0f1115; --panel:#181b22; --line:#2a2f3a; --text:#e6e8ee; --dim:#8a92a3; --accent:#5aa9ff; --ok:#4cc38a; --warn:#f2b84b; --bad:#ef6b6b; }
  * { box-sizing: border-box; }
  body { margin:0; font:14px/1.5 -apple-system, "Segoe UI", "Hiragino Sans", sans-serif; background:var(--bg); color:var(--text); }
  header { display:flex; align-items:center; gap:16px; padding:12px 20px; border-bottom:1px solid var(--line); }
  header h1 { font-size:16px; margin:0; font-weight:600; }
  .pill { padding:2px 10px; border-radius:999px; font-size:12px; background:var(--line); }
  .pill.ok { background:rgba(76,195,138,.18); color:var(--ok); }
  .pill.bad { background:rgba(239,107,107,.18); color:var(--bad); }
  main { display:grid; grid-template-columns: 1fr 380px; gap:16px; padding:16px 20px; }
  @media (max-width: 1000px) { main { grid-template-columns: 1fr; } }
  section { background:var(--panel); border:1px solid var(--line); border-radius:10px; padding:14px 16px; margin-bottom:16px; }
  h2 { font-size:13px; margin:0 0 10px; color:var(--dim); font-weight:600; letter-spacing:.04em; }
  .grid { display:grid; grid-template-columns: repeat(auto-fill, minmax(150px,1fr)); gap:10px; }
  .metric { background:#12151b; border:1px solid var(--line); border-radius:8px; padding:8px 10px; }
  .metric .k { font-size:11px; color:var(--dim); }
  .metric .v { font-size:20px; font-variant-numeric: tabular-nums; }
  .metric .v small { font-size:12px; color:var(--dim); margin-left:2px; }
  .metric canvas { width:100%; height:28px; display:block; margin-top:4px; }
  .disp { border:1px solid var(--line); border-radius:8px; padding:10px 12px; margin-bottom:10px; }
  .disp h3 { margin:0 0 8px; font-size:14px; display:flex; gap:8px; align-items:center; }
  .disp h3 .meta { color:var(--dim); font-weight:400; font-size:12px; }
  label { display:block; font-size:12px; color:var(--dim); margin:6px 0 2px; }
  input, select { width:100%; background:#12151b; border:1px solid var(--line); color:var(--text); border-radius:6px; padding:5px 8px; font:inherit; }
  .row { display:grid; grid-template-columns: 1fr 1fr; gap:8px; }
  .row3 { display:grid; grid-template-columns: 1fr 1fr 1fr; gap:8px; }
  button { background:var(--accent); color:#06121f; border:0; border-radius:6px; padding:7px 14px; font:inherit; font-weight:600; cursor:pointer; }
  button.secondary { background:var(--line); color:var(--text); }
  .cfgdisp { border-top:1px solid var(--line); padding-top:8px; margin-top:10px; }
  .cfgdisp b { font-size:13px; }
  .warn { color:var(--warn); } .bad { color:var(--bad); } .ok { color:var(--ok); }
  pre { margin:0; font-size:12px; color:var(--dim); white-space:pre-wrap; }
  .hint { font-size:12px; color:var(--dim); }
</style>
</head>
<body>
<header>
  <h1>Quest Virtual Display</h1>
  <span id="conn" class="pill">未接続</span>
  <span class="hint" id="device"></span>
  <span style="flex:1"></span>
  <button onclick="fetch('/api/recenter',{method:'POST'})">正面に戻す</button>
  <button class="secondary" onclick="fetch('/api/keyframe',{method:'POST'})">キーフレーム再送</button>
</header>
<main>
  <div>
    <section>
      <h2>PCの負荷</h2>
      <div class="grid" id="host"></div>
    </section>
    <section>
      <h2>Questの状態</h2>
      <div class="grid" id="client"></div>
    </section>
    <section>
      <h2>画面ごと</h2>
      <div id="displays"></div>
    </section>
    <section>
      <h2>センサー <span class="hint" id="sensorRate"></span></h2>
      <pre id="sensors">まだデータなし</pre>
    </section>
  </div>
  <div>
    <section>
      <h2>設定</h2>
      <div class="row">
        <div><label>表示モード</label><select id="mode"><option value="extended">拡張ディスプレイ</option><option value="mirror">ミラーリング（PCの画面は消灯）</option></select></div>
        <div></div>
      </div>
      <div class="row">
        <div><label>画面数</label><select id="count"><option>1</option><option>2</option><option>3</option><option>4</option></select></div>
        <div><label>背景</label><select id="background"><option value="passthrough">パススルー</option><option value="dark">暗い部屋</option></select></div>
      </div>
      <div class="row">
        <div><label>音声の出力先</label><select id="audioOutput"><option value="mac">PCのスピーカー</option><option value="quest">Quest</option></select></div>
        <div><label>手で操作（ハンドトラッキング）</label><select id="handInput"><option value="true">オン（指でつまむ）</option><option value="false">オフ</option></select></div>
      </div>
      <div class="row">
        <div><label>省電力（72Hz・CPU/GPU省電力）</label><select id="powerSave"><option value="false">オフ（90Hz）</option><option value="true">オン（72Hz）</option></select></div>
        <div><label>センサー送信</label><select id="sensorStream"><option value="false">オフ</option><option value="true">オン</option></select></div>
      </div>
      <div class="row">
        <div><label>音声の状態</label><div id="audioState" class="hint" style="padding-top:6px">—</div></div>
      </div>
      <div id="cfgDisplays"></div>
      <div style="display:flex; gap:8px; margin-top:12px;">
        <button onclick="save()">適用</button>
        <button class="secondary" onclick="autoArrange()">横に並べる</button>
      </div>
      <p class="hint">解像度・コーデック・ビットレートを変えた画面だけ作り直す。形状・大きさ・位置は即反映。<br>
      画面の位置は装着した瞬間の正面が基準。ずれたらコントローラーのスティック押し込みか「正面に戻す」。<br>
      PPD = 画面の横方向 1度あたりの画素数。Quest 3 のパネルは約25 PPD。大きく上回ると解像度の無駄、下回るとぼやける。</p>
    </section>
  </div>
</main>
<script>
const RES = [["1920x1080","1080p"],["2560x1440","1440p"],["3200x1800","1800p"],["3840x2160","4K"],["2560x1080","UW 1080"],["3440x1440","UW 1440"],["5120x1440","SUW 1440"],["1440x2560","縦 1440"]];
let cfg = null;
const hist = {};  // key -> recent values for sparklines

function push(key, v) { (hist[key] ??= []).push(v ?? 0); if (hist[key].length > 60) hist[key].shift(); }
function spark(key, max) {
  const c = document.querySelector(`canvas[data-k="${key}"]`); if (!c) return;
  const d = hist[key] || []; const w = c.width = c.clientWidth * devicePixelRatio; const h = c.height = 28 * devicePixelRatio;
  const ctx = c.getContext('2d'); ctx.clearRect(0,0,w,h);
  const m = Math.max(max || 0, ...d, 1e-6); ctx.strokeStyle = '#5aa9ff'; ctx.lineWidth = devicePixelRatio; ctx.beginPath();
  d.forEach((v,i) => { const x = i/(59)*w, y = h - v/m*(h-2) - 1; i ? ctx.lineTo(x,y) : ctx.moveTo(x,y); }); ctx.stroke();
}
function metric(key, label, value, unit, cls, max) {
  push(key, typeof value === 'number' ? value : 0);
  const v = value == null ? '—' : (typeof value === 'number' ? value.toFixed(value >= 100 ? 0 : 1) : value);
  return `<div class="metric"><div class="k">${label}</div><div class="v ${cls||''}">${v}<small>${unit||''}</small></div><canvas data-k="${key}" data-max="${max||0}"></canvas></div>`;
}
function level(v, warn, bad) { return v == null ? '' : v >= bad ? 'bad' : v >= warn ? 'warn' : 'ok'; }
function draw() { document.querySelectorAll('canvas[data-k]').forEach(c => spark(c.dataset.k, +c.dataset.max)); }

const es = new EventSource('/events');
es.onmessage = (e) => {
  const s = JSON.parse(e.data);
  const conn = document.getElementById('conn');
  conn.textContent = s.connected ? '接続中' : '未接続'; conn.className = 'pill ' + (s.connected ? 'ok' : 'bad');
  document.getElementById('device').textContent = s.hello ? `${s.hello.device || 'Quest'} / ${s.hello.refreshHz || '?'}Hz / 視線:${s.hello.eyeTracking ? 'あり' : 'なし'}` : '';
  const h = s.host || {};
  const totalMbps = (s.displays||[]).reduce((a,d) => a + (d.mbps||0), 0);
  document.getElementById('host').innerHTML =
    metric('cpu','CPU (全体)', h.cpuPct, '%', level(h.cpuPct,60,85), 100) +
    metric('pcpu','CPU (本アプリ)', h.processCpuPct, '%', '', 100) +
    metric('gpu','GPU', h.gpuPct, '%', level(h.gpuPct,60,85), 100) +
    metric('mbps','送信帯域 合計', totalMbps, 'Mbps', '', 0) +
    metric('pend','送信待ち', s.pendingKB, 'KB', level(s.pendingKB, 1024, 4096), 0);
  const c = s.client || {};
  document.getElementById('client').innerHTML = s.client ?
    metric('qfps','表示fps', c.fps, '', '', 0) +
    metric('qcpu','CPUレベル', c.cpuLevel, '', '', 5) +
    metric('qgpu','GPUレベル', c.gpuLevel, '', '', 5) +
    metric('qbat','バッテリー', c.batteryPct, '%', '', 100) +
    metric('qneck','頭の下向き角度', c.headDownDeg, '°', level(c.headDownDeg, 15, 30), 60) +
    metric('qfwd','頭の前方移動', c.headForwardCm, 'cm', level(c.headForwardCm, 3, 6), 0) +
    metric('qnk','首の前傾（基準から）', c.neckDeltaDeg, '°', level(c.neckDeltaDeg, 10, 20), 0) +
    metric('qma', c.charging ? '電池への電流（充電中）' : '電池からの電流', c.batteryMa, 'mA', '', 0) : '<span class="hint">Quest未接続</span>';
  const cd = {}; (c.displays||[]).forEach(d => cd[d.id] = d);
  document.getElementById('displays').innerHTML = (s.displays||[]).map(d => {
    const q = cd[d.id] || {}; const k = 'd'+d.id;
    return `<div class="disp"><h3>画面 ${d.id+1} <span class="meta">${d.resolution} ${d.codec.toUpperCase()} · PPD ${d.ppd.toFixed(1)} · macOS display ${d.displayID}</span></h3><div class="grid">` +
      metric(k+'cap','キャプチャ fps', d.captureFps, '', '', 60) +
      metric(k+'enc','エンコード時間', d.encodeMs, 'ms', level(d.encodeMs,8,14), 0) +
      metric(k+'mbps','ビットレート', d.mbps, 'Mbps', '', 0) +
      metric(k+'lat','遅延 (往復込み)', d.latencyMs, 'ms', level(d.latencyMs,50,100), 0) +
      metric(k+'dec','デコード時間', d.decodeMs, 'ms', level(d.decodeMs,8,14), 0) +
      metric(k+'drop','ドロップ /s', d.dropped, '', level(d.dropped,1,10), 0) +
      metric(k+'qrecv','Quest受信 fps', q.recvFps, '', '', 60) +
      `</div></div>`;
  }).join('');
  if (s.audio) document.getElementById('audioState').textContent =
    s.audio.streaming ? `Questへ送信中 ${Math.round(s.audio.kbps)} kbps（PCはミュート）` : (s.audio.output === 'quest' ? 'Quest接続待ち' : 'PCで再生');
  // Settings changed from inside the headset: refresh the form unless the user is editing it.
  if (cfg && !document.activeElement.closest('#cfgDisplays, select')) fetch('/api/config').then(r => r.json()).then(c => {
    if (JSON.stringify(c) !== JSON.stringify(cfg)) { cfg = c; renderCfg(); }
  });
  const sens = s.sensors || {};
  document.getElementById('sensorRate').textContent = s.sensorRate ? `${s.sensorRate} samples/s` : '';
  const keys = Object.keys(sens);
  if (keys.length) document.getElementById('sensors').textContent = keys.sort().map(k => {
    const v = sens[k]; return k.padEnd(16) + (v.v ? v.v.map(x => x.toFixed(3).padStart(8)).join(' ') : `${v.n} values`);
  }).join('\n');
  requestAnimationFrame(draw);
};

function resOptions(d) {
  const cur = `${d.width}x${d.height}`; let has = false;
  const o = RES.map(([v,l]) => { if (v === cur) has = true; return `<option value="${v}" ${v===cur?'selected':''}>${l} (${v})</option>`; }).join('');
  return o + (has ? '' : `<option value="${cur}" selected>${cur}</option>`);
}
function renderCfg() {
  document.getElementById('count').value = cfg.displays.length;
  document.getElementById('background').value = cfg.background;
  document.getElementById('mode').value = cfg.mode || 'extended';
  document.getElementById('audioOutput').value = cfg.audioOutput || 'mac';
  document.getElementById('handInput').value = String(!!cfg.handInput);
  document.getElementById('powerSave').value = String(!!cfg.powerSave);
  document.getElementById('sensorStream').value = String(!!cfg.sensorStream);
  document.getElementById('cfgDisplays').innerHTML = cfg.displays.map((d,i) => `
    <div class="cfgdisp" data-i="${i}">
      <b>画面 ${i+1}</b>
      <div class="row">
        <div><label>解像度</label><select data-f="res">${resOptions(d)}</select></div>
        <div><label>コーデック</label><select data-f="codec"><option value="hevc" ${d.codec==='hevc'?'selected':''}>HEVC</option><option value="h264" ${d.codec==='h264'?'selected':''}>H.264</option></select></div>
      </div>
      <div class="row">
        <div><label>ビットレート (Mbps)</label><input data-f="bitrateMbps" type="number" step="1" value="${d.bitrateMbps}"></div>
        <div><label>HiDPI (文字を2倍で描画)</label><select data-f="hiDPI"><option value="false" ${!d.hiDPI?'selected':''}>オフ</option><option value="true" ${d.hiDPI?'selected':''}>オン</option></select></div>
      </div>
      <div class="row">
        <div><label>形状</label><select data-f="shape"><option value="curved" ${d.shape==='curved'?'selected':''}>湾曲</option><option value="flat" ${d.shape==='flat'?'selected':''}>平面</option></select></div>
        <div><label>横幅 (m)</label><input data-f="widthM" type="number" step="0.05" value="${d.widthM}"></div>
      </div>
      <div class="row3">
        <div><label>距離 (m)</label><input data-f="distanceM" type="number" step="0.05" value="${d.distanceM}"></div>
        <div><label>湾曲半径 (m)</label><input data-f="radiusM" type="number" step="0.05" value="${d.radiusM}"></div>
        <div><label>高さ (m)</label><input data-f="heightM" type="number" step="0.05" value="${d.heightM}"></div>
      </div>
      <div class="row">
        <div><label>左右の角度 (°)</label><input data-f="yawDeg" type="number" step="1" value="${d.yawDeg}"></div>
        <div><label>上下の角度 (°)</label><input data-f="pitchDeg" type="number" step="1" value="${d.pitchDeg}"></div>
      </div>
    </div>`).join('');
}
function readCfg() {
  cfg.background = document.getElementById('background').value;
  cfg.mode = document.getElementById('mode').value;
  cfg.audioOutput = document.getElementById('audioOutput').value;
  cfg.handInput = document.getElementById('handInput').value === 'true';
  cfg.powerSave = document.getElementById('powerSave').value === 'true';
  cfg.sensorStream = document.getElementById('sensorStream').value === 'true';
  document.querySelectorAll('.cfgdisp').forEach(el => {
    const d = cfg.displays[+el.dataset.i];
    el.querySelectorAll('[data-f]').forEach(inp => {
      const f = inp.dataset.f, v = inp.value;
      if (f === 'res') { const [w,h] = v.split('x').map(Number); d.width = w; d.height = h; }
      else if (f === 'codec' || f === 'shape') d[f] = v;
      else if (f === 'hiDPI') d.hiDPI = v === 'true';
      else d[f] = parseFloat(v);
    });
  });
}
document.getElementById('count').onchange = (e) => {
  readCfg(); const n = +e.target.value;
  while (cfg.displays.length < n) cfg.displays.push({...cfg.displays[cfg.displays.length-1], id: cfg.displays.length});
  cfg.displays.length = n; renderCfg();
};
// Place screens side by side on the arc, centred in front of the user.
function autoArrange() {
  readCfg(); const gapDeg = 2;
  // Angle seen from the user; a curved screen bends on a cylinder whose axis is (distanceM - radiusM) ahead.
  const spans = cfg.displays.map(d => {
    if (d.shape !== 'curved') return 2 * Math.atan(d.widthM/2/d.distanceM) * 180 / Math.PI;
    const r = Math.max(d.radiusM, d.distanceM * 0.55), half = d.widthM / 2 / r;
    return 2 * Math.atan2(r * Math.sin(half), d.distanceM - r + r * Math.cos(half)) * 180 / Math.PI;
  });
  const total = spans.reduce((a,b) => a+b, 0) + gapDeg * (spans.length - 1);
  let x = -total / 2;
  cfg.displays.forEach((d,i) => { d.yawDeg = Math.round(-(x + spans[i]/2) * 10) / 10; x += spans[i] + gapDeg; d.pitchDeg = 0; });
  renderCfg();
}
async function save() {
  readCfg();
  const r = await fetch('/api/config', {method:'POST', body: JSON.stringify(cfg)});
  if (!r.ok) alert('適用できなかった: ' + await r.text());
}
fetch('/api/config').then(r => r.json()).then(c => { cfg = c; renderCfg(); });
</script>
</body>
</html>
"""#
