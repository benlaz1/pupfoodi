// webpage.h
// Self-contained web UI for the PopFoody pet food dispenser.
// Served straight from the ESP32 at "/". Talks to the REST API in popfoody.ino.

#pragma once
#include <pgmspace.h>

const char INDEX_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>PopFoody</title>
<style>
  :root{
    --bg:#0f1115; --card:#181b22; --line:#262b35; --txt:#e7ecf3;
    --muted:#8b95a7; --accent:#5b9dff; --accent2:#ffb05b; --ok:#46c46a; --bad:#ff5b6e;
  }
  *{box-sizing:border-box}
  body{margin:0;font-family:system-ui,-apple-system,Segoe UI,Roboto,sans-serif;
       background:var(--bg);color:var(--txt);}
  header{padding:18px 16px;border-bottom:1px solid var(--line);display:flex;
         align-items:center;gap:12px;flex-wrap:wrap}
  header h1{font-size:20px;margin:0;letter-spacing:.5px}
  .pill{font-size:12px;padding:3px 10px;border-radius:999px;background:var(--card);
        border:1px solid var(--line);color:var(--muted)}
  .pill.ok{color:var(--ok);border-color:#23502f}
  .pill.busy{color:var(--accent2);border-color:#5a3f1c}
  main{max-width:920px;margin:0 auto;padding:16px;display:grid;gap:16px}
  .grid{display:grid;gap:16px;grid-template-columns:repeat(auto-fit,minmax(260px,1fr))}
  .card{background:var(--card);border:1px solid var(--line);border-radius:14px;padding:16px}
  .card h2{margin:0 0 12px;font-size:14px;text-transform:uppercase;letter-spacing:1px;color:var(--muted)}
  .reading{display:flex;align-items:baseline;gap:8px}
  .reading .val{font-size:44px;font-weight:700}
  .reading .unit{font-size:16px;color:var(--muted)}
  .sub{color:var(--muted);font-size:13px;margin-top:6px;min-height:18px}
  button{font:inherit;cursor:pointer;border:1px solid var(--line);background:#222734;
         color:var(--txt);padding:10px 14px;border-radius:10px;transition:.12s}
  button:hover{border-color:var(--accent)}
  button:active{transform:translateY(1px)}
  button:disabled{opacity:.45;cursor:not-allowed}
  button.primary{background:var(--accent);border-color:var(--accent);color:#06122b;font-weight:600}
  button.warn{background:#3a2a17;border-color:#5a3f1c}
  button.danger{border-color:#5a2330;color:var(--bad)}
  .row{display:flex;gap:10px;flex-wrap:wrap;align-items:center}
  input[type=number]{font:inherit;background:#10131a;border:1px solid var(--line);
        color:var(--txt);padding:10px;border-radius:10px;width:110px}
  table{width:100%;border-collapse:collapse;font-size:13px}
  th,td{text-align:left;padding:8px 6px;border-bottom:1px solid var(--line)}
  th{color:var(--muted);font-weight:600}
  .tags{display:flex;flex-direction:column;gap:6px}
  .tag{font-family:ui-monospace,Menlo,monospace;font-size:13px;background:#10131a;
       border:1px solid var(--line);padding:6px 10px;border-radius:8px}
  #log{background:#0a0c11;border:1px solid var(--line);border-radius:10px;padding:10px;
       height:180px;overflow:auto;font-family:ui-monospace,Menlo,monospace;font-size:12px;
       white-space:pre-wrap;color:#b9c4d6}
  .empty{color:var(--muted);font-size:13px;padding:8px 0}
  footer{color:var(--muted);font-size:12px;text-align:center;padding:18px}
</style>
</head>
<body>
<header>
  <h1>🐾 PopFoody</h1>
  <span id="connPill" class="pill">connecting…</span>
  <span id="busyPill" class="pill" style="display:none">working…</span>
  <span id="armPill" class="pill" style="display:none">scan armed</span>
</header>

<main>
  <div class="grid">
    <div class="card">
      <h2>Bowl weight</h2>
      <div class="reading"><span id="weight" class="val">--</span><span class="unit">g</span></div>
      <div id="weightSub" class="sub"></div>
    </div>
    <div class="card">
      <h2>Distance</h2>
      <div class="reading"><span id="dist" class="val">--</span><span class="unit">in</span></div>
      <div id="status" class="sub">idle</div>
    </div>
  </div>

  <div class="card">
    <h2>Feed</h2>
    <div class="row">
      <input id="grams" type="number" min="1" step="1" value="50">
      <button class="primary" data-cmd-grams="set">Pour &amp; serve</button>
      <button data-cmd="weigh">Weigh now</button>
      <button data-cmd="read">Read distance</button>
    </div>
  </div>

  <div class="card">
    <h2>Mechanics</h2>
    <div class="row">
      <button data-cmd="act">Actuator cycle</button>
      <button data-cmd="retract">Retract bowl</button>
      <button class="warn" data-cmd="step">Stepper 20s</button>
    </div>
  </div>

  <div class="card">
    <h2>RFID chips</h2>
    <div class="row" style="margin-bottom:12px">
      <button data-cmd="add">Add chip (10s)</button>
      <input id="scanGrams" type="number" min="1" step="1" value="50">
      <button data-cmd-grams="scan">Arm scan</button>
      <button class="danger" data-cmd="cancel">Cancel scan</button>
    </div>
    <div id="tags" class="tags"><div class="empty">No saved chips yet.</div></div>
  </div>

  <div class="card">
    <h2>Transactions</h2>
    <table>
      <thead><tr><th>Time</th><th>Event</th><th>Grams</th><th>Chip</th></tr></thead>
      <tbody id="txns"><tr><td colspan="4" class="empty">No transactions yet.</td></tr></tbody>
    </table>
  </div>

  <div class="card">
    <h2>Live log</h2>
    <div id="log"></div>
  </div>
</main>

<footer>PopFoody · ESP32 · <span id="ip"></span></footer>

<script>
const $ = s => document.querySelector(s);
let online = false;

function setConn(ok){
  online = ok;
  const p = $('#connPill');
  p.textContent = ok ? 'online' : 'offline';
  p.className = 'pill ' + (ok ? 'ok' : '');
}

async function api(path, opts){
  const r = await fetch(path, opts);
  if(!r.ok) throw new Error(r.status);
  return r;
}

async function sendCmd(cmd){
  try{
    await api('/api/command?cmd=' + encodeURIComponent(cmd), {method:'POST'});
    refresh();          // pull fresh state right after a command
  }catch(e){
    appendLog('! failed to send: ' + cmd);
  }
}

// Wire up every button that carries a command.
document.querySelectorAll('[data-cmd]').forEach(b=>{
  b.addEventListener('click', ()=> sendCmd(b.dataset.cmd));
});
document.querySelectorAll('[data-cmd-grams]').forEach(b=>{
  b.addEventListener('click', ()=>{
    const base = b.dataset.cmdGrams;            // "set" or "scan"
    const src  = base === 'scan' ? '#scanGrams' : '#grams';
    const g = parseFloat($(src).value);
    if(!(g>0)){ alert('Enter grams > 0'); return; }
    sendCmd(base + ' ' + g);
  });
});

function appendLog(line){
  const el = $('#log');
  const atBottom = el.scrollTop + el.clientHeight >= el.scrollHeight - 4;
  el.textContent += (el.textContent ? '\n' : '') + line;
  if(atBottom) el.scrollTop = el.scrollHeight;
}

let lastLogLen = 0;
function renderLog(lines){
  // server returns the full recent ring each poll; only append what's new
  if(lines.length < lastLogLen) lastLogLen = 0;   // ring wrapped/reset
  for(let i=lastLogLen;i<lines.length;i++) appendLog(lines[i]);
  lastLogLen = lines.length;
}

function fmtTime(ts){
  if(!ts) return '—';
  const d = new Date(ts*1000);
  return d.toLocaleString();
}

function renderTxns(list){
  const tb = $('#txns');
  if(!list.length){ tb.innerHTML = '<tr><td colspan="4" class="empty">No transactions yet.</td></tr>'; return; }
  tb.innerHTML = list.map(t=>
    `<tr><td>${fmtTime(t.ts)}</td><td>${t.type}</td>`+
    `<td>${t.grams>0?t.grams.toFixed(1):'—'}</td>`+
    `<td>${t.uid||'—'}</td></tr>`).join('');
}

function renderTags(list){
  const el = $('#tags');
  if(!list.length){ el.innerHTML = '<div class="empty">No saved chips yet.</div>'; return; }
  el.innerHTML = list.map(u=>`<div class="tag">${u}</div>`).join('');
}

async function refresh(){
  try{
    const s = await (await api('/api/status')).json();
    setConn(true);
    $('#weight').textContent = s.weight.toFixed(1);
    $('#dist').textContent   = s.distance >= 0 ? s.distance.toFixed(1) : '—';
    $('#status').textContent = s.status || 'idle';
    $('#ip').textContent     = s.ip || '';
    $('#busyPill').style.display = s.busy ? '' : 'none';
    $('#armPill').style.display  = s.armed ? '' : 'none';
    $('#armPill').className = 'pill busy';
    $('#armPill').textContent = 'scan armed (' + s.armGrams.toFixed(0) + 'g)';
    $('#weightSub').textContent = s.target>0 ? ('target ' + s.target.toFixed(1) + ' g') : '';
    // disable action buttons while the device is busy
    document.querySelectorAll('[data-cmd],[data-cmd-grams]').forEach(b=>{
      if(b.dataset.cmd === 'cancel') return;   // cancel always allowed
      b.disabled = s.busy;
    });
    if(s.log) renderLog(s.log);
    renderTags(s.tags || []);
  }catch(e){
    setConn(false);
  }
  // transactions change rarely; piggyback on the same cycle
  try{ renderTxns(await (await api('/api/transactions')).json()); }catch(e){}
}

setConn(false);
refresh();
setInterval(refresh, 1000);
</script>
</body>
</html>
)rawliteral";
