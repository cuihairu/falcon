/**
 * @file web_console_assets.cpp
 * @brief 内嵌 NAS Web 控制台单页（todo NAS-010）——正文见 hpp
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#include "rpc/web_console_assets.hpp"

namespace falcon::daemon::rpc {

std::string web_console_html() {
    // 定界符 WEB：正文不得出现 ")WEB" 序列
    return R"WEB(<!DOCTYPE html>
<!-- falcon-web-console -->
<html lang="zh-CN" data-app="falcon-web-console">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Falcon 下载控制台</title>
<style>
  :root {
    color-scheme:light dark;
    --bg:#e1edff; --paper:#fff; --rail:#f3f7fe; --line:#dce5f0; --ink:#192941;
    --muted:#52657d; --blue:#265bd2; --tint:#e1ecff; --ok:#137859; --red:#bc3344;
  }
  @media(prefers-color-scheme:dark) {
    :root {
      --bg:#101929; --paper:#1e293b; --rail:#192333; --line:#35445b; --ink:#edf3ff;
      --muted:#afbed4; --blue:#9ec4ff; --tint:#293f62; --ok:#73e5bb; --red:#ff95a2;
    }
  }
  * { box-sizing:border-box; }
  [hidden] { display:none!important; }
  body { margin:0; font:14px/1.55 system-ui,sans-serif; font-variant-numeric:tabular-nums;
         color:var(--ink); background:linear-gradient(145deg,var(--bg),var(--tint)) fixed; }
  main { margin:4vh auto; width:min(1160px,94%); background:var(--paper); border-radius:16px;
         box-shadow:0 15px 48px #152d5624; overflow:hidden; }
  header,.tools,#add-row,#browse-row,#pair-row { display:flex; flex-wrap:wrap; gap:10px; align-items:center; }
  header { border-bottom:1px solid var(--line); padding:14px 22px; }
  header svg { width:28px; height:28px; }
  h1,h2,h3,p { margin:0; }
  h1 { font-size:17px; }
  h2 { font-size:21px; }
  h3 { font-size:17px; }
  #conn-state { margin-left:auto; font-size:13px; overflow-wrap:anywhere; }
  #conn-state.ok::before { content:"●"; padding-right:6px; font-size:11px; }
  input,button,select { color:inherit; background:var(--paper); border:1px solid var(--line);
    font:inherit; min-width:0; max-width:100%; padding:8px 11px; border-radius:8px; }
  button,select { cursor:pointer; }
  button { font-size:13px; font-weight:550; white-space:nowrap; }
  button:not(.ghost,.tab) { background:#265bd2; border-color:transparent; color:#fff; }
  button:hover:enabled { filter:brightness(.93); border-color:var(--blue); }
  button:disabled { opacity:.55; cursor:default; }
  :focus-visible { outline:2px solid var(--blue); outline-offset:2px; }
  #login-card { width:min(390px,100%); margin:auto; padding:62px 22px; }
  #login-row { display:grid; gap:10px; }
  #login-row p { margin-bottom:10px; }
  #login-msg:empty,#add-msg:empty { display:none; }
  #app-card { display:grid; grid-template-columns:186px minmax(0,1fr); min-height:480px; }
  .tabs { background:var(--rail); display:flex; flex-direction:column; padding:20px 12px; gap:5px; }
  .tab { display:flex; gap:12px; align-items:center; font-size:14px; background:none;
         border-color:transparent; padding:11px 14px; color:var(--muted); }
  .tab svg { width:18px; height:18px; stroke:currentColor; stroke-width:1.8; fill:none;
             stroke-linecap:round; stroke-linejoin:round; }
  .tab.active { color:var(--blue); background:var(--tint); font-weight:650; }
  .content { min-width:0; padding:24px; }
  .tools,#add-row,#browse-row,#pair-row { margin-bottom:16px; }
  #add-row { background:var(--rail); padding:14px; border-radius:10px; }
  #add-url { flex:2 1 200px; }
  #add-dir { flex:1 1 140px; }
  #add-msg { margin-bottom:12px; }
  #search { margin-left:auto; width:185px; }
  #stats,.muted,.blank,#console-boundary { color:var(--muted); font-size:13px; }
  #stats { margin-left:auto; }
  #console-boundary { border-top:1px solid var(--line); padding:12px 22px; font-size:12px; }
  table { width:100%; border-collapse:collapse; font-size:13px; }
  th,td { text-align:left; padding:14px 9px; overflow-wrap:anywhere; }
  th { background:var(--rail); color:var(--muted); font-weight:500; padding-block:9px; }
  tr + tr { border-top:1px solid var(--line); }
  th:last-child,td:last-child { text-align:right; }
  .transfer td:first-child { width:34%; }
  .transfer td:nth-child(3) { width:23%; }
  .transfer td:last-child { width:145px; }
  .transfer b { font-size:14px; }
  .transfer .muted { font-size:12px; }
  .transfer [data-state=active] { color:var(--blue); }
  .transfer [data-state=complete] { color:var(--ok); }
  .transfer [data-state=paused],.transfer [data-state=waiting] { color:var(--muted); }
  .act { padding:5px 7px; margin:2px 0 2px 4px; }
  [data-a=remove],[data-p] { color:var(--muted); border-color:transparent; }
  [data-a=remove]:hover,[data-p]:hover { color:var(--red); border-color:var(--red)!important; }
  progress { display:block; width:100%; height:6px; margin:6px 0; border:0; border-radius:8px;
             overflow:hidden; appearance:none; background:var(--line); }
  progress::-webkit-progress-bar { background:var(--line); }
  progress::-webkit-progress-value { background:var(--blue); }
  progress::-moz-progress-bar { background:var(--blue); }
  .err { color:var(--red); }
  .ok { color:var(--ok); }
  .blank { text-align:center; padding:58px 8px; }
  .blank strong { display:block; margin-bottom:4px; font-size:16px; color:var(--ink); }
  .blank svg { width:48px; height:48px; margin-bottom:8px; color:var(--blue); }
  td[colspan]:only-child { text-align:center; color:var(--muted); padding:26px 0; }
  #login-msg { margin-top:12px; }
  #add-msg,#login-msg,.err { overflow-wrap:anywhere; }
  #add-row:not([hidden]) + #add-msg { margin-top:6px; }
  #add-row:not([hidden]) ~ #tasks-card #task-empty { display:none; }
  .blank button { margin:14px auto 0; display:block; }
  #browse-path { overflow-wrap:anywhere; }
  .dlink { color:var(--blue); text-underline-offset:3px; }
  #pair-code { font:600 21px monospace; color:var(--blue); letter-spacing:3px; }
  #pair-row,#browse-row { padding:14px; background:var(--rail); border-radius:10px; }
  @media(max-width:980px) {
    main { margin:0; width:100%; border-radius:0; min-height:100vh; }
    #app-card { display:block; min-height:0; }
    .tabs { flex-direction:row; padding:8px; }
    .tab { flex:1; justify-content:center; padding:9px 4px; }
    .content { padding:18px; }
  }
  @media(max-width:720px) {
    .tab svg,.transfer thead { display:none; }
    .tab { font-size:13px; }
    header { padding:12px; gap:6px; }
    h1 { font-size:15px; }
    h2 { font-size:18px; }
    .content { padding:15px 12px; }
    #stats { margin:0; flex-basis:100%; }
    #add-row { display:grid; grid-template-columns:auto minmax(0,1fr); }
    #add-btn { grid-column:1/-1; }
    #search { width:100px; flex:1; }
    .transfer,.transfer tbody { display:block; }
    .transfer tr { display:grid; grid-template-columns:minmax(0,1fr) auto; gap:8px; padding:14px 0; }
    .transfer tr td:nth-child(n) { display:block; width:auto; padding:0; }
    .transfer td:nth-child(2),.transfer td:nth-child(4) { text-align:right; max-width:34vw; }
    .transfer td:last-child { grid-column:1/-1; }
    .act { padding:8px 10px; }
    th,td { padding:9px 4px; }
    #browse-table th:nth-child(2),#browse-table td:nth-child(2) { display:none; }
  }
</style>
</head>
<body>
<main>
<header>
  <svg viewBox="0 0 32 32" aria-hidden="true"><rect width="32" height="32" rx="8" fill="#265bd2"/><path d="M16 6v14m-6-6 6 6 6-6M7 22v3h18v-3" stroke="#fff" fill="none" stroke-width="2.4" stroke-linejoin="round" stroke-linecap="round"/></svg>
  <h1>Falcon 下载控制台</h1>
  <span id="conn-state" role="status">未连接</span>
  <button id="reconnect-btn" hidden>重新连接</button>
  <button id="logout-btn" class="ghost" hidden>断开</button>
</header>
  <div id="login-card">
    <div id="login-row">
      <h2>连接下载服务</h2>
      <p class="muted" id="host"></p>
      <label for="token">RPC 口令</label>
      <input id="token" type="password" placeholder="请输入节点的 RPC 口令" autocomplete="off">
      <button id="connect-btn">连接</button>
    </div>
    <p id="login-msg" class="err" role="alert"></p>
  </div>
  <div id="app-card" hidden>
    <nav class="tabs" id="console-tabs" aria-label="控制台">
      <button class="tab active" data-screen="tasks"><svg viewBox="0 0 24 24" aria-hidden="true"><path d="M12 3v13m-5-5 5 5 5-5M3 16v5h18v-5"/></svg>下载任务</button>
      <button class="tab" data-screen="history"><svg viewBox="0 0 24 24" aria-hidden="true"><path d="M3 11a9 9 0 1 1 2 7M3 5v6h6m3-4v6l3 2"/></svg>历史记录</button>
      <button class="tab" data-screen="browse"><svg viewBox="0 0 24 24" aria-hidden="true"><path d="M2 5h7l3 3h10v12H2ZM2 11h20"/></svg>文件浏览</button>
      <button class="tab" data-screen="pair"><svg viewBox="0 0 24 24" aria-hidden="true"><path d="M12 15H2V4h14v3M9 15v4m-4 0h7M15 9h7v12h-7Z"/></svg>设备配对</button>
    </nav>
    <div class="content">
    <div class="tools">
      <h2 id="heading">下载任务</h2>
      <div id="stats"></div>
      <button id="new-task" aria-expanded="false" aria-controls="add-row">＋ 新建下载</button>
    </div>
    <form id="add-row" hidden>
      <label for="add-url">链接</label>
      <input id="add-url" required placeholder="https:// 或 magnet:" autocomplete="off">
      <label for="add-dir">目录</label>
      <input id="add-dir" value="/downloads">
      <button id="add-btn">添加任务</button>
    </form>
    <div id="add-msg" role="status"></div>
    <div id="filters" class="tools">
      <select id="state-filter" aria-label="按状态筛选"></select>
      <input id="search" type="search" aria-label="搜索已加载的任务" placeholder="搜索已加载的任务">
    </div>
    <div id="tasks-card">
      <table id="task-table" class="transfer">
        <thead><tr><th>文件 / 目录</th><th>状态</th><th>进度</th><th>速度</th><th>操作</th></tr></thead>
        <tbody id="task-body"></tbody>
      </table>
      <div class="blank" id="task-empty" hidden>
        <svg aria-hidden="true" viewBox="0 0 48 48" fill="none" stroke="currentColor" stroke-width="2.5" stroke-linejoin="round" stroke-linecap="round">
          <path d="M24 6v21m-8-8 8 8 8-8M6 29l6-14h3m18 0h3l6 14v11H6V29h11l3 5h8l3-5h11"/>
        </svg>
        <strong>暂无下载任务（空队列）</strong>添加链接后，节点将在后台下载文件。
        <button id="first-task">新建下载</button>
      </div>
    </div>
    <div id="history-card" hidden>
      <table id="history-table" class="transfer">
        <thead><tr><th>文件 / 目录</th><th>状态</th><th>进度</th><th>速度</th><th>操作</th></tr></thead>
        <tbody id="history-body"></tbody>
      </table>
      <div class="blank" id="history-empty" hidden>
        <strong>暂无历史记录</strong>下载完成或停止后，任务会显示在这里。
      </div>
    </div>
    <div class="blank" id="no-match" hidden>没有匹配的任务<button id="reset-filter" class="ghost">清除筛选</button></div>
    <div id="browse-card" hidden>
      <div id="browse-row">
        <label for="browse-src">位置</label>
        <select id="browse-src"></select>
        <span id="browse-path" class="muted"></span>
        <button id="browse-up" class="ghost">上级</button>
        <button id="browse-refresh" class="ghost">刷新</button>
        <span id="browse-msg" class="err" style="font-size:12px"></span>
      </div>
      <table id="browse-table" style="margin-top:10px">
        <thead><tr><th>名称</th><th>类型</th><th>大小</th><th>修改时间</th></tr></thead>
        <tbody id="browse-body"></tbody>
      </table>
    </div>
    <div id="pair-card" hidden>
      <div id="pair-row">
        <span class="muted">在另一台设备上输入配对码并确认。</span>
        <button id="pair-start">发起配对</button>
        <button id="pair-cancel" class="ghost" hidden>取消配对</button>
        <span id="pair-code"></span>
        <span id="pair-state" class="muted"></span>
        <span id="pair-msg" class="err" style="font-size:12px"></span>
      </div>
      <table id="pair-table" style="margin-top:10px">
        <thead><tr><th>已配对设备</th><th>配对时间</th><th>操作</th></tr></thead>
        <tbody id="pair-body"></tbody>
      </table>
    </div>
    </div>
  </div>
  <footer id="console-boundary">此控制台不写入设备配置。Docker Compose 部署请在 NAS 上管理，OpenWrt 服务设置和日志请在 LuCI 中查看。</footer>
</main>
<script>
(function () {
  'use strict';
  var token = '';
  var timer = null;
  var $ = function (id) { return document.getElementById(id); };

  var session = new AbortController();
  var screen = 'tasks';
  var rows = { tasks: null, history: null };
  var pollId = 0;
  var browseId = 0;
  var pairId = 0;
  $('host').textContent = location.host;

  function rpc(method, params) {
    var signal = session.signal;
    var body = { jsonrpc: '2.0', id: 'web', method: method,
                 params: ['token:' + token].concat(params || []) };
    return fetch('/jsonrpc', {
      method: 'POST', signal: signal,
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body)
    }).then(function (r) { return r.json(); }).then(function (j) {
      if (signal.aborted) throw new DOMException('Disconnected', 'AbortError');
      if (j.error) { throw new Error(j.error.message || ('错误码 ' + j.error.code)); }
      return j.result;
    });
  }

  function bytes(n) {
    n = Number(n) || 0;
    var u = ['B', 'KB', 'MB', 'GB', 'TB'], i = 0;
    while (n >= 1024 && i < u.length - 1) { n /= 1024; i++; }
    return n.toFixed(n >= 100 || i === 0 ? 0 : 1) + ' ' + u[i];
  }

  function esc(s) {
    var d = document.createElement('div');
    d.textContent = s == null ? '' : String(s);
    return d.innerHTML.replace(/"/g, '&quot;');
  }

  var labels = { active: '下载中', waiting: '等待中', paused: '已暂停',
                 complete: '已完成', error: '失败', removed: '已移除' };

  function firstFile(t) {
    return (t.files || []).find(function (f) { return f && f.path; });
  }

  function taskName(t) {
    var file = firstFile(t);
    return (file && file.path.split(/[\\/]/).filter(Boolean).pop()) || String(t.gid);
  }

  function statusText(t, status) {
    var label = labels[status] || status;
    return status === 'error' && t.errorMessage
        ? '<span class="err">' + esc(label) + ': ' + esc(t.errorMessage) + '</span>'
        : esc(label);
  }

  function speedOf(t) {
    if (t.status !== 'active') return '—';
    return bytes(t.downloadSpeed) + '/s';
  }

  function rowOf(t) {
    var total = Number(t.totalLength) || 0;
    var done = Number(t.completedLength) || 0;
    var pct = total > 0 ? Math.min(100, Math.max(0, Math.round(done * 100 / total))) : 0;
    var file = firstFile(t);
    var name = taskName(t);
    var dir = t.dir || (file ? file.path.slice(0, -name.length) : '');
    var row = '<tr>';
    row += '<td><b>' + esc(name) + '</b>'
        + '<div class="muted">' + esc(dir) + '</div>'
        + '<div class="muted">ID ' + esc(t.gid) + '</div></td>';
    row += '<td data-state="' + esc(t.status) + '">' + statusText(t, t.status) + '</td>';
    row += '<td>' + (total > 0 ? pct + '%' : '大小未知')
        + '<progress max="100" aria-label="下载进度" value="' + pct + '"></progress>'
        + '<span class="muted">' + bytes(done) + (total > 0 ? ' / ' + bytes(total) : '') + '</span></td>';
    row += '<td>' + esc(speedOf(t)) + '</td>';
    row += '<td>';
    if (t.status === 'active' || t.status === 'waiting') {
      row += '<button class="act ghost" data-a="pause" data-g="' + esc(t.gid)
          + '">暂停</button>';
    }
    if (t.status === 'paused' || t.status === 'waiting') {
      row += '<button class="act ghost" data-a="unpause" data-g="' + esc(t.gid)
          + '">继续</button>';
    }
    if (t.status !== 'removed') {
      // 停止态（完成/失败）的历史条目走 removeDownloadResult，活动/等待
      // 任务走 remove
      var stopped = (t.status === 'complete' || t.status === 'error') ? '1' : '0';
      row += '<button class="act ghost" data-a="remove" data-stopped="'
          + stopped + '" data-g="' + esc(t.gid) + '">移除</button>';
    }
    row += '</td></tr>';
    return row;
  }

  function renderTasks() {
    if (screen !== 'tasks' && screen !== 'history') return;
    var list = rows[screen];
    var key = screen === 'tasks' ? 'task' : 'history';
    var state = $('state-filter').value;
    var query = $('search').value.trim().toLowerCase();
    var shown = (list || []).filter(function (t) {
      return (!state || t.status === state) &&
        (!query || taskName(t).toLowerCase().includes(query) || String(t.gid).toLowerCase().includes(query));
    });
    $('filters').hidden = !list || !list.length;
    updateAddButton();
    $(key + '-table').hidden = !shown.length;
    $(key + '-empty').hidden = !list || !!list.length;
    $('no-match').hidden = !list || !list.length || !!shown.length;
    var body = $(key + '-body');
    var html = shown.map(rowOf).join('');
    if (body.rendered === html) return;
    body.rendered = html;
    var focused = body.contains(document.activeElement) ? document.activeElement.dataset : null;
    body.innerHTML = html;
    if (focused) {
      var replacement = Array.from(body.querySelectorAll('button')).find(function (b) {
        return b.dataset.g === focused.g && b.dataset.a === focused.a;
      });
      if (replacement) replacement.focus({preventScroll:true});
    }
  }

  function resetSession() {
    stopPolling();
    session.abort();
    session = new AbortController();
    ++pollId;
    ++browseId;
    ++pairId;
  }

  function renderError(e) {
    if (e.name === 'AbortError') return;
    resetSession();
    $('conn-state').textContent = '连接中断';
    $('conn-state').className = 'err';
    $('login-msg').textContent = '无法读取节点状态，请重新连接或断开后更换口令。';
    $('app-card').hidden = true;
    $('login-card').hidden = false;
    $('login-row').hidden = true;
    $('reconnect-btn').hidden = false;
  }

  function refresh() {
    stopPolling();
    var id = ++pollId;
    var stopped = rpc('falcon.task.stopped', [0, 50]);
    var waiting = rpc('falcon.task.waiting', [0, 50]);
    var active = rpc('falcon.task.active', []);
    var stat = rpc('falcon.daemon.stats', []);
    Promise.all([active, waiting, stopped, stat]).then(function (r) {
      if (id !== pollId) return;
      rows.tasks = r[0].concat(r[1]);
      rows.history = r[2];
      renderTasks();
      $('stats').textContent = '活动 ' + r[3].numActive + ' · 等待 ' + r[3].numWaiting + ' · 已停止 ' + r[3].numStopped
          + ' · ↓ ' + bytes(r[3].downloadSpeed) + '/s';
      if (screen === 'pair') loadPairing();
      timer = setTimeout(refresh, 2000);
    }).catch(function (e) { if (id === pollId) renderError(e); });
  }

  function stopPolling() {
    if (timer) { clearTimeout(timer); timer = null; }
  }

  function logout() {
    resetSession();
    token = '';
    rows = { tasks: null, history: null };
    $('task-body').rendered = $('history-body').rendered = null;
    ['token', 'add-url', 'search'].forEach(function (key) { $(key).value = ''; });
    $('add-dir').value = '/downloads';
    $('add-btn').disabled = false;
    ['stats','add-msg','login-msg','pair-code','pair-state','pair-msg','browse-path','browse-msg',
     'task-body','history-body','pair-body','browse-body','browse-src'].forEach(function (key) {
      $(key).textContent = '';
    });
    browse = { src: '', path: '/' };
    $('login-row').hidden = false;
    $('pair-start').hidden = false;
    $('pair-cancel').hidden = true;
    selectScreen('tasks');
    $('app-card').hidden = true;
    $('logout-btn').hidden = true;
    $('reconnect-btn').hidden = true;
    $('login-card').hidden = false;
    $('conn-state').textContent = '未连接';
    $('conn-state').className = '';
  }

  function connect(retry) {
    if ($('connect-btn').disabled) return;
    if (!retry) token = $('token').value;
    $('token').value = '';
    $('login-msg').textContent = '';
    $('token').disabled = $('connect-btn').disabled = $('reconnect-btn').disabled = true;
    rpc('falcon.daemon.stats', []).then(function () {
      $('login-card').hidden = true;
      $('app-card').hidden = false;
      $('logout-btn').hidden = false;
      $('reconnect-btn').hidden = true;
      $('conn-state').textContent = '已连接';
      $('conn-state').className = 'ok';
      $('add-btn').disabled = false;
      refresh();
      loadSources();
      loadBrowse();
    }).catch(function (e) {
      if (e.name === 'AbortError') return;
      logout();
      $('login-msg').textContent = '连接失败，请检查节点地址和 RPC 口令。';
    }).finally(function () {
      $('token').disabled = $('connect-btn').disabled = $('reconnect-btn').disabled = false;
    });
  }

  function updateAddButton() {
    var open = !$('add-row').hidden;
    $('new-task').setAttribute('aria-expanded', String(open));
    $('new-task').textContent = open ? '收起' : '＋ 新建下载';
    $('new-task').hidden = screen !== 'tasks' || (!open && !!rows.tasks && !rows.tasks.length);
  }

  function toggleAdd(open) {
    $('add-row').hidden = !open;
    updateAddButton();
    $('add-msg').textContent = '';
    if (open) $('add-url').focus();
  }

  function addTask(ev) {
    ev.preventDefault();
    if ($('add-btn').disabled) return;
    var url = $('add-url').value.trim();
    if (!url) { $('add-msg').textContent = 'URL 不能为空'; return; }
    var dir = $('add-dir').value.trim();
    var opts = dir ? { dir: dir } : {};
    $('add-btn').disabled = true;
    rpc('falcon.task.create', [[url], opts]).then(function (gid) {
      toggleAdd(false);
      $('add-msg').textContent = '已添加任务 ' + gid;
      if (screen === 'tasks') clearFilter();
      $('add-url').value = '';
      refresh();
    }).catch(function (e) {
      if (e.name !== 'AbortError') $('add-msg').textContent = '添加失败：' + e.message;
    }).finally(function () { $('add-btn').disabled = false; });
  }

  function onTableClick(ev) {
    var btn = ev.target.closest('button[data-a]');
    if (!btn) return;
    var action = btn.getAttribute('data-a');
    var gid = btn.getAttribute('data-g');
    var method = action === 'pause' ? 'falcon.task.pause'
        : action === 'unpause' ? 'falcon.task.resume'
        : btn.getAttribute('data-stopped') === '1'
            ? 'falcon.history.remove' : 'falcon.task.cancel';
    if (action === 'remove' && !window.confirm(method === 'falcon.history.remove'
        ? '从历史记录中移除此任务？' : '取消下载并移除这条记录？')) return;
    var call = rpc(method, [gid]);
    if (method === 'falcon.task.cancel') {
      // remove 只把任务挪进停止态（status=removed 仍占列表），
      // 紧跟 removeDownloadResult 清掉记录，列表上等于「移除即消失」
      call = call.then(function (removedGid) {
        return rpc('falcon.history.remove', [removedGid]);
      });
    }
    call.then(refresh).catch(function (e) {
      if (e.name !== 'AbortError') $('add-msg').textContent = '任务操作失败：' + e.message;
    });
  }

  function fmtTime(v) {
    if (typeof v === 'number' && v > 0) {
      return new Date(v * 1000).toLocaleString();
    }
    return v || '—';
  }

  // ---- 目录浏览（todo NAS-011）：下载目录 + 已配置存储 ------------
  var browse = { src: '', path: '/' };  // src '' = 下载目录

  function joinPath(dir, name) {
    return dir === '/' ? '/' + name : dir + '/' + name;
  }

  function renderBrowse(data) {
    $('browse-path').textContent = data.path;
    var rows = (data.entries || []).map(function (e) {
      var nameCell = e.type === 'dir'
          ? '<a href="#" class="dlink" data-d="' + esc(e.name) + '">'
            + esc(e.name) + '</a>'
          : esc(e.name);
      return '<tr><td>' + nameCell + '</td><td>'
          + (e.type === 'dir' ? '目录' : '文件') + '</td><td>'
          + (e.type === 'dir' ? '—' : bytes(e.size))
          + '</td><td class="muted">' + esc(fmtTime(e.mtime)) + '</td></tr>';
    });
    $('browse-body').innerHTML = rows.length
        ? rows.join('') : '<tr><td colspan="4" class="muted">空目录</td></tr>';
  }

  function loadBrowse() {
    var id = ++browseId;
    $('browse-body').textContent = '';
    $('browse-path').textContent = browse.path;
    $('browse-up').disabled = browse.path === '/';
    var call = browse.src === ''
        ? rpc('falcon.listDir', [browse.path])
        : rpc('falcon.listStorageDir', [browse.src, browse.path]);
    call.then(function (data) {
      if (id !== browseId) return;
      renderBrowse(data);
      $('browse-msg').textContent = '';
    }).catch(function (e) {
      if (id === browseId) $('browse-msg').textContent = '浏览失败：' + e.message;
    });
  }

  function loadSources() {
    rpc('falcon.listStorages', []).then(function (list) {
      var sel = $('browse-src');
      sel.innerHTML = '';
      var opt = document.createElement('option');
      opt.value = '';
      opt.textContent = '下载目录';
      sel.appendChild(opt);
      (list || []).forEach(function (s) {
        var o = document.createElement('option');
        o.value = s.name;
        o.textContent = s.name + '（' + s.type + '）';
        sel.appendChild(o);
      });
      sel.value = browse.src;
      if (sel.selectedIndex < 0) {
        sel.value = '';
        browse = {src:'', path:'/'};
        loadBrowse();
      }
    }).catch(function () { /* 浏览服务未注入时下拉留空，不阻断任务面 */ });
  }

  function onBrowseClick(ev) {
    var link = ev.target.closest('a.dlink');
    if (!link) return;
    ev.preventDefault();
    browse.path = joinPath(browse.path, link.getAttribute('data-d'));
    loadBrowse();
  }

  $('browse-src').addEventListener('change', function () {
    browse.src = this.value;
    browse.path = '/';
    loadBrowse();
  });
  $('browse-up').addEventListener('click', function () {
    if (browse.path === '/') return;
    var idx = browse.path.lastIndexOf('/');
    browse.path = idx <= 0 ? '/' : browse.path.slice(0, idx);
    loadBrowse();
  });
  $('browse-refresh').addEventListener('click', loadBrowse);
  $('browse-body').addEventListener('click', onBrowseClick);

  // ---- 设备配对（todo NAS-012）：发起 → 出示配对码 → 对端确认 → 入册 --
  function renderPairing(data) {
    var s = data.session;
    var has = !!(s && s.code);
    $('pair-start').hidden = has;
    $('pair-cancel').hidden = !has;
    $('pair-code').textContent = has ? s.code : '';
    if (has) {
      var left = Number(s.remaining_seconds) || 0;
      var confirmed = s.state === 'confirmed';
      $('pair-state').textContent = confirmed
          ? '对端已确认' : '等待对端确认 · 剩余 ' + left + 's';
      $('pair-state').className = confirmed ? 'ok' : 'muted';
    } else {
      $('pair-state').textContent = '';
    }
    var rows = (data.devices || []).map(function (d) {
      return '<tr><td><b>' + esc(d.name) + '</b><div class="muted">'
          + esc(d.id) + '</div></td><td class="muted">'
          + esc(fmtTime(d.paired_at)) + '</td><td><button class="act ghost" '
          + 'data-p="' + esc(d.id) + '">移除</button></td></tr>';
    });
    $('pair-body').innerHTML = rows.length
        ? rows.join('') : '<tr><td colspan="3" class="muted">暂无已配对设备</td></tr>';
  }

  function loadPairing() {
    var id = ++pairId;
    rpc('falcon.pairStatus', []).then(function (data) {
      if (id !== pairId) return;
      renderPairing(data);
      $('pair-msg').textContent = '';
    }).catch(function (e) {
      if (id === pairId) $('pair-msg').textContent = '配对状态获取失败：' + e.message;
    });
  }

  function startPairing() {
    $('pair-msg').textContent = '';
    rpc('falcon.pairStart', []).then(loadPairing).catch(function (e) {
      if (e.name !== 'AbortError') $('pair-msg').textContent = '发起失败：' + e.message;
    });
  }

  function cancelPairing() {
    $('pair-msg').textContent = '';
    rpc('falcon.pairCancel', []).then(loadPairing).catch(function (e) {
      if (e.name !== 'AbortError') $('pair-msg').textContent = '取消失败：' + e.message;
    });
  }

  function onPairClick(ev) {
    var btn = ev.target.closest('button[data-p]');
    if (!btn) return;
    if (!window.confirm('移除此配对设备？')) return;
    rpc('falcon.pairRemoveDevice', [btn.getAttribute('data-p')])
        .then(loadPairing).catch(function (e) {
          if (e.name !== 'AbortError') $('pair-msg').textContent = '移除失败：' + e.message;
        });
  }

  $('pair-start').addEventListener('click', startPairing);
  $('pair-cancel').addEventListener('click', cancelPairing);
  $('pair-body').addEventListener('click', onPairClick);

  // UI-UX-010：与 fnOS 原型四屏对齐（全部由真实 RPC 驱动）
  function clearFilter() {
    $('state-filter').value = '';
    $('search').value = '';
    renderTasks();
  }

  function selectScreen(next) {
    screen = next;
    var transfer = next === 'tasks' || next === 'history';
    document.querySelectorAll('#console-tabs button').forEach(function (tab) {
      var name = tab.dataset.screen;
      var selected = name === next;
      $(name + '-card').hidden = !selected;
      tab.classList.toggle('active', selected);
      tab.setAttribute('aria-pressed', String(selected));
      if (selected) $('heading').textContent = tab.textContent;
    });
    toggleAdd(false);
    $('stats').hidden = next !== 'tasks';
    $('add-msg').hidden = !transfer;
    $('filters').hidden = $('no-match').hidden = true;
    if (transfer) {
      var states = next === 'tasks' ? ['active','waiting','paused'] : ['complete','error','removed'];
      var sel = $('state-filter');
      sel.replaceChildren(new Option('全部状态', ''));
      states.forEach(function (key) { sel.add(new Option(labels[key], key)); });
      clearFilter();
    }
    if (next === 'pair') loadPairing();
  }
  $('console-tabs').addEventListener('click', function (ev) {
    var tab = ev.target.closest('button[data-screen]');
    if (tab && tab.dataset.screen !== screen) selectScreen(tab.dataset.screen);
  });
  selectScreen('tasks');
  $('state-filter').addEventListener('change', renderTasks);
  $('search').addEventListener('input', renderTasks);
  $('reset-filter').addEventListener('click', clearFilter);
  $('new-task').addEventListener('click', function () { toggleAdd($('add-row').hidden); });
  $('first-task').addEventListener('click', function () { toggleAdd(true); });
  $('connect-btn').addEventListener('click', function () { connect(false); });
  $('reconnect-btn').addEventListener('click', function () { connect(true); });
  $('token').addEventListener('keydown', function (ev) {
    if (ev.key === 'Enter') connect(false);
  });
  $('logout-btn').addEventListener('click', logout);
  $('add-row').addEventListener('submit', addTask);
  $('task-body').addEventListener('click', onTableClick);
  $('history-body').addEventListener('click', onTableClick);
})();
</script>
</body>
</html>
)WEB";
}

} // namespace falcon::daemon::rpc
