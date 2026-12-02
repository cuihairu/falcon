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
  footer { padding: 10px 20px; font-size: 12px; color: #6b7280; }
</style>
</head>
<body>
<header>
  <h1>Falcon 下载控制台</h1>
  <span id="conn-state">未连接</span>
  <span style="flex:1"></span>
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
      // 任务走 remove（aria2 语义：remove 不接受已完成任务）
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
    stopPolling();
  }

  function refresh() {
    var stopped = rpc('aria2.tellStopped', [0, 50]);
    var waiting = rpc('aria2.tellWaiting', [0, 50]);
    var active = rpc('aria2.tellActive', []);
    var stat = rpc('aria2.getGlobalStat', []);
    Promise.all([active, waiting, stopped, stat]).then(function (r) {
      var rows = r[0].concat(r[1], r[2]).map(rowOf);
      $('task-body').innerHTML = rows.length
          ? rows.join('') : '<tr><td colspan="5" class="muted">暂无任务</td></tr>';
      $('stats').textContent = '全局：活跃 ' + r[3].numActive + ' · 等待 '
          + r[3].numWaiting + ' · 已停止 ' + r[3].numStopped + ' · 速度 '
          + bytes(r[3].downloadSpeed) + '/s';
      $('conn-state').textContent = '已连接';
      $('conn-state').className = 'ok';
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
    $('login-card').hidden = false;
    $('conn-state').textContent = '未连接';
    $('conn-state').className = '';
  }

  function connect() {
    token = $('token').value;
    $('login-msg').textContent = '';
    rpc('aria2.getGlobalStat', []).then(function (s) {
      $('login-card').hidden = true;
      $('app-card').hidden = false;
      $('logout-btn').hidden = false;
      $('stats').textContent = '全局：活跃 ' + s.numActive + ' · 等待 '
          + s.numWaiting + ' · 已停止 ' + s.numStopped;
      startPolling();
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
    rpc('aria2.addUri', [[url], opts]).then(function (gid) {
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
    var method = action === 'pause' ? 'aria2.pause'
        : action === 'unpause' ? 'aria2.unpause'
        : btn.getAttribute('data-stopped') === '1'
            ? 'aria2.removeDownloadResult' : 'aria2.remove';
    var call = rpc(method, [gid]);
    if (method === 'aria2.remove') {
      // remove 只把任务挪进停止态（status=removed 仍占列表），
      // 紧跟 removeDownloadResult 清掉记录，列表上等于「移除即消失」
      call = call.then(function (removedGid) {
        return rpc('aria2.removeDownloadResult', [removedGid]);
      });
    }
    call.then(refresh).catch(renderError);
  }

  $('connect-btn').addEventListener('click', connect);
  $('token').addEventListener('keydown', function (ev) {
    if (ev.key === 'Enter') connect();
  });
  $('logout-btn').addEventListener('click', logout);
  $('add-btn').addEventListener('click', addTask);
  $('task-body').addEventListener('click', onTableClick);
})();
</script>
</body>
</html>
)WEB";
}

} // namespace falcon::daemon::rpc
