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
  :root { color-scheme: light dark; }
  body { font-family: system-ui, sans-serif; margin: 0; background: #14161a;
         color: #e6e6e6; }
  header { display: flex; align-items: baseline; gap: 12px; padding: 14px 20px;
           background: #1d2026; border-bottom: 1px solid #2a2e36; }
  header h1 { font-size: 18px; margin: 0; }
  #conn-state { font-size: 13px; color: #9aa2af; }
  main { padding: 16px 20px; max-width: 960px; margin: 0 auto; }
  .card { background: #1d2026; border: 1px solid #2a2e36; border-radius: 8px;
          padding: 14px; margin-bottom: 14px; }
  label { font-size: 13px; color: #9aa2af; }
  input { background: #14161a; color: #e6e6e6; border: 1px solid #2a2e36;
          border-radius: 6px; padding: 7px 10px; font-size: 14px; }
  button { background: #3b6ef5; color: #fff; border: 0; border-radius: 6px;
           padding: 7px 14px; font-size: 14px; cursor: pointer; }
  button.ghost { background: transparent; color: #9aa2af;
                 border: 1px solid #2a2e36; }
  button.act { padding: 3px 8px; font-size: 12px; margin-left: 4px; }
  button:disabled { opacity: .45; cursor: default; }
  #login-row { display: flex; gap: 8px; align-items: center; }
  #login-msg { font-size: 13px; color: #e5484d; margin-left: 8px; }
  #add-row { display: flex; flex-wrap: wrap; gap: 8px; align-items: center; }
  #add-row input { flex: 1 1 240px; }
  table { width: 100%; border-collapse: collapse; font-size: 13px; }
  th, td { text-align: left; padding: 7px 8px; border-bottom: 1px solid #2a2e36;
           vertical-align: top; }
  th { color: #9aa2af; font-weight: 500; white-space: nowrap; }
  .bar { background: #2a2e36; border-radius: 4px; height: 6px; width: 120px;
         display: inline-block; vertical-align: middle; margin-right: 6px; }
  .bar > div { background: #3b6ef5; border-radius: 4px; height: 6px; }
  .muted { color: #9aa2af; }
  .err { color: #e5484d; }
  .ok { color: #46a758; }
  #stats { font-size: 12px; color: #9aa2af; margin-top: 10px; }
  #browse-row { display: flex; gap: 8px; align-items: center; flex-wrap: wrap; }
  #browse-row select { background: #14161a; color: #e6e6e6;
                       border: 1px solid #2a2e36; border-radius: 6px;
                       padding: 7px 10px; font-size: 14px; }
  #browse-path { font-size: 13px; color: #9aa2af; word-break: break-all; }
  .dlink { color: #7aa2ff; text-decoration: none; }
  .dlink:hover { text-decoration: underline; }
  #pair-row { display: flex; gap: 10px; align-items: center; flex-wrap: wrap; }
  #pair-code { font-size: 20px; font-weight: 600; letter-spacing: 3px;
               font-family: ui-monospace, monospace; }
  .tabs { display: flex; gap: 8px; flex-wrap: wrap; margin-bottom: 12px; }
  .tab { background: transparent; color: #9aa2af; border: 1px solid #2a2e36; }
  .tab.active { background: #3b6ef5; color: #fff; border-color: #3b6ef5; }
  .notice { font-size: 12px; color: #9aa2af; border-left: 3px solid #3b6ef5;
            padding: 6px 10px; margin-bottom: 12px; }
  .blank { color: #9aa2af; font-size: 13px; padding: 10px 0; }
  footer { padding: 10px 20px; font-size: 12px; color: #6b7280; }
</style>
</head>
<body>
<header>
  <h1>Falcon 下载控制台</h1>
  <span id="conn-state">未连接</span>
  <span style="flex:1"></span>
  <button id="reconnect-btn" class="ghost" hidden>重新连接</button>
  <button id="logout-btn" class="ghost" hidden>断开</button>
</header>
<main>
  <div class="card" id="login-card">
    <div id="login-row">
      <label for="token">RPC 口令</label>
      <input id="token" type="password" placeholder="daemon rpc.secret"
             autocomplete="current-password">
      <button id="connect-btn">连接</button>
      <span id="login-msg"></span>
    </div>
  </div>
  <div class="card" id="app-card" hidden>
    <div class="tabs" id="console-tabs" role="tablist">
      <button type="button" class="tab active" data-screen="tasks">下载任务</button>
      <button type="button" class="tab" data-screen="history">历史记录</button>
      <button type="button" class="tab" data-screen="browse">文件浏览</button>
      <button type="button" class="tab" data-screen="pair">设备配对</button>
    </div>
    <div class="notice" id="console-boundary">下载任务 / 历史记录 / 文件浏览 / 设备配对由节点真实 RPC 提供；部署指南（Docker Compose 首次部署）与 OpenWrt LuCI 11 项 UCI 服务设置、运行日志为原型演示内容，本控制台不写入设备配置。</div>
    <div id="add-row">
      <label for="add-url">URL</label>
      <input id="add-url" placeholder="https://example.com/file.zip">
      <label for="add-dir">目录</label>
      <input id="add-dir" value="/downloads" style="flex:0 0 180px">
      <button id="add-btn">添加任务</button>
    </div>
    <span id="add-msg" class="muted" style="font-size:12px"></span>
    <table id="task-table" style="margin-top:12px">
      <thead><tr><th>任务</th><th>状态</th><th>进度</th><th>速度</th><th>操作</th></tr></thead>
      <tbody id="task-body"></tbody>
    </table>
    <div id="stats"></div>
    <div class="card" id="history-card" style="margin-top:14px" hidden>
      <h3>历史记录</h3>
      <table id="history-table" style="margin-top:10px">
        <thead><tr><th>任务</th><th>状态</th><th>进度</th><th>速度</th><th>操作</th></tr></thead>
        <tbody id="history-body"></tbody>
      </table>
      <div class="blank" id="history-empty" hidden>暂无历史记录</div>
    </div>
    <div class="card" id="browse-card" style="margin-top:14px" hidden>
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
    <div class="card" id="pair-card" style="margin-top:14px" hidden>
      <div id="pair-row">
        <label>设备配对</label>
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
</main>
<footer>由节点侧 Falcon Daemon 提供 · 页面不含口令，认证走 RPC token</footer>
<script>
(function () {
  'use strict';
  var token = '';
  var timer = null;
  var $ = function (id) { return document.getElementById(id); };

  function rpc(method, params) {
    var body = { jsonrpc: '2.0', id: 'web', method: method,
                 params: ['token:' + token].concat(params || []) };
    return fetch('/jsonrpc', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body)
    }).then(function (r) { return r.json(); }).then(function (j) {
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
    return d.innerHTML;
  }

  function statusText(t, status) {
    var m = { active: '下载中', waiting: '等待中', paused: '已暂停',
              complete: '已完成', error: '失败', removed: '已移除' };
    var label = m[status] || status;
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
    var pct = total > 0 ? Math.round(done * 100 / total) : 0;
    var name = '';
    if (t.files && t.files.length > 0) {
      var p = t.files[0].path || '';
      name = p.split('/').filter(Boolean).pop() || p;
    }
    var row = '<tr>';
    row += '<td><b>' + esc(name || t.gid) + '</b>'
        + '<div class="muted">' + esc(t.gid) + '</div>'
        + '<div class="muted">' + esc(t.dir || '') + '</div></td>';
    row += '<td>' + statusText(t, t.status) + '</td>';
    row += '<td><span class="bar"><div style="width:' + pct + '%"></div></span>'
        + pct + '% <span class="muted">(' + bytes(done) + ' / ' + bytes(total)
        + ')</span></td>';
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

  function renderError(e) {
    $('conn-state').textContent = '连接断开：' + e.message;
    $('conn-state').className = 'err';
    $('reconnect-btn').hidden = false;
    stopPolling();
  }

  function refresh() {
    var stopped = rpc('falcon.task.stopped', [0, 50]);
    var waiting = rpc('falcon.task.waiting', [0, 50]);
    var active = rpc('falcon.task.active', []);
    var stat = rpc('falcon.daemon.stats', []);
    Promise.all([active, waiting, stopped, stat]).then(function (r) {
      var activeRows = r[0].concat(r[1]).map(rowOf);
      var historyRows = r[2].map(rowOf);
      $('task-body').innerHTML = activeRows.length
          ? activeRows.join('')
          : '<tr><td colspan="5" class="muted">暂无下载任务（空队列）</td></tr>';
      $('history-body').innerHTML = historyRows.length
          ? historyRows.join('')
          : '<tr><td colspan="5" class="muted">暂无历史记录</td></tr>';
      $('history-empty').hidden = historyRows.length > 0;
      $('stats').textContent = '全局：活跃 ' + r[3].numActive + ' · 等待 '
          + r[3].numWaiting + ' · 已停止 ' + r[3].numStopped + ' · 速度 '
          + bytes(r[3].downloadSpeed) + '/s';
      $('conn-state').textContent = '已连接';
      $('conn-state').className = 'ok';
      $('reconnect-btn').hidden = true;
      loadPairing();  // 配对状态随 2s 轮询刷新（对端确认来自外部 RPC）
    }).catch(renderError);
  }

  function startPolling() {
    stopPolling();
    timer = setInterval(refresh, 2000);
    refresh();
  }

  function stopPolling() {
    if (timer) { clearInterval(timer); timer = null; }
  }

  function logout() {
    stopPolling();
    token = '';
    $('app-card').hidden = true;
    $('logout-btn').hidden = true;
    $('reconnect-btn').hidden = true;
    $('login-card').hidden = false;
    $('conn-state').textContent = '未连接';
    $('conn-state').className = '';
  }

  function connect() {
    token = $('token').value;
    $('login-msg').textContent = '';
    rpc('falcon.daemon.stats', []).then(function (s) {
      $('login-card').hidden = true;
      $('app-card').hidden = false;
      $('logout-btn').hidden = false;
      $('stats').textContent = '全局：活跃 ' + s.numActive + ' · 等待 '
          + s.numWaiting + ' · 已停止 ' + s.numStopped;
      startPolling();
      loadSources();
      loadBrowse();
      loadPairing();
    }).catch(function (e) {
      token = '';
      $('login-msg').textContent = '认证失败：' + e.message;
    });
  }

  function addTask() {
    var url = $('add-url').value.trim();
    if (!url) { $('add-msg').textContent = 'URL 不能为空'; return; }
    var dir = $('add-dir').value.trim();
    var opts = dir ? { dir: dir } : {};
    rpc('falcon.task.create', [[url], opts]).then(function (gid) {
      $('add-msg').textContent = '已添加任务 ' + gid;
      $('add-url').value = '';
      refresh();
    }).catch(function (e) {
      $('add-msg').textContent = '添加失败：' + e.message;
    });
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
    var call = rpc(method, [gid]);
    if (method === 'falcon.task.cancel') {
      // remove 只把任务挪进停止态（status=removed 仍占列表），
      // 紧跟 removeDownloadResult 清掉记录，列表上等于「移除即消失」
      call = call.then(function (removedGid) {
        return rpc('falcon.history.remove', [removedGid]);
      });
    }
    call.then(refresh).catch(renderError);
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
    var call = browse.src === ''
        ? rpc('falcon.listDir', [browse.path])
        : rpc('falcon.listStorageDir', [browse.src, browse.path]);
    call.then(function (data) {
      renderBrowse(data);
      $('browse-msg').textContent = '';
    }).catch(function (e) {
      $('browse-msg').textContent = '浏览失败：' + e.message;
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
    rpc('falcon.pairStatus', []).then(function (data) {
      renderPairing(data);
      $('pair-msg').textContent = '';
    }).catch(function (e) {
      $('pair-msg').textContent = '配对状态获取失败：' + e.message;
    });
  }

  function startPairing() {
    $('pair-msg').textContent = '';
    rpc('falcon.pairStart', []).then(loadPairing).catch(function (e) {
      $('pair-msg').textContent = '发起失败：' + e.message;
    });
  }

  function cancelPairing() {
    $('pair-msg').textContent = '';
    rpc('falcon.pairCancel', []).then(loadPairing).catch(function (e) {
      $('pair-msg').textContent = '取消失败：' + e.message;
    });
  }

  function onPairClick(ev) {
    var btn = ev.target.closest('button[data-p]');
    if (!btn) return;
    rpc('falcon.pairRemoveDevice', [btn.getAttribute('data-p')])
        .then(loadPairing).catch(function (e) {
          $('pair-msg').textContent = '移除失败：' + e.message;
        });
  }

  $('pair-start').addEventListener('click', startPairing);
  $('pair-cancel').addEventListener('click', cancelPairing);
  $('pair-body').addEventListener('click', onPairClick);

  // UI-UX-010：与 fnOS 原型四屏对齐（全部由真实 RPC 驱动）
  var screens = ['tasks', 'history', 'browse', 'pair'];
  function selectScreen(next) {
    for (var i = 0; i < screens.length; i++) {
      var name = screens[i];
      var selected = name === next;
      var el = $(name === 'tasks' ? 'app-card' : name + '-card');
      if (el) {
        if (name === 'tasks') {
          $('add-row').hidden = !selected;
          $('task-table').hidden = !selected;
          $('stats').hidden = !selected;
        } else {
          el.hidden = !selected;
        }
      }
    }
    var tabs = document.querySelectorAll('#console-tabs button[data-screen]');
    for (var j = 0; j < tabs.length; j++) {
      tabs[j].className = tabs[j].getAttribute('data-screen') === next
          ? 'tab active' : 'tab';
    }
  }
  var tab_buttons = document.querySelectorAll('#console-tabs button[data-screen]');
  for (var k = 0; k < tab_buttons.length; k++) {
    tab_buttons[k].addEventListener('click', function () {
      selectScreen(this.getAttribute('data-screen'));
    });
  }
  selectScreen('tasks');

  $('connect-btn').addEventListener('click', connect);
  $('reconnect-btn').addEventListener('click', connect);
  $('token').addEventListener('keydown', function (ev) {
    if (ev.key === 'Enter') connect();
  });
  $('logout-btn').addEventListener('click', logout);
  $('add-btn').addEventListener('click', addTask);
  $('task-body').addEventListener('click', onTableClick);
  $('history-body').addEventListener('click', onTableClick);
})();
</script>
</body>
</html>
)WEB";
}

} // namespace falcon::daemon::rpc
