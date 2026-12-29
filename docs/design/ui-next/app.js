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
    {name:'ubuntu-24.04.3-desktop-amd64.iso', size:'5.7 GB', speed:10.7, progress:57, origin:1949.4, p2p:1299.6, state:'下载中', src:{mirror:3,peer:7,dht:2}},
    {name:'fedora-workstation-live.x86_64.iso', size:'2.7 GB', speed:3.9, progress:35, origin:189, p2p:756, state:'下载中', src:{mirror:1,peer:4,dht:1}},
    {name:'movie-2026.mkv', size:'4.2 GB', speed:8.2, progress:41, origin:1200, p2p:522, state:'下载中', src:{mirror:2,peer:5,dht:1}, playable:'38:12'},
    {name:'source-code.tar.gz', size:'463.5 MB', speed:0, progress:72, origin:333.72, p2p:0, state:'已暂停', ai:'Claude Desktop'},
    {name:'season-01.m3u8', size:'743.9 MB', speed:0, progress:12, origin:89.268, p2p:0, state:'失败'}
  ];
  let view = 'download-card';
  let filter = '';
  let status = '全部';
  // The same identity is kept when a partial download is removed and restored.
  tasks[0].resourceId='ubuntu';
  tasks[1].resourceId='fedora';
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
  const sideRates = $('#sideRates');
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
      if(task?.live&&!blocked()){
        const detail=document.createElement('p');
        detail.textContent='当前速度示例 · 源站 '+formatSpeed(task.live*data.origin/total)+' · P2P '+formatSpeed(task.live*data.p2p/total);
        body.append(detail);
      }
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
    syncCounts();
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
  const box = $('#actionBox');
  const scenario = $('#scenario');
  const selected = new Set();
  const changes = [['下载中','暂停'],['已暂停','继续'],['失败','重试']];
  const blocked = () => ['offline','denied'].includes(scenario.value);
  const downCap = () => Number($('#downloadLimit').dataset.kb);
  function promptActions(title, message, actions) {
    $('#actionTitle').textContent = title;
    $('p',box).textContent = message;
    const fields = $('.fields',box);
    fields.replaceChildren();
    $('footer',box).replaceChildren(...actions.map(([label,fn,cls])=>button(label,()=>{
      if (fn?.() !== false) box.close();
    },'btn '+(cls || ''))));
    if (!box.open) box.showModal();
    return fields;
  }
  box.onkeydown=e=>e.stopPropagation();
  function downloadCap() {
    const target = $('#downloadLimit');
    const input = document.createElement('input');
    Object.assign(input,{type:'number',min:0,max:100000,required:true,value:downCap(),className:'input'});
    input.setAttribute('aria-label','下载上限（KB/s）');
    const fields=promptActions('全局下载限速','下载上限（KB/s） · 输入 0 取消限制',[
      ['取消'],['应用',()=>{
        if(!input.reportValidity()) return false;
        target.value=input.value;
        target.onblur();
      },'primary']
    ]);
    fields.append(input);
    for (const kb of [0,512,1024,2048,5120]) {
      fields.append(button(!kb?'不限速':kb<1024?'512 KB/s':kb/1024+' MB/s',()=>input.value=kb));
    }
    input.select();
    input.onkeydown=e=>{if(e.key==='Enter') $('footer .primary',box).click();};
  }
  $('#statusDownload').onclick = $('#sideDown').onclick = downloadCap;
  $('[data-count="下载"]').onclick = () => { clearFilters(); showScreen(view,true); };

  function syncCounts(){
    for(const count of all('[data-count]')) if(count.hidden!==count.previousElementSibling.hidden) count.hidden=count.previousElementSibling.hidden;
  }
  syncCounts();
  function requestRemoval(list) {
    promptActions('移到回收站',list.length===1?list[0].name:'已选 '+list.length+' 项 · 7 天内可还原',[
      ['取消'],['移到回收站',()=>{for(const t of list) if(tasks.includes(t)) removeTask(t);},'danger']
    ]);
  }
  function taskMenu(t){
    const failed=t.state==='失败';
    const actions=[['下载来源',()=>{box.close();openSources(t);}]];
    if(!blocked()) actions.push(['移到回收站',()=>{requestRemoval([t]);return false;},'danger']);
    if(!blocked()) actions.push([failed?'重试':['下载中','排队'].includes(t.state)?'暂停':'继续',()=>toggleTask(t),'primary']);
    promptActions(failed?'连接超时':'任务操作',t.name+(failed?' · 服务器未及时响应，已保留下载进度。请检查网络后重试。':' · '+t.state),actions);
  }
  function bulk(page,visible){
    const controls=$('.batch',page);
    controls.replaceChildren();
    const list=selected.size?[...selected]:visible;
    if(!list.length) return;
    controls.append(button(selected.size?'取消选择 '+selected.size:'全选',()=>{
      if(selected.size) selected.clear(); else visible.forEach(t=>selected.add(t));
      renderQueue();
    },'btn sm ghost'));
    if(blocked())return;
    for(const [state,title] of changes){
      const subset=list.filter(t=>t.state===state || (state==='下载中' && t.state==='排队'));
      if(subset.length) controls.append(button(title+' '+subset.length,()=>{
        subset.forEach(t=>t.state=state==='下载中'?'已暂停':'下载中');
        selected.clear();
        renderQueue();
      }));
    }
    if(selected.size) controls.append(button('移到回收站',()=>requestRemoval(list),'btn sm ghost danger'));
  }
  function eta(t){
    if(t.state!=='下载中'||!t.live)return '';
    const seconds=Math.ceil((t.origin+t.p2p)*(100-t.progress)/t.progress/t.live);
    return '剩余 '+(seconds>=3600?Math.floor(seconds/3600)+'时':'')+Math.floor(seconds%3600/60)+'分'+seconds%60+'秒';
  }
  document.addEventListener('keydown',e=>{
    if(!$('.screen.active .queue')||$('dialog[open]')||e.target.matches('input:not([type=checkbox]),textarea,select'))return;
    if(e.key==='Delete'&&selected.size&&!blocked())requestRemoval([...selected]);
    if(e.key==='Escape'){selected.clear();renderQueue();}
  });
  const positionKey = 'falcon.ui-next.statusPosition';
  const positions = all('.status-position button');
  function displayStats(position) {
    const bottom = position === 'bottom';
    bar.hidden = !bottom && !$('.sidebar').hidden;
    sideRates.hidden = bottom;
    positions.forEach(b => b.setAttribute('aria-pressed', String(b.dataset.position === position)));
    $('#statusHint').textContent = bottom
      ? '在窗口底部显示详细状态，点击右下角的 ••• 选择显示项目'
      : '在左侧菜单下方显示实时下载和上传速度';
  }
  let initialPosition = 'sidebar';
  try { if (localStorage.getItem(positionKey) === 'bottom') initialPosition = 'bottom'; } catch {}
  displayStats(initialPosition);
  positions.forEach(b => b.onclick = () => {
    displayStats(b.dataset.position);
    try { localStorage.setItem(positionKey,b.dataset.position); } catch {}
  });
  document.querySelector('#sourceDialog button').onclick = () => $('#sourceDialog').close();
  $('#sourceDialog').onkeydown = e => e.stopPropagation();

  function toggleTask(task) {
    task.state = ['下载中','排队'].includes(task.state) ? '已暂停' : '下载中';
    renderQueue();
  }

  function renderQueue() {
    const data = queueTasks();
    const capacity=Math.max(1,Number($('#maxActive').value)||3);
    let slots=capacity;
    for(const task of data){
      if(!['下载中','排队'].includes(task.state)) continue;
      task.state=slots>0?'下载中':'排队';
      slots--;
    }
    const found = data.filter(t => matches(t.name, filter));
    const visible = found.filter(t => status === '全部' || (status === 'AI 创建' ? !!t.ai : status === t.state));
    const running = data.filter(t => t.state === '下载中');
    $('.nav-item[data-screen="download-card"] .badge').textContent = data.length;
    for(const t of selected) if(!visible.includes(t)) selected.delete(t);
    const totalRate=running.reduce((sum,t)=>sum+t.speed,0);
    const ratio=downCap()&&totalRate?Math.min(1,downCap()/1024/totalRate):1;
    for(const t of data)t.live=t.state==='下载中'?t.speed*ratio:0;
    for(const id of ['#sideDown','#statusDownload']) $(id).classList.toggle('capped',!!downCap());
    const received=data.reduce((sum,t)=>sum+(t.origin||0)+(t.p2p||0),0);
    const hint='下载中 '+running.length+' 项 · 队列已下载 '+formatVolume(received)+' · 全局限速 '+$('#downloadLimit').value+' · 点击调整';
    $('#sideDown').title=$('#statusDownload').title=hint;
    document.dispatchEvent(new CustomEvent('queue-change',{detail:data.map(t=>t.resourceId).filter(Boolean)}));
    $('#runningCount').textContent = running.length;
    $('#sideDown b').textContent = $('#runningSpeed').textContent = blocked()?'—':formatSpeed(totalRate*ratio);
    function playStream(t) {
      if (window.demoToast) window.demoToast('<span class="t-ico ok"><svg viewBox="0 0 24 24" class="ico"><use href="#i-play"/></svg></span><div class="t-main"><b>边下边播</b><small>'+t.name+' · 已缓冲到 '+t.playable+' · 正在调用系统默认播放器（原型演示）</small></div>');
    }
    for (const panel of all('.queue')) {
      const page = panel.closest('.screen');
      const cards = panel.dataset.view === 'card';
      $('.filter',page).value = filter;
      all('.segmented button',page).forEach(b => b.classList.toggle('active',b.dataset.go === page.dataset.screen));
      const states = $('.states',page);
      states.replaceChildren();
      for (const key of ['全部','下载中',...(data.some(t=>t.state==='排队')||status==='排队'?['排队']:[]),'已暂停','失败',...(data.some(t=>t.ai)?['AI 创建']:[])]) {
        const count = found.filter(t => key === '全部' || (key === 'AI 创建' ? !!t.ai : t.state === key)).length;
        const tab = button(key+' '+count, () => { status = key; renderQueue(); }, 'state');
        tab.setAttribute('aria-pressed', key === status);
        states.append(tab);
      }
      bulk(page,visible);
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
        const speed = t.state !== '下载中' ? '—' : blocked()?'—':t.live ? formatSpeed(t.live) : '连接中';
        const volume=t.progress?formatVolume(t.origin+t.p2p)+' / '+t.size:t.size;
        const remaining=blocked()?'':eta(t);
        const progress = '<div class="progress"><i style="width:'+t.progress+'%"></i></div>';
        const label = t.state === '失败' ? '连接超时' : t.state;
        const badge = '<span class="tag '+(t.state==='失败'?'err':t.state==='已暂停'?'gray':'info')+'">'+label+'</span>';
        const aiBadge = t.ai ? '<span class="tag ai" title="由 '+t.ai+' 通过 MCP 创建">AI · '+t.ai+'</span>' : '';
        const srcInfo = t.state==='下载中'&&!blocked()&&t.live&&t.src ? (t.src.mirror+t.src.peer+t.src.dht)+' 连接 · 镜像 '+t.src.mirror+' / Peer '+t.src.peer+' / DHT '+t.src.dht : '';
        const playBtn = t.playable ? '<button type="button" class="btn sm play-btn" title="边下边播 · 已缓冲到 '+t.playable+'"><svg viewBox="0 0 24 24" class="ico" style="width:14px;height:14px"><use href="#i-play"/></svg>播放</button>' : '';
        if (cards) {
          item.className = 'task-card';
          item.innerHTML = '<div class="file-line"><span class="ext"></span><strong></strong></div>'+
            '<div class="task-meta"><b>'+t.progress+'%</b><span>'+volume+'</span><span>'+speed+'</span>'+(srcInfo?'<span class="conn">'+srcInfo+'</span>':'')+'</div>'+
            progress+'<div class="task-foot">'+badge+aiBadge+playBtn+'<div class="spacer"></div></div>';
          $('.ext',item).textContent = t.name.split('.').pop().slice(0,4).toUpperCase();
          $('strong',item).textContent = t.name;
        } else {
          item.innerHTML = '<td class="fname"></td><td>'+volume+'</td><td>'+t.progress+'%'+progress+'</td><td>'+speed+'<br><small>'+remaining+(srcInfo?(remaining?' · ':'')+srcInfo:'')+'</small></td><td>'+badge+'</td><td>'+playBtn+'</td>';
          item.cells[0].textContent = t.name;
          if (t.ai) item.cells[0].insertAdjacentHTML('beforeend',aiBadge);
        }
        const actions = cards ? $('.task-foot',item) : item.cells[5];
        const pb=$('.play-btn',item);
        if(pb)pb.onclick=e=>{e.stopPropagation();playStream(t);};
        const check=document.createElement('input');
        check.type='checkbox';
        check.checked=selected.has(t);
        check.setAttribute('aria-label','选择 '+t.name);
        check.onchange=()=>{
          check.checked?selected.add(t):selected.delete(t);
          renderQueue();
          all('input[type=checkbox]',panel)[visible.indexOf(t)]?.focus({preventScroll:true});
        };
        (cards?$('.file-line',item):item.cells[0]).prepend(check);
        item.classList.toggle('picked',check.checked);
        if(cards&&remaining) {
          const time=document.createElement('small');
          time.textContent=remaining;
          actions.prepend(time);
          $('.tag',item).hidden=true;
        }
        if(t.state==='失败'){
          const error=button('连接超时 ⓘ',()=>taskMenu(t),'tag err');
          error.title='查看错误原因与恢复方式';
          $('.tag',item).replaceWith(error);
        }
        actions.append(sourceButton(t));
        const action=button(t.state==='失败'?'重试':['下载中','排队'].includes(t.state)?'暂停':'继续',()=>toggleTask(t));
        action.disabled=blocked();
        const more=button('•••',()=>taskMenu(t),'btn sm ghost');
        more.setAttribute('aria-label','更多操作 · '+t.name);
        actions.append(action,more);
        item.oncontextmenu=e=>{e.preventDefault();taskMenu(t);};
        (cards ? panel : $('tbody',panel)).append(item);
      }
    }
  }
  function clearFilters() { filter = ''; status = '全部'; renderQueue(); }
  all('.filter').forEach(input => input.oninput = () => { filter = input.value; renderQueue(); });
  $('#maxActive').onchange=()=>{if($('#maxActive').reportValidity())renderQueue();};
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

  document.addEventListener('open-download',e=>{
    const task=queueTasks().find(t=>t.resourceId===e.detail);
    if(!task)return;
    filter=task.name;
    status='全部';
    renderQueue();
    showScreen(view,true);
  });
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
    $('#startTask').disabled = blocked() || !link.test(address);
  }
  url.oninput = updateLink;
  updateLink();
  $('#startTask').onclick = () => {
    if(blocked()||scenario.value==='disk'){scenario.onchange();return;}
    const name=filename.value.trim()||'新任务';
    const existing=tasks.find(t=>t.name===name);
    const inFiles=all('tbody .fname',completed).some(cell=>cell.textContent===name);
    if(!existing&&inFiles){
      promptActions('已完成同名文件',name+' · 可查看已有文件或另存副本。',[
        ['查看已有文件',()=>{filterCompleted(name);showScreen('completed');}],
        ['另存副本',()=>{filename.value=name.replace(/(\.[^.]+)?$/,' (副本)$1');},'primary']
      ]);
      return;
    }
    if(existing){
      promptActions('已存在同名任务',name+' · 替换会重置该任务的下载进度。',[
        ['跳过',()=>{clearFilters();showScreen(view);}],
        ['重命名',()=>{
          let i=1;
          const dot=name.lastIndexOf('.');
          const base=dot>0?name.slice(0,dot):name;
          let candidate;
          do{candidate=base+' ('+(i++)+')'+name.slice(base.length);}while(tasks.some(t=>t.name===candidate));
          filename.value=candidate; filename.focus();
        }],
        ['替换任务',()=>{tasks.splice(tasks.indexOf(existing),1);$('#startTask').click();},'danger']
      ]);
      return;
    }
    tasks.unshift({name,directory:dest.value,size:'待获取',speed:0,progress:0,state:'下载中'});
    emptyDemo.checked = false;
    url.value = '';
    updateLink();
    clearFilters();
    showScreen(view);
  };
  const searchInput = $('#searchInput');
  const gs = $('#globalSearch');
  const results = $('#spEmpty');
  results.addEventListener('click',e=>{if(e.target.closest('button')) closeSearch();});
  function closeSearch() { gs.classList.remove('open'); }
  function renderResults() {
    const q = searchInput.value.trim();
    gs.classList.add('open');
    results.replaceChildren();
    if (!q) { results.textContent = '搜索下载和云盘，或粘贴链接按回车新建下载'; return; }
    if (link.test(q)) {
      results.append(button('新建下载 · '+(q.startsWith('magnet:')?'磁力链接':q.split('?')[0].split('/').pop()||'网页资源'), () => {
        url.value = q; updateLink(); showScreen('add-task'); searchInput.value = '';
      }));
      results.append(button('复制链接',async e=>{
        const button=e.currentTarget;
        try {await navigator.clipboard.writeText(q);button.textContent='已复制';}
        catch {searchInput.focus();searchInput.select();}
      },'btn sm ghost'));
      return;
    }
    const files = queueTasks().map(t => [t.name,view]);
    for (const key of ['completed','cloud']) all('tbody .fname',screen(key)).forEach(cell => files.push([cell.textContent,key]));
    let lastKey;
    for (const [name,key] of files.filter(([name]) => matches(name,q))) {
      if(lastKey!==key){
        const heading=document.createElement('strong');
        heading.textContent=key===view?'下载任务':key==='cloud'?'云盘':'已完成';
        results.append(heading);
        lastKey=key;
      }
      results.append(button(name, () => {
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
  const social = $('.nav-group[data-group="social"]');
  const privateScreens = new Set(all('.nav-item',social).map(item=>item.dataset.screen));
  privateScreens.add('edit-profile');
  let signedIn=false;
  try { signedIn=localStorage.getItem('falcon.demo.signedIn')==='yes'; } catch {}
  function updateAccountUI() {
    social.hidden = $('.profile-link').hidden = !signedIn;
    renderMessages();
    $('#signInEntry').hidden = signedIn;
    for (const option of picker.options) option.hidden=!signedIn && privateScreens.has(option.value);
  }
  function setSignedIn(value) {
    signedIn=value;
    try { localStorage.setItem('falcon.demo.signedIn',value?'yes':'no'); } catch {}
    $('#loginEmail').value=$('#loginCode').value='';
    updateAccountUI();
    showScreen(value?'account':view,true);
  }
  $('#signOut').onclick=()=>setSignedIn(false);
  $('#demoLogin').onclick=$('.primary',screen('login')).onclick=()=>setSignedIn(true);
  $('#loginCode').nextElementSibling.onclick=()=>{
    $('#loginCode').value='123456';
    $('#loginCode').focus();
  };
  for (const group of all('.side-scroll .nav-group')) {
    const key = 'falcon.nav.' + group.dataset.group;
    try { const saved=localStorage.getItem(key); if(saved) group.open=saved==='open'; } catch {}
    group.addEventListener('toggle', () => {
      try { localStorage.setItem(key, group.open ? 'open' : 'closed'); } catch {}
    });
  }

  // 子页面沿用所属侧栏项的高亮状态
  var NAV_ALIAS = { "catalog":"discovery", "resource":"discovery", "download-table": "download-card", "nas-web": "nas-nodes", "mcp-activity": "settings" };
  function navKeyFor(name) { return NAV_ALIAS[name] || name; }

  function showScreen(name, fromNav) {
    if (!signedIn && privateScreens.has(name) && !(name==='profile' && catalog.isPublicProfile())) {
      name='login';
    }
    var target = screens.filter(function (s) { return s.getAttribute("data-screen") === name; })[0];
    if (!target) return;
    closeSearch();
    const current = $('.screen.active').dataset.screen;
    if(!name.startsWith('download-')&&selected.size){selected.clear();renderQueue();}
    if (current!==name && $('.modal',target) && fromNav !== false) previous.push(current);
    if (!$('.modal',target)) previous.length = 0;
    picker.value = name;
    if (name === 'download-card' || name === 'download-table') {
      view = name;
      all('#viewModeSeg button',settings).forEach((b,i)=>b.classList.toggle('active',i===Number(view==='download-table')));
    }
    if (name==='add-task' && current!=='add-task') updateLink();
    if(name==='settings' && current!=='settings')selectGroup(groups[0]);
    if (name==='show-code') newCode();

    screens.forEach(function (s) { s.classList.remove("active"); });
    target.classList.add("active");
    if(name==='airdrop') $('#receiver').dispatchEvent(new Event('change'));
    if(name==='messages')openThread(activeThread);
    catalog.enter(name);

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
    if(name==='uploading') document.dispatchEvent(new Event('uploads-opened'));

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
  // 资源嗅探（与 Qt SniffResourcesPage 同构：筛选 / 选中 / 打开 / 重试 / 清理 / 清空）
  (function setupSniff() {
    const sniff = screen('sniff');
    const tbody = $('tbody',$('#sniffTable'));
    const status = $('#sniffStatus');
    const source = $('#sniffSourceFilter');
    const type = $('#sniffTypeFilter');
    const min_size = $('#sniffMinSize');
    const max_size = $('#sniffMaxSize');
    let rows = [
      {name:'ubuntu-24.04.3-desktop-amd64.iso',source:'Ubuntu 官方',type:'文档',bytes:6114654208,size:'5.7 GB',time:'2026-12-29 10:12',url:'https://example.com/ubuntu-24.04.3-desktop-amd64.iso'},
      {name:'Falcon_User_Guide_2026.pdf',source:'文档站',type:'文档',bytes:19293798,size:'18.4 MB',time:'2026-12-29 09:44',url:'https://example.com/Falcon_User_Guide_2026.pdf'},
      {name:'season-01.m3u8',source:'视频站',type:'视频',bytes:779304960,size:'743.9 MB',time:'2026-12-28 21:06',url:'https://example.com/season-01.m3u8'}
    ];
    function render() {
      tbody.innerHTML = '';
      rows.forEach(r => {
        const tr = document.createElement('tr');
        tr.dataset.key = r.url;
        [r.name,r.source,r.type,r.size,r.time].forEach(text => {
          const td = document.createElement('td');
          td.textContent = text;
          tr.append(td);
        });
        tr.onclick = () => tr.classList.toggle('selected');
        tbody.append(tr);
      });
      applyFilters();
    }
    function applyFilters() {
      const q = source.value.trim().toLowerCase();
      const t = type.value;
      const min = Number(min_size.value);
      const max = Number(max_size.value);
      let visible = 0;
      all('tr',tbody).forEach((tr,i) => {
        const r = rows[i];
        if (!r) return;
        const ok = (!q || r.source.toLowerCase().includes(q)) &&
                   (t === '全部类型' || r.type === t) &&
                   (!Number.isFinite(min) || min <= 0 || r.bytes >= min) &&
                   (!Number.isFinite(max) || max <= 0 || r.bytes <= max);
        tr.hidden = !ok;
        if (ok) visible++;
      });
      status.textContent = visible ? '共 ' + visible + ' 条嗅探记录' : '暂无匹配的嗅探记录';
    }
    function selectedRows() {
      const keys = new Set(all('tr.selected',tbody).map(tr => tr.dataset.key));
      return rows.filter(r => keys.has(r.url));
    }
    $('#sniffOpenButton').onclick = () => {
      const picked = selectedRows();
      if (picked.length) status.textContent = '已打开：' + picked[0].name;
    };
    $('#sniffRetryButton').onclick = () => {
      const picked = selectedRows();
      picked.forEach(r => tasks.push({name:r.name,size:r.size,speed:0,progress:0,origin:0,p2p:0,state:'下载中'}));
      renderQueue();
      status.textContent = picked.length ? '已重新发送 ' + picked.length + ' 项到下载' : '请先选中要重试的资源';
    };
    $('#sniffRemoveButton').onclick = () => {
      const keys = new Set(selectedRows().map(r => r.url));
      rows = rows.filter(r => !keys.has(r.url));
      render();
      status.textContent = keys.size ? '已清理 ' + keys.size + ' 条记录' : '请先选中要清理的记录';
    };
    $('#sniffClearButton').onclick = () => {
      rows = [];
      render();
      status.textContent = '已清空资源嗅探记录';
    };
    [source,type,min_size,max_size].forEach(el => {
      el.oninput = applyFilters;
      el.onchange = applyFilters;
    });
    render();
  })();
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
  const tabs = $('.settings-tabs');
  const searchSettings = document.createElement('input');
  searchSettings.type='search';
  searchSettings.className='input';
  searchSettings.placeholder='搜索设置';
  searchSettings.setAttribute('aria-label','搜索设置');
  const layout=document.createElement('div');
  layout.className='settings-layout';
  const rail=document.createElement('div');
  const pane=document.createElement('div');
  const noSettings=document.createElement('p');
  noSettings.textContent='没有匹配的设置';
  noSettings.hidden=true;
  rail.append(searchSettings,tabs);
  layout.append(rail,pane);
  settings.append(layout);
  const original=all('.section-card',settings);
  function category(name,content){
    const section=document.createElement('div');
    section.className='section-card';
    section.innerHTML='<h3>'+name+'</h3>'+content;
    return section;
  }
  const general=category('常规','<div class="setting-row">启动时打开<select class="input" aria-label="启动页面"><option>下载任务</option><option>上次页面</option></select></div><div class="setting-row">关闭时最小化到托盘<button class="switch on" data-sw aria-label="关闭时最小化到托盘"></button></div><div class="setting-row"><span>在“此电脑”中显示 Falcon <small class="muted">仅 Windows · 命名空间扩展</small></span><button class="switch" data-sw aria-label="在此电脑中显示 Falcon"></button></div>');
  const features=category('功能开关','<div class="setting-row"><div class="s-label">跨设备与节点<div class="s-desc">关闭后侧栏不再显示跨设备、我的设备（NAS 与路由）与 NAS Web 管理</div></div><button id="featDevices" class="switch on" data-sw aria-label="跨设备与节点"></button></div><div class="setting-row"><div class="s-label">账号与分享<div class="s-desc">关闭后侧栏不再显示账号、好友、隔空传送、分享组与分享记录</div></div><button id="featAccount" class="switch on" data-sw aria-label="账号与分享"></button></div>');
  const storage=category('存储','<div class="setting-row">管理存储节点<button class="btn sm" data-go="nas-nodes">设备与节点</button></div>');
  const folder=$('.setting-row',original[2]);
  $('h3',storage).after(folder);
  const notification=category('通知','<div class="setting-row">下载完成提醒<button id="notifyDone" data-sw class="switch on" aria-label="下载完成提醒"></button></div><div class="setting-row">错误提醒<button class="switch on" data-sw aria-label="错误提醒"></button></div><div class="setting-row">提示音<button class="switch" data-sw aria-label="提示音"></button></div><div class="setting-row">下载完成后动作<select class="input" aria-label="下载完成后动作"><option>仅显示通知</option><option>打开文件</option><option>打开所在文件夹</option></select></div><div class="setting-row">前台时仅应用内提醒<button class="switch on" data-sw aria-label="前台时仅应用内提醒"></button></div><p class="muted">应用在前台不打扰；后台或最小化到托盘时走系统通知（Windows 右下角 / macOS 通知中心 / Linux 由桌面环境决定）。样式见「通知（Toast）」屏。</p>');
  const playTab=category('播放','<div class="setting-row">播放器<select class="input" aria-label="播放器"><option>系统默认（按文件关联）</option><option>mpv</option><option>PotPlayer</option><option>VLC</option><option>自定义路径…</option></select></div><div class="setting-row">自定义播放器<input class="input" style="width:200px" placeholder="/usr/bin/mpv" aria-label="自定义播放器路径"><button class="btn sm">浏览…</button></div><div class="setting-row">边下边播<button class="switch on" data-sw aria-label="边下边播"></button></div><div class="setting-row">可播放缓冲阈值<input class="input" style="width:70px" value="5" aria-label="可播放缓冲阈值"><span class="muted tiny">秒</span></div><p class="muted">支持 MP4（faststart / fragmented）、MKV、TS / m3u8；moov 在尾的 MP4 会优先抓取索引。播放走本机 127.0.0.1 流式服务；支持的任务在下载中显示播放按钮，点击调起所选播放器。</p>');
  const floatWin=category('悬浮速度窗','<div class="setting-row">显示策略<div class="segmented"><button>永久关闭</button><button class="active">总显示</button><button>仅下载时显示</button></div></div><div class="setting-row">形态<div class="segmented"><button class="active">六边形紧凑</button><button>长方形详情</button></div></div><div class="setting-row">悬停显示任务明细<button class="switch on" data-sw aria-label="悬停显示任务明细"></button></div><div class="setting-row">贴边自动收起<button class="switch on" data-sw aria-label="贴边自动收起"></button></div><p class="muted">显示策略与托盘菜单联动；仅下载时显示 = 无下载中任务自动隐藏，新任务开始自动出现。贴边后收缩为窄条胶囊，悬停或点击展开回完整形态。</p>');
  const advanced=category('高级','<div class="setting-row">日志级别<select class="input" aria-label="日志级别"><option>标准</option><option>详细</option></select></div><p class="muted">详细日志仅用于排查问题。</p>');
  const capRow=document.createElement('div');
  capRow.className='setting-row';
  capRow.innerHTML='全局上传限速<button id="capEntry" class="btn sm">不限速</button>';
  $('h3',original[4]).after(capRow);
  const aiMcp=$('#aiMcpSettings',settings);
  const groups=[original[0],general,features,floatWin,original[2],playTab,original[4],original[5],original[1],original[3],storage,notification,aiMcp,advanced,original[7]];
  pane.append(...groups,noSettings);
  function selectGroup(group,keepSearch=false) {
    if(!keepSearch){
      searchSettings.value='';
      noSettings.hidden=true;
      all('button',tabs).forEach(b=>b.hidden=false);
    }
    groups.forEach((g,i) => {
      g.hidden = group !== g;
      tabs.children[i].classList.toggle('active',!g.hidden);
      tabs.children[i].setAttribute('aria-pressed',String(!g.hidden));
    });
  }
  groups.forEach(g => tabs.append(button(g===aiMcp?'AI 与 MCP':$('h3',g).textContent.split(/[（ (]/)[0],()=>selectGroup(g,true),'')));
  searchSettings.oninput=()=>{
    const hits=groups.filter((g,i)=>{
      const match=matches(g.textContent,searchSettings.value);
      tabs.children[i].hidden=!match;
      return match;
    });
    noSettings.hidden=!!hits.length;
    selectGroup(hits[0],true);
  };
  selectGroup(groups[0]);
  // 功能开关 → 侧栏条目显隐（与 Qt 端语义一致；整组全隐藏时收起分组）
  const syncNavGroups=()=>{
    all('.nav-group').forEach(g=>{
      const items=all('.nav-item',g);
      if(items.length) g.hidden=items.every(i=>i.hidden);
    });
  };
  const wireFeature=(id,screens)=>{
    const sw=$('#'+id);
    if(!sw) return;
    sw.addEventListener('click',()=>setTimeout(()=>{
      const on=sw.classList.contains('on');
      screens.forEach(s=>{
        const item=document.querySelector('.nav-item[data-screen="'+s+'"]');
        if(item) item.hidden=!on;
      });
      syncNavGroups();
    }));
  };
  wireFeature('featDevices',['cross-device','nas-nodes']);
  wireFeature('featAccount',['account','profile','following','favorites','messages','friends','airdrop','share-groups','share-records']);
  const navToggle=$('#navToggle');
  sideRates.oncontextmenu=e=>{
    e.preventDefault();
    showScreen('settings',true);
    selectGroup(groups[0]);
    $('.status-position [aria-pressed=true]').focus();
  };
  function compactNav(hidden){
    $('.sidebar').hidden=hidden;
    navToggle.setAttribute('aria-expanded',String(!hidden));
    navToggle.title=hidden?'展开侧栏':'收起侧栏';
    navToggle.setAttribute('aria-label',navToggle.title);
    bar.hidden=!hidden&&!sideRates.hidden;
  }
  navToggle.onclick=()=>compactNav(!$('.sidebar').hidden);
  $('#refreshTasks').onclick=renderQueue;
  const scrollNav=$('.side-scroll');
  function fadeNav(){
    scrollNav.classList.toggle('has-more',scrollNav.scrollHeight-scrollNav.scrollTop>scrollNav.clientHeight+2);
  }
  scrollNav.onscroll=fadeNav;
  scrollNav.addEventListener('toggle',fadeNav,true);
  new ResizeObserver(fadeNav).observe(scrollNav);
  const directory=$('input',folder);
  const dest=all('.form-grid input',screen('add-task'))[1];
  function chooseFolder(input) {
    const edit=document.createElement('input');
    edit.className='input';
    edit.value=input.value;
    edit.setAttribute('aria-label','保存路径');
    promptActions('选择保存目录','输入原型中的模拟路径，不会访问本机文件。',[['取消'],['使用此目录',()=>{
      if(!edit.value.trim())return false;
      input.value=edit.value.trim();
      if(input===directory)dest.value=input.value;
      if(scenario.value==='disk'&&input.value!=='/home/cui/Downloads')resetScenario();
    },'primary']]).append(edit,button('备用磁盘 · 充足',()=>edit.value='/mnt/data/Downloads'));
  }
  $('button',folder).onclick=()=>chooseFolder(directory);
  $('.form-grid button',screen('add-task')).onclick=()=>chooseFolder(dest);
  directory.onchange=()=>dest.value=directory.value;
  function resetScenario(){scenario.value='';scenario.onchange();}
  scenario.onchange=()=>{
    const banner=$('#condition');
    const cases={
      offline:['引擎已断开 · 正在显示上次的任务快照','重新连接',resetScenario],
      disk:['默认磁盘空间不足 · 新任务需要其他保存位置','更换目录',()=>chooseFolder(directory)],
      denied:['当前设备没有任务控制权限 · 仅可查看','查看设备',()=>showScreen('cross-device')],
      sendFailed:['设备发送失败 · 接收方已离线','查看任务',()=>$('.nav-item[data-screen="uploading"]').click()],
      done:['下载完成 · linuxmint-22-cinnamon.iso','查看文件',()=>{filterCompleted('linuxmint');showScreen('completed');resetScenario();}]
    };
    const active=cases[scenario.value];
    banner.hidden=!active||(scenario.value==='done'&&!$('#notifyDone').classList.contains('on'));
    banner.replaceChildren();
    if(active)banner.append(active[0],button(active[1],active[2]),button('结束预览',resetScenario,'btn sm ghost'));
    $('.app').classList.toggle('unavailable',blocked());
    for(const el of all('#sideRates button,#statusDownload,[data-status="上传"],#capEntry,.limit')) el.disabled=blocked();
    for(const el of all('.upl,.screen[data-screen=recycle]')) el.inert=blocked();
    $('#startTask').disabled=blocked()||!link.test(url.value.trim());
    $('#engineMode').textContent=scenario.value==='offline'?'已断开':scenario.value==='denied'?'只读':daemonMode.classList.contains('on')?'远程引擎':'本机引擎';
    renderQueue();
  };
  all('#viewModeSeg button',settings).forEach((b,i)=>b.onclick=()=>{ view = i?'download-table':'download-card'; });
  all('.limit').forEach(input => {
    input.onfocus = () => { input.value = input.dataset.kb; input.select(); };
    input.onblur = () => {
      if (/^\d+$/.test(input.value) && +input.value<=100000) input.dataset.kb = input.value;
      const kb = +input.dataset.kb;
      input.value = kb>=1024 ? (kb/1024).toFixed(2)+' MB/s' : kb ? kb+' KB/s' : '不限速';
      if (input.id === 'downloadLimit') renderQueue();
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
    const send = $('button:last-child',row);
    if (!send || send.textContent !== '传送文件') return;
    send.disabled = row.textContent.includes('离线');
    send.onclick = () => { $('#receiver').value = $('b',row).textContent; showScreen('airdrop'); };
  });
  const messagesScreen=screen('messages');
  const threads=[
    {id:'zhang',name:'zhang',avatar:'Z',online:true,synced:2,unread:1,preview:'晚些时候可以发我那个文件吗？',time:'10:42',messages:[{from:'them',text:'你上次提到的镜像找到了吗？',time:'10:35'},{from:'me',text:'找到了，晚些时候发你。',time:'10:38'},{from:'them',text:'晚些时候可以发我那个文件吗？',time:'10:42'}]},
    {id:'wang',name:'wang',avatar:'W',online:false,synced:1,unread:0,preview:'好的，我明天再试。',time:'昨天',messages:[{from:'me',text:'传送任务目前需要双方在线。',time:'昨天'},{from:'them',text:'好的，我明天再试。',time:'昨天'}]},
    {id:'chen',name:'chen',avatar:'C',online:true,synced:2,unread:1,preview:'分享组权限已更新。',time:'09:18',messages:[{from:'them',text:'分享组权限已更新。',time:'09:18'}]}
  ];
  let activeThread='zhang';
  let messageQuery='';
  const editor=$('.composer textarea',messagesScreen);
  const sendMessage=$('.composer button',messagesScreen);
  const drafts=new Map();
  editor.oninput=()=>{
    drafts.set(activeThread,editor.value);
    sendMessage.disabled=editor.disabled||!editor.value.trim();
  };
  function unreadTotal(){return threads.reduce((sum,t)=>sum+t.unread,0);}
  function renderMessages(){
    const list=$('.message-threads',messagesScreen);
    list.replaceChildren();
    for(const t of threads.filter(x=>x.name.toLowerCase().includes(messageQuery.toLowerCase()))){
      const item=button('',()=>openThread(t.id),'message-thread'+(t.id===activeThread?' active':''));
      item.innerHTML='<span class="avatar">'+t.avatar+'</span><span class="thread-main"><b></b><small></small></span><span class="thread-side"><time></time><i></i></span>';
      item.setAttribute('aria-pressed',String(t.id===activeThread));
      $('b',item).textContent=t.name;
      $('small',item).textContent=t.preview;
      $('time',item).textContent=t.time;
      $('i',item).textContent=t.unread||'';
      $('i',item).hidden=!t.unread;
      list.append(item);
    }
    if(!list.children.length)list.textContent='没有匹配的好友';
    const total=(signedIn ? unreadTotal() : 0)+all('#systemEvents button[data-read-event]:not([hidden])').length;
    $('#readInbox').disabled=$('#markAllRead').disabled=!total;
    $('#messagesButton').setAttribute('aria-label',total?'消息，未读 '+total+' 条':'消息');
    for(const badge of [$('#messageBadge'),$('#messageNavBadge')]){
      badge.textContent=total;
      badge.hidden=!total;
    }
    const t=threads.find(x=>x.id===activeThread);
    if(!t)return;
    const head=$('.conversation-head',messagesScreen);
    head.innerHTML='<span class="avatar">'+t.avatar+'</span><span><b></b><small></small></span><button class="btn sm" data-thread-send>发送文件</button>';
    $('b',head).textContent=t.name;
    const avatar=$('.avatar',head);
    avatar.setAttribute('role','button');
    avatar.tabIndex=0;
    avatar.title='查看 '+t.name+' 的主页';
    avatar.onclick=()=>catalog.profile(t.id);
    avatar.onkeydown=e=>{if(e.key==='Enter'||e.key===' ')avatar.click();};
    $('small',head).textContent=(t.online?'在线':'离线 · 可查看历史消息')+(t.synced?' · 已同步至 '+t.synced+' 台设备':'');
    $('[data-thread-send]',head).disabled=!t.online;
    $('[data-thread-send]',head).onclick=()=>{$('#receiver').value=t.name;showScreen('airdrop');};
    const body=$('.conversation-body',messagesScreen);
    body.replaceChildren();
    for(const m of t.messages){
      const row=document.createElement('div');
      row.className='message-row '+m.from;
      row.innerHTML='<span class="avatar"></span><div><p class="bubble"></p><time></time></div>';
      $('.avatar',row).textContent=m.from==='me'?'我':t.avatar;
      $('.bubble',row).textContent=m.text;
      $('time',row).textContent=m.time;
      body.append(row);
    }
    body.scrollTop=body.scrollHeight;
    editor.disabled=!t.online;
    editor.value=drafts.get(t.id)||'';
    editor.placeholder=t.online?'输入消息…':'好友离线，可查看历史消息';
    sendMessage.disabled=!t.online||!editor.value.trim();
  }
  function openThread(id){
    activeThread=id;
    threads.find(x=>x.id===id).unread=0;
    renderMessages();
  }
  $('#messageSearch').oninput=e=>{
    messageQuery=e.target.value;
    renderMessages();
  };
  $('#messagesButton').onclick=()=>showScreen('inbox',true);
  all('#systemEvents button[data-read-event]').forEach(b=>b.onclick=()=>{b.hidden=true;renderMessages();});
  $('#readInbox').onclick=$('#markAllRead').onclick=()=>{
    if(signedIn) threads.forEach(t=>t.unread=0);
    all('#systemEvents button[data-read-event]').forEach(b=>b.hidden=true);
    renderMessages();
  };
  const pluginTabs=all('#pluginTabs button');
  const pluginBrowserTabs=all('#pluginBrowserTabs button');
  let pluginBrowserSub=0; // 0=Chromium 1=Firefox（记忆子页签选择）
  function filterPlugins(index){
    const query=$('#pluginSearch').value.trim().toLowerCase();
    pluginTabs.forEach((tab,i)=>tab.setAttribute('aria-pressed',String(i===index)));
    // 浏览器扩展 tab（索引 3）才有二级页签（Chromium/Firefox）
    $('#pluginBrowserTabs').hidden=index!==3;
    const rows=all('#pluginRows [data-kind]');
    rows.forEach(row=>{
      let show=Number(row.dataset.kind)===index;
      if(show&&index===3)show=row.dataset.sub===(pluginBrowserSub===0?'chromium':'firefox');
      row.hidden=show?!row.textContent.toLowerCase().includes(query):true;
    });
    $('#noPlugins').hidden=rows.some(row=>!row.hidden);
    $('#noPlugins').textContent=index===4?'暂无可安装的第三方插件，已安装的第三方插件见「已安装」页签':'没有匹配的结果';
  }
  pluginTabs.forEach((tab,i)=>tab.onclick=()=>filterPlugins(i));
  pluginBrowserTabs.forEach((tab,i)=>tab.onclick=()=>{
    pluginBrowserSub=i;
    pluginBrowserTabs.forEach((t,j)=>t.setAttribute('aria-pressed',String(j===i)));
    filterPlugins(3);
  });
  // 已安装插件：更新 / 卸载（原型演示，仅提示）
  all('#pluginRows button[data-pact]').forEach(btn=>btn.onclick=()=>{
    const name=btn.closest('.section-card').querySelector('b').childNodes[0].textContent.trim();
    if(window.demoToast)demoToast('<b>'+(btn.dataset.pact==='update'?'更新完成':'已卸载')+'</b><div class="muted">'+name+' · 原型演示，未执行真实操作</div>');
  });
  $('#pluginSearch').oninput=()=>filterPlugins(pluginTabs.findIndex(t=>t.getAttribute('aria-pressed')==='true'));
  $('.composer',messagesScreen).onsubmit=e=>{
    e.preventDefault();
    const input=$('.composer textarea',messagesScreen),value=input.value.trim();
    if(!value)return;
    const t=threads.find(x=>x.id===activeThread);
    if(!t.online)return;
    drafts.delete(t.id);
    t.messages.push({from:'me',text:value,time:new Date().toLocaleTimeString([],{hour:'2-digit',minute:'2-digit'})});
    t.preview=value;t.time='现在';renderMessages();editor.focus();
  };
  $('.composer textarea',messagesScreen).onkeydown=e=>{
    if(e.key==='Enter'&&!e.shiftKey&&!e.isComposing){e.preventDefault();$('.composer',messagesScreen).requestSubmit();}
  };
  all('.message-friend').forEach(b=>b.onclick=()=>{const id=b.closest('.friend-row').querySelector('.f-info b').textContent;activeThread=id;messageQuery=$('#messageSearch').value='';showScreen('messages',true);});
  renderMessages();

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
    if (e.key==='Escape' && !$('dialog[open]') && $('.screen.active .modal')) back();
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
      else if (anchor === 'aiMcpSettings') selectGroup(aiMcp);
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
    sw.setAttribute('role','switch');
    sw.setAttribute('aria-checked',String(sw.classList.contains('on')));
    if(!sw.hasAttribute('aria-label')) sw.setAttribute('aria-label',sw.closest('.setting-row')?.textContent.trim()||'开关');
    if(sw.tagName!=='BUTTON'){
      sw.tabIndex=0;
      sw.onkeydown=e=>{if([' ','Enter'].includes(e.key)){e.preventDefault();sw.click();}};
    }
    sw.addEventListener('click',()=>sw.setAttribute('aria-checked',String(sw.classList.toggle('on'))));
  });
  const daemonMode = $('#connectionSettings [data-sw]');
  daemonMode.addEventListener('click', () => {
    scenario.onchange();
  });

  /* ---------- AI 与 MCP（纯原型演示，不访问真实 daemon） ---------- */
  const mcpPreview=$('#mcpPreviewState');
  const mcpEnabled=$('#mcpEnabled');
  const mcpStatus=$('#mcpStatus');
  const mcpNotice=$('#mcpStateNotice');
  const mcpTestResult=$('#mcpTestResult');
  let mcpDesired=true;
  let mcpActive=true;
  let mcpDaemon=true;
  let mcpSecret=true;
  let mcpHost='desktop';
  const mcpHostConfigs={
    desktop:'{\n  "mcpServers": {\n    "falcon": {\n      "command": "falcon-mcp",\n      "args": ["--rpc-url", "http://127.0.0.1:6800", "--secret", "<你的 RPC 密钥>"]\n    }\n  }\n}',
    code:'claude mcp add --transport stdio falcon -- falcon-mcp --rpc-url http://127.0.0.1:6800 --secret "<你的 RPC 密钥>"',
    cursor:'{\n  "mcpServers": {\n    "falcon": {\n      "command": "falcon-mcp",\n      "args": ["--rpc-url", "http://127.0.0.1:6800", "--secret", "<你的 RPC 密钥>"]\n    }\n  }\n}',
    http:'{\n  "name": "falcon",\n  "transport": "streamable-http",\n  "url": "http://127.0.0.1:6800/mcp",\n  "headers": {\n    "Authorization": "Bearer <你的 RPC 密钥>"\n  }\n}'
  };
  function renderMcpConfig(){
    $('#mcpConfig').textContent=mcpHostConfigs[mcpHost];
    all('[data-mcp-host]').forEach(b=>b.setAttribute('aria-pressed',String(b.dataset.mcpHost===mcpHost)));
  }
  all('[data-mcp-host]').forEach(b=>b.onclick=()=>{mcpHost=b.dataset.mcpHost;renderMcpConfig();});
  function renderMcpState(){
    mcpEnabled.classList.toggle('on',mcpDesired);
    mcpEnabled.setAttribute('aria-checked',String(mcpDesired));
    mcpEnabled.disabled=!mcpDaemon;
    $('#mcpSecret').value=mcpSecret?'prototype-only':'';
    $('#mcpSecret').placeholder=mcpSecret?'':'未配置 RPC 密钥';
    let tone='ok';
    let title='服务运行中';
    let meta='Streamable HTTP · 21 个工具 · 2 个活动会话（示例）';
    let notice='';
    if(!mcpDaemon){
      tone='warn';title='Daemon 未连接';meta='MCP 仅由常驻 falcon-daemon 提供，进程内引擎不暴露端点';
      notice='请先在「网络连接」启用并连接 Daemon。当前页面仅展示配置结构。';
    }else if(mcpDesired!==mcpActive){
      tone='warn';title='配置已保存 · 待重启';meta='目标：'+(mcpDesired?'开启':'关闭')+' · 当前：'+(mcpActive?'运行中':'未运行');
      notice=mcpDesired?'重启 falcon-daemon 后才会接受 /mcp 连接；当前仍未开启。':'重启 falcon-daemon 后停止 MCP；当前已有连接仍按运行中状态展示。';
    }else if(!mcpDesired){
      tone='neutral';title='MCP 未启用';meta='开启后，外部 AI 客户端才能通过 Falcon MCP 工具面连接';
    }else if(!mcpSecret){
      tone='err';title='已启用，但无法接入';meta='未配置 RPC 密钥时，/mcp 会拒绝所有请求';
      notice='先在「网络连接」配置 Daemon RPC 密钥，再复制接入配置。';
    }
    mcpStatus.className='ai-status '+tone;
    $('#mcpStatusText').textContent=title;
    $('#mcpStatusMeta').textContent=meta;
    mcpNotice.hidden=!notice;
    mcpNotice.textContent=notice;
    $('#mcpTest').disabled=!mcpDaemon||!mcpActive;
    $('#copyMcpEndpoint').disabled=!mcpDaemon;
  }
  function resetMcpFeedback(){
    mcpTestResult.textContent='';
    mcpTestResult.className='mcp-test-result';
    $('#mcpLastCheck').textContent='尚未执行本次自检';
  }
  mcpPreview.onchange=()=>{
    const states={
      running:[true,true,true,true],disabled:[false,false,true,true],pending:[true,false,true,true],
      'no-daemon':[false,false,false,true],'no-secret':[true,true,true,false]
    };
    [mcpDesired,mcpActive,mcpDaemon,mcpSecret]=states[mcpPreview.value];
    daemonMode.classList.toggle('on',mcpDaemon);
    daemonMode.setAttribute('aria-checked',String(mcpDaemon));
    resetMcpFeedback();renderMcpState();scenario.onchange();
  };
  mcpEnabled.onclick=()=>{
    mcpDesired=!mcpDesired;
    mcpPreview.value=mcpDesired===mcpActive?(mcpDesired?'running':'disabled'):'pending';
    resetMcpFeedback();renderMcpState();
  };
  daemonMode.addEventListener('click',()=>{
    mcpDaemon=daemonMode.classList.contains('on');
    if(!mcpDaemon)mcpActive=false;
    mcpPreview.value=mcpDaemon?(mcpDesired===mcpActive?(mcpDesired?'running':'disabled'):'pending'):'no-daemon';
    resetMcpFeedback();renderMcpState();
  });
  $('#mcpTest').onclick=()=>{
    const ok=mcpSecret;
    mcpTestResult.textContent=ok?'自检通过：initialize、tools/list、ping 正常（原型演示）':'自检失败：未配置访问令牌，服务返回 403（原型演示）';
    mcpTestResult.className='mcp-test-result '+(ok?'ok':'err');
    $('#mcpLastCheck').textContent=ok?'刚刚自检通过 · 演示':'刚刚自检失败 · 演示';
  };
  async function copyMcpText(text,btn,success){
    try{await navigator.clipboard.writeText(text);btn.textContent=success;}
    catch{btn.textContent='复制不可用，请手动复制';}
  }
  $('#copyMcpEndpoint').onclick=()=>copyMcpText($('#mcpEndpoint').value,$('#copyMcpEndpoint'),'已复制');
  $('#copyMcpConfig').onclick=()=>copyMcpText(mcpHostConfigs[mcpHost],$('#copyMcpConfig'),'已复制示例');
  all('#mcpActivityFilters button').forEach(b=>b.onclick=()=>{
    const kind=b.dataset.activityFilter;
    all('#mcpActivityFilters button').forEach(x=>x.setAttribute('aria-pressed',String(x===b)));
    const rows=all('.activity-row',$('#mcpActivityList'));
    rows.forEach(row=>row.hidden=kind!=='all'&&row.dataset.kind!==kind);
    $('#mcpActivityEmpty').hidden=rows.some(row=>!row.hidden);
  });
  renderMcpConfig();
  renderMcpState();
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


  /* ---------- 紧凑悬浮窗：与 Qt SpeedCapsule 同几何的单体胶囊 ----------
     六边形与速度条共用一条外轮廓；水位 = 51-50p 的正弦波（50ms 相位
     步进 2π/64，与 Qt wave_ 定时器一致）；展开宽 max(130, 82+文本宽)。
     点击六边形区收起/展开速度，点击速度区（x≥45）查看详情。 */
  (function () {
    var FS_PROGRESS = 0.57; // 演示进度
    function hexD() { return "M23 1 45 13.5 45 38.5 23 51 1 38.5 1 13.5Z"; }
    function capsuleD(end) {
      // 注意：quadTo 之后必须写显式 L——隐式坐标在 Q 之后会被解析为
      // 隐式 Q（参数不足 → 路径在首个错误处截断，只渲染顶部一段）
      return "M23 1 45 13.5 " + (end - 6) + " 13.5Q" + end + " 13.5 " + end + " 19.5L" +
             end + " 32.5Q" + end + " 38.5 " + (end - 6) + " 38.5L45 38.5 23 51 1 38.5 1 13.5Z";
    }
    function waveD(phase) {
      var level = 51 - 50 * FS_PROGRESS;
      var amp = Math.min(1.8, Math.min(level - 1, 51 - level));
      var d = "M0 52";
      for (var x = 0; x <= 54; x += 2) {
        d += " " + x + " " + (level + amp * Math.sin(0.14 * x + phase)).toFixed(2);
      }
      return d + " 54 52Z";
    }
    function measure(text, size, weight, spacing) {
      var ctx = measure.ctx || (measure.ctx = document.createElement("canvas").getContext("2d"));
      ctx.font = weight + " " + size + "px " + getComputedStyle(document.body).fontFamily;
      return ctx.measureText(text).width + spacing * Math.max(0, text.length - 1);
    }

    document.querySelectorAll(".fs-capsule").forEach(function (button) {
      var svg = button.querySelector(".fs-hex");
      var num = button.querySelector(".fs-num");
      var unit = button.querySelector(".fs-unit");
      var wave = button.querySelector(".fs-wave");
      var chev = button.querySelector(".fs-chev");
      var paths = button.querySelectorAll(".fs-fill, .fs-tint, .fs-outline, .fs-clip-path");
      var phase = 0;

      var numW = measure(num.textContent, 17, 800, -0.5);
      var unitW = measure(unit.textContent, 11, 650, 0);
      var wide = Math.ceil(Math.max(130, 82 + numW + unitW));

      function render() {
        var open = button.getAttribute("aria-expanded") === "true";
        var w = open ? wide : 46;
        var end = w - 1;
        var d = open ? capsuleD(end) : hexD();
        svg.setAttribute("viewBox", "0 0 " + w + " 52");
        svg.setAttribute("width", w);
        paths.forEach(function (p) { p.setAttribute("d", d); });
        unit.setAttribute("x", String(55 + numW + 3));
        chev.setAttribute("d", open
          ? "M" + (end - 12) + " 31V24M" + (end - 14) + " 26 " + (end - 12) + " 24 " + (end - 10) + " 26"
          : "");
        button.title = open ? "点击六边形收起，点击速度查看详情" : "点击显示速度，拖动移动位置";
      }

      button.addEventListener("click", function (e) {
        var rect = button.getBoundingClientRect();
        if (button.getAttribute("aria-expanded") === "true" &&
            e.clientX - rect.left >= 45) {
          showScreen("float-detail");
          return;
        }
        button.setAttribute("aria-expanded", String(button.getAttribute("aria-expanded") !== "true"));
        render();
      });

      render();
      wave.setAttribute("d", waveD(0));
      if (window.matchMedia("(prefers-reduced-motion: no-preference)").matches) {
        setInterval(function () {
          if (!button.isConnected) return;
          phase = (phase + 2 * Math.PI / 64) % (2 * Math.PI);
          wave.setAttribute("d", waveD(phase));
        }, 50);
      }
    });
  })();
  document.querySelectorAll("[data-fs-toggle], [data-fs-collapse]").forEach(function (el) {
    el.addEventListener("click", function () {
      var demo = el.closest(".fs-demo");
      if (!demo) return;
      demo.querySelectorAll(".fs-state").forEach(function (s) { s.classList.remove("fs-active"); });
      var target = el.classList.contains("fs-collapse") ? el.closest(".fs-state") : el.closest(".fs-state").nextElementSibling;
      if (target) target.classList.add("fs-active");
    });
  });

  /* ---------- 应用内通知 toast（演示触发 + 顶栏打开下载目录） ---------- */
  (function () {
    const host = document.createElement('div');
    host.id = 'toastHost';
    host.setAttribute('aria-live', 'polite');
    document.body.append(host);
    function showToast(inner) {
      while (host.children.length >= 3) host.firstElementChild.remove();
      const t = document.createElement('div');
      t.className = 'toast';
      t.innerHTML = inner + '<button class="t-close" aria-label="关闭">×</button><i class="t-life"></i>';
      const done = () => { if (t.isConnected) t.remove(); };
      t.querySelector('.t-close').onclick = done;
      const actions = t.querySelector('.t-actions');
      if (actions) actions.onclick = done;
      let kill = setTimeout(done, 6000);
      t.onmouseenter = () => clearTimeout(kill);
      t.onmouseleave = () => { kill = setTimeout(done, 3000); };
      host.append(t);
    }
    window.demoToast = showToast;
    const demo = $('#toastDemo');
    if (demo) demo.onclick = () => showToast(
      '<span class="t-ico ok"><svg viewBox="0 0 24 24" class="ico"><use href="#i-check"/></svg></span>'+
      '<div class="t-main"><b>下载完成</b><small>ubuntu-24.04.3-desktop-amd64.iso · 5.7 GB</small>'+
      '<div class="t-actions"><button class="btn sm">打开文件</button><button class="btn sm ghost">打开文件夹</button></div></div>');
  })();

  /* ---------- 我的资源：类型筛选 + 搜索 + 播放/收藏 ---------- */
  (function () {
    const page = screen('my-library');
    if (!page) return;
    const cats = $('#libCats', page), search = $('#libSearch', page);
    const rows = all('.lib-row', page);
    function apply() {
      const key = (cats.querySelector('[aria-pressed="true"]') || {}).textContent || '全部';
      const cat = key.replace(/\s*\d+\s*$/, '');
      const q = search.value.trim().toLowerCase();
      rows.forEach(r => {
        const matchCat = cat === '全部' || r.dataset.cat === cat;
        const matchQ = !q || r.textContent.toLowerCase().includes(q);
        r.hidden = !(matchCat && matchQ);
      });
    }
    all('button', cats).forEach(b => b.onclick = () => {
      all('button', cats).forEach(x => x.setAttribute('aria-pressed', String(x === b)));
      apply();
    });
    search.oninput = apply;
    rows.forEach(r => {
      const play = $('.play-btn', r);
      if (play) play.onclick = () => window.demoToast && window.demoToast('<span class="t-ico ok"><svg viewBox="0 0 24 24" class="ico"><use href="#i-play"/></svg></span><div class="t-main"><b>本地播放</b><small>' + $('b', r).textContent + ' · 调用系统默认播放器（原型演示）</small></div>');
      const star = $('.lib-star', r);
      if (star) star.onclick = () => {
        const on = star.getAttribute('aria-pressed') !== 'true';
        star.setAttribute('aria-pressed', String(on));
        star.textContent = on ? '★' : '☆';
        star.title = on ? '取消收藏' : '收藏';
      };
    });
  })();

  /* ---------- 键盘快捷键：← → 逐屏审查 ---------- */
  document.addEventListener("keydown", function (e) {
    if (e.target.matches('input, textarea, select') || $('dialog[open]')) return;
    if (e.key !== "ArrowLeft" && e.key !== "ArrowRight") return;
    var current = screens.findIndex(function (s) { return s.classList.contains("active"); });
    const step = e.key === "ArrowRight" ? 1 : -1;
    var next = current + step;
    while (screens[next] && picker.options[next].hidden) next+=step;
    if (next < 0 || next >= screens.length) return;
    var name = screens[next].getAttribute("data-screen");
    showScreen(name);
  });

  // 初始化
  var params = new URLSearchParams(location.search);
  if (params.get("clean") === "1") document.body.classList.add("export-clean");
  setTheme(params.get("theme") || "warm");
  setMode(params.get("mode") || "light");
  const catalog=setupCatalog({
    screen,showScreen,
    message(id){
      activeThread=id;
      messageQuery=$('#messageSearch').value='';
      showScreen('messages',true);
    },
    download(item){
      url.value='https://preview.invalid/resources/'+item.id+'/'+encodeURIComponent(item.file);
      showScreen('add-task');
      filename.value=item.file;
    }
  });
  setupNearby(showScreen);
  updateAccountUI();
  var initialScreen = params.get("screen");
  showScreen(initialScreen==='seeding'?'uploading':initialScreen || view);
  if(params.get('anchor')==='aiMcpSettings')selectGroup(aiMcp);
  scenario.onchange();
})();
