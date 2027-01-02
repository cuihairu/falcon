// Offline fnOS proposal for apps/daemon/src/rpc/web_console_assets.cpp.
// All task, directory and pairing data lives only in this document.
(() => {
  const $ = s => document.querySelector(s);
  const params = new URLSearchParams(location.search);
  const scene = $('#scene');
  const labels = {active:'下载中', waiting:'等待中', paused:'已暂停', complete:'已完成', error:'失败'};
  const pages = ['tasks','records','files','my-space','pair','deploy'];
  const samples = [
    {name:'ubuntu-24.04.3-desktop-amd64.iso', dir:'/downloads/系统镜像', size:'5.7 GB', pct:64, speed:12.6, state:'active'},
    {name:'山野四季 · 春日篇.mp4', dir:'/downloads/视频', size:'2.4 GB', pct:38, speed:5.8, state:'active'},
    {name:'Blender-4.3-windows-x64.zip', dir:'/downloads/软件', size:'340 MB', pct:82, speed:3.2, state:'active'},
    {name:'debian-13-amd64-netinst.iso', dir:'/downloads/系统镜像', size:'754 MB', pct:0, speed:1.6, state:'waiting'},
    {name:'家庭相册备份.zip', dir:'/downloads', size:'1.8 GB', pct:49, speed:2.4, state:'paused'},
    {name:'Fedora-Workstation-Live.iso', dir:'/downloads/系统镜像', size:'2.7 GB', pct:100, state:'complete'},
    {name:'旅行素材包.zip', dir:'/downloads/视频', size:'1.2 GB', pct:100, state:'complete'},
    {name:'Falcon_User_Guide.pdf', dir:'/downloads', size:'18 MB', pct:16, state:'error', error:'连接超时'}
  ];
  const roots = {
    local: {
      '/downloads':[['系统镜像'],['视频'],['软件'],['新建文件夹'],['使用说明.pdf','1.4 MB']],
      '/downloads/系统镜像':[['Fedora-Workstation-Live.iso','2.7 GB']],
      '/downloads/视频':[['旅行素材包.zip','1.2 GB']],
      '/downloads/软件':[], '/downloads/新建文件夹':[]
    },
    shared: {'家庭共享':[['归档'],['备份清单.pdf','230 KB']],'家庭共享/归档':[['家庭影像.mp4','842 MB']]}
  };
  const devices = [{name:'书房电脑', id:'falcon-pc-01', date:'2026-12-24'}, {name:'客厅笔记本', id:'falcon-laptop-02', date:'2026-12-16'}];
  const sampleJobs = () => samples.map((j,i) => ({...j, gid:String(i+1).padStart(16,'0')}));
  let jobs = sampleJobs(), page, connected, filter, folder, highlight;
  let expires = 0, sequence = 0, lastId = samples.length;
  const terminal = j => ['complete','error'].includes(j.state);
  const inside = dir => dir === '/downloads' || dir.startsWith('/downloads/');
  const total = () => jobs.filter(j => !terminal(j)).length;
  function node(tag,text,cls='') {
    const el = document.createElement(tag);
    el.className = cls;
    el.textContent = text;
    return el;
  }
  function action(label,fn,cls='') {
    const el = node('button',label,cls);
    el.onclick = fn;
    return el;
  }
  function icon(id) {
    const svg = document.createElementNS('http://www.w3.org/2000/svg','svg');
    const use = document.createElementNS(svg.namespaceURI,'use');
    use.setAttribute('href','#'+id);
    svg.setAttribute('aria-hidden','true');
    svg.append(use);
    return svg;
  }
  function extension(name) {
    const kind = name.includes('.') ? name.split('.').pop().slice(0,4).toUpperCase() : 'FILE';
    const el = node('span',kind,'ext');
    el.dataset.kind = kind;
    return el;
  }
  function confirm(title,description,yes) {
    const d = $('#confirm');
    $('#confirm h2').textContent = title;
    $('#confirm p').textContent = description;
    d.returnValue = '';
    d.onclose = () => {if (d.returnValue === 'yes') yes();};
    d.showModal();
  }
  function navigate(dest) {
    if (!connected && dest !== 'deploy') dest = 'auth';
    page = dest;
    $('.layout').hidden = page === 'auth';
    $('.auth').hidden = page !== 'auth';
    $('nav').hidden = !connected;
    $('#disconnect').hidden = !connected;
    $('.window').classList.toggle('online',connected);
    $('#status').textContent = connected ? '已连接' : scene.value === 'offline' ? '已断线' : '未连接';
    for (const b of document.querySelectorAll('[data-page]')) b.setAttribute('aria-pressed',b.dataset.page === page);
    for (const section of document.querySelectorAll('.content > section')) {
      section.hidden = section.id === 'transfer' ? !['tasks','records'].includes(page) : section.id !== page;
    }
    if (page === 'tasks' || page === 'records') {
      filter = 'all';
      $('#query').value = '';
      renderJobs();
    }
    if (page === 'files') renderFiles();
    if (page === 'pair') renderDevices();
    if (page === 'deploy') {
      $('#back').textContent = connected ? '返回任务' : '返回连接';
      $('#finish').textContent = connected ? '查看下载任务' : '已完成部署，前往连接';
    }
    if (page === 'auth') {
      const offline = scene.value === 'offline';
      $('#login').hidden = offline;
      $('#retry').hidden = !offline;
      $('#authTitle').textContent = offline ? '与飞牛 NAS 的连接已中断' : '连接书房 · 飞牛 NAS';
      $('#message').textContent = offline ? '请检查局域网连接和 Docker 容器状态，再重新连接。' : '192.168.1.20:6800 · Falcon 下载服务';
      $('#error').textContent = '';
      $('#token').value = '';
    }
  }
  function connect() {
    connected = true;
    scene.value = total() ? 'connected' : 'empty';
    navigate('tasks');
  }
  function changeScene() {
    const value = scene.value;
    connected = ['connected','empty'].includes(value);
    expires = 0;
    $('#pairNote').textContent = '';
    if (connected) jobs = value === 'empty' ? [] : sampleJobs();
    $('#source').value = 'local';
    folder = '/downloads';
    highlight = '';
    navigate(value === 'deploy' ? 'deploy' : 'tasks');
  }
  for (const b of document.querySelectorAll('[data-page]')) b.onclick = () => navigate(b.dataset.page);
  // A custody-only NAS cannot list the private library or decrypt a photo.
  let receiving = true;
  let badCopy = false;
  let repairPending = false;
  function showCustody(message = '') {
    const usage = $('#vaultUsage');
    usage.max = Number($('#vaultQuota').value);
    const full = usage.value >= usage.max;
    $('#vaultLimit').textContent = usage.max + ' GB';
    $('#vaultStatus').textContent = !receiving ? '已暂停接收' : full ? '配额已满' : '允许接收';
    $('#vaultStatus').classList.toggle('attention',full || !receiving);
    $('#vaultPause').textContent = receiving ? '暂停接收' : '恢复接收';
    $('#vaultDiskNote').textContent = {
      ok:'阵列内的多块硬盘计作一个存储位置。',
      degraded:'冗余能力降低。请检查硬盘并在其他设备复核副本。',
      unknown:'无法确认底层介质，保持一个存储位置。'
    }[$('#vaultDisk').value];
    $('#vaultObjects').textContent = badCopy ? '979 / 980 项已核验 · 1 项已隔离' : '980 / 980 项已核验 · 清单已保存';
    $('#vaultRepair').hidden = !badCopy;
    $('#vaultRepair').disabled = !receiving || full;
    $('#vaultRepair').textContent = repairPending ? '模拟收到替代副本' : '请求修复';
    $('#vaultNotice').textContent = message || (full ? '可提高接收上限。不会自动清除旧版本。' :
      repairPending ? '等待其他位置返回完整副本，核验前不计入可用数量。' : '');
  }
  $('#vaultQuota').onchange = $('#vaultDisk').onchange = () => showCustody();
  $('#vaultPause').onclick = () => {
    receiving = !receiving;
    showCustody(receiving ? '' : '已保留现有副本，已获授权的设备仍可取回。');
  };
  $('#vaultVerify').onclick = () => {
    if ($('#vaultFault').checked) badCopy = true;
    showCustody(badCopy ? '检测到损坏，须从另一位置补齐后重新校验。' : '密文和加密清单校验通过。');
  };
  $('#vaultRepair').onclick = () => {
    if (!repairPending) {
      repairPending = true;
      showCustody();
    } else {
      repairPending = badCopy = $('#vaultFault').checked = false;
      showCustody('演示修复完成。新副本已落盘并通过校验，未增加重复副本。');
    }
  };
  showCustody();
  $('#disconnect').onclick = () => { scene.value = 'login'; changeScene(); };
  $('#help').onclick = () => navigate('deploy');
  $('#back').onclick = $('#finish').onclick = () => {
    if (!connected && scene.value === 'deploy') scene.value = 'login';
    navigate('tasks');
  };
  $('#login').onsubmit = e => {
    e.preventDefault();
    const correct = $('#token').value === 'falcon';
    $('#token').value = '';
    if (correct) connect();
    else {
      $('#error').textContent = '口令不匹配，请使用演示口令 falcon。';
      $('#token').focus();
    }
  };
  $('#retry').onclick = connect;
  function showDetails(job) {
    const [amount,unit] = job.size.split(' ');
    const done = unit ? Number((Number(amount)*job.pct/100).toFixed(2))+' '+unit : '0 B';
    const fields = [
      ['文件名',job.name],['执行设备','书房 · 飞牛 NAS'],['任务编号',job.gid],['保存目录',job.dir],
      ['任务状态',labels[job.state]],['下载进度',done+' / '+job.size+'（'+job.pct+'%）']
    ];
    if (job.error) fields.push(['失败原因',job.error]);
    $('#detail dl').replaceChildren(...fields.flatMap(([label,value]) => [node('dt',label),node('dd',value)]));
    $('#detail').showModal();
  }
  function taskRow(job) {
    const row = node('div','','grid');
    row.dataset.state = job.state;
    const file = node('div','','file flex');
    const details = node('div','');
    const path = inside(job.dir) ? action(job.dir,() => browse(job.dir,job.state === 'complete' ? job.name : ''),'path') :
      node('div',job.dir,'path');
    const title = action('',() => showDetails(job),'filename');
    title.append(node('strong',job.name));
    title.title = '查看任务详情';
    details.append(title,path);
    if(job.received)details.append(node('small','书房 NAS 已接收 · #'+Number(job.gid),'muted'));
    file.append(extension(job.name),details);
    const meter = node('div','','meter');
    const stats = node('small',job.size,'flex');
    stats.append(node('span',job.pct+'%','push'));
    const progress = document.createElement('progress');
    progress.max = 100;
    progress.value = job.pct;
    progress.setAttribute('aria-label',job.name);
    meter.append(stats,progress);
    const state = node('div',labels[job.state],'state');
    if (job.state === 'active') state.append(node('small',job.speed ? job.speed+' MB/s' : '连接中'));
    if (job.error) state.append(node('small',job.error));
    const ops = node('div','','ops flex');
    if (!terminal(job)) {
      const setState = next => {job.state = next; renderJobs();};
      if (job.state !== 'paused') ops.append(action('暂停',() => setState('paused'),'action'));
      if (job.state !== 'active') ops.append(action('继续',() => setState('active'),'action'));
    } else if (job.state === 'complete' && inside(job.dir)) {
      ops.append(action('定位',() => browse(job.dir,job.name),'action'));
    }
    const remove = action('',() => {
      const title = terminal(job) ? '移除历史记录？' : '取消下载并移除记录？';
      confirm(title,'「'+job.name+'」将从列表中移除。此操作不会删除 NAS 中已有的文件。',() => {
        jobs = jobs.filter(other => other !== job);
        if (!total()) scene.value = 'empty';
        renderJobs();
      });
    },'remove');
    remove.append(icon('trash'));
    remove.title = terminal(job) ? '移除记录' : '取消并移除';
    remove.setAttribute('aria-label',remove.title+' '+job.name);
    ops.append(remove);
    row.append(file,meter,state,ops);
    return row;
  }
  function renderJobs() {
    const history = page === 'records';
    const list = jobs.filter(j => terminal(j) === history);
    $('#total').textContent = total();
    $('#taskTitle').textContent = history ? '历史记录' : '下载任务';
    $('#rate').hidden = history || !list.length;
    $('#rate').textContent = '↓ '+Number(list.reduce((n,j) => n+(j.state === 'active' ? j.speed : 0),0).toFixed(1))+' MB/s';
    const keys = history ? ['all','complete','error'] : ['all','active','waiting','paused'];
    $('#filters').replaceChildren(...keys.map(key => {
      const count = key === 'all' ? list.length : list.filter(j => j.state === key).length;
      const b = action((labels[key] || '全部')+' '+count,() => {filter = key; renderJobs();});
      b.dataset.filter = key;
      b.setAttribute('aria-pressed',filter === key);
      return b;
    }));
    const q = $('#query').value.toLowerCase().trim();
    const visible = list.filter(j => (filter === 'all' || filter === j.state) && j.name.toLowerCase().includes(q));
    $('#items').replaceChildren(...visible.map(taskRow));
    $('#transfer .tools').hidden = !list.length;
    $('#headings').hidden = !visible.length;
    $('#blank').hidden = !!visible.length;
    if (visible.length) return;
    const [title,detail,button,fn] = list.length ?
      ['没有匹配的任务','请尝试其他文件名或任务状态。','清除筛选',() => navigate(page)] : history ?
      ['暂无历史记录','任务完成或失败后会显示在这里。','查看下载任务',() => navigate('tasks')] :
      ['暂无下载任务','新建任务后，飞牛 NAS 会在后台下载文件。','新建下载',() => openAdd()];
    $('#blank h2').textContent = title;
    $('#blank p').textContent = detail;
    $('#blank button').textContent = button;
    $('#blank button').onclick = fn;
  }
  $('#query').oninput = renderJobs;
  function openAdd(dir='/downloads') {
    $('#dir').value = dir;
    $('#create').showModal();
  }
  $('#newTask').onclick = () => openAdd();
  $('#cancel').onclick = () => $('#create').close();
  for (const el of [$('#dir'),$('#url')]) el.oninput = () => el.setCustomValidity('');
  $('#add').onsubmit = e => {
    e.preventDefault();
    const url = $('#url').value.trim();
    const dir = $('#dir').value.trim().replace(/\/+/g,'/').replace(/\/$/,'') || '/';
    if (!/^(?:[a-z][\w+.-]*:\/\/|magnet:)\S+$/i.test(url)) $('#url').setCustomValidity('请填写完整的下载链接。');
    if (dir.split('/').some(p => p === '.' || p === '..')) $('#dir').setCustomValidity('请填写绝对目录，不使用 . 或 ..');
    if (!e.target.reportValidity()) return;
    const name = /^magnet:/i.test(url) ? '磁力链接任务' : url.replace(/^[^:]+:\/\/[^/?#]*/,'').split(/[?#]/)[0].split('/').pop();
    jobs.unshift({gid:String(++lastId).padStart(16,'0'), name:name || '新下载任务',
      dir, received:true, size:'等待元数据', pct:0, speed:0, state:'waiting'});
    if (inside(dir)) {
      let path = '/downloads';
      for (const part of dir.split('/').slice(2)) {
        const next = path+'/'+part;
        if (!Object.hasOwn(roots.local,next)) {
          roots.local[path].push([part]);
          roots.local[next] = [];
        }
        path = next;
      }
    }
    scene.value = 'connected';
    $('#create').close();
    e.target.reset();
    navigate('tasks');
  };
  function browse(dir,name='') {
    $('#source').value = 'local';
    folder = dir;
    highlight = name;
    navigate('files');
  }
  function goTo(dir) {
    folder = dir;
    highlight = '';
    renderFiles();
  }
  function renderFiles() {
    const local = $('#source').value === 'local';
    const entries = roots[$('#source').value][folder];
    const parts = folder.split('/').filter(Boolean);
    $('#up').disabled = parts.length === 1;
    $('#useDir').hidden = !local;
    $('#crumbs').replaceChildren();
    parts.forEach((part,i) => {
      const dir = (local ? '/' : '')+parts.slice(0,i+1).join('/');
      if (i) $('#crumbs').append(' / ');
      $('#crumbs').append(action(i ? part : dir,() => goTo(dir)));
    });
    $('#entries').replaceChildren(...entries.map(([name,size]) => {
      const el = node('div','','entry flex');
      if (size) el.append(extension(name),node('strong',name),node('small',size,'push'));
      else el.append(icon('folder'),action(name,() => goTo(folder+'/'+name),'openDir'),node('small','文件夹','push'));
      el.classList.toggle('highlight',name === highlight);
      return el;
    }));
    $('#fileNote').textContent = !entries.length ? '此目录为空。' : local ? '下载目录映射到 NAS 项目中的 ./downloads。' : '已配置的外部存储，仅供浏览。';
  }
  $('#source').onchange = () => goTo($('#source').value === 'local' ? '/downloads' : '家庭共享');
  $('#up').onclick = () => goTo(folder.slice(0,folder.lastIndexOf('/')));
  $('#refresh').onclick = () => {renderFiles(); $('#fileNote').textContent += ' 已刷新。';};
  $('#useDir').onclick = () => openAdd(folder);
  function renderDevices() {
    $('#pairedCount').textContent = '已配对设备（'+devices.length+'）';
    $('#devicesList').replaceChildren(...devices.map(d => {
      const el = node('div','','entry flex');
      const info = node('div','');
      info.append(node('strong',d.name),node('small',d.id+' · 配对于 '+d.date));
      el.append(icon('devices'),info,action('移除',() => {
        confirm('移除配对设备？','「'+d.name+'」需要重新配对才能恢复关联。',() => {
          devices.splice(devices.indexOf(d),1);
          renderDevices();
        });
      },'action push'));
      return el;
    }));
    if (!devices.length) $('#devicesList').append(node('p','暂无配对设备。','note'));
    tick();
  }
  function tick() {
    if (expires && expires <= Date.now()) {
      expires = 0;
      $('#pairNote').textContent = '配对码已过期，请重新发起配对。';
    }
    $('#session').hidden = !expires;
    $('#startPair').hidden = !!expires;
    if (expires) $('#remaining').textContent = '等待对端确认 · 剩余 '+Math.ceil((expires-Date.now())/1000)+' 秒';
  }
  $('#startPair').onclick = () => {
    $('#code').textContent = String(120000+Math.floor(Math.random()*870000));
    expires = Date.now()+120000;
    $('#pairNote').textContent = '';
    tick();
  };
  $('#cancelPair').onclick = () => { expires = 0; tick(); };
  $('#approve').onclick = () => {
    tick();
    if (!expires) return;
    expires = 0;
    sequence++;
    devices.unshift({name:'移动设备 '+sequence,id:'demo-'+sequence,date:'今天'});
    $('#pairNote').textContent = '对端已确认，配对成功。';
    renderDevices();
  };
  setInterval(() => {if (expires && page === 'pair') tick();},1000);
  function theme(mode) {
    document.documentElement.dataset.mode = mode === 'dark' ? 'dark' : 'light';
    $('#mode').textContent = mode === 'dark' ? '切换浅色' : '切换深色';
  }
  $('#mode').onclick = () => theme(document.documentElement.dataset.mode === 'dark' ? 'light' : 'dark');
  if (window.parent !== window) {
    document.body.classList.add('embedded');
    window.addEventListener('message',e => {
      if (e.source === window.parent && e.data?.falconMode) theme(e.data.falconMode);
    });
  }
  theme(params.get('mode'));
  scene.onchange = changeScene;
  scene.value = params.get('scenario') || 'connected';
  if (!scene.value) scene.value = 'connected';
  changeScene();
  if (pages.includes(params.get('page'))) navigate(params.get('page'));
})();
