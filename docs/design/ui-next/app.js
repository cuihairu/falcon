/* ==========================================================================
   Falcon UI · ui-next 原型交互
   1) 主题色 / 亮暗切换（写 data-theme / data-mode 到 <html>）
   2) 侧栏导航 + data-go 内部跳转
   3) 开关、复选、匹配码输入等轻交互
   ========================================================================== */
(function () {
  "use strict";

  var root = document.documentElement;

  /* ---------- 主题切换（审查工具条 + 设置页外观区，双向联动）---------- */
  const THEME_NAMES = {
    warm: "暖橙（默认）", cold: "冷蓝", graphite: "石墨绿", violet: "紫罗兰",
    teal: "青碧", rose: "玫红", amber: "琥珀"
  };
  for (const [selector, className] of [["#reviewColors", "swatch"], [".theme-picker", "q-swatch"]]) {
    const palette = document.querySelector(selector);
    for (const [id, name] of Object.entries(THEME_NAMES)) {
      const swatch = document.createElement("button");
      swatch.className = className;
      swatch.dataset.set = id;
      swatch.title = name;
      swatch.setAttribute("aria-label", name);
      palette.append(swatch);
    }
  }

  function setTheme(theme) {
    if (!Object.hasOwn(THEME_NAMES, theme)) theme = "warm";
    root.setAttribute("data-theme", theme);
    // 同步所有色块：审查工具条 .swatch 与设置页 .q-swatch
    document.querySelectorAll(".swatch, .q-swatch").forEach(function (s) {
      s.classList.toggle("active", s.dataset.set === theme);
      s.setAttribute("aria-pressed", String(s.dataset.set === theme));
    });
    var name = THEME_NAMES[theme];
    var note = document.querySelector(".scale-note");
    if (note) note.textContent = "当前：" + name + " · 1120 × 720 预览";
    var label = document.getElementById("themeName");
    if (label) label.textContent = name;
  }

  // 主题模式：light / dark / system（跟随系统深色偏好）
  var modePref = "light";
  var mediaDark = window.matchMedia ? window.matchMedia("(prefers-color-scheme: dark)") : null;
  function applyMode() {
    var effective = modePref === "system"
      ? (mediaDark && mediaDark.matches ? "dark" : "light")
      : modePref;
    root.setAttribute("data-mode", effective);
  }
  function setMode(mode) {
    modePref = mode;
    applyMode();
    // 同步审查工具条与设置页的模式按钮
    document.querySelectorAll(".mode-toggle button").forEach(function (b) {
      b.classList.toggle("active", b.getAttribute("data-mode") === mode);
    });
  }
  // 系统主题变化时，若当前为「跟随系统」则实时应用
  if (mediaDark) {
    var onSysChange = function () { if (modePref === "system") applyMode(); };
    if (mediaDark.addEventListener) mediaDark.addEventListener("change", onSysChange);
    else if (mediaDark.addListener) mediaDark.addListener(onSysChange);
  }

  // 工具条色块 + 设置页色块
  document.querySelectorAll(".swatch, .q-swatch").forEach(function (s) {
    s.addEventListener("click", function () { setTheme(s.getAttribute("data-set")); });
  });
  // 工具条 + 设置页的模式按钮
  document.querySelectorAll(".mode-toggle button").forEach(function (b) {
    b.addEventListener("click", function () { setMode(b.getAttribute("data-mode")); });
  });

  /* ---------- 全局搜索（顶栏「搜文件、贴链接」）---------- */
  const $ = (selector, parent = document) => parent.querySelector(selector);
  const all = (selector, parent = document) => Array.from(parent.querySelectorAll(selector));
  const screen = name => $('.screen[data-screen="' + name + '"]');
  const picker = $('#screens');
  const emptyDemo = $('#emptyDemo');
  const tasks = [
    {name:'ubuntu-24.04.3-desktop-amd64.iso', size:'5.7 GB', speed:10.7, progress:57, origin:1949.4, p2p:1299.6, state:'下载中'},
    {name:'fedora-workstation-live.x86_64.iso', size:'2.7 GB', speed:3.9, progress:35, origin:189, p2p:756, state:'下载中'},
    {name:'source-code.tar.gz', size:'463.5 MB', speed:0, progress:72, origin:333.72, p2p:0, state:'已暂停'},
    {name:'season-01.m3u8', size:'743.9 MB', speed:0, progress:12, origin:89.268, p2p:0, state:'失败'}
  ];
  let view = 'download-card';
  let filter = '';
  let status = '全部';
  const queueTasks = () => emptyDemo.checked ? [] : tasks;
  const matches = (name, term) => name.toLowerCase().includes(term.trim().toLowerCase());
  function button(text, action, cls = 'btn sm') {
    const b = document.createElement('button');
    b.className = cls;
    b.textContent = text;
    b.onclick = action;
    return b;
  }
  // Fixture amounts in decimal MB. Peer counts cannot be used to infer traffic.
  const bar = $('#statusBar');
  const statsSwitch = $('#statsSwitch');
  const formatVolume = mb => mb >= 1000 ? Number((mb/1000).toFixed(2))+' GB' : Number(mb.toFixed(2))+' MB';
  const formatSpeed = mb => mb >= 1 ? mb.toFixed(1)+' MB/s' : Math.round(mb*1024)+' KB/s';
  function showBreakdown(container, {origin, p2p}) {
    const total = origin + p2p;
    const share = Math.round(origin / total * 100);
    $('.source-bar i',container).style.width = share+'%';
    $('.source-labels',container).innerHTML = ['原站','P2P'].map((label,i) =>
      '<span>'+label+'<b>'+formatVolume(i ? p2p : origin)+'</b>'+
      ' '+(i ? 100-share : share)+'%</span>').join('');
  }
  function openSources(task) {
    const sourceDialog = $('#sourceDialog');
    const periods = [
      {label:'今日', origin:3200, p2p:3200},
      {label:'近 7 天', origin:18600, p2p:12400},
      {label:'近 30 天', origin:45360, p2p:62640}
    ];
    const ranges = $('#sourceRanges');
    const body = $('#sourceBody');
    $('#sourceTitle').textContent = task ? '下载来源' : '近期下载统计';
    $('#sourceFile').hidden = !task;
    $('#sourceFile').textContent = task?.name || '';
    ranges.hidden = !!task;
    function draw(data) {
      all('button',ranges).forEach((b,i)=>{
        b.classList.toggle('active',periods[i] === data);
        b.setAttribute('aria-pressed',periods[i] === data);
      });
      const total = data.origin + data.p2p;
      if (!total) {
        body.textContent = '尚未收到数据，开始传输后可查看来源。';
        return;
      }
      body.innerHTML = '已下载 <strong>'+formatVolume(total)+'</strong>'+
        '<div class="source-bar"><i></i></div><div class="source-labels"></div>';
      showBreakdown(body,data);
    }
    ranges.replaceChildren(...periods.map(period=>button(period.label,()=>draw(period),'')));
    draw(task || periods[0]);
    sourceDialog.showModal();
  }
  function sourceButton(task) {
    const btn = button('来源',()=>openSources(task),'source-link');
    btn.setAttribute('aria-label','查看下载来源 · '+task.name);
    btn.setAttribute('aria-haspopup','dialog');
    return btn;
  }
  const options = $('#statusOptions');
  const more = $('#statusMore');
  const statusItems = all('[data-status]',bar);
  const prefsKey = 'falcon.ui-next.statusHidden';
  let hiddenItems = [];
  try {
    const saved = JSON.parse(localStorage.getItem(prefsKey));
    if (Array.isArray(saved)) hiddenItems = saved;
  } catch {}
  function saveItems() {
    try { localStorage.setItem(prefsKey,JSON.stringify(statusItems.filter(b=>b.hidden).map(b=>b.dataset.status))); } catch {}
  }
  for (const item of statusItems) {
    const label = document.createElement('label');
    const check = document.createElement('input');
    check.type = 'checkbox';
    item.hidden = hiddenItems.includes(item.dataset.status);
    check.checked = !item.hidden;
    check.onchange = () => { item.hidden = !check.checked; saveItems(); };
    label.append(check,item.dataset.status);
    options.insertBefore(label,$('#statusReset'));
  }
  $('#statusReset').onclick = () => {
    statusItems.forEach(b=>b.hidden=false);
    all('input',options).forEach(input=>input.checked=true);
    saveItems();
  };
  function placeOptions(x) {
    const rect = bar.getBoundingClientRect();
    options.style.left = Math.max(6,Math.min(x,rect.right-196))+'px';
    options.style.bottom = (innerHeight-rect.top+4)+'px';
  }
  more.onclick = () => placeOptions(more.getBoundingClientRect().left);
  bar.oncontextmenu = e => {
    if (options.contains(e.target)) return;
    e.preventDefault();
    placeOptions(e.clientX);
    options.showPopover();
  };
  $('#statusDownload').onclick = () => { clearFilters(); showScreen(view,true); };
  const statsKey = 'falcon.ui-next.showStatusBar';
  function displayStats(enabled) {
    bar.hidden = !enabled;
    statsSwitch.classList.toggle('on',enabled);
    statsSwitch.setAttribute('aria-checked',enabled);
  }
  try { displayStats(localStorage.getItem(statsKey) !== 'false'); } catch { /* Storage may be blocked. */ }
  statsSwitch.onclick = () => {
    displayStats(bar.hidden);
    try { localStorage.setItem(statsKey,String(!bar.hidden)); } catch { /* Keep session preference. */ }
  };
  document.querySelector('#sourceDialog button').onclick = () => $('#sourceDialog').close();
  $('#sourceDialog').onkeydown = e => e.stopPropagation();

  function toggleTask(task) {
    task.state = task.state === '下载中' ? '已暂停' : '下载中';
    renderQueue();
  }
  function updateDownloadHint(count) {
    $('#statusDownload').title = '下载中 '+count+' 项 · 全局限速 '+$('#downloadLimit').value;
  }
  function renderQueue() {
    const data = queueTasks();
    const found = data.filter(t => matches(t.name, filter));
    const visible = found.filter(t => status === '全部' || status === t.state);
    const running = data.filter(t => t.state === '下载中');
    $('.nav-item[data-screen="download-card"] .badge').textContent = data.length;
    updateDownloadHint(running.length);
    document.dispatchEvent(new CustomEvent('queue-change',{detail:data.map(t=>t.name)}));
    $('#runningCount').textContent = running.length;
    $('#runningSpeed').textContent = formatSpeed(running.reduce((sum,t)=>sum+t.speed,0));
    for (const panel of all('.queue')) {
      const page = panel.closest('.screen');
      const cards = panel.dataset.view === 'card';
      $('.filter',page).value = filter;
      all('.segmented button',page).forEach(b => b.classList.toggle('active',b.dataset.go === page.dataset.screen));
      const states = $('.states',page);
      states.replaceChildren();
      for (const key of ['全部','下载中','已暂停','失败']) {
        const count = found.filter(t => key === '全部' || t.state === key).length;
        const tab = button(key+' '+count, () => { status = key; renderQueue(); }, 'state');
        tab.setAttribute('aria-pressed', key === status);
        states.append(tab);
      }
      const batch = $('.batch',page);
      const pause = visible.some(t => t.state === '下载中');
      const targets = visible.filter(t => pause === (t.state === '下载中'));
      batch.hidden = !targets.length;
      batch.textContent = (pause ? '暂停' : '继续') + ' ' + targets.length + ' 项';
      batch.onclick = () => {
        targets.forEach(t => { t.state = pause ? '已暂停' : '下载中'; });
        renderQueue();
      };
      panel.replaceChildren();
      panel.className = 'queue ' + (cards ? 'task-grid' : 'table-wrap');
      if (!visible.length) {
        panel.className = 'queue blank';
        panel.innerHTML = data.length ? '<strong>没有匹配的任务</strong>' :
          '<svg viewBox="0 0 24 24" class="ico"><use href="#i-download"/></svg><strong>还没有下载任务</strong>在顶部粘贴链接并按回车，或点击「新建下载」';
        if (data.length) panel.append(button('清除筛选', clearFilters));
        continue;
      }
      if (!cards) panel.innerHTML = '<table class="tbl"><thead><tr><th>文件名</th><th>大小</th><th>进度</th><th>速度</th><th>状态</th><th>操作</th></tr></thead><tbody></tbody></table>';
      for (const t of visible) {
        const item = document.createElement(cards ? 'article' : 'tr');
        const speed = t.state !== '下载中' ? '—' : t.speed ? t.speed.toFixed(1)+' MB/s' : '连接中';
        const progress = '<div class="progress"><i style="width:'+t.progress+'%"></i></div>';
        const label = t.state === '失败' ? '连接超时' : t.state;
        const badge = '<span class="tag '+(t.state==='失败'?'err':t.state==='已暂停'?'gray':'info')+'">'+label+'</span>';
        if (cards) {
          item.className = 'task-card';
          item.innerHTML = '<div class="file-line"><span class="ext"></span><strong></strong></div>'+
            '<div class="task-meta"><b>'+t.progress+'%</b><span>'+t.size+'</span><span>'+speed+'</span></div>'+
            progress+'<div class="task-foot">'+badge+'<div class="spacer"></div></div>';
          $('.ext',item).textContent = t.name.split('.').pop().slice(0,4).toUpperCase();
          $('strong',item).textContent = t.name;
        } else {
          item.innerHTML = '<td class="fname"></td><td>'+t.size+'</td><td>'+t.progress+'%'+progress+'</td><td>'+speed+'</td><td>'+badge+'</td><td></td>';
          item.cells[0].textContent = t.name;
        }
        const actions = cards ? $('.task-foot',item) : item.cells[5];
        actions.append(sourceButton(t));
        actions.append(button(t.state==='失败'?'重试':t.state==='下载中'?'暂停':'继续',()=>toggleTask(t)));
        actions.append(button('移到回收站',()=>removeTask(t),'btn sm ghost'));
        item.oncontextmenu = e => { e.preventDefault(); showScreen('task-context-menu'); };
        (cards ? panel : $('tbody',panel)).append(item);
      }
    }
  }
  function clearFilters() { filter = ''; status = '全部'; renderQueue(); }
  all('.filter').forEach(input => input.oninput = () => { filter = input.value; renderQueue(); });
  emptyDemo.onchange = () => { clearFilters(); showScreen(view); };

  const trash = screen('recycle');
  const bin = $('tbody',trash);
  const removed = new Map();
  function updateTrash() {
    $('.page-head button',trash).disabled = !bin.rows.length;
    $('#binStatus').textContent = bin.rows.length ? bin.rows.length+' 项 · 保留 7 天' : '回收站为空';
  }
  function removeTask(t) {
    const row = bin.insertRow(0);
    removed.set(row,t);
    [t.name,t.size,'刚刚','7 天'].forEach(s => row.insertCell().textContent = s);
    row.insertCell().innerHTML = '<button class="btn sm">还原</button> <button class="btn sm ghost danger">永久删除</button>';
    tasks.splice(tasks.indexOf(t),1);
    updateTrash();
    renderQueue();
  }
  bin.onclick = e => {
    const b = e.target.closest('button');
    if (!b) return;
    const row = b.closest('tr');
    const name = row.cells[0].textContent;
    if (b.textContent === '还原') {
      tasks.push(removed.get(row) || {name, size:row.cells[1].textContent, speed:0, progress:0, state:'已暂停'});
      emptyDemo.checked = false;
      clearFilters();
    } else if (!confirm('永久删除 '+name+'？此操作无法还原。')) return;
    removed.delete(row);
    row.remove();
    updateTrash();
  };
  $('.page-head button',trash).onclick = () => {
    if (!confirm('永久删除回收站中的 '+bin.rows.length+' 项？此操作无法还原。')) return;
    bin.replaceChildren();
    removed.clear();
    updateTrash();
  };
  updateTrash();
  renderQueue();

  const url = $('#url');
  const filename = $('.form-grid input', screen('add-task'));
  const link = /^(https?:\/\/|ftps?:\/\/|magnet:\?)\S+/i;
  function updateLink() {
    const address = url.value.trim();
    const bt = /^magnet:/i.test(address) || /\.torrent($|\?)/i.test(address);
    filename.value = bt && address.startsWith('magnet:') ? '磁力任务' : address.split('?')[0].split('/').pop();
    all('details .form-grid > *',screen('add-task')).forEach((el,i) => {
      el.hidden = i >= 2 && (i < 6 ? !bt : bt);
    });
    $('#startTask').disabled = !link.test(address);
  }
  url.oninput = updateLink;
  updateLink();
  $('#startTask').onclick = () => {
    tasks.unshift({name:filename.value.trim() || '新任务',size:'待获取',speed:0,progress:0,state:'下载中'});
    emptyDemo.checked = false;
    url.value = '';
    updateLink();
    clearFilters();
    showScreen(view);
  };
  const searchInput = $('#searchInput');
  const gs = $('#globalSearch');
  const results = $('#spEmpty');
  function closeSearch() { gs.classList.remove('open'); }
  function renderResults() {
    const q = searchInput.value.trim();
    gs.classList.add('open');
    results.replaceChildren();
    if (!q) { results.textContent = '搜索下载和云盘，或粘贴链接按回车新建下载'; return; }
    if (link.test(q)) {
      results.append(button('使用此链接新建下载', () => {
        url.value = q; updateLink(); showScreen('add-task'); searchInput.value = '';
      }));
      return;
    }
    const files = queueTasks().map(t => [t.name,view]);
    for (const key of ['completed','cloud']) all('tbody .fname',screen(key)).forEach(cell => files.push([cell.textContent,key]));
    for (const [name,key] of files.filter(([name]) => matches(name,q))) {
      results.append(button(name+' · '+(key===view?'下载中':key==='cloud'?'云盘':'已完成'), () => {
        if (key===view) { filter = name; status = '全部'; renderQueue(); }
        if (key==='completed') filterCompleted(name);
        if (key==='cloud') browse('');
        showScreen(key);
      },'sp-result'));
    }
    results.append(button('在资源站搜索“'+q+'”', discover));
  }
  searchInput.onfocus = searchInput.oninput = renderResults;
  searchInput.onkeydown = e => {
    if (e.key === 'Enter') $('button',results)?.click();
    if (e.key === 'Escape') { closeSearch(); searchInput.blur(); }
  };
  $('#gsGlobe').onclick = discover;
  document.addEventListener('click', e => { if (!gs.contains(e.target)) closeSearch(); });
  /* ---------- 界面导航 ---------- */
  var screens = Array.prototype.slice.call(document.querySelectorAll(".screen"));
  var navItems = Array.prototype.slice.call(document.querySelectorAll(".nav-item"));
  for (const group of all('.side-scroll .nav-group')) {
    const key = 'falcon.nav.' + group.dataset.group;
    try { group.open = localStorage.getItem(key) !== 'closed'; } catch {}
    group.addEventListener('toggle', () => {
      try { localStorage.setItem(key, group.open ? 'open' : 'closed'); } catch {}
    });
  }

  // 子页面沿用所属侧栏项的高亮状态
  var NAV_ALIAS = { "download-table": "download-card", "nas-web": "nas-nodes" };
  function navKeyFor(name) { return NAV_ALIAS[name] || name; }

  function showScreen(name, fromNav) {
    var target = screens.filter(function (s) { return s.getAttribute("data-screen") === name; })[0];
    if (!target) return;
    closeSearch();
    const current = $('.screen.active').dataset.screen;
    if (current!==name && $('.modal',target) && fromNav !== false) previous.push(current);
    if (!$('.modal',target)) previous.length = 0;
    picker.value = name;
    if (name === 'download-card' || name === 'download-table') {
      view = name;
      all('.setting-row .segmented button',settings).forEach((b,i)=>b.classList.toggle('active',i===Number(view==='download-table')));
    }
    if (name==='add-task' && current!=='add-task') updateLink();
    if (name==='show-code') newCode();

    screens.forEach(function (s) { s.classList.remove("active"); });
    target.classList.add("active");

    // 侧栏高亮：视图别名归一化后匹配导航项
    var navKey = navKeyFor(name);
    var nav = navItems.filter(function (n) { return n.getAttribute("data-screen") === navKey; })[0];
    navItems.forEach(function (n) { n.classList.remove("active"); });
    if (nav) {
      nav.classList.add("active");
      const group = nav.closest('.nav-group');
      if (group && (current !== name || fromNav)) {
        group.open = true;
        const list = group.parentElement;
        const box = list.getBoundingClientRect();
        const item = nav.getBoundingClientRect();
        if (item.bottom > box.bottom) list.scrollTop += item.bottom - box.bottom;
        if (item.top < box.top) list.scrollTop -= box.top - item.top;
      }
    }

    var content = document.getElementById("content");
    if (content) content.scrollTop = 0;

  }

  const completed = screen('completed');
  for (const cell of all('[data-origin]',completed)) {
    const task = {name:cell.parentElement.cells[0].textContent, origin:Number(cell.dataset.origin), p2p:Number(cell.dataset.p2p)};
    const link = sourceButton(task);
    link.textContent = task.origin && task.p2p ? '原站 + P2P' : task.origin ? '原站' : 'P2P';
    cell.append(link);
  }
  function filterTable(page,q) {
    const rows = all('tbody tr',page);
    rows.forEach(row => row.hidden = !matches(row.cells[0].textContent,q));
    const none = rows.every(row => row.hidden);
    let empty = $('.no-results',page);
    if (!empty) {
      empty = document.createElement('p');
      empty.className = 'no-results';
      empty.textContent = '没有匹配的文件 ';
      empty.append(button('清除筛选',()=>{ $('input',page).value=''; filterTable(page,''); }));
      page.append(empty);
    }
    empty.hidden = !none;
    if (page === completed) $('#completedMenu').disabled = none;
  }
  function filterCompleted(q) {
    $('input',completed).value = q;
    filterTable(completed,q);
  }
  $('input',completed).oninput = e => filterCompleted(e.target.value);
  $('#completedMenu').onclick = () => showScreen('completed-context-menu');
  const discovery = screen('discovery');
  const query = $('input',discovery);
  function discover() {
    query.value = searchInput.value;
    filterTable(discovery,query.value);
    showScreen('discovery');
  }
  $('.btn.primary',discovery).onclick = () => filterTable(discovery,query.value);
  query.onkeydown = e => { if (e.key==='Enter') filterTable(discovery,query.value); };
  $('.btn.ghost',discovery).onclick = () => { query.value=''; filterTable(discovery,''); };
  all('tbody button',discovery).forEach(b => b.onclick = () => {
    url.value = 'https://example.com/'+b.closest('tr').cells[0].textContent;
    updateLink(); showScreen('add-task');
  });
  const cloud = screen('cloud');
  function browse(name) {
    $('#cloudScope').textContent = name || '全部存储';
    if (name) $('#cloudScope').append(' ',button('显示全部',()=>browse('')));
    const rows = all('tbody tr',cloud);
    rows.forEach(row => row.hidden = !!name && row.cells[2].textContent!==name);
    if (rows.every(r=>r.hidden)) $('#cloudScope').append('　暂无文件');
  }
  all('.node-card',cloud).forEach(card => $('button',card).onclick = () => browse($('.n-name',card).textContent));
  const settings = screen('settings');
  const groups = all('.section-card',settings);
  const tabs = $('.settings-tabs');
  function selectGroup(group) {
    groups.forEach((g,i) => {
      g.hidden = group !== g;
      tabs.children[i].classList.toggle('active',!g.hidden);
    });
  }
  groups.forEach(g => tabs.append(button($('h3',g).textContent.split(/[（ (]/)[0],()=>selectGroup(g),'')));
  selectGroup(groups[0]);
  all('.setting-row .segmented button',settings).forEach((b,i)=>b.onclick=()=>{ view = i?'download-table':'download-card'; });
  all('.limit').forEach(input => {
    input.onfocus = () => { input.value = input.dataset.kb; input.select(); };
    input.onblur = () => {
      if (/^\d+$/.test(input.value) && +input.value<=100000) input.dataset.kb = input.value;
      const kb = +input.dataset.kb;
      input.value = kb>=1024 ? (kb/1024).toFixed(2)+' MB/s' : kb ? kb+' KB/s' : '不限速';
      if (input.id === 'downloadLimit') updateDownloadHint($('#runningCount').textContent);
    };
  });
  const node = screen('add-node');
  const fields = $('.form-grid',node).children;
  const protocols = all('.form-grid button',node);
  function protocol(b) {
    const s3 = b.textContent==='S3';
    fields[4].textContent = s3 ? 'Access Key' : '用户名';
    fields[6].textContent = s3 ? 'Secret Key' : '密码';
    fields[5].placeholder = fields[4].textContent;
    fields[7].placeholder = fields[6].textContent;
    fields[8].hidden = fields[9].hidden = !s3;
    fields[3].placeholder = ['https://nas.local','smb://nas/share','sftp://nas','https://s3.example.com'][protocols.indexOf(b)];
  }
  protocols.forEach(b => b.onclick = () => protocol(b));
  protocol(protocols[0]);

  all('.segmented',node)[0].querySelectorAll('button').forEach((b,i) => b.onclick=()=>{
    protocols[[0,0,2,3][i]].click();
    $('.m-group .muted',node).textContent = i ? b.textContent+' · 请填写连接地址和凭据' : '手动填写连接信息';
  });
  $('#prepare').onclick = () => {
    const file = $('#transferFile').files[0];
    $('#transferStatus').textContent = file ? file.name+' → '+$('#receiver').value+' · 仅预览，未发送' : '请先选择文件';
  };
  const records = screen('share-records');
  all('.segmented button',records).forEach((b,i)=>b.onclick=()=>{
    const rows = all('tbody tr',records);
    rows.forEach(r => r.hidden = i!==0 && (i===2)!==r.cells[2].textContent.includes('组'));
    $('h3',records).textContent = b.textContent+' · '+rows.filter(r=>!r.hidden).length+' 条';
  });
  all('.friend-row',screen('friends')).forEach(row => {
    const send = $('button',row);
    if (!send || send.textContent !== '传送文件') return;
    send.disabled = row.textContent.includes('离线');
    send.onclick = () => { $('#receiver').value = $('b',row).textContent; showScreen('airdrop'); };
  });
  const previous = [];
  screens.forEach((s,i) => {
    const name = s.dataset.screen;
    const title = name === 'download-card' || name === 'download-table' ? '下载中 · '+(name===view?'卡片':'列表') : $('h1',s).textContent;
    picker.add(new Option((i+1)+'  '+title,name));
  });
  picker.onchange = () => showScreen(picker.value);
  $('#backToDownloads').onclick = () => showScreen(view,false);
  all('#statsPeriod button').forEach(b=>b.onclick=()=>{
    all('#statsPeriod button').forEach(x=>x.classList.toggle('active',x===b));
    const long=b.dataset.period==='30';
    $('#statTotal').textContent=long?'108.00 GB':'18.60 GB';
    const cards=all('.stats-summary-grid .stat-card');
    cards[1].querySelector('strong').textContent=long?'45.36 GB':'11.16 GB';
    cards[1].querySelector('small').textContent=long?'42% 的下载流量':'60% 的下载流量';
    cards[2].querySelector('strong').textContent=long?'62.64 GB':'7.44 GB';
    cards[2].querySelector('small').textContent=long?'58% 的下载流量':'40% 的下载流量';
  });
  function back() { showScreen(previous.pop() || view, false); }
  all('[data-back],.m-foot button').forEach(b=>{
    if (b.hasAttribute('data-back') || b.textContent==='取消' && !b.dataset.go) b.onclick = back;
  });
  document.addEventListener('keydown',e=>{
    if (e.key==='Escape' && $('.screen.active .modal')) back();
  });

  navItems.forEach(function (item) {
    item.tabIndex = 0;
    item.setAttribute('role','button');
    item.onkeydown = e => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); item.click(); } };
    item.addEventListener("click", function () {
      showScreen(item.dataset.screen === "download-card" ? view : item.dataset.screen, true);
    });
  });

  // 内容区内的 data-go 按钮（跨界面跳转，不强制高亮侧栏）
  document.querySelectorAll("[data-go]").forEach(function (el) {
    el.addEventListener("click", function () {
      var name = el.getAttribute("data-go");
      showScreen(name);
      // 若带 data-anchor，跳转后滚动到目标分区
      var anchor = el.getAttribute("data-anchor");
      if (anchor === "engines") selectGroup($("#engines"));
      else if (anchor === 'connectionSettings') selectGroup($('#connectionSettings'));
      else if (anchor) {
        var target = document.getElementById(anchor);
        var content = document.getElementById("content");
        if (target && content) {
          content.scrollTop = Math.max(0, target.offsetTop - content.offsetTop - 8);
        }
      }
    });
  });

  /* ---------- 轻交互 ---------- */
  // 开关
  document.querySelectorAll("[data-sw]").forEach(function (sw) {
    sw.addEventListener("click", function () { sw.classList.toggle("on"); });
  });
  const daemonMode = $('#connectionSettings [data-sw]');
  daemonMode.addEventListener('click', () => {
    $('#engineMode').textContent = daemonMode.classList.contains('on') ? 'Daemon' : '本地引擎';
  });
  // 复选
  document.querySelectorAll("[data-ck]").forEach(function (ck) {
    ck.addEventListener("click", function () {
      ck.classList.toggle("on");
      ck.textContent = ck.classList.contains("on") ? "✓" : "";
    });
  });
  // 已启用资源站：默认折叠，点击图标入口展开/收起
  var engineSection = document.getElementById("engineSection");
  var engineSummary = document.getElementById("engineSummary");
  if (engineSummary && engineSection) {
    engineSummary.addEventListener("click", function () {
      var expanded = engineSection.classList.toggle("expanded");
      engineSummary.setAttribute("aria-expanded", expanded ? "true" : "false");
    });
  }
  const customEngines = $('#customEngines');
  const engineDialog = $('#engineDialog');
  const engineForm = $('#engineForm');
  const engineStoreKey = 'falcon.ui-next.customEngines';
  let customEngineData = [];
  try { customEngineData = JSON.parse(localStorage.getItem(engineStoreKey) || '[]'); } catch { customEngineData = []; }
  function saveEngines() { try { localStorage.setItem(engineStoreKey,JSON.stringify(customEngineData)); } catch {} }
  function renderCustomEngines() {
    customEngines.replaceChildren();
    customEngineData.forEach((engine,index)=>{
      const row=document.createElement('div'); row.className='setting-row custom-engine-row';
      const info=document.createElement('div'); info.className='s-label';
      const name=document.createElement('b'); name.textContent=engine.name;
      const desc=document.createElement('div'); desc.className='s-desc mono'; desc.textContent=engine.url+' · '+engine.format.toUpperCase()+' · 权重 '+engine.weight;
      info.append(name,desc);
      const controls=document.createElement('div'); controls.className='s-ctrl';
      const toggle=document.createElement('button'); toggle.className='switch'+(engine.enabled?' on':''); toggle.type='button'; toggle.setAttribute('role','switch'); toggle.setAttribute('aria-checked',String(engine.enabled)); toggle.setAttribute('aria-label','启用'+engine.name);
      toggle.onclick=()=>{engine.enabled=!engine.enabled;saveEngines();renderCustomEngines();};
      const edit=button('编辑',()=>openEngineEditor(index),'btn sm ghost');
      const remove=button('删除',()=>{customEngineData.splice(index,1);saveEngines();renderCustomEngines();},'btn sm ghost');
      controls.append(toggle,edit,remove); row.append(info,controls); customEngines.append(row);
    });
  }
  function openEngineEditor(index=-1) {
    engineForm.reset(); engineForm.elements.weight.value='1';
    $('#engineDialogTitle').textContent=index<0?'添加自定义引擎':'编辑自定义引擎';
    if(index>=0){const e=customEngineData[index]; for(const key of ['name','url','format','weight','enabled']) engineForm.elements[key].type==='checkbox' ? engineForm.elements[key].checked=e[key] : engineForm.elements[key].value=e[key];}
    engineForm.dataset.editIndex=String(index); engineDialog.showModal();
  }
  $('#addEngine').onclick=()=>openEngineEditor();
  all('[data-close-engine]').forEach(b=>b.onclick=()=>engineDialog.close());
  engineForm.onsubmit=e=>{
    e.preventDefault(); const data=new FormData(engineForm); const url=String(data.get('url')).trim();
    if(!url.includes('{query}')){engineForm.elements.url.setCustomValidity('搜索地址必须包含 {query} 占位符');engineForm.elements.url.reportValidity();return;}
    engineForm.elements.url.setCustomValidity('');
    const item={name:String(data.get('name')).trim(),url,format:String(data.get('format')),weight:Number(data.get('weight')),enabled:engineForm.elements.enabled.checked};
    const index=Number(engineForm.dataset.editIndex); if(index<0) customEngineData.push(item); else customEngineData[index]=item;
    saveEngines();renderCustomEngines();engineDialog.close();
  };
  engineForm.elements.url.oninput=()=>engineForm.elements.url.setCustomValidity('');
  renderCustomEngines();
  // 分段按钮组内单选（外观主题色预览等）
  document.querySelectorAll(".segmented").forEach(function (seg) {
    seg.addEventListener("click", function (e) {
      var btn = e.target.closest("button");
      if (!btn || btn.hasAttribute("data-go")) return;
      seg.querySelectorAll("button").forEach(function (b) { b.classList.remove("active"); });
      btn.classList.add("active");
    });
  });
  // 匹配码：自动跳到下一格 + 只允许数字
  var codeInputs = Array.prototype.slice.call(document.querySelectorAll(".code-inputs .ci"));
  codeInputs.forEach(function (ci, idx) {
    ci.addEventListener("input", function () {
      ci.value = ci.value.replace(/\D/g, "").slice(0, 1);
      if (ci.value && idx < codeInputs.length - 1) codeInputs[idx + 1].focus();
    });
    ci.addEventListener("keydown", function (e) {
      if (e.key === "Backspace" && !ci.value && idx > 0) codeInputs[idx - 1].focus();
    });
  });

  /* ---------- 配对：扫码 / 手动输入（同一串码的两种形态）---------- */
  var pairTabs = document.getElementById("pairTabs");
  if (pairTabs) {
    pairTabs.addEventListener("click", function (e) {
      var btn = e.target.closest("button[data-tab]");
      if (!btn) return;
      var tab = btn.getAttribute("data-tab");
      pairTabs.querySelectorAll("button").forEach(function (b) { b.classList.toggle("active", b === btn); });
      document.querySelectorAll(".pair-pane").forEach(function (p) {
        p.classList.toggle("active", p.getAttribute("data-pane") === tab);
      });
    });
  }

  /* ---------- 展示传送码：二维码 + 6 位码 + 倒计时 ---------- */
  var CODE_ALPHABET = "0123456789";
  var qrGrid = document.getElementById("qrGrid");
  var bigCode = document.getElementById("bigCode");
  var countdown = document.getElementById("qrCountdown");
  var codeText = "482 913";
  var secondsLeft = 120;
  var ticker = null;

  function newCode() {
    var pick = function () { return CODE_ALPHABET[Math.floor(Math.random() * CODE_ALPHABET.length)]; };
    var raw = pick() + pick() + pick() + pick() + pick() + pick();
    codeText = raw.slice(0, 3) + " " + raw.slice(3);
    if (bigCode) bigCode.textContent = codeText;
    secondsLeft = 120;
    countdown.textContent = '120 秒后失效';
    copyCode.disabled = false;
    $('#qrBox').style.visibility = 'visible';
    drawQR();
    startTicker();
  }
  function drawQR() {
    if (!qrGrid) return;
    var seed = codeText.replace(/\s/g, "");
    var html = "";
    for (var y = 0; y < 11; y++) {
      for (var x = 0; x < 11; x++) {
        var hash = (seed.charCodeAt((x + y * 3) % seed.length) * (x + 3) * (y + 5)) % 7;
        if (hash < 3) html += '<i style="left:' + (x * 9.09) + '%;top:' + (y * 9.09) + '%;width:8%;height:8%"></i>';
      }
    }
    qrGrid.innerHTML = html;
  }
  function startTicker() {
    if (ticker) clearInterval(ticker);
    if (!countdown) return;
    ticker = setInterval(function () {
      secondsLeft = secondsLeft > 0 ? secondsLeft - 1 : 0;
      countdown.textContent = secondsLeft > 0 ? secondsLeft + " 秒后失效" : "已失效 · 请刷新";
      if (secondsLeft === 0 && ticker) { clearInterval(ticker); ticker = null;
        bigCode.textContent = '已过期';
        copyCode.disabled = true;
        $('#qrBox').style.visibility = 'hidden'; }
    }, 1000);
  }
  var refreshCode = document.getElementById("refreshCode");
  if (refreshCode) refreshCode.addEventListener("click", newCode);
  var copyCode = document.getElementById("copyCode");
  if (copyCode) {
    copyCode.addEventListener("click", async function () {
      var text = codeText.replace(/\s/g, "");
      try { await navigator.clipboard.writeText(text); }
      catch { copyCode.textContent = '请手动复制'; return; }
      copyCode.textContent = "已复制 " + text;
      setTimeout(function () { copyCode.textContent = "复制码"; }, 1600);
    });
  }


  // 悬浮速度窗：迷你胶囊 ↔ 详细卡片，点击时标注当前态
  document.querySelectorAll("[data-fs-toggle], [data-fs-collapse]").forEach(function (el) {
    el.addEventListener("click", function () {
      var demo = el.closest(".fs-demo");
      if (!demo) return;
      demo.querySelectorAll(".fs-state").forEach(function (s) { s.classList.remove("fs-active"); });
      var target = el.classList.contains("fs-collapse") ? el.closest(".fs-state") : el.closest(".fs-state").nextElementSibling;
      if (target) target.classList.add("fs-active");
    });
  });

  /* ---------- 键盘快捷键：← → 逐屏审查 ---------- */
  document.addEventListener("keydown", function (e) {
    if (e.target.matches("input, textarea, select")) return;
    if (e.key !== "ArrowLeft" && e.key !== "ArrowRight") return;
    var current = screens.findIndex(function (s) { return s.classList.contains("active"); });
    var next = e.key === "ArrowRight" ? current + 1 : current - 1;
    if (next < 0 || next >= screens.length) return;
    var name = screens[next].getAttribute("data-screen");
    showScreen(name);
  });

  // 初始化
  var params = new URLSearchParams(location.search);
  if (params.get("clean") === "1") document.body.classList.add("export-clean");
  setTheme(params.get("theme") || "warm");
  setMode(params.get("mode") || "light");
  var initialScreen = params.get("screen");
  showScreen(initialScreen || view);
})();
