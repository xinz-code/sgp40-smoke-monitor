// 内联网页：不依赖外部 CDN，热点模式下也能直接打开
#pragma once

static const char PAGE_HTML[] PROGMEM = R"HTML(<!doctype html>
<html lang="zh">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">
<title>SGP40 烟味监测</title>
<style>
:root{--bg:#0f1115;--fg:#e6e8eb;--dim:#8b93a1;--line:#22262e;--ok:#4ade80;--bad:#f87171;--band:rgba(74,222,128,.20)}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--fg);padding:16px;padding-bottom:calc(24px + env(safe-area-inset-bottom));font:15px/1.45 -apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,"PingFang SC","Microsoft YaHei",sans-serif}
h1{font-size:15px;font-weight:600;margin:0 0 12px;color:var(--dim);letter-spacing:.3px}
.card{background:#161a21;border:1px solid var(--line);border-radius:12px;padding:14px;margin-bottom:12px}
.live{display:flex;align-items:baseline;gap:10px;flex-wrap:wrap}
.live b{font-size:46px;line-height:1;font-weight:700;font-variant-numeric:tabular-nums}
.tag{font-size:13px;padding:3px 9px;border-radius:999px;background:#1f2937}
.tag.ok{color:var(--ok)}.tag.bad{color:var(--bad)}
.sub{color:var(--dim);font-size:13px;margin-top:10px}
.row{display:flex;gap:8px;margin-bottom:10px}
button{flex:1;background:#1b2029;color:var(--fg);border:1px solid var(--line);border-radius:9px;padding:9px 0;font-size:14px;font-family:inherit}
button.on{background:#24303f;border-color:#3b4a60}
canvas{width:100%;display:block;touch-action:pan-y}
#cv{height:190px}
#cr{height:140px;margin-top:12px}
#cT{height:120px;margin-top:12px}
#cH{height:120px;margin-top:12px}
.ct{color:var(--dim);font-size:12px;margin:0 0 4px}
.tag.warn{color:#fbbf24}
.legend{display:flex;justify-content:space-between;color:var(--dim);font-size:12px;margin-top:8px}
a.btn{display:block;text-align:center;text-decoration:none;color:var(--fg);background:#1b2029;border:1px solid var(--line);border-radius:9px;padding:12px;font-size:14px}
.hint{color:var(--dim);font-size:12px;margin:10px 2px 0;line-height:1.5}
</style>
</head>
<body>
<h1>SGP40 烟味监测</h1>

<div class="card">
  <div class="live"><b id="voc">--</b><span class="tag ok" id="st">等待数据</span></div>
  <div class="sub">VOC Index（100 = 基线）&nbsp;·&nbsp;SRAW <span id="sraw">--</span>&nbsp;·&nbsp;已记录 <span id="cnt">--</span> 秒</div>
  <div class="sub">温度 <span id="temp">--</span> °C&nbsp;·&nbsp;湿度 <span id="rh">--</span> %</div>
</div>

<div class="card">
  <div class="row">
    <button data-m="60">1 小时</button>
    <button data-m="360">6 小时</button>
    <button data-m="720" class="on">12 小时</button>
  </div>
  <div class="ct">VOC Index</div>
  <canvas id="cv"></canvas>
  <div class="ct">SRAW 原始信号</div>
  <canvas id="cr"></canvas>
  <div class="ct">温度 °C</div>
  <canvas id="cT"></canvas>
  <div class="ct">湿度 %</div>
  <canvas id="cH"></canvas>
  <div class="legend"><span id="t0">--</span><span id="t1">--</span></div>
</div>

<a class="btn" href="/export.csv" download="sgp40.csv">导出 CSV（全部数据）</a>
<div class="hint">横轴是设备累计运行时间，不是真实时钟。阴影表示每段的最小值和最大值，中线是该段的平均值。SRAW 越高表示还原性气体越多。VOC 指数连续高于 150 达 60 秒才判为有烟味，对着传感器哈气这种几秒的尖峰只会显示「气味上升」，不会报警。数据只保留最近 12 小时。</div>

<script>
const $ = id => document.getElementById(id);
const VOC = { min: 'vmin', max: 'vmax', avg: 'vavg', color: '#4ade80',
              band: 'rgba(74,222,128,0.20)', base: 100, floor: 60 };
const RAW = { min: 'rmin', max: 'rmax', avg: 'ravg', color: '#60a5fa',
              band: 'rgba(96,165,250,0.20)' };
const TEMP = { min: 'tmin', max: 'tmax', avg: 'tavg', color: '#fb923c',
               band: 'rgba(251,146,60,0.18)' };
const HUM = { min: 'hmin', max: 'hmax', avg: 'havg', color: '#22d3ee',
              band: 'rgba(34,211,238,0.18)' };
let minutes = 720;
let series = null;
let canvasW = 0;            // 两张图共用宽度，保证横轴对齐

document.querySelectorAll('button[data-m]').forEach(b => {
  b.onclick = () => {
    document.querySelectorAll('button[data-m]').forEach(x => x.classList.remove('on'));
    b.classList.add('on');
    minutes = +b.dataset.m;
    loadSeries();
  };
});

function fmt(sec) {
  const h = Math.floor(sec / 3600);
  const m = Math.floor((sec % 3600) / 60);
  return h + 'h ' + String(m).padStart(2, '0') + 'm';
}

async function loadSeries(retry = 0) {
  const w = Math.max(150, Math.round($('cv').clientWidth));
  try {
    const r = await fetch('/api/series?minutes=' + minutes + '&buckets=' + w, { cache: 'no-store' });
    const buf = await r.arrayBuffer();
    if (buf.byteLength < 16) throw new Error('响应太短');
    const dv = new DataView(buf);
    const magic = String.fromCharCode(dv.getUint8(0), dv.getUint8(1), dv.getUint8(2), dv.getUint8(3));
    if (magic !== 'SGP1') throw new Error('格式不符');
    const t_start = dv.getUint32(4, true);
    const t_end = dv.getUint32(8, true);
    const bucketSec = dv.getUint16(12, true);
    const count = dv.getUint16(14, true);
    const buckets = [];
    const env = v => v === -32768 ? NaN : v / 100;   // 无效温湿度标记
    for (let i = 0, o = 16; i < count && o + 26 <= buf.byteLength; i++, o += 26) {
      buckets.push({
        vmin: dv.getInt16(o, true), vmax: dv.getInt16(o + 2, true), vavg: dv.getInt16(o + 4, true),
        rmin: dv.getUint16(o + 6, true), rmax: dv.getUint16(o + 8, true), ravg: dv.getUint16(o + 10, true),
        tmin: env(dv.getInt16(o + 12, true)), tmax: env(dv.getInt16(o + 14, true)), tavg: env(dv.getInt16(o + 16, true)),
        hmin: env(dv.getInt16(o + 18, true)), hmax: env(dv.getInt16(o + 20, true)), havg: env(dv.getInt16(o + 22, true)),
        cnt: dv.getUint16(o + 24, true)
      });
    }
    const valid = buckets.reduce((k, x) => k + (x.cnt > 0 ? 1 : 0), 0);
    $('t1').textContent = fmt(t_end);
    // 没有有效数据时保留上一次画面，避免曲线突然消失
    if (valid || !series) {
      series = { t_start, t_end, bucketSec, buckets };
      drawAll();
    }
    $('t0').textContent = fmt(t_start) + ' · ' + valid + '/' + buckets.length + ' 段有数据';
  } catch (e) {
    if (retry < 3) {                       // 通常是页面重载导致连接被掐断，自动重试
      setTimeout(() => loadSeries(retry + 1), 1500);
      return;
    }
    $('t0').textContent = '加载失败: ' + (e && e.message ? e.message : e);
  }
}

function fmtAxis(v) {
  const a = Math.abs(v);
  if (a >= 10000) return Math.round(v / 1000) + 'k';
  if (a >= 1000) return (v / 1000).toFixed(1) + 'k';
  return String(Math.round(v));
}

// pick 决定取哪组字段，两张图共用同一套 x 轴参数，保证横轴对齐
function drawChart(id, pick) {
  const canvas = $(id);
  const W = canvasW || canvas.clientWidth;
  const H = canvas.clientHeight;
  const dpr = window.devicePixelRatio || 1;
  canvas.width = Math.round(W * dpr);
  canvas.height = Math.round(H * dpr);
  const ctx = canvas.getContext('2d');
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, W, H);
  ctx.font = '11px -apple-system, sans-serif';

  const b = series && series.buckets;
  if (!b || !b.length) {
    ctx.fillStyle = '#8b93a1';
    ctx.fillText('暂无数据', 12, 22);
    return;
  }

  const padL = 46, padR = 8, padT = 10, padB = 8;
  const w = W - padL - padR, h = H - padT - padB;
  const n = b.length;

  const ok = (x, k) => x.cnt > 0 && Number.isFinite(x[k]);
  let lo = Infinity, hi = -Infinity, any = false;
  for (const x of b) {
    if (!ok(x, pick.min)) continue;
    any = true;
    if (x[pick.min] < lo) lo = x[pick.min];
    if (x[pick.max] > hi) hi = x[pick.max];
  }
  if (!any) {
    ctx.fillStyle = '#8b93a1';
    ctx.fillText('暂无数据', 12, 22);
    return;
  }
  if (pick.floor != null && lo > pick.floor) lo = pick.floor;
  const pad = Math.max(10, (hi - lo) * 0.12);
  lo -= pad; hi += pad;
  if (hi - lo < 20) hi = lo + 20;

  const X = i => padL + (n === 1 ? w / 2 : w * i / (n - 1));
  const Y = v => padT + h - (v - lo) / (hi - lo) * h;

  // 网格
  ctx.strokeStyle = '#22262e';
  ctx.fillStyle = '#8b93a1';
  ctx.lineWidth = 1;
  for (let g = 0; g <= 4; g++) {
    const v = lo + (hi - lo) * g / 4;
    const y = Y(v);
    ctx.beginPath(); ctx.moveTo(padL, y); ctx.lineTo(W - padR, y); ctx.stroke();
    ctx.fillText(fmtAxis(v), 6, y + 4);
  }

  // 基线，只有 VOC 图有
  if (pick.base != null && lo < pick.base && hi > pick.base) {
    ctx.strokeStyle = '#3b4250';
    ctx.setLineDash([4, 4]);
    ctx.beginPath(); ctx.moveTo(padL, Y(pick.base)); ctx.lineTo(W - padR, Y(pick.base)); ctx.stroke();
    ctx.setLineDash([]);
  }

  // 有效点按“间断不超过 MAX_SKIP 个桶”切段：
  // 零星缺失秒不再把曲线切成虚线，只有真正的长时间断档才断开
  const MAX_SKIP = Math.max(2, Math.round(n * 0.03));
  const segs = [];
  let cur = null, lastIdx = -1000000;
  for (let i = 0; i < n; i++) {
    if (!ok(b[i], pick.avg)) continue;
    if (!cur || i - lastIdx > MAX_SKIP) { cur = []; segs.push(cur); }
    cur.push(i);
    lastIdx = i;
  }

  // min/max 带
  ctx.fillStyle = pick.band;
  for (const seg of segs) {
    if (seg.length < 2) continue;
    ctx.beginPath();
    for (let k = 0; k < seg.length; k++) {
      const i = seg[k], x = X(i), y = Y(b[i][pick.max]);
      if (k === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
    }
    for (let k = seg.length - 1; k >= 0; k--) {
      const i = seg[k];
      ctx.lineTo(X(i), Y(b[i][pick.min]));
    }
    ctx.closePath();
    ctx.fill();
  }

  // 平均值折线
  ctx.strokeStyle = pick.color;
  ctx.lineWidth = 2;
  for (const seg of segs) {
    if (seg.length < 2) continue;
    ctx.beginPath();
    for (let k = 0; k < seg.length; k++) {
      const i = seg[k], x = X(i), y = Y(b[i][pick.avg]);
      if (k === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
    }
    ctx.stroke();
  }
}

function drawAll() {
  canvasW = Math.round($('cv').clientWidth);
  drawChart('cv', VOC);
  drawChart('cr', RAW);
  drawChart('cT', TEMP);
  drawChart('cH', HUM);
}

async function loadLive() {
  try {
    const j = await (await fetch('/api/live')).json();
    $('voc').textContent = j.voc;
    $('sraw').textContent = j.sraw;
    $('cnt').textContent = j.count;
    $('temp').textContent = j.t == null ? '--' : j.t.toFixed(1);
    $('rh').textContent = j.rh == null ? '--' : j.rh.toFixed(1);
    const run = j.run | 0;
    const st = $('st');
    if (run >= 60) {
      st.textContent = '有烟味';
      st.className = 'tag bad';
    } else if (run >= 10) {
      st.textContent = '气味上升 ' + run + 's';
      st.className = 'tag warn';
    } else {
      st.textContent = '正常';
      st.className = 'tag ok';
    }
  } catch (e) {}
}

window.addEventListener('resize', () => { if (series) drawAll(); });
loadSeries();
loadLive();
setInterval(loadLive, 2000);
setInterval(loadSeries, 30000);
</script>
</body>
</html>)HTML";
