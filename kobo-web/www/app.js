const W = 600, H = 800;
const WEEK_CHARS = ['', '一', '二', '三', '四', '五', '六', '日'];
const WEEK_NAMES = ['', '周一', '周二', '周三', '周四', '周五', '周六', '周日'];

let deviceState = { isoWday: 0, mday: 0, ip: '' };
let cachedRules = [];

// --- WMO Weather Code -> Chinese Label ---
function wmoLabel(code) {
  if (code === 0) return '晴';
  if (code === 1 || code === 2) return '多云';
  if (code === 3) return '阴';
  if (code === 45 || code === 48) return '雾';
  if ((code >= 51 && code <= 57) || code === 80) return '小雨';
  if ((code >= 61 && code <= 67) || code === 81 || code === 82) return '雨';
  if ((code >= 71 && code <= 77) || code === 85 || code === 86) return '雪';
  if (code >= 95) return '雷雨';
  return '多云';
}

function batStatusCn(s) {
  if (s === 'Charging') return '充电中';
  if (s === 'Full') return '已充满';
  if (s === 'Discharging') return '电池供电';
  return s || '未知';
}

// --- Tabs ---
const tabs = {
  sched: { btn: document.querySelector('#tab-sched'), panel: document.querySelector('#panel-sched') },
  tracker: { btn: document.querySelector('#tab-tracker'), panel: document.querySelector('#panel-tracker') },
  cast: { btn: document.querySelector('#tab-cast'), panel: document.querySelector('#panel-cast') },
  device: { btn: document.querySelector('#tab-device'), panel: document.querySelector('#panel-device') },
};

function switchTab(name) {
  Object.entries(tabs).forEach(([k, obj]) => {
    const active = k === name;
    obj.btn.classList.toggle('active', active);
    obj.btn.setAttribute('aria-selected', String(active));
    obj.panel.classList.toggle('hidden', !active);
  });
  if (name === 'sched') loadRules();
  if (name === 'tracker') loadTracker();
  if (name === 'device') loadStatus();
}

Object.entries(tabs).forEach(([k, obj]) => {
  obj.btn.addEventListener('click', () => switchTab(k));
});

// --- Unified API helper (/cgi-bin/api.cgi) ---
async function apiCall(mod, params = {}, bodyText = null, method = null) {
  const sp = new URLSearchParams({ m: mod, ...params, _t: String(Date.now()) });
  const opts = { cache: 'no-store' };
  const inferredPost = bodyText !== null || (params.action && params.action !== 'list' && params.action !== 'get');
  opts.method = method || (inferredPost ? 'POST' : 'GET');
  if (bodyText !== null) {
    opts.headers = { 'Content-Type': 'text/plain; charset=utf-8' };
    opts.body = bodyText;
  }
  const res = await fetch('/cgi-bin/api.cgi?' + sp.toString(), opts);
  const data = await res.json();
  if (!res.ok || !data.ok) throw new Error(data.error || '请求失败');
  return data;
}

// --- Live Status Telemetry ---
async function loadStatus(action = '') {
  try {
    const params = action ? { action } : {};
    const d = await apiCall('status', params, null, action ? 'POST' : 'GET');

    deviceState = { isoWday: d.isoWday || 0, mday: d.mday || 0, ip: d.ip || '' };

    const pill = document.querySelector('#online-pill');
    pill.textContent = d.uiRunning ? '运行中' : '已连接';
    pill.classList.add('online');

    document.querySelector('#hero-sub').textContent =
      `${d.time || '--'}  ·  ${d.ssid || d.ip || 'Kobo N905B'}`;

    document.querySelector('#m-bat').textContent = d.battery >= 0 ? `${d.battery}%` : '--';
    document.querySelector('#m-weather').textContent =
      d.weather && d.weather.valid ? `${d.weather.curTemp}° ${wmoLabel(d.weather.curCode)}` : '--';
    document.querySelector('#m-gallery').textContent = `${d.galleryCount ?? 0} 张`;
    document.querySelector('#m-rules').textContent = `${d.ruleCount ?? 0} 条`;

    // Device detail tab
    document.querySelector('#dev-uptime').textContent = `已运行 ${d.uptimeMin ?? 0} 分钟`;
    document.querySelector('#d-time').textContent = d.time || '--';
    document.querySelector('#d-net').textContent =
      d.ip ? `${d.ssid ? d.ssid + ' · ' : ''}${d.ip}` : '离线';
    document.querySelector('#d-bat').textContent =
      d.battery >= 0 ? `${d.battery}% · ${batStatusCn(d.batteryStatus)}` : '--';

    if (d.weather && d.weather.valid) {
      document.querySelector('#d-wtoday').textContent =
        `${d.weather.city || ''} ${wmoLabel(d.weather.curCode)} ${d.weather.curTemp}° (${d.weather.todayMin}°/${d.weather.todayMax}°) · ${d.weather.updated}`;
      document.querySelector('#d-wtom').textContent =
        `${wmoLabel(d.weather.tomCode)} ${d.weather.tomMin}° / ${d.weather.tomMax}°`;
    } else {
      document.querySelector('#d-wtoday').textContent = '未缓存';
      document.querySelector('#d-wtom').textContent = '--';
    }

    document.querySelector('#d-svc').textContent =
      `主控 ${d.uiRunning ? '正常' : '未运行'} · SSH ${d.sshRunning ? '开启' : '关闭'}`;
    document.querySelector('#d-ssh').textContent = `ssh root@${d.ip || location.hostname}`;

    if (cachedRules.length) renderRules(cachedRules);
    return d;
  } catch (e) {
    document.querySelector('#online-pill').textContent = '离线';
    document.querySelector('#online-pill').classList.remove('online');
    return null;
  }
}

// --- Recurring Schedule Rules (Multi-Select Weekly & Monthly) ---
const typeWBtn = document.querySelector('#type-w');
const typeMBtn = document.querySelector('#type-m');
const pickerW = document.querySelector('#picker-w');
const pickerM = document.querySelector('#picker-m');
const weekGrid = document.querySelector('#week-grid');
const monthGrid = document.querySelector('#month-grid');
const selectedSummary = document.querySelector('#selected-summary');
const schedTitle = document.querySelector('#sched-title');
const schedAdd = document.querySelector('#sched-add');
const schedStatus = document.querySelector('#sched-status');
const schedList = document.querySelector('#sched-list');
const ruleCountNote = document.querySelector('#rule-count-note');

let schedType = 'W';
const selectedWeeks = new Set([5]);  // default: Friday
const selectedMonths = new Set([10]); // default: 10th

// Build 7 weekday multi-select chips
for (let i = 1; i <= 7; i++) {
  const btn = document.createElement('button');
  btn.type = 'button';
  btn.className = 'day-chip';
  btn.dataset.val = String(i);
  btn.textContent = WEEK_CHARS[i];
  btn.addEventListener('click', () => {
    if (selectedWeeks.has(i)) selectedWeeks.delete(i);
    else selectedWeeks.add(i);
    syncSelectionUI();
  });
  weekGrid.appendChild(btn);
}

// Build 1..31 monthly multi-select chips
for (let d = 1; d <= 31; d++) {
  const btn = document.createElement('button');
  btn.type = 'button';
  btn.className = 'day-chip';
  btn.dataset.val = String(d);
  btn.textContent = String(d);
  btn.addEventListener('click', () => {
    if (selectedMonths.has(d)) selectedMonths.delete(d);
    else selectedMonths.add(d);
    syncSelectionUI();
  });
  monthGrid.appendChild(btn);
}

// Weekly presets
document.querySelectorAll('#picker-w .preset-btn').forEach(btn => {
  btn.addEventListener('click', () => {
    const p = btn.dataset.preset;
    selectedWeeks.clear();
    if (p === 'workday') [1, 2, 3, 4, 5].forEach(v => selectedWeeks.add(v));
    else if (p === 'weekend') [6, 7].forEach(v => selectedWeeks.add(v));
    else if (p === 'everyday') [1, 2, 3, 4, 5, 6, 7].forEach(v => selectedWeeks.add(v));
    syncSelectionUI();
  });
});

document.querySelector('#month-clear').addEventListener('click', () => {
  selectedMonths.clear();
  syncSelectionUI();
});

function formatDaysLabel(type, values) {
  const arr = [...values].sort((a, b) => a - b);
  if (arr.length === 0) return '未选择日期';
  if (type === 'W') {
    const key = arr.join(',');
    if (key === '1,2,3,4,5,6,7') return '每天';
    if (key === '1,2,3,4,5') return '工作日（周一至周五）';
    if (key === '6,7') return '周末（周六、周日）';
    if (arr.length === 1) return '每' + WEEK_NAMES[arr[0]];
    return '每周' + arr.map(v => WEEK_CHARS[v]).join('、');
  }
  if (arr.length === 1) return `每月 ${arr[0]} 日`;
  return `每月 ${arr.join('、')} 日`;
}

function formatBadgeShort(type, values) {
  const arr = [...values].sort((a, b) => a - b);
  if (type === 'W') {
    const key = arr.join(',');
    if (key === '1,2,3,4,5,6,7') return '每天';
    if (key === '1,2,3,4,5') return '工作日';
    if (key === '6,7') return '周末';
    if (arr.length === 1) return '每' + WEEK_NAMES[arr[0]];
    return '每周' + arr.map(v => WEEK_CHARS[v]).join('、');
  }
  return `每月${arr.join('、')}日`;
}

function syncSelectionUI() {
  weekGrid.querySelectorAll('.day-chip').forEach(btn => {
    btn.classList.toggle('selected', selectedWeeks.has(Number(btn.dataset.val)));
  });
  monthGrid.querySelectorAll('.day-chip').forEach(btn => {
    btn.classList.toggle('selected', selectedMonths.has(Number(btn.dataset.val)));
  });
  const activeSet = schedType === 'W' ? selectedWeeks : selectedMonths;
  selectedSummary.textContent = '已选：' + formatDaysLabel(schedType, activeSet);
}

typeWBtn.addEventListener('click', () => {
  schedType = 'W';
  typeWBtn.classList.add('active');
  typeMBtn.classList.remove('active');
  pickerW.classList.remove('hidden');
  pickerM.classList.add('hidden');
  syncSelectionUI();
});

typeMBtn.addEventListener('click', () => {
  schedType = 'M';
  typeMBtn.classList.add('active');
  typeWBtn.classList.remove('active');
  pickerM.classList.remove('hidden');
  pickerW.classList.add('hidden');
  syncSelectionUI();
});

syncSelectionUI();

function getRuleValues(rule) {
  if (Array.isArray(rule.values) && rule.values.length) return rule.values.map(Number);
  if (typeof rule.value === 'string') return rule.value.split(',').map(Number).filter(Boolean);
  if (typeof rule.value === 'number') return [rule.value];
  return [];
}

function isRuleActiveToday(rule) {
  const vals = getRuleValues(rule);
  if (rule.type === 'W' && deviceState.isoWday) return vals.includes(deviceState.isoWday);
  if (rule.type === 'M' && deviceState.mday) return vals.includes(deviceState.mday);
  return false;
}

function renderRules(rules) {
  cachedRules = rules || [];
  schedList.innerHTML = '';
  document.querySelector('#m-rules').textContent = `${cachedRules.length} 条`;
  ruleCountNote.textContent = cachedRules.length ? `共 ${cachedRules.length} 条` : '';

  if (cachedRules.length === 0) {
    const li = document.createElement('li');
    li.className = 'empty';
    li.textContent = '暂无重复事项规则，可在上方多选星期或日期添加。';
    schedList.appendChild(li);
    return;
  }

  const sorted = [...cachedRules].sort((a, b) => {
    const ta = isRuleActiveToday(a) ? 0 : 1;
    const tb = isRuleActiveToday(b) ? 0 : 1;
    if (ta !== tb) return ta - tb;
    if (a.type !== b.type) return a.type === 'W' ? -1 : 1;
    return (getRuleValues(a)[0] || 0) - (getRuleValues(b)[0] || 0);
  });

  for (const r of sorted) {
    const vals = getRuleValues(r);
    const activeToday = isRuleActiveToday(r);

    const li = document.createElement('li');
    li.className = 'rule-item' + (activeToday ? ' today' : '');

    const main = document.createElement('div');
    main.className = 'rule-main';

    const tags = document.createElement('div');
    tags.className = 'rule-tags';

    const badge = document.createElement('span');
    badge.className = 'badge' + (r.type === 'M' ? ' monthly' : '');
    badge.textContent = formatBadgeShort(r.type, vals);
    tags.appendChild(badge);

    if (activeToday) {
      const t = document.createElement('span');
      t.className = 'badge today-tag';
      t.textContent = '今日生效';
      tags.appendChild(t);
    }

    const title = document.createElement('span');
    title.className = 'rule-title';
    title.textContent = r.title;

    main.appendChild(tags);
    main.appendChild(title);

    const del = document.createElement('button');
    del.type = 'button';
    del.className = 'del-btn';
    del.textContent = '删除';
    del.addEventListener('click', () => deleteRule(r.id));

    li.appendChild(main);
    li.appendChild(del);
    schedList.appendChild(li);
  }
}

async function loadRules() {
  try {
    const data = await apiCall('schedule', { action: 'list' });
    renderRules(data.rules);
  } catch (e) {
    schedStatus.textContent = '加载失败：' + e.message;
  }
}

async function addRule() {
  const activeSet = schedType === 'W' ? selectedWeeks : selectedMonths;
  const vals = [...activeSet].sort((a, b) => a - b);
  const title = schedTitle.value.trim();

  if (vals.length === 0) {
    schedStatus.textContent = '请至少选择一个重复日期。';
    return;
  }
  if (!title) {
    schedStatus.textContent = '请先输入事项内容。';
    schedTitle.focus();
    return;
  }

  schedAdd.disabled = true;
  schedStatus.textContent = '正在保存并同步至 Kobo…';
  try {
    const data = await apiCall('schedule', { action: 'add', type: schedType, value: vals.join(',') }, title, 'POST');
    schedTitle.value = '';
    renderRules(data.rules);
    schedStatus.textContent = '已保存并实时同步到 Kobo 屏幕。';
  } catch (e) {
    schedStatus.textContent = '添加失败：' + e.message;
  } finally {
    schedAdd.disabled = false;
  }
}

async function deleteRule(id) {
  schedStatus.textContent = '正在删除…';
  try {
    const data = await apiCall('schedule', { action: 'delete', id }, null, 'POST');
    renderRules(data.rules);
    schedStatus.textContent = '已删除并同步到 Kobo。';
  } catch (e) {
    schedStatus.textContent = '删除失败：' + e.message;
  }
}

schedAdd.addEventListener('click', addRule);
schedTitle.addEventListener('keydown', e => {
  if (e.key === 'Enter') addRule();
});

// --- Photo Cast ---
const picker = document.querySelector('#image');
const canvas = document.querySelector('#preview');
const canvasEmpty = document.querySelector('#canvas-empty');
const ctx = canvas.getContext('2d', { willReadFrequently: true });
const send = document.querySelector('#send');
const rotateBtn = document.querySelector('#rotate');
const statusEl = document.querySelector('#status');
const cover = document.querySelector('#cover');
const dither = document.querySelector('#dither');
let image = null;
let angle = 0;

function formatLocalTimestamp() {
  const d = new Date();
  const pad = n => String(n).padStart(2, '0');
  return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())}_${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())}`;
}

function drawPreview() {
  if (!image) return;
  ctx.fillStyle = 'white';
  ctx.fillRect(0, 0, W, H);
  const swapped = (angle % 180) !== 0;
  const srcW = swapped ? image.naturalHeight : image.naturalWidth;
  const srcH = swapped ? image.naturalWidth : image.naturalHeight;
  const scale = cover.checked ? Math.max(W / srcW, H / srcH) : Math.min(W / srcW, H / srcH);
  const drawW = image.naturalWidth * scale;
  const drawH = image.naturalHeight * scale;

  ctx.save();
  ctx.translate(W / 2, H / 2);
  ctx.rotate((angle * Math.PI) / 180);
  ctx.drawImage(image, -drawW / 2, -drawH / 2, drawW, drawH);
  ctx.restore();
}

picker.addEventListener('change', () => {
  const file = picker.files[0];
  if (!file) return;
  angle = 0;
  image = new Image();
  image.onload = () => {
    canvasEmpty.classList.add('hidden');
    drawPreview();
    send.disabled = false;
    rotateBtn.disabled = false;
    statusEl.textContent = '预览已就绪，点击“立即投屏”发送。';
    URL.revokeObjectURL(image.src);
  };
  image.onerror = () => { statusEl.textContent = '无法读取这张图片。'; };
  image.src = URL.createObjectURL(file);
});

rotateBtn.addEventListener('click', () => {
  if (!image) return;
  angle = (angle + 90) % 360;
  drawPreview();
});

cover.addEventListener('change', drawPreview);

function rgb565() {
  const pixels = ctx.getImageData(0, 0, W, H).data;
  const gray = new Float32Array(W * H);
  for (let p = 0, i = 0; p < pixels.length; p += 4, i++) {
    gray[i] = 0.299 * pixels[p] + 0.587 * pixels[p + 1] + 0.114 * pixels[p + 2];
  }
  if (dither && dither.checked) {
    for (let y = 0; y < H; y++) {
      for (let x = 0; x < W; x++) {
        const idx = y * W + x;
        const oldVal = Math.max(0, Math.min(255, gray[idx]));
        const newVal = Math.round(oldVal / 17) * 17;
        gray[idx] = newVal;
        const err = oldVal - newVal;
        if (x + 1 < W) gray[idx + 1] += err * (7 / 16);
        if (y + 1 < H) {
          if (x > 0) gray[idx + W - 1] += err * (3 / 16);
          gray[idx + W] += err * (5 / 16);
          if (x + 1 < W) gray[idx + W + 1] += err * (1 / 16);
        }
      }
    }
  } else {
    for (let i = 0; i < gray.length; i++) {
      gray[i] = Math.round(Math.max(0, Math.min(255, gray[i])) / 17) * 17;
    }
  }
  const result = new Uint8Array(W * H * 2);
  for (let i = 0, o = 0; i < gray.length; i++, o += 2) {
    const y = gray[i] | 0;
    const value = ((y >> 3) << 11) | ((y >> 2) << 5) | (y >> 3);
    result[o] = value & 255;
    result[o + 1] = value >> 8;
  }
  return result;
}

send.addEventListener('click', async () => {
  if (!image) return;
  send.disabled = true;
  statusEl.textContent = '正在发送到 Kobo…';
  try {
    const saveParam = document.querySelector('#save').checked ? 'save=1&' : '';
    const query = `?${saveParam}ts=${encodeURIComponent(formatLocalTimestamp())}`;
    const response = await fetch('/cgi-bin/display.cgi' + query, { method: 'POST', body: rgb565() });
    if (!response.ok) throw new Error(await response.text());
    const result = await response.json();
    statusEl.textContent = result.saved
      ? '已投屏，并已存入 Kobo 图库。'
      : '已临时投屏（在 Kobo 屏幕上轻触可收藏或设锁屏）。';
    loadStatus();
  } catch (error) {
    statusEl.textContent = '发送失败：' + error.message;
  } finally {
    send.disabled = false;
  }
});

// --- Device Quick Actions ---
const devFeedback = document.querySelector('#device-feedback');

document.querySelector('#btn-weather').addEventListener('click', async () => {
  devFeedback.textContent = '正在拉取最新天气…';
  const d = await loadStatus('weather');
  if (d && d.weather && d.weather.valid) {
    devFeedback.textContent = `天气已更新：${d.weather.city || ''} ${wmoLabel(d.weather.curCode)} ${d.weather.curTemp}°`;
  } else {
    devFeedback.textContent = '天气更新失败，请检查 Kobo 外网连接。';
  }
});

document.querySelector('#btn-synctime').addEventListener('click', async () => {
  devFeedback.textContent = '正在同步手机时间…';
  try {
    const data = await apiCall('time', { ts: formatLocalTimestamp() }, null, 'POST');
    devFeedback.textContent = '已同步时间：' + data.synced;
    loadStatus();
  } catch (e) {
    devFeedback.textContent = '时间同步失败：' + e.message;
  }
});

document.querySelector('#btn-wake').addEventListener('click', async () => {
  devFeedback.textContent = '正在唤醒 Kobo 主桌面…';
  try {
    await apiCall('wake', {}, null, 'POST');
    devFeedback.textContent = '已唤醒 Kobo 主桌面。';
    loadStatus();
  } catch (e) {
    devFeedback.textContent = '唤醒失败：' + e.message;
  }
});

document.querySelector('#btn-refresh').addEventListener('click', async () => {
  devFeedback.textContent = '正在刷新状态…';
  await loadStatus();
  devFeedback.textContent = '状态已刷新。';
});

document.querySelector('#btn-copy-ssh').addEventListener('click', async () => {
  const txt = document.querySelector('#d-ssh').textContent;
  try {
    await navigator.clipboard.writeText(txt);
    devFeedback.textContent = '已复制：' + txt;
  } catch {
    devFeedback.textContent = '请手动复制：' + txt;
  }
});

// --- Progress Tracker ---
let trackerTasks = [];
let selectedTaskId = '';
let defaultSubWeight = 1;

const trTaskName = document.querySelector('#tr-task-name');
const trTaskAdd = document.querySelector('#tr-task-add');
const trTaskList = document.querySelector('#tr-task-list');
const trDetailCard = document.querySelector('#tr-detail-card');
const trCurTitle = document.querySelector('#tr-cur-title');
const trCurSummary = document.querySelector('#tr-cur-summary');
const trCurBar = document.querySelector('#tr-cur-bar');
const trSubInput = document.querySelector('#tr-sub-input');
const trSubAdd = document.querySelector('#tr-sub-add');
const trSubList = document.querySelector('#tr-sub-list');
const trStatus = document.querySelector('#tr-status');
const trGenPre = document.querySelector('#tr-gen-pre');
const trGenStart = document.querySelector('#tr-gen-start');
const trGenEnd = document.querySelector('#tr-gen-end');
const trGenSuf = document.querySelector('#tr-gen-suf');
const trGenBtn = document.querySelector('#tr-gen-btn');

document.querySelectorAll('.tr-wpill').forEach((btn) => {
  btn.addEventListener('click', () => {
    defaultSubWeight = Number(btn.dataset.w) || 1;
    document.querySelectorAll('.tr-wpill').forEach((b) => b.classList.toggle('active', b === btn));
  });
});

function calcTaskProgress(task) {
  const subs = task.subtasks || [];
  let doneCnt = 0, doneW = 0, totalW = 0;
  for (const s of subs) {
    const w = Number(s.weight) || 1;
    totalW += w;
    if (s.done) {
      doneCnt++;
      doneW += w;
    }
  }
  const pct = totalW > 0 ? Math.round((doneW * 1000) / totalW) / 10 : 0;
  const pctText = Number.isInteger(pct) ? `${pct}%` : `${pct.toFixed(1)}%`;
  return { count: subs.length, doneCnt, doneW, totalW, pct, pctText };
}

function renderTracker() {
  trTaskList.innerHTML = '';
  if (!trackerTasks.length) {
    const li = document.createElement('li');
    li.className = 'empty';
    li.textContent = '暂无追踪任务，可在上方输入课程或项目名称新建。';
    trTaskList.appendChild(li);
    trDetailCard.classList.add('hidden');
    selectedTaskId = '';
    return;
  }

  if (!trackerTasks.some((t) => t.id === selectedTaskId)) {
    selectedTaskId = trackerTasks[0].id;
  }

  for (const t of trackerTasks) {
    const p = calcTaskProgress(t);
    const li = document.createElement('li');
    li.className = 'tr-task-item' + (t.id === selectedTaskId ? ' active' : '');

    const top = document.createElement('div');
    top.className = 'tr-task-top';

    const name = document.createElement('span');
    name.className = 'tr-task-name';
    name.textContent = t.name;

    const meta = document.createElement('div');
    meta.className = 'tr-task-meta';
    const pct = document.createElement('span');
    pct.textContent = `${p.pctText} (${p.doneCnt}/${p.count})`;
    const del = document.createElement('button');
    del.type = 'button';
    del.className = 'tr-sub-del';
    del.textContent = '删除';
    del.addEventListener('click', (e) => {
      e.stopPropagation();
      delTrackerTask(t.id);
    });
    meta.appendChild(pct);
    meta.appendChild(del);

    top.appendChild(name);
    top.appendChild(meta);

    const track = document.createElement('div');
    track.className = 'tr-bar-track';
    const fill = document.createElement('div');
    fill.className = 'tr-bar-fill';
    fill.style.width = `${p.pct}%`;
    track.appendChild(fill);

    li.appendChild(top);
    li.appendChild(track);
    li.addEventListener('click', () => {
      selectedTaskId = t.id;
      renderTracker();
    });
    trTaskList.appendChild(li);
  }

  const cur = trackerTasks.find((t) => t.id === selectedTaskId);
  if (!cur) {
    trDetailCard.classList.add('hidden');
    return;
  }
  const cp = calcTaskProgress(cur);
  trDetailCard.classList.remove('hidden');
  trCurTitle.textContent = cur.name;
  trCurSummary.textContent = `${cp.pctText} · ${cp.doneCnt}/${cp.count}项 · 权重${cp.doneW}/${cp.totalW}`;
  trCurBar.style.width = `${cp.pct}%`;

  trSubList.innerHTML = '';
  const subs = cur.subtasks || [];
  if (!subs.length) {
    const li = document.createElement('li');
    li.className = 'empty';
    li.textContent = '暂无子任务，可在上方粘贴目录或编号一键生成。';
    trSubList.appendChild(li);
    return;
  }

  for (const s of subs) {
    const li = document.createElement('li');
    li.className = 'tr-sub-item' + (s.done ? ' done' : '');

    const cb = document.createElement('input');
    cb.type = 'checkbox';
    cb.className = 'tr-sub-check';
    cb.checked = !!s.done;
    cb.addEventListener('change', () => toggleTrackerSub(s.id));

    const title = document.createElement('span');
    title.className = 'tr-sub-title';
    title.textContent = s.title;

    const wgroup = document.createElement('div');
    wgroup.className = 'tr-sub-weights';
    for (const wv of [1, 2, 3]) {
      const wb = document.createElement('button');
      wb.type = 'button';
      wb.className = 'tr-wmini' + (Number(s.weight) === wv ? ' active' : '');
      wb.textContent = `×${wv}`;
      wb.addEventListener('click', () => setTrackerWeight(s.id, wv));
      wgroup.appendChild(wb);
    }

    const del = document.createElement('button');
    del.type = 'button';
    del.className = 'tr-sub-del';
    del.textContent = '删';
    del.addEventListener('click', () => delTrackerSub(s.id));

    li.appendChild(cb);
    li.appendChild(title);
    li.appendChild(wgroup);
    li.appendChild(del);
    trSubList.appendChild(li);
  }
}

async function trackerRequest(params, bodyText = null) {
  const data = await apiCall('tracker', params, bodyText);
  trackerTasks = data.tasks || [];
  renderTracker();
  return data;
}

async function loadTracker() {
  try {
    await trackerRequest({ action: 'list' });
  } catch (e) {
    trStatus.textContent = '加载进度追踪失败：' + e.message;
  }
}

async function delTrackerTask(id) {
  try {
    await trackerRequest({ action: 'del_task', id });
    trStatus.textContent = '已删除任务并同步到 Kobo。';
  } catch (e) {
    trStatus.textContent = '删除失败：' + e.message;
  }
}

async function toggleTrackerSub(id) {
  try {
    await trackerRequest({ action: 'toggle_sub', id });
  } catch (e) {
    trStatus.textContent = '切换失败：' + e.message;
  }
}

async function setTrackerWeight(id, w) {
  try {
    await trackerRequest({ action: 'set_weight', id, weight: String(w) });
  } catch (e) {
    trStatus.textContent = '修改权重失败：' + e.message;
  }
}

async function delTrackerSub(id) {
  try {
    await trackerRequest({ action: 'del_sub', id });
  } catch (e) {
    trStatus.textContent = '删除失败：' + e.message;
  }
}

trTaskAdd.addEventListener('click', async () => {
  const name = trTaskName.value.trim();
  if (!name) { trStatus.textContent = '请输入任务名称。'; return; }
  trTaskAdd.disabled = true;
  try {
    const prevIds = new Set(trackerTasks.map((t) => t.id));
    await trackerRequest({ action: 'add_task' }, name);
    const added = trackerTasks.find((t) => !prevIds.has(t.id));
    if (added) {
      selectedTaskId = added.id;
      renderTracker();
    }
    trTaskName.value = '';
    trStatus.textContent = `已新建「${name}」。`;
  } catch (e) {
    trStatus.textContent = '新建失败：' + e.message;
  } finally {
    trTaskAdd.disabled = false;
  }
});

trSubAdd.addEventListener('click', async () => {
  if (!selectedTaskId) return;
  const text = trSubInput.value.trim();
  if (!text) { trStatus.textContent = '请输入至少一条子任务。'; return; }
  trSubAdd.disabled = true;
  try {
    await trackerRequest({ action: 'add_sub', task_id: selectedTaskId, weight: String(defaultSubWeight) }, text);
    trSubInput.value = '';
    trStatus.textContent = `已添加并同步（默认权重 ×${defaultSubWeight}）。`;
  } catch (e) {
    trStatus.textContent = '添加失败：' + e.message;
  } finally {
    trSubAdd.disabled = false;
  }
});

trGenBtn.addEventListener('click', async () => {
  if (!selectedTaskId) return;
  const pre = trGenPre.value || '';
  const suf = trGenSuf.value || '';
  const s = Math.max(1, parseInt(trGenStart.value, 10) || 1);
  const e = Math.max(s, Math.min(s + 99, parseInt(trGenEnd.value, 10) || s));
  const lines = [];
  const pad = e >= 10 ? 2 : 1;
  for (let i = s; i <= e; i++) {
    lines.push(`${pre}${String(i).padStart(pad, '0')}${suf}`);
  }
  trGenBtn.disabled = true;
  try {
    await trackerRequest({ action: 'add_sub', task_id: selectedTaskId, weight: String(defaultSubWeight) }, lines.join('\n'));
    trStatus.textContent = `已生成 ${lines.length} 条子任务并同步到 Kobo。`;
  } catch (err) {
    trStatus.textContent = '生成失败：' + err.message;
  } finally {
    trGenBtn.disabled = false;
  }
});

// Initial load
loadStatus().then(() => { loadRules(); loadTracker(); });
