// Offline LuCI prototype. The fixtures mirror the fields in controller/falcon.lua.
(() => {
  const $ = selector => document.querySelector(selector);
  const params = new URLSearchParams(location.search);
  const form = $('#settings'), fields = form.elements;
  const scenario = $('#scenario');
  const defaults = {
    enabled:false, download_dir:'/mnt/downloads', task_db_path:'/etc/falcon/tasks.db', log_file:'',
    max_concurrent:'5', speed_limit:'0', rpc_listen_host:'127.0.0.1', rpc_port:'6800',
    rpc_secret:false, allow_origin_all:false, mcp_enabled:false
  };
  const states = {active:'下载中', waiting:'等待中', paused:'已暂停'};
  let applied, saved, jobs, stopped, lines, filter, page;
  const online = () => applied.enabled && scenario.value !== 'error';
  const now = () => new Date().toLocaleTimeString('zh-CN',{hour12:false});
  const appendLog = message => {
    if (!applied.log_file) lines.push(now()+'  falcon  '+message);
  };
  function selectPage(next) {
    page = next;
    for (const b of document.querySelectorAll('[data-page]')) {
      const selected = b.dataset.page === page;
      b.setAttribute('aria-pressed',selected);
      $('#screen-'+b.dataset.page).hidden = !selected;
    }
    renderStatus();
  }
  function resetScenario() {
    applied = {...defaults, enabled:scenario.value !== 'stopped'};
    saved = {...applied};
    jobs = scenario.value === 'empty' ? [] : [
      {name:'ubuntu-24.04.3-desktop-amd64.iso', size:'5.7 GB', pct:57, down:10.7, up:0, state:'active'},
      {name:'openwrt-x86-64-generic.img.gz', size:'128 MB', pct:82, down:3.9, up:0, state:'active'},
      {name:'debian-13-amd64-netinst.iso', size:'754 MB', pct:0, down:0, up:0, state:'waiting'},
      {name:'source-archive.zip', size:'460 MB', pct:36, down:0, up:0, state:'paused'}
    ];
    stopped = jobs.length ? 18 : 0;
    lines = applied.enabled ? [
      '13:40:02  falcon  启动服务',
      '13:40:02  falcon  已打开任务数据库',
      '13:40:03  falcon  RPC 服务已启动',
      '13:40:03  falcon  已恢复 '+jobs.length+' 个任务'
    ] : ['13:40:02  falcon  服务已停止'];
    if (scenario.value === 'error') appendLog('读取任务状态失败，RPC 请求超时');
    $('#logSearch').value = '';
    loadSaved();
    clearFilter();
    renderStatus();
  }
  function confirmAction(title, description, label, proceed) {
    const d = $('#confirm');
    $('#confirm h2').textContent = title;
    $('#confirm p').textContent = description;
    $('#confirm [value=yes]').textContent = label;
    d.returnValue = '';
    d.onclose = () => { if (d.returnValue === 'yes') proceed(); };
    d.showModal();
  }
  function row(job) {
    const el = document.createElement('div');
    el.className = 'grid';
    el.innerHTML = '<div class="file"><span class="ext"></span><strong></strong></div>'+
      '<div><small class="flex"><span></span><span class="push"></span></small><progress max="100"></progress></div>'+
      '<div class="rates"><span></span><small></small></div><span class="state"></span>'+
      '<div class="ops flex"><button class="action"></button><button class="remove">移除</button></div>';
    const find = s => el.querySelector(s);
    const active = job.state === 'active', paused = job.state === 'paused';
    find('.ext').textContent = job.name.includes('.') ? job.name.split('.').pop().slice(0,4).toUpperCase() : 'FILE';
    find('strong').textContent = job.name;
    find('small span').textContent = job.size;
    find('.push').textContent = job.pct+'%';
    const meter = find('progress');
    meter.value = job.pct;
    meter.setAttribute('aria-label',job.name);
    meter.style.setProperty('--bar',paused?'var(--muted)':'var(--accent)');
    find('.rates span').textContent = active ? '↓ '+job.down+' MB/s' : '—';
    find('.rates small').textContent = active ? '↑ '+job.up+' KB/s' : '';
    find('.state').textContent = states[job.state];
    find('.state').classList.add(job.state);
    const toggle = find('.action');
    toggle.textContent = paused ? '继续' : '暂停';
    toggle.setAttribute('aria-label',toggle.textContent+' '+job.name);
    toggle.onclick = () => {
      job.state = paused ? (job.down ? 'active' : 'waiting') : 'paused';
      appendLog(paused ? '任务已恢复' : '任务已暂停');
      renderStatus();
    };
    find('.remove').setAttribute('aria-label','移除 '+job.name);
    find('.remove').onclick = () => confirmAction('移除任务？','将取消「'+job.name+'」并从队列移除。','确认移除',() => {
      jobs = jobs.filter(other => other !== job);
      stopped++;
      appendLog('已取消任务');
      renderStatus();
    });
    return el;
  }
  function clearFilter() {
    $('#search').value = '';
    filter = 'all';
    renderQueue();
  }
  function renderQueue() {
    const query = $('#search').value.trim().toLowerCase();
    const matches = online() ? jobs.filter(job =>
      (filter === 'all' || job.state === filter) && job.name.toLowerCase().includes(query)) : [];
    for (const b of document.querySelectorAll('[data-filter]')) {
      b.setAttribute('aria-pressed',b.dataset.filter === filter);
      b.disabled = !online();
    }
    $('#search').disabled = !online();
    $('#tasks').replaceChildren(...matches.map(row));
    $('.labels').hidden = !matches.length;
    $('#empty').hidden = !!matches.length;
    if (matches.length) return;
    const empty = !online() ? ['暂时无法读取队列','服务恢复后，这里会显示任务进度。'] :
      jobs.length ? ['没有匹配的任务','请尝试其他文件名或状态。','清除筛选'] :
      ['队列为空','添加下载链接，让路由器在后台完成下载。','新建任务'];
    $('#empty h2').textContent = empty[0];
    $('#empty p').textContent = empty[1];
    $('#empty button').hidden = !online();
    $('#empty button').textContent = empty[2] || '';
    $('#empty button').onclick = jobs.length ? clearFilter : openAdd;
  }
  function renderLogs() {
    const query = $('#logSearch').value.trim().toLowerCase();
    $('#logs').textContent = lines.slice(-25).filter(l => l.toLowerCase().includes(query)).join('\n') || '没有匹配的日志';
    $('#logWarning').hidden = !applied.log_file;
    $('#logWarning').textContent = '新日志写入 '+applied.log_file+'，这里只显示已有的系统日志。';
  }
  function markRefresh() {
    $('#lastRefresh').textContent = '模拟刷新于 '+now();
  }
  function renderStatus() {
    const ok = online();
    $('#service').dataset.status = ok ? 'running' : applied.enabled ? 'error' : 'stopped';
    $('#service').textContent = ok ? '运行中' : applied.enabled ? 'RPC 异常' : '已停用';
    $('#newTask').disabled = !ok;
    $('#notice').hidden = ok;
    $('#notice span').textContent = applied.enabled ? '服务进程在运行，RPC 连接失败。请检查监听地址、端口和密钥。' :
      '服务已停用。在服务设置中启用并应用后，即可管理任务。';
    $('#recover').textContent = applied.enabled ? '重试连接' : '前往设置';
    $('#recover').hidden = !applied.enabled && page === 'settings';
    const active = jobs.filter(j => j.state === 'active');
    const sum = key => active.reduce((n,j) => n+j[key],0);
    const stats = [
      ['#down',Number(sum('down').toFixed(1)),'MB/s'],['#up',sum('up'),'KB/s'],
      ['#counts',active.length+' / '+(jobs.length-active.length)],['#stopped',stopped]
    ];
    for (const [id,value,unit] of stats) {
      $(id).textContent = ok ? value : '—';
      if (ok && unit) {
        const label = document.createElement('small');
        label.textContent = unit;
        $(id).append(label);
      }
    }
    $('#directory').textContent = applied.download_dir;
    renderQueue();
    renderLogs();
    markRefresh();
  }
  function openAdd() {
    $('#targetPath').textContent = applied.download_dir;
    $('#addDialog').showModal();
  }
  $('#newTask').onclick = openAdd;
  $('#cancelAdd').onclick = () => $('#addDialog').close();
  const url = $('#furl'), out = $('#fout');
  for (const el of [url,out]) el.oninput = () => el.setCustomValidity('');
  $('#fadd').onsubmit = e => {
    e.preventDefault();
    const link = url.value.trim(), name = out.value.trim();
    if (!/^(?:[a-z][\w+.-]*:\/\/|magnet:)\S+$/i.test(link)) url.setCustomValidity('请输入完整的下载链接。');
    if (/[/\\]|^\.{1,2}$/.test(name)) out.setCustomValidity('只填写文件名，请勿包含路径。');
    if (!e.target.reportValidity()) return;
    const file = link.replace(/^[^:]+:\/\/[^/?#]*/, '').split(/[?#]/)[0].split('/').pop();
    jobs.unshift({name:name || (/^magnet:/i.test(link) ? '磁力链接任务' : file) || '新任务',
      size:'等待元数据', pct:0, down:0, up:0, state:'waiting'});
    appendLog('任务已加入等待队列');
    $('#addDialog').close();
    e.target.reset();
    clearFilter();
    selectPage('panel');
  };
  function loadSaved() {
    for (const [key,value] of Object.entries(saved)) {
      const el = fields[key];
      if (el.type === 'checkbox') el.checked = value;
      else el.value = key === 'rpc_secret' ? '' : value;
    }
    showChanges();
  }
  // Track only whether a key exists. A blank field clears the key on a new CBI save.
  function draft() {
    const next = {};
    for (const key of Object.keys(saved)) {
      const el = fields[key];
      next[key] = el.type === 'checkbox' ? el.checked : key === 'rpc_secret' ? !!el.value : el.value;
    }
    return next;
  }
  const differs = (a,b) => Object.keys(a).some(k => a[k] !== b[k]);
  const edited = next => next.rpc_secret || differs({...next,rpc_secret:saved.rpc_secret},saved);
  let keyChanged = false;
  function showChanges() {
    const next = draft(), dirty = edited(next), pending = keyChanged || differs(saved,applied);
    $('#pending').hidden = !dirty && !pending;
    $('#changes').textContent = dirty ? '有未保存的更改' : pending ? '已保存，尚未应用' : '配置已同步';
    $('#save').disabled = $('#reset').disabled = !dirty;
    $('#apply').disabled = !dirty && !pending;
    $('#keyHelp').textContent = saved.rpc_secret ? '已设密钥，不回显。再次修改配置并留空保存将清除密钥。' : '留空表示不鉴权，仅建议本机使用。';
    $('#keyWarning').hidden = next.rpc_listen_host === '127.0.0.1' || (dirty ? next.rpc_secret : saved.rpc_secret);
    $('#pathWarning').hidden = ![next.download_dir,next.task_db_path,next.log_file].some(path => /^\/(tmp|var)(\/|$)/.test(path));
  }
  function save(apply) {
    if (!form.reportValidity()) return;
    const next = draft(), dirty = edited(next);
    const clearing = dirty && saved.rpc_secret && !next.rpc_secret;
    function commit() {
      if (dirty) {
        keyChanged ||= next.rpc_secret;
        saved = next;
      }
      if (apply) {
        applied = {...saved};
        keyChanged = false;
        scenario.value = applied.enabled ? (jobs.length ? 'running' : 'empty') : 'stopped';
        appendLog(applied.enabled ? '已应用配置，服务已启动' : '服务已停止');
        renderStatus();
      }
      loadSaved();
    }
    if (!apply && !clearing) return commit();
    const action = !apply || (!applied.enabled && !next.enabled) ? '保存配置' : !next.enabled ? '停止服务' : applied.enabled ? '重启服务' : '启动服务';
    confirmAction('确认'+action+'？',(clearing ? '留空保存会清除已有 RPC 密钥。' : '')+
      (apply ? '应用后将'+action+'。'+(applied.enabled ? '正在进行的传输会中断。' : '') : ''),action,commit);
  }
  form.oninput = showChanges;
  form.onsubmit = e => {e.preventDefault();save(true);};
  $('#save').onclick = () => save(false);
  $('#reset').onclick = loadSaved;
  $('#changePath').onclick = () => {selectPage('settings');fields.download_dir.focus();};
  $('#recover').onclick = () => {
    if (!applied.enabled) { selectPage('settings'); fields.enabled.focus(); return; }
    scenario.value = jobs.length ? 'running' : 'empty';
    appendLog('RPC 连接已恢复');
    renderStatus();
  };
  for (const b of document.querySelectorAll('[data-page]')) b.onclick = () => selectPage(b.dataset.page);
  for (const b of document.querySelectorAll('[data-filter]')) b.onclick = () => { filter = b.dataset.filter; renderQueue(); };
  $('#search').oninput = renderQueue;
  $('#logSearch').oninput = renderLogs;
  $('#refresh').onclick = renderStatus;
  setInterval(() => { if ($('#poll').checked && !document.hidden) markRefresh(); },5000);
  function theme(dark) {
    document.documentElement.dataset.mode = dark ? 'dark' : 'light';
    $('#mode-btn').textContent = dark ? '切换浅色' : '切换深色';
  }
  $('#mode-btn').onclick = () => theme(document.documentElement.dataset.mode !== 'dark');
  theme(params.get('mode') === 'dark');
  if (window.parent !== window) {
    document.body.classList.add('embedded');
    window.addEventListener('message',e => {
      if (e.source === window.parent && ['dark','light'].includes(e.data?.falconMode)) theme(e.data.falconMode === 'dark');
    });
  }
  scenario.onchange = () => { keyChanged = false; resetScenario(); };
  scenario.value = params.get('scenario') || 'running';
  if (!scenario.value) scenario.value = 'running';
  resetScenario();
  selectPage(['settings','logs'].includes(params.get('page')) ? params.get('page') : 'panel');
})();
