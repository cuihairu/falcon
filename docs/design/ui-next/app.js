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
  const consoles = document.querySelectorAll('.device-console');
  for(const frame of consoles)frame.onload = () => applyMode();
  function selectConsole(device) {
    const selected = document.getElementById(device === 'fnos' ? 'fnosConsole' : 'routerConsole');
    for(const frame of consoles)frame.hidden = frame !== selected;
    document.getElementById('consoleTitle').textContent = selected.dataset.name+' · 离线预览';
    document.getElementById('consoleLink').href = selected.getAttribute('src')+'?mode='+root.dataset.mode;
  }
  var mediaDark = window.matchMedia ? window.matchMedia("(prefers-color-scheme: dark)") : null;
  function applyMode() {
    var effective = modePref === "system"
      ? (mediaDark && mediaDark.matches ? "dark" : "light")
      : modePref;
    root.setAttribute("data-mode", effective);
    for(const frame of consoles){
      frame.contentWindow.postMessage({falconMode:effective},'*');
      if(!frame.hidden)document.getElementById('consoleLink').href = frame.getAttribute('src')+'?mode='+effective;
    }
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
  emptyDemo.checked=new URLSearchParams(location.search).get('empty')==='1';
  let transfers, spaceDemo, planFilter = '', detailTab = 0;
  const sampleTasks = [
    {name:'ubuntu-24.04.3-desktop-amd64.iso', size:'5.7 GB', speed:10.7, progress:57, origin:1949.4, p2p:1299.6, state:'下载中', src:{mirror:3,peer:7,dht:2}, url:'https://releases.ubuntu.com/24.04/ubuntu-24.04.3-desktop-amd64.iso', directory:'/home/cui/Downloads'},
    {name:'fedora-workstation-live.x86_64.iso', size:'2.7 GB', speed:3.9, progress:35, origin:189, p2p:756, state:'下载中', src:{mirror:1,peer:4,dht:1}, url:'https://download.fedoraproject.org/pub/fedora/linux/releases/40/Workstation/x86_64/iso/Fedora-Workstation-Live-x86_64-40-1.14.iso', directory:'/home/cui/Downloads'},
    {name:'movie-2026.mkv', size:'4.2 GB', speed:8.2, progress:41, origin:1200, p2p:522, state:'下载中', src:{mirror:2,peer:5,dht:1}, playable:'38:12', url:'magnet:?xt=urn:btih:8f3d19c07a4b2e65d1c0f9a23b7e4815c9d0a3f2&dn=movie-2026.mkv', directory:'/home/cui/Downloads/片库'},
    {name:'source-code.tar.gz', size:'463.5 MB', speed:0, progress:72, origin:333.72, p2p:0, state:'已暂停', ai:'Claude Desktop', url:'https://example.com/releases/source-code.tar.gz', directory:'/home/cui/Downloads'},
    {name:'season-01.m3u8', size:'743.9 MB', speed:0, progress:12, origin:89.268, p2p:0, state:'失败',failure:'timeout', url:'https://cdn.example.com/hls/season-01.m3u8', directory:'/home/cui/Downloads/片库'}
  ];
  let view = 'download-card';
  let filter = '';
  let status = '全部';
  // The same identity is kept when a partial download is removed and restored.
  sampleTasks[0].resourceId='ubuntu';
  sampleTasks[1].resourceId='fedora';
  let tasks=emptyDemo.checked?[]:sampleTasks;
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
    const btn = button('来源',()=>{detailTask=task;detailTab=1;showScreen('task-detail');},'source-link');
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
  const failures={
    timeout:{title:'连接超时',reason:'服务器连接超时，请检查网络后重试。',action:'重试'},
    space:{title:'磁盘空间不足',reason:'磁盘空间不足，请选择其他保存目录。',action:'更改目录'},
    auth:{title:'认证失效',reason:'站点认证已失效，请更新凭据。',action:'更新凭据'}
  };
  const failureFor=t=>t.state==='失败'?failures[t.failure]:null;
  function actionLabel(t){
    return failureFor(t)?.action||(['下载中','排队'].includes(t.state)?'暂停':'继续');
  }
  function runTaskAction(t){
    const issue=failureFor(t);
    if(issue===failures.space){
      const path={value:t.directory||'/home/Downloads'};
      chooseFolder(path,value=>{t.directory=value;toggleTask(t);});
    }else if(issue===failures.auth){
      promptActions('更新凭据','仅模拟重新授权，无需输入真实账号或密码。',[
        ['取消'],['模拟授权并重试',()=>toggleTask(t),'primary']
      ]);
    }else toggleTask(t);
  }
  function taskMenu(t){
    const issue=failureFor(t);
    const actions=[['下载来源',()=>{box.close();openSources(t);}]];
    if(!blocked()){
      actions.push(['移到回收站',()=>{requestRemoval([t]);return false;},'danger']);
      actions.push([actionLabel(t),()=>{box.close();runTaskAction(t);return false;},'primary']);
    }
    if(issue&&!blocked())actions.unshift(['刷新下载地址',()=>{detailTask=t;showScreen('refresh-link');}]);
    const fields=promptActions(issue?.title||'任务操作',t.name+' · '+(issue?.reason||t.state),actions);
    if(issue&&!blocked()){
      const label=document.createElement('label');
      label.textContent='模拟失败原因 ';
      const choice=document.createElement('select');
      choice.className='input';
      for(const [key,value] of Object.entries(failures))choice.add(new Option(value.title,key));
      choice.value=t.failure;
      choice.onchange=()=>{t.failure=choice.value;renderQueue();taskMenu(t);};
      label.append(choice);
      fields.append(label);
    }
  }
  function bulk(page,visible){
    const controls=$('.batch',page);
    controls.replaceChildren();
    const list=selected.size?[...selected]:visible;
    if(!list.length) return;
    controls.append(button(selected.size?'取消选择 ('+selected.size+')':'全选 ('+visible.length+')',()=>{
      if(selected.size) selected.clear(); else visible.forEach(t=>selected.add(t));
      renderQueue();
    },'btn sm ghost'));
    if(blocked())return;
    for(const [state,title] of changes){
      const subset=list.filter(t=>state==='失败'?failureFor(t)===failures.timeout:
        t.state===state||(state==='下载中'&&t.state==='排队'));
      if(subset.length) controls.append(button(title+(selected.size?'所选':visible.length===tasks.length?'全部':'筛选结果')+' ('+subset.length+')',()=>{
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

  all('.density').forEach(select=>select.onchange=()=>{
    all('.density').forEach(other=>other.value=select.value);
    document.body.classList.toggle('compact-tasks',select.value==='compact');
  });
  let detailTask;
  function taskTitle(t) {
    const link=button('',()=>{detailTask=t;showScreen('task-detail');},'task-name');
    link.title=t.name;
    // Keep the extension visible even when the version string is longer than the row.
    const tail=t.name.match(/(?:[-_]v?\d[\w.-]{1,16}|[-_](?:amd64|x86_64|arm64)[\w.-]{1,12}|\.tar\.\w+|\.[^.]{1,8})$/i)?.[0]||'';
    const stem=document.createElement('span');
    stem.textContent=t.name.slice(0,t.name.length-tail.length);
    const suffix=document.createElement('span');
    suffix.className='suffix';
    suffix.textContent=tail;
    link.append(stem,suffix);
    return link;
  }
  // Prototype-only connection fixtures derived from the selected task so the
  // drill-down counts, volumes and speeds match its row.
  // Real data requires extending the daemon RPC beyond count-only TaskSnapshot.
  const kSourceHosts = {
    'ubuntu-24.04.3-desktop-amd64.iso': [
      ['releases.ubuntu.com/24.04/ubuntu-24.04.3-desktop-amd64.iso', '原站'],
      ['mirrors.tuna.tsinghua.edu.cn/ubuntu-releases/24.04/', 'CDN 镜像'],
      ['mirrors.aliyun.com/ubuntu-releases/24.04/', 'CDN 镜像'],
    ],
    'fedora-workstation-live.x86_64.iso': [
      ['download.fedoraproject.org/pub/fedora/linux/releases/40/', '原站'],
      ['mirrors.tuna.tsinghua.edu.cn/fedora/linux/releases/40/', 'CDN 镜像'],
    ],
    'movie-2026.mkv': [
      ['p2sp://node-203.0.113.18:4455/movie-2026.mkv', 'P2SP 节点'],
      ['p2sp://node-198.51.100.62:4455/movie-2026.mkv', 'P2SP 节点'],
    ],
  };
  const kPeerFixtures = [
    ['203.0.113.42:6881', 'qBittorrent 4.6', 'DHT'],
    ['198.51.100.17:51413', 'Transmission 4.0', 'PEX'],
    ['192.0.2.88:6889', 'libtorrent 2.0', 'Tracker'],
    ['203.0.113.96:6885', 'Falcon 0.1', '手动'],
    ['198.51.100.203:6883', 'aria2 1.37', 'PEX'],
  ];
  const kDiscoveryFixtures = [
    ['router.bittorrent.com:6881', 'Tracker', '2 秒前', '42', '正常'],
    ['dht.libtorrent.org:25401', 'DHT 引导', '5 秒前', '118', '正常'],
    ['203.0.113.9:6881', 'DHT 节点', '8 秒前', '26', '正常'],
    ['tracker.opensource.example:80', 'Tracker', '超时', '—', '不可达'],
  ];
  function connectionSamplesFor(t) {
    const src = t.src || {mirror:0, peer:0, dht:0};
    const live = t.live || 0;
    const origin = t.origin || 0;
    const p2p = t.p2p || 0;
    const hosts = kSourceHosts[t.name] || [[t.url || 'https://example.com/' + t.name, '原站']];
    const mirrorCount = Math.min(Math.max(src.mirror, 1), hosts.length);
    const totalShards = Math.max(1, Math.round((origin + p2p) / 24));
    const doneShards = Math.round(totalShards * (t.progress || 0) / 100);
    const mirrorRows = hosts.slice(0, mirrorCount).map(([host, type], i) => {
      const share = i === 0 ? 0.6 : 0.4 / Math.max(1, mirrorCount - 1);
      return [
        host, type,
        Math.round(doneShards * share) + ' / ' + totalShards,
        formatVolume((origin + p2p) * share),
        formatSpeed(live * share),
        (12 + i * 23) + ' ms',
        i === mirrorCount - 1 && mirrorCount > 1 ? '备用' : '正常',
      ];
    });
    const peerCount = Math.min(Math.max(src.peer, 1), kPeerFixtures.length);
    const peerRows = kPeerFixtures.slice(0, peerCount).map(([addr, client, from], i) => {
      const share = 1 / peerCount;
      return [
        addr, client, from,
        formatSpeed(live * share * 0.85),
        formatSpeed(Math.max(0.02, live * share * 0.01)),
        i === peerCount - 1 ? '握手' : '下载中',
      ];
    });
    const dhtRows = kDiscoveryFixtures.slice(
      0, Math.min(Math.max(src.dht, 1), kDiscoveryFixtures.length));
    return {
      mirror: {
        title: '镜像与来源明细',
        columns: ['来源地址', '类型', '分片', '已贡献', '速率', '延迟', '状态'],
        rows: mirrorRows,
        note: '分片与贡献量按本任务的 ' + formatVolume(origin + p2p) +
              ' 计算；真实数据复用 DLX-004 多来源贡献计量。',
      },
      peer: {
        title: 'Peer 连接明细',
        columns: ['IP:端口', '客户端', '来源', '下载', '上传', '状态'],
        rows: peerRows,
        note: '速率按本任务 ' + formatSpeed(live) +
              ' 分摊演示；真实数据由 libtorrent get_peer_info 提供。',
      },
      dht: {
        title: 'DHT 与发现节点',
        columns: ['节点 / 追踪器', '类型', '最后响应', '节点数', '状态'],
        rows: dhtRows,
        note: 'DHT 为路由表节点、Tracker 为追踪服务器；私有模式下自动关闭。',
      },
    };
  }
  let connectionOrigin = null;
  function closeConnectionDetail() {
    if (connectionOrigin === 'list') {
      connectionOrigin = null;
      back();
      return;
    }
    connectionOrigin = null;
    $('#detailConnections').hidden = true;
    $('#detailMain').hidden = false;
    $('#detailModal').classList.remove('wide');
  }
  function openConnectionDetail(t, kind, origin) {
    const spec = connectionSamplesFor(t)[kind];
    if (!spec) return;
    connectionOrigin = origin || 'detail';
    $('#detailMain').hidden = true;
    const box = $('#detailConnections');
    box.hidden = false;
    $('#detailModal').classList.add('wide');
    box.replaceChildren();
    const head = document.createElement('div');
    head.className = 'conn-detail-head';
    const backBtn = document.createElement('button');
    backBtn.type = 'button';
    backBtn.className = 'btn sm';
    backBtn.textContent = connectionOrigin === 'list' ? '← 返回列表' : '← 返回详情';
    backBtn.addEventListener('click', closeConnectionDetail);
    const title = document.createElement('h3');
    title.textContent = spec.title;
    head.append(backBtn, title);
    box.append(head);
    const sub = document.createElement('p');
    sub.className = 'sub';
    sub.textContent = t.name + ' · 原型演示数据 · 真实数据需后端扩展连接明细 RPC';
    box.append(sub);
    const table = document.createElement('table');
    table.className = 'tbl conn-tbl';
    const thead = document.createElement('thead');
    const headerRow = document.createElement('tr');
    for (const col of spec.columns) {
      const th = document.createElement('th');
      th.textContent = col;
      headerRow.append(th);
    }
    thead.append(headerRow);
    const tbody = document.createElement('tbody');
    for (const cells of spec.rows) {
      const tr = document.createElement('tr');
      for (const cell of cells) {
        const td = document.createElement('td');
        td.textContent = cell;
        tr.append(td);
      }
      tbody.append(tr);
    }
    table.append(thead, tbody);
    box.append(table);
    const note = document.createElement('p');
    note.className = 'detail-note muted tiny';
    note.textContent = spec.note;
    box.append(note);
  }
  function renderDetail(t){
    const detail=screen('task-detail');
    connectionOrigin=null;
    $('#detailMain').hidden=false;
    $('#detailConnections').hidden=true;
    $('#detailModal').classList.remove('wide');
    $('#detailName').textContent=t.name;
    $('#detailStatus').textContent=[t.state,t.progress+'%',t.live&&!blocked()?formatSpeed(t.live):'',eta(t)&&!blocked()?eta(t):'',failureFor(t)?.reason].filter(Boolean).join(' · ');
    $('#detailProgress').style.width=t.progress+'%';
    const fields=$('#taskFields');
    fields.replaceChildren();
    const source=t.src;
    const active=t.state==='下载中'&&source&&!blocked();
    for(const [label,value] of [
      ['文件大小',t.size==='待获取'?'等待元数据':t.size],
      ['已下载',formatVolume((t.origin||0)+(t.p2p||0))],
      ['保存路径',(t.directory||'/home/Downloads').replace(/\/$/,'')+'/'+t.name],
      ['下载链接',t.url||'未记录'],
      ['连接来源',''],
      ...(t.completedAt?[['完成时间',t.completedAt]]:[]),['校验','未设置'],['创建渠道',t.ai?'AI · '+t.ai:'手动添加']
    ]){
      const row=document.createElement('div');
      const key=document.createElement('span');
      key.className='muted tiny';key.textContent=label;
      if(label==='连接来源'){
        const chips=document.createElement('div');
        chips.className='conn-chips';
        for(const [kind,text,count] of [
          ['mirror','镜像',source?source.mirror:0],
          ['peer','Peer',source?source.peer:0],
          ['dht','DHT',source?source.dht:0],
        ]){
          const chip=document.createElement('button');
          chip.type='button';
          chip.className='conn-chip';
          chip.dataset.kind=kind;
          chip.textContent=text+' '+count;
          chip.disabled=!active||!count;
          chip.title=!active?'仅下载中任务可查看活动连接'
                    :!count?'当前无'+text+'连接'
                    :'查看'+text+'明细（原型演示）';
          chip.addEventListener('click',()=>openConnectionDetail(t,kind));
          chips.append(chip);
        }
        row.append(key,chips);
        if(!active){
          const hint=document.createElement('span');
          hint.className='muted tiny';hint.textContent='暂无活动连接';
          row.append(hint);
        }
      } else {
        const val=document.createElement('b');val.textContent=value;
        row.append(key,val);
      }
      fields.append(row);
    }
    $('[data-go="mcp-activity"]',detail).hidden=!t.ai;
    $('.m-foot button[title]',detail).hidden=t.state==='已完成';
  }
  function renderQueue() {
    const data = tasks;
    const capacity=Math.max(1,Number($('#maxActive').value)||3);
    let slots=capacity;
    for(const task of data){
      if(!['下载中','排队'].includes(task.state)) continue;
      if(task.hold){task.state='排队';continue;}
      task.state=slots>0?'下载中':'排队';
      slots--;
    }
    const found = data.filter(t => (!planFilter || (t.plan||'默认队列')===planFilter) && matches(t.name, filter));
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
      page.classList.toggle('no-tasks',!data.length);
      if(emptyDemo.checked&&page.classList.contains('active')){
        picker.value=data.length?page.dataset.screen:'empty-download';
      }
      $('.filter',page).value = filter;
      if(!data.length){
        panel.className='queue';
        if(!$('.transfer-empty',panel)){
          panel.replaceChildren($('#emptyDownloads').content.cloneNode(true));
          $('.primary',panel).onclick=()=>{showScreen('add-task');url.focus();};
          $('.search-sites',panel).onclick=()=>{showScreen('discovery');query.focus();};
        }
        $('.primary',panel).disabled=blocked();
        continue;
      }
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
        panel.innerHTML='<strong>没有匹配的任务</strong>';
        panel.append(button('清除筛选',clearFilters));
        continue;
      }
      if (!cards) panel.innerHTML = '<table class="tbl"><thead><tr><th>文件名与来源</th><th>进度与大小</th><th>速度与剩余时间</th><th>状态</th><th>操作</th></tr></thead><tbody></tbody></table>';
      for (const t of visible) {
        const item = document.createElement(cards ? 'article' : 'tr');
        const speed = t.state !== '下载中' ? '—' : blocked()?'—':t.live ? formatSpeed(t.live) : '连接中';
        const volume=t.progress?formatVolume(t.origin+t.p2p)+' / '+t.size:t.size;
        const remaining=blocked()?'':eta(t);
        const progress = '<div class="progress"><i style="width:'+t.progress+'%"></i></div>';
        const badge = '<span class="tag '+(t.state==='失败'?'err':t.state==='已暂停'?'gray':'info')+'">'+t.state+'</span>';
        const aiBadge = t.ai ? '<span class="tag ai" title="由 '+t.ai+' 通过 MCP 创建">AI · '+t.ai+'</span>' : '';
        const playBtn = t.playable ? '<button type="button" class="btn sm play-btn" title="边下边播 · 已缓冲到 '+t.playable+'"><svg viewBox="0 0 24 24" class="ico" style="width:14px;height:14px"><use href="#i-play"/></svg>播放</button>' : '';
        const meter='<div class="task-meta"><b>'+t.progress+'%</b><span>'+volume+'</span></div>'+progress;
        const timing='<div class="timing">'+speed+'<small>'+remaining+'</small></div>';
        const file='<div class="file-line">'+(cards?'<span class="ext"></span>':'')+'</div><div class="task-source"></div>';
        if(cards){
          item.className='task-card';
          item.innerHTML=file+meter+'<div class="task-foot">'+badge+timing+'<div class="spacer"></div>'+playBtn+'</div>';
          $('.ext',item).textContent=t.name.split('.').pop().slice(0,4).toUpperCase();
        }else{
          item.innerHTML='<td class="fname">'+file+'</td><td>'+meter+'</td><td>'+timing+'</td><td>'+badge+'</td><td>'+playBtn+'</td>';
        }
        $('.file-line',item).append(taskTitle(t));
        const info=$('.task-source',item);
        info.append(sourceButton(t));
        if(t.device||t.hold)info.append(document.createTextNode([t.device,t.hold].filter(Boolean).join(' · ')));
        if(t.ai)info.insertAdjacentHTML('beforeend',aiBadge);
        if(t.state==='下载中'&&!blocked()&&t.live&&t.src){
          const inline=document.createElement('span');
          inline.className='conn-inline';
          inline.append(document.createTextNode((t.src.mirror+t.src.peer+t.src.dht)+' 连接 · '));
          for(const [kind,text,count] of [
            ['mirror','镜像',t.src.mirror],
            ['peer','Peer',t.src.peer],
            ['dht','DHT',t.src.dht],
          ]){
            const chip=document.createElement('button');
            chip.type='button';
            chip.className='conn-chip conn-chip-inline';
            chip.textContent=text+' '+count;
            chip.title='查看'+text+'明细（原型演示）';
            chip.addEventListener('click',e=>{
              e.stopPropagation();
              detailTask=t;
              showScreen('task-detail');
              openConnectionDetail(t,kind,'list');
            });
            inline.append(chip);
          }
          info.append(inline);
        }
        if(t.state==='失败'){
          const error=button(failureFor(t).reason,()=>taskMenu(t),'failure-note');
          error.title='查看错误与恢复方式';
          info.prepend(error);
        }
        const actions=cards?$('.task-foot',item):item.cells[4];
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
        $('.file-line',item).prepend(check);
        item.classList.toggle('picked',check.checked);
        const action=button(actionLabel(t),()=>runTaskAction(t));
        action.disabled=blocked();
        const more=button('•••',()=>taskMenu(t),'btn sm ghost');
        more.setAttribute('aria-label','更多操作 · '+t.name);
        actions.append(action,more);
        item.oncontextmenu=e=>{e.preventDefault();taskMenu(t);};
        (cards ? panel : $('tbody',panel)).append(item);
      }
    }
  }
  function clearFilters() { planFilter=''; all('.dx-filter').forEach(el=>el.value=''); filter = ''; status = '全部'; renderQueue(); }
  all('.filter').forEach(input => input.oninput = () => { filter = input.value; renderQueue(); });
  $('#maxActive').onchange=()=>{if($('#maxActive').reportValidity())renderQueue();};
  function previewQueues(target){
    if(emptyDemo.checked&&scenario.value==='sendFailed')resetScenario();
    tasks=emptyDemo.checked?[]:sampleTasks;
    detailTask=null;
    selected.clear();
    previewCompleted();
    document.dispatchEvent(new Event('queue-preview'));
    clearFilters();
    showScreen(target);
  }
  emptyDemo.onchange=()=>{
    const current=$('.screen.active').dataset.screen;
    previewQueues(['uploading','completed'].includes(current)?current:view);
  };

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
    const task=tasks.find(t=>t.resourceId===e.detail);
    if(!task)return;
    filter=task.name;
    status='全部';
    renderQueue();
    showScreen(view,true);
  });
  const url = $('#url');
  const filename = $('.form-grid input', screen('add-task'));
  const link = /^(https?:\/\/|ftps?:\/\/|magnet:\?)\S+/i;
  const optionFields=all('#taskOptions input,#taskOptions textarea');
  optionFields.forEach(field=>field.setAttribute('aria-label',field.previousElementSibling.textContent));
  function countOptions(){
    const count=optionFields.filter(field=>!field.hidden&&field.value!==field.defaultValue).length;
    $('#optionCount').textContent=count?'已修改 '+count+' 项':'使用默认值';
  }
  $('#taskOptions').oninput=countOptions;
  function updateLink() {
    const address = url.value.trim();
    const bt = /^magnet:/i.test(address) || /\.torrent($|\?)/i.test(address);
    filename.value = bt && address.startsWith('magnet:') ? '磁力任务' : address.split('?')[0].split('/').pop();
    all('details .form-grid > *',screen('add-task')).forEach((el,i) => {
      el.hidden = i >= 2 && (i < 6 ? !bt : bt);
    });
    countOptions();
    $('#startTask').disabled = blocked() || !link.test(address);
  }
  url.oninput = updateLink;
  updateLink();
  $('#startTask').onclick = () => {
    if(blocked()||scenario.value==='disk'){scenario.onchange();return;}
    if(!transfers.ready()) return;
    const output=transfers.output();
    let name=output.name;
    if(output.match && output.conflict!=='询问'){
      const exists=n=>tasks.some(t=>t.name===n)||all('tbody .fname',completed).some(cell=>cell.textContent===n);
      if(exists(name)&&output.conflict==='跳过'){transfers.skipped();return;}
      let n=1;
      while(exists(name))name=output.name.replace(/(\.[^.]+)?$/,' ('+(n++)+')$1');
    }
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
    transfers.submit(name,url.value.trim());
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
    const files = tasks.map(t => [t.name,view]);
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

  function showScreen(name, fromNav, device) {
    if(name==='nas-web')selectConsole(device);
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
    if(name==='completed'&&target.classList.contains('no-tasks'))picker.value='empty-completed';
    if(emptyDemo.checked&&target.classList.contains('no-tasks')&&$('.queue',target)){
      picker.value='empty-download';
    }
    if (name === 'download-card' || name === 'download-table') {
      view = name;
      all('#viewModeSeg button',settings).forEach((b,i)=>b.classList.toggle('active',i===Number(view==='download-table')));
    }
    if(name==='task-detail')renderDetail(detailTask||tasks[0]||completedFiles[0]);
    if (name==='add-task' && current!=='add-task') updateLink();
    if(name==='settings' && current!=='settings')selectGroup(groups[0]);
    if (name==='show-code') newCode();

    screens.forEach(function (s) { s.classList.remove("active"); });
    target.classList.add("active");
    transfers?.enter(name,detailTask||tasks[0]||completedFiles[0],detailTab);
    detailTab=0;
    if(name==='airdrop') $('#receiver').dispatchEvent(new Event('change'));
    if(name==='messages')openThread(activeThread);
    catalog.enter(name);
    spaceDemo?.enter(name);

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
  const completedRows=all('tbody tr',completed);
  const completedFiles=completedRows.map(row=>{
    const [file,size,source,date,,folder]=row.cells;
    return {name:file.textContent,size:size.textContent,ai:file.dataset.ai,
      origin:Number(source.dataset.origin),p2p:Number(source.dataset.p2p),
      completedAt:date.textContent,directory:folder.textContent,progress:100,state:'已完成'};
  });
  function folderLabel(path){
    const parts=path.split('/');
    let label=parts.pop();
    while(parts.length&&completedFiles.some(t=>t.directory!==path&&t.directory.endsWith('/'+label))){
      label=parts.pop()+'/'+label;
    }
    return label;
  }
  function showFolder(file){
    const path=file.directory+'/'+file.name;
    promptActions('打开文件夹 · 原型预览',path,[
      ['关闭'],['复制文件路径',()=>{
        const copy=$('footer .primary',box);
        copyText(path,copy,'已复制');
        return false;
      },'primary']
    ]);
  }
  function wireCompleted(row,task){
    const [file,,source,,,folder,actions]=row.cells;
    file.replaceChildren(taskTitle(task));
    if(task.ai){
      file.title='AI · '+task.ai;
      file.classList.add('ai-file');
    }
    const link=sourceButton(task);
    link.textContent=task.origin&&task.p2p?'原站 + P2P':task.origin?'原站':'P2P';
    source.append(link);
    folder.textContent=folderLabel(task.directory);
    folder.title=task.directory;
    const more=button('•••',()=>{
      promptActions('文件操作',task.directory+'/'+task.name,[
        ['关闭'],['查看详情',()=>{detailTask=task;showScreen('task-detail');}],
        ['加入空间',()=>{box.close();spaceDemo.importFile(task.name, task.size, task.directory);}],
        ['发布',()=>{
          box.close();
          document.dispatchEvent(new CustomEvent('publish-file',{detail:{file:task.name,size:task.size,directory:task.directory}}));
        }]
      ]);
    },'btn sm ghost');
    more.setAttribute('aria-label','更多操作 · '+task.name+' · '+task.directory);
    actions.append(button('打开文件夹',()=>showFolder(task)),more);
  }
  completedRows.forEach((row,index)=>wireCompleted(row,completedFiles[index]));
  function completeForSpace(task){
    const index=tasks.indexOf(task);
    if(index<0||blocked()||!task.space)return;
    tasks.splice(index,1);
    selected.delete(task);
    const torrent=/^magnet:/i.test(task.url)||/\.torrent$/i.test(task.name);
    Object.assign(task,{state:'已完成',completedAt:'刚刚',size:'24 MB',progress:100,hold:'',
      origin:torrent?0:24,p2p:torrent?24:0});
    const row=document.createElement('tr');
    for(const value of [task.name,task.size,'',task.completedAt,'—',task.directory,''])row.insertCell().textContent=value;
    row.cells[0].className='fname';
    row.cells[5].className='mono';
    completedFiles.unshift(task);
    completedRows.unshift(row);
    wireCompleted(row,task);
    previewCompleted(emptyDemo.checked?[row,...all('tbody tr',completed)]:completedRows);
    addLibraryFile(task);
    renderQueue();
    spaceDemo.saveCompleted(task);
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
  function previewCompleted(rows=emptyDemo.checked?[]:completedRows){
    const empty=!rows.length;
    $('tbody',completed).replaceChildren(...rows);
    completed.classList.toggle('no-tasks',empty);
    $('#emptyCompleted').hidden=!empty;
    $('.table-wrap',completed).hidden=empty;
    $('input',completed).value='';
    if(!empty)filterCompleted('');
    else if($('.no-results',completed))$('.no-results',completed).hidden=true;
  }
  $('#completedAdd').onclick=()=>{showScreen('add-task');url.focus();};
  $('#completedQueue').onclick=()=>showScreen(view);
  $('input',completed).oninput = e => filterCompleted(e.target.value);
  $('#completedMenu').onclick = () => showScreen('completed-context-menu');
  $('#completedSpace').onclick = () => {
    const row = $('.ctx-row.selected',screen('completed-context-menu'));
    spaceDemo.importFile($('b',row).textContent, row.children[1].textContent, '/Downloads');
  };
  const discovery = screen('discovery');
  const query = $('input',discovery);
  function discover() {
    query.value = searchInput.value;
    searchSites.click();
    showScreen('discovery');
  }
  $('.btn.primary',discovery).onclick = () => filterTable(discovery,query.value);
  query.onkeydown = e => { if (e.key==='Enter') searchSites.click(); };
  $('.btn.ghost',discovery).onclick = () => { query.value=''; searchSites.click(); };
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
        if(r.type==='视频')tr.firstElementChild.append(button('选版本',e=>{e.stopPropagation();showScreen('media-choice');},'btn sm'));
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
  const storage=category('存储','<div class="setting-row">管理存储节点<button class="btn sm" data-go="nas-nodes">存储节点</button></div>');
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
  const naming=category('保存与命名规则','<div id="namingRules" class="dx"></div>');
  naming.id='naming';
  const metadata=category('元数据与刮削','<div id="scraping" class="dx"></div>');
  metadata.id='metadata';
  const sections=[
    ['个性化',original[0],general,floatWin],
    ['下载与传输',original[2],original[4],original[5]],
    ['文件管理',storage,playTab,naming],
    ['媒体库',metadata],
    ['资源发现',original[3],original[1]],
    ['系统集成',notification,aiMcp,features],
    ['应用',advanced,$('#updateSettings'),$('#aboutSettings')]
  ];
  const groups=sections.flatMap(([, ...items])=>items);
  const settingTabs=groups.map(g=>button($('h3',g).textContent.trim(),()=>selectGroup(g,true),''));
  sections.forEach(([title,...items])=>{
    const block=document.createElement('div');
    const label=document.createElement('b');
    label.textContent=title;
    block.append(label,...items.map(g=>settingTabs[groups.indexOf(g)]));
    tabs.append(block);
  });
  pane.append(...groups,noSettings);
  function selectGroup(group,keepSearch=false) {
    if(group)$('#content').scrollTop=0;
    if(!keepSearch){
      searchSettings.value='';
      noSettings.hidden=true;
      all('button',tabs).forEach(b=>b.hidden=false);
    }
    groups.forEach((g,i) => {
      g.hidden = group !== g;
      settingTabs[i].classList.toggle('active',!g.hidden);
      settingTabs[i].setAttribute('aria-pressed',String(!g.hidden));
    });
    if(group&&!settings.hidden&&settings.classList.contains('active')){
      const tab=settingTabs[groups.indexOf(group)];
      const block=tab.parentElement;
      // Keep neighboring entries visible when opening a short settings group.
      const target=block.offsetHeight<=rail.clientHeight-searchSettings.offsetHeight?block:tab;
      target.scrollIntoView({block:'nearest',inline:'nearest'});
    }
  }
  searchSettings.oninput=()=>{
    const hits=groups.filter((g,i)=>{
      const match=matches(g.textContent,searchSettings.value);
      if(g.id==='aboutSettings'&&searchSettings.value.trim()){
        const dependencies=$('.about-dependencies',g);
        dependencies.open=matches(dependencies.textContent,searchSettings.value);
      }
      settingTabs[i].hidden=!match;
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
  function chooseFolder(input,onChosen) {
    const edit=document.createElement('input');
    edit.className='input';
    edit.value=input.value;
    edit.setAttribute('aria-label','保存路径');
    promptActions('选择保存目录','输入原型中的模拟路径，不会访问本机文件。',[['取消'],['使用此目录',()=>{
      if(!edit.value.trim()||onChosen&&edit.value.trim()===input.value){
        edit.setCustomValidity('请选择新的保存目录');edit.reportValidity();return false;
      }
      input.value=edit.value.trim();
      onChosen?.(input.value);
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
      denied:['当前设备没有任务控制权限 · 仅可查看','查看节点',()=>showScreen('nas-nodes')],
      sendFailed:['设备发送失败 · 接收方已离线','查看任务',()=>$('.nav-item[data-screen="uploading"]').click()],
      done:['下载完成 · linuxmint-22-cinnamon.iso','查看文件',()=>{
        if(emptyDemo.checked)previewCompleted(completedRows.filter(row=>row.cells[0].textContent==='linuxmint-22-cinnamon.iso'));
        filterCompleted('linuxmint');showScreen('completed');resetScenario();
      }]
    };
    const active=cases[scenario.value];
    banner.hidden=!active||(scenario.value==='done'&&!$('#notifyDone').classList.contains('on'));
    banner.replaceChildren();
    if(active)banner.append(active[0],button(active[1],active[2]),button('结束预览',resetScenario,'btn sm ghost'));
    $('.app').classList.toggle('unavailable',blocked());
    for(const el of all('#sideRates button,#statusDownload,[data-status="上传"],#capEntry,.limit')) el.disabled=blocked();
    for(const el of all('.upl,.screen[data-screen=recycle]')) el.inert=blocked();
    $('#completedAdd').disabled=blocked();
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
  const platforms=document.createElement('optgroup');
  platforms.label='独立平台原型';
  for(const [name,title] of [['linux-desktop','Linux · 8 种桌面'],['macos-menubar','macOS 菜单栏'],['openwrt','OpenWrt · LuCI'],['fnos','fnOS · NAS'],['companion','Android · 手机伴侣']]){
    platforms.append(new Option(title,name+'.html'));
  }
  picker.append(platforms);
  const emptyOptions=document.createElement('optgroup');
  emptyOptions.label='空状态预览';
  emptyOptions.append(new Option('下载任务 · 空状态','empty-download'),new Option('上传任务 · 空状态','empty-upload'),new Option('已完成 · 空状态','empty-completed'),
    new Option('我的空间 · 首次使用','empty-space'));
  picker.append(emptyOptions);
  picker.onchange=()=>{
    if(platforms.contains(picker.selectedOptions[0])){
      const platform=picker.value;
      picker.value=$('.screen.active').dataset.screen;
      location.assign(platform+'?mode='+root.dataset.mode);
      return;
    }
    if(picker.value==='empty-space'){
      showScreen('my-space');
      spaceDemo.previewFirst();
      picker.value='empty-space';
      return;
    }
    if(!picker.value.startsWith('empty-')){
      if(emptyDemo.checked&&['download-card','download-table','uploading','completed'].includes(picker.value)){
        emptyDemo.checked=false;
        return previewQueues(picker.value);
      }
      return showScreen(picker.value);
    }
    emptyDemo.checked=true;
    previewQueues(picker.value==='empty-upload'?'uploading':picker.value==='empty-completed'?'completed':view);
  };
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
    all('.stats-source-row').forEach((row,i)=>{
      const percent=long?[42,58][i]:[60,40][i];
      $('i',row).style.width=percent+'%';
      $('small',row).textContent=percent+'%';
      $('strong',row).textContent=$('strong',cards[i+1]).textContent;
    });
  });
  function back() { if (connectionOrigin) { closeConnectionDetail(); return; } showScreen(previous.pop() || view, false); }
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
      showScreen(name,true,el.dataset.device);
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
  const proxyButtons=all('#proxyMode button');
  proxyButtons.forEach((b,i)=>{
    b.setAttribute('aria-pressed',String(i===0));
    b.onclick=()=>{
      $('#manualProxy').hidden=i!==2;
      proxyButtons.forEach(x=>x.setAttribute('aria-pressed',String(x===b)));
    };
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
  const rpcKey=$('#rpcKey');
  const rpcAddress=$('#rpcAddress');
  const configDialog=$('#configDialog');
  let template='';
  function renderMcpConfig(){
    const address=rpcAddress.value.trim();
    const valid=/^(?:[a-z0-9.-]+|\[[0-9a-f:]+\]):[1-9]\d{0,4}$/i.test(address)&&URL.canParse('http://'+address);
    rpcAddress.setAttribute('aria-invalid',String(!valid));
    $('#rpcError').hidden=valid;
    $('#copyMcpConfig').disabled=$('#expandConfig').disabled=!valid;
    $('#copyMcpEndpoint').textContent='复制';
    all('[data-mcp-host]').forEach(b=>b.setAttribute('aria-pressed',String(b.dataset.mcpHost===mcpHost)));
    if(!valid){
      $('#mcpEndpoint').value='';
      $('#mcpConfig').textContent='请先修正 RPC 地址。';
      template='';
      return;
    }
    const base='http://'+address;
    $('#mcpEndpoint').value=base+'/mcp';
    const json=mcpHost!=='code';
    template=json?JSON.stringify(JSON.parse(mcpHostConfigs[mcpHost]),null,2):mcpHostConfigs[mcpHost];
    template=template.replace('http://127.0.0.1:6800',()=>json?JSON.stringify(base).slice(1,-1):base);
    const pre=$('#mcpConfig');
    pre.replaceChildren();
    template.split('\n').forEach((line,index)=>{
      if(index)pre.append('\n');
      const row=document.createElement('span');
      row.className='code-line';
      row.dataset.line=index+1;
      if(!json)row.textContent=line;
      else{
        let offset=0;
        for(const token of line.matchAll(/"(?:[^"\\]|\\.)*"/g)){
          row.append(line.slice(offset,token.index));
          const span=document.createElement('span');
          span.textContent=token[0];
          offset=token.index+token[0].length;
          span.className=line[offset]===':'?'json-key':'json-value';
          row.append(span);
        }
        row.append(line.slice(offset));
      }
      pre.append(row);
    });
    $('#copyMcpConfig').textContent='复制模板';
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
    }else if(!template){
      title='RPC 地址无效';tone='err';meta='请填写正确的主机与端口。';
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
    $('#rpcFields').hidden=!mcpDaemon;
    if(!mcpDaemon||!mcpSecret||!template){
      mcpNotice.hidden=false;
      mcpNotice.append(button('前往网络连接',()=>{
        selectGroup($('#connectionSettings'));
        (!mcpDaemon?daemonMode:!template?rpcAddress:rpcKey).focus();
      }));
    }
    $('#mcpTest').disabled=!mcpDaemon||!mcpActive||!template;
    $('#copyMcpEndpoint').disabled=!mcpDaemon||!template;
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
    rpcKey.value=mcpSecret?'prototype-only':'';
    daemonMode.classList.toggle('on',mcpDaemon);
    daemonMode.setAttribute('aria-checked',String(mcpDaemon));
    resetMcpFeedback();renderMcpState();scenario.onchange();
  };
  rpcAddress.oninput=()=>{renderMcpConfig();renderMcpState();resetMcpFeedback();};
  rpcKey.oninput=()=>{
    mcpSecret=!!rpcKey.value.trim();
    resetMcpFeedback();renderMcpState();
    if(mcpActive&&mcpDesired)mcpPreview.value=mcpSecret?'running':'no-secret';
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
  async function copyText(text,btn,success){
    try{await navigator.clipboard.writeText(text);btn.textContent=success;}
    catch{btn.textContent='复制不可用，请手动复制';}
  }
  $('#copyVersions').onclick=()=>{
    const lines=['Falcon 桌面版 '+$('#desktopVersion').textContent,'构建平台 '+$('#buildPlatform').textContent];
    for(const pair of all('.about-versions > div')){
      lines.push($('dt',pair).textContent+' '+$('dd',pair).textContent);
    }
    copyText(lines.join('\n'),$('#copyVersions'),'已复制版本信息');
  };
  $('#autoUpdate').addEventListener('click',()=>{
    $('#updateInterval').disabled=!$('#autoUpdate').classList.contains('on');
  });
  const checkUpdates=$('#checkUpdates');
  const updateChannel=$('#updateChannel');
  const updateStatus=$('#updateStatus');
  $('#updateVersion').textContent=$('#desktopVersion').textContent;
  updateChannel.onchange=()=>{
    $('#channelHint').textContent=updateChannel.selectedIndex===0?'适合日常使用':'提前体验新功能，可能不够稳定';
    updateStatus.textContent='当前渠道尚未检查更新';
  };
  updateChannel.onchange();
  checkUpdates.onclick=()=>{
    checkUpdates.disabled=updateChannel.disabled=true;
    updateStatus.textContent='正在检查更新…';
    setTimeout(()=>{
      checkUpdates.disabled=updateChannel.disabled=false;
      updateStatus.textContent=updateChannel.value+' · 暂无可用更新（模拟结果）';
    },600);
  };
  $('#copyMcpEndpoint').onclick=()=>copyText($('#mcpEndpoint').value,$('#copyMcpEndpoint'),'已复制');
  $('#expandConfig').onclick=()=>{
    $('pre',configDialog).replaceChildren(...Array.from($('#mcpConfig').childNodes,n=>n.cloneNode(true)));
    $('#copyLargeConfig').textContent='复制模板';
    configDialog.showModal();
  };
  $('#closeConfig').onclick=()=>configDialog.close();
  for(const b of all('#copyMcpConfig,#copyLargeConfig'))b.onclick=()=>copyText(template,b,'已复制');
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
  const presets=[
    ['TorrentGalaxy','torrentgalaxy.to',1],['1337x','1337x.to',0.9],
    ['ThePirateBay','apibay.org',1],['EZTV','eztv.re',0.8],['MagnetDL','magnetdl.com',0.85]
  ].map(([name,domain,weight])=>({name,domain,weight,preset:true,enabled:true,format:domain==='apibay.org'?'json':'html'}));
  const siteKey='falcon.ui-next.searchSites';
  const siteScenario=$('#engineScenario');
  const feedback=$('#engineFeedback');
  const searchSites=$('.btn.primary',discovery);
  let sites=[];
  let readFailed=false;
  const domainOf=site=>site.preset?site.domain:new URL(site.url).host;
  function readSites(){
    try{
      const saved=localStorage.getItem(siteKey);
      const list=saved===null?[...presets,...JSON.parse(localStorage.getItem(engineStoreKey)||'[]')]:JSON.parse(saved);
      if(!Array.isArray(list)||list.some(s=>!s.name||!domainOf(s)||typeof s.enabled!=='boolean'||typeof s.format!=='string'))throw Error();
      sites=list;
      readFailed=siteScenario.value==='read';
    }catch{readFailed=true;}
    renderSites();
  }
  function retryRead(){siteScenario.value='';readSites();}
  function saveSites(next){
    try{
      if(siteScenario.value==='write')throw Error();
      localStorage.setItem(siteKey,JSON.stringify(next));
    }catch{
      feedback.textContent='无法写入本地存储，已保留原设置。';
      feedback.append(button('重试',()=>saveSites(next)));
      return false;
    }
    sites=next;
    renderSites();
    feedback.textContent='已自动保存到此浏览器 · 仅用于原型';
    return true;
  }
  function manageSites(){
    showScreen('settings');
    selectGroup($('#engines'));
  }
  function renderSites(){
    const list=readFailed?[]:sites;
    const enabled=list.filter(s=>s.enabled);
    const count=readFailed?'无法读取资源站配置':!list.length?'尚未添加资源站':'已启用 '+enabled.length+' / '+list.length+' 个站点';
    $('#engineCount').textContent=$('.es-text b',engineSummary).textContent=count;
    $('.es-text .tiny',engineSummary).textContent=enabled.map(s=>s.name).join(' · ');
    const grid=$('.engine-grid',engineSection);
    const recovery=$('#engineRecovery');
    const choices=$('#presetChoices');
    const rules=$('#engineRules');
    for(const node of [grid,recovery,choices,rules,customEngines])node.replaceChildren();
    feedback.textContent=readFailed?'读取失败，原配置未改动。':'站点更改自动保存到此浏览器 · 原型不联网';
    if(readFailed)feedback.append(button('重试',retryRead));
    $('#addEngine').disabled=readFailed;
    searchSites.disabled=!enabled.length;
    engineSection.hidden=!enabled.length;
    recovery.hidden=!!enabled.length;
    $('.table-wrap',discovery).hidden=!enabled.length;
    if(enabled.length)filterTable(discovery,query.value);
    else{
      const empty=$('.no-results',discovery);
      if(empty)empty.hidden=true;
      recovery.append(count,button(readFailed?'重试':list.length?'管理并启用':'添加资源站',readFailed?retryRead:manageSites));
    }
    if(readFailed)return;
    for(const preset of presets){
      if(!sites.some(s=>s.preset&&s.domain===preset.domain)){
        choices.append(button('添加 '+preset.name+' · '+preset.domain,()=>saveSites([...sites,{...preset,enabled:false}])));
      }
    }
    sites.forEach((site,index)=>{
      const row=document.createElement('div');
      row.className='setting-row custom-engine-row';
      row.innerHTML='<div class="s-label"><b></b><div class="s-desc"></div></div><div class="s-ctrl"></div>';
      $('b',row).textContent=site.name;
      $('.s-desc',row).textContent=domainOf(site)+(site.preset?' · 预置':'');
      const controls=$('.s-ctrl',row);
      const toggle=button('',()=>{
        if(saveSites(sites.map(s=>s===site?{...s,enabled:!site.enabled}:s))){
          $('.switch',customEngines.children[index]).focus({preventScroll:true});
        }
      },'switch'+(site.enabled?' on':''));
      toggle.setAttribute('role','switch');
      toggle.setAttribute('aria-checked',String(site.enabled));
      toggle.setAttribute('aria-label','启用 '+site.name);
      controls.append(site.enabled?'已启用':'已关闭',toggle);
      if(!site.preset)controls.append(button('编辑',()=>openEngineEditor(index),'btn sm ghost'));
      customEngines.append(row);
      const rule=document.createElement('div');
      rule.className='setting-row';
      rule.append(site.name+' · '+site.format.toUpperCase()+' · 权重 '+site.weight,button('移除',()=>{
        promptActions('移除资源站',site.name+' · '+domainOf(site),[
          ['取消'],['移除',()=>{saveSites(sites.filter(s=>s!==site));},'danger']
        ]);
      },'btn sm ghost'));
      rules.append(rule);
      if(!site.enabled)return;
      const card=button('',()=>{manageSites();toggle.focus();},'engine-card');
      card.innerHTML='<b class="e-name"></b><span class="e-url"></span><span class="muted tiny">管理站点 →</span>';
      $('b',card).textContent=site.name;
      $('.e-url',card).textContent=domainOf(site);
      grid.append(card);
    });
  }
  $('#viewEnginePath').onclick=()=>promptActions('配置位置','config/search_engines.json · 原型仅预览路径，不访问本机文件。',[['关闭']]);
  siteScenario.onchange=readSites;
  function openEngineEditor(index=-1) {
    $('#engineSaveError').hidden=true;
    engineForm.reset(); engineForm.elements.weight.value='1';
    $('#engineDialogTitle').textContent=index<0?'添加自定义引擎':'编辑自定义引擎';
    if(index>=0){const e=sites[index]; for(const key of ['name','url','format','weight','enabled']) engineForm.elements[key].type==='checkbox' ? engineForm.elements[key].checked=e[key] : engineForm.elements[key].value=e[key];}
    engineForm.dataset.editIndex=String(index); engineDialog.showModal();
  }
  $('#addEngine').onclick=()=>openEngineEditor();
  all('[data-close-engine]').forEach(b=>b.onclick=()=>engineDialog.close());
  engineForm.onsubmit=e=>{
    e.preventDefault(); const data=new FormData(engineForm); const url=String(data.get('url')).trim();
    if(!URL.canParse(url)||!/^https?:\/\//i.test(url)||!url.includes('{query}')){engineForm.elements.url.setCustomValidity('请输入含 {query} 的 HTTP 或 HTTPS 地址');engineForm.elements.url.reportValidity();return;}
    engineForm.elements.url.setCustomValidity('');
    const item={name:String(data.get('name')).trim(),url,format:String(data.get('format')),weight:Number(data.get('weight')),enabled:engineForm.elements.enabled.checked};
    if(!item.name){engineForm.elements.name.focus();return;}
    const index=Number(engineForm.dataset.editIndex);
    const next=sites.slice();
    if(index<0)next.push(item);else next[index]=item;
    if(saveSites(next))engineDialog.close();
    else{
      $('#engineSaveError').hidden=false;
      $('#engineSaveError').textContent='保存失败，请检查本地存储后重试。';
    }
  };
  engineForm.elements.url.oninput=()=>engineForm.elements.url.setCustomValidity('');
  readSites();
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


  // Preview states are local to this screen and leave the download queue intact.
  const trayIcon=$('.tray-icon');
  const trayMenu=$('#winTrayMenu');
  const floatMenu=$('#trayFloatOptions');
  const floatEntry=$('.tm-parent',trayMenu);
  const traySummary={
    idle:'空闲 · 暂无下载任务',
    downloading:'2 个任务下载中 · 22.8 MB/s',
    paused:'2 个任务已暂停',
    done:'2 个任务已完成'
  };
  function previewTray(state){
    $('use',trayIcon).setAttribute('href','#win-'+state);
    trayIcon.title='Falcon · '+traySummary[state];
    trayIcon.setAttribute('aria-label',trayIcon.title+'，预览菜单');
    $('.tm-head span',trayMenu).textContent=traySummary[state];
    for(const b of all('[data-tray]'))b.setAttribute('aria-pressed',String(b.dataset.tray===state));
    $('#winPause').disabled=state!=='downloading';
    $('#winResume').disabled=state!=='paused';
  }
  for(const b of all('[data-tray]'))b.onclick=()=>previewTray(b.dataset.tray);
  $('#winPause').onclick=()=>previewTray('paused');
  $('#winResume').onclick=()=>previewTray('downloading');
  previewTray('downloading');
  function showFloatMenu(open){
    floatMenu.hidden=!open;
    floatEntry.setAttribute('aria-expanded',String(open));
  }
  showFloatMenu(true);
  function showTrayMenu(open){
    trayMenu.hidden=!open;
    trayIcon.setAttribute('aria-expanded',String(open));
  }
  trayIcon.onclick=()=>showTrayMenu(trayMenu.hidden);
  trayIcon.oncontextmenu=e=>{e.preventDefault();showTrayMenu(true);};
  floatEntry.onclick=()=>showFloatMenu(floatMenu.hidden);
  const floatModes=all('button',$('.segmented',floatWin));
  const trayModes=all('button',floatMenu);
  function markTrayMode(index){
    trayModes.forEach((b,i)=>{
      b.classList.toggle('checked',i===index);
      b.setAttribute('aria-pressed',String(i===index));
    });
  }
  trayModes.forEach((b,i)=>b.onclick=()=>{
    floatModes[i].click();
    showFloatMenu(false);
    floatEntry.focus();
  });
  floatModes.forEach((b,i)=>b.addEventListener('click',()=>markTrayMode(i)));
  markTrayMode(floatModes.findIndex(b=>b.classList.contains('active')));
  document.addEventListener('keydown',e=>{
    if(e.key!=='Escape'||!screen('tray-windows').classList.contains('active'))return;
    if(!floatMenu.hidden){showFloatMenu(false);floatEntry.focus();}
    else if(!trayMenu.hidden){showTrayMenu(false);trayIcon.focus();}
  });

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
  const addLibraryFile = (function () {
    const page = screen('my-library');
    if (!page) return;
    const cats = $('#libCats', page), search = $('#libSearch', page);
    function categoryFor(name){
      if(/\.(zip|rar|7z|tar(\.(gz|bz2|xz|zst))?|tgz|gz)$/i.test(name))return '压缩包';
      if(/\.(iso|dmg|img|vhdx?)$/i.test(name))return '镜像';
      if(/\.(pdf|txt|docx?)$/i.test(name))return '资料';
      return '其他';
    }
    function libraryRow(file){
      const row=document.createElement('div');
      row.className='row lib-row';
      row.dataset.cat=categoryFor(file.name);
      row.dataset.directory=file.directory;
      row.innerHTML='<span class="ext"></span><div><b></b><div class="muted tiny"></div></div><div class="spacer"></div><button class="btn sm ghost">打开文件夹</button><button class="btn sm ghost lib-star" aria-pressed="false" title="收藏">☆</button>';
      $('.ext',row).textContent=file.name.split('.').pop().toUpperCase();
      $('b',row).append(taskTitle(file));
      $('.muted',row).textContent=[file.size,row.dataset.cat,folderLabel(file.directory),file.ai,file.completedAt+' 完成'].filter(Boolean).join(' · ');
      return row;
    }
    for(const file of completedFiles)$('#libRows').append(libraryRow(file));
    const rows=all('.lib-row',page);
    const empty=document.createElement('p');
    const emptyText=document.createElement('span');
    const toggles = $('#libSourceToggles', page);
    const resetFilters=()=>{
      search.value='';
      all('[data-source]',toggles).forEach(b=>b.classList.add('on'));
      all('button',cats).forEach(x=>x.setAttribute('aria-pressed',String(x===cats.firstChild)));
      apply();
    };
    empty.append(emptyText,button('清除筛选',resetFilters));
    $('#libRows').after(empty);
    cats.replaceChildren();
    for(const label of ['全部',...new Set(rows.map(r=>r.dataset.cat))]){
      const tab=button(label,null,'state');
      tab.dataset.cat=label;
      tab.setAttribute('aria-pressed',String(label==='全部'));
      cats.append(tab);
    }
    function apply(){
      const cat=$('[aria-pressed=true]',cats).dataset.cat;
      const enabled=new Set(all('[data-source].on',toggles).map(b=>b.dataset.source));
      const visible=rows.filter(r=>enabled.has(r.dataset.source||'local'));
      const found=visible.filter(r=>matches($('b',r).textContent,search.value));
      const inCategory=(r,key)=>key==='全部'||r.dataset.cat===key;
      for(const tab of cats.children){
        tab.textContent=tab.dataset.cat+' '+found.filter(r=>inCategory(r,tab.dataset.cat)).length;
      }
      rows.forEach(r=>r.hidden=!found.includes(r)||!inCategory(r,cat));
      empty.hidden=rows.some(r=>!r.hidden);
      emptyText.textContent=enabled.size?'没有匹配的资源 ':'请至少开启一个资源来源 ';
    }
    apply();
    all('[data-source]',toggles).forEach(btn=>btn.addEventListener('click',apply));
    all('button', cats).forEach(b => b.onclick = () => {
      all('button', cats).forEach(x => x.setAttribute('aria-pressed', String(x === b)));
      apply();
    });
    search.oninput = apply;
    function wireLibraryRow(r){
      const file={name:$('b',r).textContent,directory:r.dataset.directory||'/home/Downloads'};
      const folder=$('.ghost:not(.lib-star)',r);
      folder.onclick=()=>showFolder(file);
      folder.before(button('加入空间',()=>spaceDemo.importFile(file.name, $('.muted',r).textContent.split(' · ')[0],file.directory),'btn sm'));
      const play = $('.play-btn', r);
      if (play) play.onclick = () => window.demoToast && window.demoToast('<span class="t-ico ok"><svg viewBox="0 0 24 24" class="ico"><use href="#i-play"/></svg></span><div class="t-main"><b>本地播放</b><small>' + $('b', r).textContent + ' · 调用系统默认播放器（原型演示）</small></div>');
      const star = $('.lib-star', r);
      if (star) star.onclick = () => {
        const on = star.getAttribute('aria-pressed') !== 'true';
        star.setAttribute('aria-pressed', String(on));
        star.textContent = on ? '★' : '☆';
        star.title = on ? '取消收藏' : '收藏';
      };
    }
    rows.forEach(wireLibraryRow);
    return file=>{
      const row=libraryRow(file);
      wireLibraryRow(row);
      rows.unshift(row);
      $('#libRows').prepend(row);
      apply();
    };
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
  previewCompleted();
  spaceDemo=window.setupSpaceDemo({
    overview: $('#mySpace'), photos: $('#spacePhotos'), navigate:showScreen,
    scroll:$('#content')
  });
  window.setupCinema(showScreen,()=>{showScreen('settings');selectGroup(metadata);});
  transfers = window.createTransferDemo({
    tasks:()=>tasks,show:showScreen,back,dest,filename,url,blocked,formatVolume,
    destinations:spaceDemo.destinations,completeForSpace,
    add:task=>tasks.unshift({size:'待获取',speed:0,progress:0,state:'下载中',...task}),
    locate:receipt=>{
      const task=tasks.find(t=>t.receipt===receipt);
      if(task){detailTask=task;detailTab=3;showScreen('task-detail');}
    },
    refresh:renderQueue, list:(plan='')=>{
      clearFilters(); planFilter=plan;
      all('.dx-filter').forEach(el=>el.value=plan);
      renderQueue();showScreen(view);
    },
    rules:()=>{showScreen('settings'); selectGroup(naming);}
  });
  var initialScreen = params.get("screen");
  showScreen(initialScreen==='seeding'?'uploading':initialScreen || view,true,params.get('device'));
  const initialGroup=groups.find(g=>g.id&&g.id===params.get('anchor'));
  if(initialGroup)selectGroup(initialGroup);
  scenario.onchange();
})();
