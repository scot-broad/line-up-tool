// A/V Sync operator interface. Polls /api/status about 4 times a second and draws one
// row per audio pair. No framework and no external assets.
'use strict';

// The bar runs from twice the end-to-end early limit to twice the late limit (EBU R37:
// -80 .. +120 ms), so zero is not centred: the scale follows the standard's asymmetry.
const POLL_MS = 250;
const PREVIEW_MS = 50;         // pause between preview requests (new frames arrive at 12.5 a second)
const $ = (id) => document.getElementById(id);

let limits = { name: 'EBU R37', stage: { earlyMs: 5, lateMs: 15 }, endToEnd: { earlyMs: 40, lateMs: 60 } };
let scaleMin = -80, scaleMax = 120;
let limitsKey = '';
let calWasRunning = false;
let previewSeq = '';      // frame number of the picture shown
let rows = [];
let lastOk = 0;
let busy = false;
let offsetSynced = false;

// ---------- static parts ----------

function pct(ms) {
  const v = Math.max(scaleMin, Math.min(scaleMax, ms));
  return ((v - scaleMin) / (scaleMax - scaleMin)) * 100;
}

// Labelled tick spacing: about one label per 60 px of bar.
function tickStep() {
  const span = scaleMax - scaleMin;
  const px = $('scale').clientWidth || 800;
  for (const s of [10, 20, 40, 50, 100, 200]) if ((px * s) / span >= 60) return s;
  return 500;
}

function buildScale() {
  const scale = $('scale');
  scale.querySelectorAll('.tick-label, .limit').forEach((e) => e.remove());
  const step = tickStep();
  for (let ms = Math.ceil(scaleMin / step) * step; ms <= scaleMax; ms += step) {
    if (ms <= scaleMin || ms >= scaleMax) continue;
    const l = document.createElement('span');
    l.className = 'tick-label' + (ms === 0 ? ' major' : '');
    l.style.left = pct(ms) + '%';
    l.textContent = ms > 0 ? '+' + ms : ms < 0 ? '−' + -ms : '0';
    scale.appendChild(l);
  }
  const lim = (cls, ms) => {
    const l = document.createElement('span');
    l.className = 'limit ' + cls;
    l.style.left = pct(ms) + '%';
    l.textContent = ms > 0 ? '+' + ms : '−' + -ms;
    scale.appendChild(l);
  };
  lim('e2e', -limits.endToEnd.earlyMs); lim('e2e', limits.endToEnd.lateMs);
  // The per-stage labels sit close together: drop them on a narrow bar (the band still shows).
  const px = scale.clientWidth || 800;
  if ((px * (limits.stage.earlyMs + limits.stage.lateMs)) / (scaleMax - scaleMin) >= 36) {
    lim('stage', -limits.stage.earlyMs); lim('stage', limits.stage.lateMs);
  }
}

function buildRows() {
  const tpl = $('row-tpl');
  const list = $('rows');
  list.textContent = '';
  rows = [];
  for (let p = 1; p <= 8; p++) {
    const li = tpl.content.firstElementChild.cloneNode(true);
    li.querySelector('.pair-name').textContent = 'Pair ' + p;
    li.querySelector('.pair-ch').textContent = 'Ch ' + (2 * p - 1) + ' / ' + 2 * p;
    list.appendChild(li);
    rows.push({
      el: li,
      ticks: li.querySelector('.ticks'),
      zero: li.querySelector('.zero'),
      stage: li.querySelector('.band.stage'),
      e2e: li.querySelector('.band.e2e'),
      fill: li.querySelector('.fill'),
      marker: li.querySelector('.marker'),
      value: li.querySelector('.value'),
      sub: li.querySelector('.sub'),
    });
  }
}

// Draws everything that depends on the limits: scale, bands and ticks.
function setLimits(l) {
  limits = l;
  scaleMin = -2 * l.endToEnd.earlyMs || -80;
  scaleMax = 2 * l.endToEnd.lateMs || 120;
  buildScale();
  const span = (lo, hi) => ({ left: pct(lo) + '%', width: (pct(hi) - pct(lo)) + '%' });
  const step = tickStep() / 2;
  for (const r of rows) {
    Object.assign(r.stage.style, span(-l.stage.earlyMs, l.stage.lateMs));
    Object.assign(r.e2e.style, span(-l.endToEnd.earlyMs, l.endToEnd.lateMs));
    r.ticks.textContent = '';
    for (let ms = Math.ceil(scaleMin / step) * step; ms < scaleMax; ms += step) {
      if (ms <= scaleMin || ms === 0) continue;
      const t = document.createElement('i');
      if (ms % (2 * step) === 0) t.className = 'major';
      t.style.left = pct(ms) + '%';
      r.ticks.appendChild(t);
    }
    r.zero.style.left = pct(0) + '%';
  }
  $('lg-name').textContent = l.name;
}

// ---------- formatting ----------

function fmt(v, digits = 1) {
  return v.toFixed(digits);
}
function signed(v, digits = 1) {
  const s = Math.abs(v).toFixed(digits);
  if (Number(s) === 0) return (0).toFixed(digits);
  return (v > 0 ? '+' : '−') + s;
}
const LEVEL = { stage: 'ok', endToEnd: 'warn', outside: 'bad' };

// ---------- drawing ----------

function drawPair(r, p) {
  const el = r.el;
  el.dataset.state = p.state;
  const v = p.valueMs;
  const locked = p.state === 'LOCKED' || p.state === 'SPLIT';
  if (v === null || v === undefined || !locked) {
    el.dataset.level = '';
    r.fill.style.display = 'none';
    r.marker.style.display = 'none';
    r.value.classList.add('small');
    r.value.textContent = p.state === 'NOT MEASURED' ? '' : p.state;
    r.sub.textContent = p.text && p.text !== p.state ? p.text : '';
    if (p.state === 'NO AUDIO') r.sub.textContent = 'No audio on this pair';
    if (p.state === 'NO TONE') r.sub.textContent = 'Audio present, no test tone';
    return;
  }
  const lv = LEVEL[p.grade] || '';
  el.dataset.level = lv;
  r.value.classList.remove('small');
  r.value.textContent = signed(v) + ' ms';
  const frames = v / 40;
  let sub = (Math.abs(v) < 0.05 ? 'in sync' : v > 0 ? 'audio late' : 'audio early') +
            ' · ' + signed(frames, 2) + ' fr';
  if (p.state === 'SPLIT') sub = 'L ' + signed(p.left.valueMs) + ' / R ' + signed(p.right.valueMs) + ' ms — channels differ';
  else if (p.text && p.text.includes('only')) sub += ' · ' + p.text.replace(/^.*\((.*)\)$/, '$1');
  r.sub.textContent = sub;

  // Fill from zero to the value; marker at the value (an arrow at the edge if off scale).
  const x0 = pct(0), x = pct(v);
  r.fill.style.display = 'block';
  r.fill.style.left = Math.min(x0, x) + '%';
  r.fill.style.width = Math.abs(x - x0) + '%';
  r.marker.style.display = 'block';
  r.marker.className = 'marker' + (v < scaleMin ? ' clipped-left' : v > scaleMax ? ' clipped-right' : '');
  r.marker.style.left = x + '%';
}

function bannerLevel(j) {
  switch (j.headline) {
    case 'MEASURING': {
      const vals = j.pairs.filter((p) => p.valueMs !== null && (p.state === 'LOCKED' || p.state === 'SPLIT'));
      if (vals.some((p) => p.grade === 'outside')) return 'bad';
      if (vals.some((p) => p.grade === 'endToEnd') || j.pairs.some((p) => p.state === 'SPLIT')) return 'warn';
      return 'ok';
    }
    case 'ACQUIRING': return 'idle';
    case 'NO TEST PATTERN': case 'NO AUDIO': return 'warn';
    default: return 'bad';
  }
}

function draw(j) {
  if (j.limits && JSON.stringify(j.limits) !== limitsKey) { limitsKey = JSON.stringify(j.limits); setLimits(j.limits); }
  $('device').textContent = j.device.open ? j.device.name + ' · driver ' + j.device.driver : 'no device';
  $('headline').textContent = j.headline;
  $('guidance').textContent = j.guidance;
  $('banner').dataset.level = bannerLevel(j);

  const fmtIn = j.state === 'NO SIGNAL' ? 'no signal' : j.state === 'WRONG FORMAT' ? (j.input.detectedFormat || 'wrong format') : '1080i 50';
  $('f-input').textContent = fmtIn + (j.input.ownSignal ? ' (own output)' : '');
  $('f-pattern').textContent = j.pattern ? (j.pattern === 'SyncIt' ? 'Sync-it' : j.pattern) : '—';
  $('f-period').textContent = j.periodMs ? fmt(j.periodMs / 1000, 2) + ' s' : '—';
  const cal = j.calibration;
  $('f-cal').textContent = cal.measured ? signed(cal.loopbackCorrectionMs, 2) + ' ms' + (cal.driverChanged ? ' (driver changed)' : '') : 'none';

  // Reference (genlock) input
  const ref = j.reference || {};
  const fref = $('f-ref');
  const refFmt = (ref.format || '').replace(/^(\d+[ip])\s*(\d)/, '$1 $2');
  if (!j.device.open || !ref.known) { fref.textContent = '—'; fref.className = 'off'; }
  else if (ref.locked) { fref.textContent = (refFmt || 'present') + ', locked'; fref.className = 'ok'; }
  else if (ref.format) { fref.textContent = refFmt + ', not locked'; fref.className = 'warn'; }
  else { fref.textContent = 'free run'; fref.className = 'off'; }

  j.pairs.forEach((p, i) => drawPair(rows[i], p));

  // Generator
  const g = j.generator;
  if (!offsetSynced) { $('gen-offset').value = g.offsetMs; offsetSynced = true; }
  document.querySelectorAll('.seg button').forEach((b) => b.classList.toggle('on', b.dataset.mode === g.mode));
  $('gen-clip').disabled = !g.clipAvailable;
  const tag = $('gen-state');
  tag.textContent = g.mode === 'off' ? 'off' : (g.mode === 'clip' ? 'Sync-it clip' : 'FlashBeep') + ' ' + signed(g.offsetMs, 0) + ' ms';
  tag.classList.toggle('on', g.mode !== 'off');
  $('gen-hint').textContent = g.error ? 'Error: ' + g.error :
    'Plays a test signal on the card’s SDI output, e.g. to feed a chain or for the loopback calibration.';

  // Calibration
  $('cal-value').textContent = cal.measured ? signed(cal.loopbackCorrectionMs, 3) + ' ms' : 'none';
  $('cal-date').textContent = cal.measured ? cal.measured.replace('T', ' ').slice(0, 16) : 'never';
  const job = j.job;
  const running = job.state === 'running';
  $('cal-run').disabled = running;
  $('cal-progress').hidden = !running;
  $('cal-summary').textContent = running ? 'running…' : cal.measured ? signed(cal.loopbackCorrectionMs, 2) + ' ms' : 'none';
  if (running && !calWasRunning) $('cal-panel').open = true;  // show progress while it runs
  calWasRunning = running;
  $('cal-progress').firstElementChild.style.width = Math.round(100 * job.progress) + '%';
  if (job.state !== 'idle') $('cal-msg').textContent = job.message;

  // Diagnostics
  const c = j.counters;
  const d = [
    ['Frames', c.frames], ['Flashes', c.flashes], ['Malformed flashes', c.malformedFlashes],
    ['Discontinuities', c.discontinuities], ['Dropped frames', c.droppedFrames], ['Resets', c.resets],
    ['Input resyncs', j.input.timestampResyncs], ['Last warning', c.lastWarning || '—'],
  ];
  $('diag').innerHTML = d.map(([k, v]) => '<div><dt>' + k + '</dt><dd>' + String(v).replace(/</g, '&lt;') + '</dd></div>').join('');
}

function lost() {
  $('headline').textContent = 'NO CONNECTION';
  $('guidance').textContent = 'The browser cannot reach the measurement service. Check that avsyncd is running (sudo systemctl status avsyncd) and the network.';
  $('banner').dataset.level = 'bad';
  for (const r of rows) drawPair(r, { state: 'NOT MEASURED', text: '' });
}

async function poll() {
  if (!busy) {
    busy = true;
    try {
      const ctl = new AbortController();
      const t = setTimeout(() => ctl.abort(), 2000);
      const res = await fetch('/api/status', { cache: 'no-store', signal: ctl.signal });
      clearTimeout(t);
      if (!res.ok) throw new Error(res.status);
      draw(await res.json());
      lastOk = Date.now();
    } catch (e) {
      if (Date.now() - lastOk > 2500) lost();
    } finally {
      busy = false;
    }
  }
  setTimeout(poll, POLL_MS);
}

// ---------- preview ----------

function previewLoop() {
  const img = $('preview');
  const frame = $('frame');
  if (!$('preview-on').checked) {
    frame.classList.remove('live');
    $('frame-msg').textContent = 'Preview off';
    setTimeout(previewLoop, 500);
    return;
  }
  const next = () => setTimeout(previewLoop, PREVIEW_MS);
  fetch('/api/preview.jpg?since=' + previewSeq, { cache: 'no-store' })
    .then((res) => {
      if (res.status === 304) return 'same';  // no newer frame: keep the current picture
      if (res.status !== 200) return null;
      previewSeq = res.headers.get('X-Frame') || '';
      return res.blob();
    })
    .then((blob) => {
      if (blob === 'same') {
        next();
      } else if (blob) {
        const url = URL.createObjectURL(blob);
        img.onload = () => { URL.revokeObjectURL(url); frame.classList.add('live'); next(); };
        img.onerror = () => { URL.revokeObjectURL(url); next(); };
        img.src = url;
      } else {
        frame.classList.remove('live');
        previewSeq = '';
        $('frame-msg').textContent = 'No picture';
        setTimeout(previewLoop, 1000);
      }
    })
    .catch(() => { frame.classList.remove('live'); setTimeout(previewLoop, 1000); });
}

// ---------- controls ----------

async function post(path, body) {
  const res = await fetch(path, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body || {}) });
  let j = {};
  try { j = await res.json(); } catch (e) { /* empty */ }
  if (!res.ok && j.error) alert(j.error);
  return j;
}

function wire() {
  document.querySelectorAll('.seg button').forEach((b) =>
    b.addEventListener('click', () => post('/api/generator', { mode: b.dataset.mode, offsetMs: Number($('gen-offset').value) || 0 })));
  $('gen-offset').addEventListener('change', () => {
    const on = document.querySelector('.seg button.on');
    if (on && on.dataset.mode !== 'off') post('/api/generator', { mode: on.dataset.mode, offsetMs: Number($('gen-offset').value) || 0 });
  });
  $('cal-run').addEventListener('click', () => {
    if (confirm('Calibrate now? The generator will play FlashBeep for about 30 s. A short SDI cable must connect the card’s output to its input.'))
      post('/api/calibrate');
  });
  $('cal-clear').addEventListener('click', () => {
    if (confirm('Clear the loopback calibration? Readings will then be raw.')) post('/api/calibration/clear');
  });
  $('reset').addEventListener('click', () => post('/api/reset'));
}

buildRows();
setLimits(limits);
let resizeTimer = 0;
window.addEventListener('resize', () => { clearTimeout(resizeTimer); resizeTimer = setTimeout(() => setLimits(limits), 150); });
wire();
poll();
previewLoop();
