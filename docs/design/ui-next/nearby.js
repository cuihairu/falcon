// Local prototype data shared by the directory and the transfer picker.
function setupNearby(showScreen) {
  const $ = id => document.getElementById(id);
  const devices = [
    {name:'我的 MacBook', os:'macOS', icon:'laptop', channel:'Falcon', paired:true, send:true},
    {name:'飞牛 NAS · 书房', os:'fnOS', icon:'server', channel:'Falcon', paired:true, browse:true},
    {name:'客厅 iPhone', os:'iOS', icon:'phone', channel:'Falcon', send:true},
    {name:'小米平板', os:'Android', icon:'tablet', channel:'LocalSend', send:true},
    {name:'iPhone 15 Pro', os:'iOS', icon:'phone', channel:'LocalSend', send:true},
    {name:'小米 14', os:'Android · 澎湃OS', icon:'phone', channel:'小米互传', send:true, experimental:true},
    {name:'家庭存储', os:'WebDAV', icon:'server', channel:'网络存储', endpoint:'https://192.168.1.32:5006'}
  ];
  const paths = {
    laptop:'M4 16V5h16v11M2 18h20l-2 2H4z',
    phone:'M7 2h10q1 0 1 2v16q0 2-1 2H7q-1 0-1-2V4q0-2 1-2ZM10 19h4',
    tablet:'M5 3h14q2 0 2 2v14q0 2-2 2H5q-2 0-2-2V5q0-2 2-2ZM10 18h4',
    server:'M3 4h18v7H3zM3 14h18v6H3zM6 7.5h2M6 17h2'
  };
  const icon = d => `<svg class="ico" viewBox="0 0 24 24" aria-hidden="true"><path d="${paths[d.icon]}"/></svg>`;
  const state = {scan:true, visible:false};
  let filter='全部', timer, updated='自动发现中';
  const receiver=$('receiver'), dialog=$('lanDialog');
  function choose(d) {
    receiver.value=d.name;
    showScreen('airdrop');
    $('transferFile').focus();
  }
  function selection() {
    for (const b of $('lanPicker').querySelectorAll('button'))
      b.setAttribute('aria-pressed',String(b.dataset.name===receiver.value));
    $('transferStatus').textContent=receiver.value
      ? '接收方 · '+receiver.value+'　仅预览，文件不会离开本机。' : '请选择接收方';
    $('prepare').disabled=!receiver.value;
  }
  receiver.addEventListener('change',selection);
  function recipients() {
    const old=receiver.value;
    const targets=state.scan ? devices.filter(d=>d.send) : [];
    $('lanRecipients').replaceChildren();
    $('lanPicker').replaceChildren();
    for (const d of targets) {
      if (![...receiver.options].some(o=>o.value===d.name))
        $('lanRecipients').append(new Option(d.name,d.name));
      const b=document.createElement('button');
      b.className='btn lan-target';
      b.dataset.name=d.name;
      b.innerHTML=icon(d)+d.name+' · '+d.channel;
      b.onclick=()=>choose(d);
      $('lanPicker').append(b);
    }
    if (!state.scan) $('lanPicker').textContent='自动发现已关闭，可在附近设备页开启。';
    receiver.value=old;
    selection();
  }
  function pair(d) {
    dialog.innerHTML=`<h2 id="lanTitle">与${d.name}配对</h2>
      <p>请确认两台设备上的数字一致。</p><strong>483 216</strong>
      <p>模拟配对，仅本次预览有效。文件浏览和远程控制仍需单独授权。</p>
      <footer class="row"><button class="btn">取消</button><button class="btn primary">一致，确认配对</button></footer>`;
    dialog.querySelector('button').onclick=()=>dialog.close();
    dialog.querySelector('.primary').onclick=()=>{ d.paired=true; dialog.close(); render(); };
    dialog.showModal();
  }
  function row(d) {
    const el=document.createElement('div');
    el.className='row wrap lan-device';
    el.innerHTML=`<span class="lan-icon">${icon(d)}</span><div><strong>${d.name}</strong>
      <small>${d.os} · ${d.channel}${d.channel==='LocalSend'?' · 仅临时传送':''}${d.experimental?' · 实验性插件':''}</small></div><div class="spacer"></div>`;
    function action(text,fn,style='') {
      const b=document.createElement('button');
      b.className='btn sm '+style;
      b.textContent=text;
      b.onclick=fn;
      el.append(b);
    }
    if (d.send) {
      if (d.channel==='Falcon' && !d.paired) action('配对',()=>pair(d),'ghost');
      action(d.paired?'发送文件':'请求发送',()=>choose(d));
    }
    if (d.browse) action('浏览文件',()=>showScreen('cloud'));
    if (d.endpoint) action('添加存储',()=>{
      showScreen('add-node');
      const page=document.querySelector('.screen[data-screen="add-node"]');
      page.querySelector('.segmented button').click();
      page.querySelector('.form-grid input').value=d.endpoint;
    });
    return el;
  }
  function render() {
    for (const b of document.querySelectorAll('[data-lan]')) {
      const on=state[b.dataset.lan];
      b.classList.toggle('on',on);
      b.setAttribute('aria-checked',String(on));
    }
    $('lanStatus').textContent='家庭网络 · '+(state.scan?updated:'发现已关闭')+' · '+(state.visible?'本机可见':'本机已隐藏');
    $('lanRefresh').disabled=!state.scan || !!timer;
    const results=$('lanResults'), filters=$('lanFilters');
    results.replaceChildren();
    filters.replaceChildren();
    filters.hidden=!state.scan;
    if (!state.scan) {
      results.innerHTML='<div class="section-card lan-empty"><h3>自动发现已关闭</h3><p>开启后可以查找同一网络中的设备，本机可见性由你单独控制。</p><button class="btn primary">开启发现</button></div>';
      results.querySelector('button').onclick=()=>toggle('scan');
      return;
    }
    const matching = key => devices.filter(d=>key==='全部'||d.channel===key);
    for (const key of ['全部','Falcon','LocalSend','小米互传','网络存储']) {
      const b=document.createElement('button');
      b.className='btn sm ghost';
      b.textContent=key+' '+matching(key).length;
      b.setAttribute('aria-pressed',String(filter===key));
      b.onclick=()=>{filter=key;render();filters.querySelector('[aria-pressed=true]').focus();};
      filters.append(b);
    }
    for (const group of ['已配对','新发现','网络存储']) {
      const list=matching(filter).filter(d=>(d.paired?'已配对':d.endpoint?'网络存储':'新发现')===group);
      if (!list.length) continue;
      const section=document.createElement('div');
      section.className='section-card lan-group';
      section.innerHTML='<h3>'+group+' · '+list.length+'</h3>';
      section.append(...list.map(row));
      results.append(section);
    }
  }
  function toggle(key) {
    state[key]=!state[key];
    if (key==='scan') {
      clearTimeout(timer);
      timer=null;
      updated='自动发现中';
      filter='全部';
      recipients();
    }
    render();
  }
  for (const b of document.querySelectorAll('[data-lan]')) b.onclick=()=>toggle(b.dataset.lan);
  $('lanRefresh').onclick=()=>{
    updated='正在查找设备…';
    timer=setTimeout(()=>{
      timer=null;
      updated='已刷新 '+new Date().toLocaleTimeString('zh-CN',{hour12:false});
      render();
    },700);
    render();
  };
  recipients();
  render();
}
