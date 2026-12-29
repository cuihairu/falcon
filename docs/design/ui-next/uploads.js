// Interactive sample data for the HTML design review. Rates in KB/s, volumes in MB.
(() => {
  const $ = s => document.querySelector(s);
  const dialog = $('#uploadDialog');
  const sampleResources = [
    {id:'debian', name:'debian-12.8.0-amd64-netinst.iso', type:'BT', rate:1229, cap:2048, peers:6, mb:1095, size:672, time:'3 小时 12 分', goal:2},
    {resourceId:'ubuntu',name:'ubuntu-24.04.3-desktop-amd64.iso', type:'P2SP', rate:768, cap:1024, peers:4, mb:436, time:'28 分', partial:true},
    {resourceId:'fedora',name:'fedora-workstation-live.x86_64.iso', type:'BT', rate:384, cap:0, peers:2, mb:185, time:'16 分', partial:true},
    {id:'dataset', name:'dataset-sample.zip', type:'BT', rate:0, cap:512, peers:0, mb:960, size:1200, time:'1 天 5 小时', goal:1.5},
    {id:'mint', name:'linuxmint-22-cinnamon.iso', type:'BT', size:2765, cap:0, result:'未做种'},
    {id:'arch', name:'archlinux-x86_64.iso', type:'BT', size:1225, cap:0, result:'达到分享率'},
    {name:'blender-4.3-windows-x64.zip', type:'BT', rate:0, cap:0, peers:0, mb:428, size:340, time:'6 小时 20 分', goal:3}
  ];
  // The empty preview still has completed files available for manual seeding.
  function previewResources(){
    if(!$('#emptyDemo').checked)return sampleResources;
    return sampleResources.filter(r=>r.id).map(({id,name,type,size,cap})=>
      ({id,name,type,size,cap,result:'未做种'}));
  }
  let resources=previewResources();
  const sampleHistory = [
    ['archlinux-x86_64.iso','BT',2450,'5 小时 18 分','达到分享率',0],
    ['Falcon_User_Guide.pdf','P2SP',18.4,'42 秒','传输完成',0],
    ['kubuntu-24.04-desktop.iso','BT',3860,'9 小时 42 分','手动停止',1],
    ['city-night-4k.mp4','P2SP',893,'36 分','传输完成',2],
    ['debian-live-amd64.iso','BT',6120,'1 天 3 小时','达到分享率',5],
    ['textures-pack.zip','P2SP',725,'1 小时 8 分','传输完成',12]
  ].map(([name,type,mb,time,result,days],i)=>({name,type,mb,time,result,
    end:new Date(Date.now()-days*86400000-(i+1)*1200000)}));
  let history=$('#emptyDemo').checked?sampleHistory.slice():sampleHistory;
  document.addEventListener('queue-preview',()=>{
    resources=previewResources();
    history=$('#emptyDemo').checked?sampleHistory.slice():sampleHistory;
  });
  let globalCap = 0;
  const speed = kb => kb>=1024 ? (kb/1024).toFixed(2).replace(/0$/,'')+' MB/s' : kb+' KB/s';
  const volume = mb => mb>=1024 ? (mb/1024).toFixed(2)+' GB' : mb+' MB';
  const limit = kb => kb ? speed(kb) : '不限速';
  const total = (rows,key) => rows.reduce((n,r)=>n+r[key],0);
  const stamp = date => date.toLocaleString('sv-SE').slice(5,16);
  const action = (label,fn,cls='btn sm') => {
    const b=document.createElement('button');
    b.className=cls;
    b.textContent=label;
    b.onclick=fn;
    return b;
  };
  function open(title,body) {
    dialog.innerHTML = `<header><h2 id="uploadTitle">${title}</h2></header>${body}`;
    dialog.querySelector('header').append(action('关闭',()=>dialog.close(),'btn sm ghost'));
    dialog.showModal();
  }
  dialog.onkeydown=e=>e.stopPropagation();
  $('#capEntry').onclick = $('#upRate').parentElement.onclick = $('#sideUp').onclick = () => editLimit();
  function editLimit(row) {
    open(row?'资源上传限速':'全局上传限速',`
      <p>${row?row.name:'所有 BT 和 P2SP 任务共享此上限'}</p>
      <form><label>上传上限（KB/s）<input class="input" type="number" min="0" max="2097151" required value="${row?row.cap:globalCap}"></label>
      <div class="toolbar"></div><small>输入 0 取消此限制。资源仍受全局限速约束。</small>
      <footer><button class="btn primary">应用</button></footer></form>`);
    const form=dialog.querySelector('form'), input=form.querySelector('input');
    for (const kb of [0,512,1024,2048,5120]) {
      form.querySelector('.toolbar').append(action(limit(kb),e=>{e.preventDefault();input.value=kb;}));
    }
    form.onsubmit=e=>{
      e.preventDefault();
      if(row) row.cap=input.valueAsNumber;
      else globalCap=input.valueAsNumber;
      dialog.close();
      render();
    };
    input.select();
  }
  $('#autoSeed').addEventListener('click',e=>{
    e.currentTarget.setAttribute('aria-checked',String(e.currentTarget.classList.contains('on')));
  });
  function showSeed(row) {
    navigate('全部',seedKind);
    const target=current.page.querySelector('[data-resource="'+row.id+'"]');
    target.scrollIntoView({block:'nearest'});
    target.tabIndex=-1;
    target.focus({preventScroll:true});
  }
  $('#chooseSeed').onclick=()=>{
    const candidates=resources.filter(r=>r.id&&r.result);
    open('选择文件做种','<p>仅显示已完成且当前没有做种的 BT 文件。</p><div class="seed-choices"></div>');
    const choices=dialog.querySelector('.seed-choices');
    for(const row of candidates){
      const pick=action(row.name,()=>{dialog.close();start(row);},'btn');
      const size=document.createElement('small');
      size.textContent=volume(row.size);
      pick.append(size);
      choices.append(pick);
    }
    if(!candidates.length)choices.textContent='暂无可做种的文件';
  };
  function start(row) {
    const ratio=Number($('#seedRatio').value);
    const goal=Number.isFinite(ratio)&&ratio>0?ratio:1;
    open(row.result==='未做种'?'开始做种':'重新做种',`<p>${row.name}</p>
      <p>使用原种子和本地文件，校验通过后等待其他用户连接。</p>
      <label>本次目标分享率<input class="input" type="number" min="0.01" step="0.01" required value="${goal.toFixed(2)}"></label>
      <small>本次从 0 开始计算，达到目标后停止。上传限速为${limit(row.cap)}，可在「上传任务」中调整。</small>
      <footer></footer>`);
    const input=dialog.querySelector('input');
    dialog.querySelector('footer').append(action('取消',()=>dialog.close()),action('开始做种',()=>{
      if(!input.reportValidity()) return;
      Object.assign(row,{goal:input.valueAsNumber,hours:0,paused:false,rate:0,peers:0,mb:0,time:'0 分',result:null,end:null});
      dialog.close();
      showSeed(row);
    },'btn primary'));
  }
  function syncCompleted(row) {
    const cell=$('[data-seed="'+row.id+'"]');
    if(!cell)return; // A local seed can exist without a visible download history entry.
    const label=row.result?(row.result==='未做种'?'开始做种':'重新做种'):row.paused?'继续做种':row.live?'做种中':'等待连接';
    const button=action(label,()=>{
      if(row.result) return start(row);
      row.paused=false;
      showSeed(row);
    },row.result||row.paused?'btn sm':'tag '+(row.live?'ok':'info'));
    button.title=row.result|| (row.paused?'恢复上传':'查看做种详情');
    button.disabled=['offline','denied'].includes($('#scenario').value);
    cell.replaceChildren(button);
  }
  function stop(row) {
    open('停止做种',`<p>${row.name}</p><p>停止后将断开上传连接，保留本地文件和上传记录。</p><footer></footer>`);
    dialog.querySelector('footer').append(action('取消',()=>dialog.close()),action('停止做种',()=>{
      row.result='手动停止';
      row.end=new Date();
      history.unshift({...row});
      dialog.close();
      render();
    },'btn primary'));
  }
  function analysis() {
    open('上传分析','<div class="segmented"></div><div class="upl-chart"></div>');
    const tabs=dialog.querySelector('.segmented');
    function plot(days) {
      const today=new Date();
      today.setHours(0,0,0,0);
      const bins=Array(days).fill(0);
      const rows=history.filter(r=>{
        const i=days-1+Math.floor((r.end-today)/86400000);
        if(i<0 || i>=days) return false;
        bins[i]+=r.mb;
        return true;
      });
      const max=Math.max(1,...bins);
      dialog.querySelector('.upl-chart').innerHTML=`
        <p>已结束任务累计上传 <strong>${volume(total(rows,'mb'))}</strong></p>
        <div class="upl-bars">${bins.map((n,i)=>`<div title="${i===days-1?'今天':(days-i-1)+' 天前'} · ${volume(n)}"><i style="height:${100*n/max}%"></i></div>`).join('')}</div>
        <div class="upl-axis"><span>${days-1} 天前</span>今天</div>
        ${['BT','P2SP'].map(type=>`<p>${type}　${volume(total(rows.filter(r=>r.type===type),'mb'))}</p>`).join('')}
        <small>按任务结束日期归集，不含进行中的任务。</small>`;
      for(const b of tabs.children) b.classList.toggle('active',b.value===String(days));
    }
    for(const days of [7,30]){
      const b=action('近 '+days+' 天',()=>plot(days),'');
      b.value=days;
      tabs.append(b);
    }
    plot(7);
  }
  const kind=$('#uploadKind'), protocol=$('#uploadProtocol');
  const seedKind='完成后做种';
  const kindOf=r=>r.goal?seedKind:r.partial?'下载时上传':'主动发送';
  const pages = Array.from(document.querySelectorAll('.upl'),page=>{
    const past=page.dataset.screen==='upload-history';
    const state={page,past,filter:'全部',query:page.querySelector('input')};
    const head=page.querySelector('.page-head');
    head.append(action('上传分析',analysis));
    if(!past){
      state.cap=action('',()=>editLimit(null));
      head.append(state.cap);
    }
    const filters=past?['全部','BT','P2SP']:['全部','正在上传','等待连接','已暂停','失败'];
    for(const f of filters){
      const b=action(f,()=>{state.filter=f;render();},past?'':'state');
      b.dataset.filter=f;
      page.querySelector(past?'.segmented':'.states').append(b);
    }
    state.query.oninput=render;
    return state;
  });
  const current=pages.find(s=>!s.past);
  function reset(filter='全部',type=''){
    current.filter=filter;
    current.query.value=protocol.value='';
    kind.value=type;
    render();
  }
  function navigate(filter,type){
    $('.nav-item[data-screen="uploading"]').click();
    reset(filter,type);
  }
  document.addEventListener('uploads-opened',()=>reset());
  $('[data-count="上传"]').onclick=()=>navigate('正在上传');
  $('[data-status="做种"]').onclick=()=>navigate('全部',seedKind);
  $('#clearUploads').onclick=()=>reset();
  kind.onchange=protocol.onchange=render;
  function peers(r){
    const count=r.live?r.peers:0;
    const lines=Array.from({length:count},(_,i)=>'<p>节点 '+(i+1)+' · '+r.type+' · '+speed(Math.floor(r.live/count)+(i<r.live%count?1:0))+'</p>');
    open('连接节点',lines.join('')||'<p>当前没有活动连接。</p>');
  }
  function goals(r){
    open('做种目标',`<p>${r.name}</p>
      <form><label>目标分享率<input type="number" min="0.01" step="0.01" value="${r.goal}" required></label>
      <label>目标时长（小时，0 表示不限）<input type="number" min="0" value="${r.hours||0}" required></label>
      <small>达到任一目标后停止做种，保留本地文件。</small>
      <footer><button class="btn primary">保存</button></footer></form>`);
    const form=dialog.querySelector('form');
    form.onsubmit=e=>{
      e.preventDefault();
      r.goal=form.elements[0].valueAsNumber;
      r.hours=form.elements[1].valueAsNumber;
      dialog.close();
      render();
    };
  }
  function details(r){
    const location=r.directory||'/home/Downloads';
    open('上传详情',`<p>${r.name}</p><p>${kindOf(r)} · ${r.type} · ${r.status}</p>
      <p>已上传 ${volume(r.mb)} · 连接 ${r.live?r.peers:0} 个节点</p>
      ${r.goal?`<p>分享率 ${(r.mb/r.size).toFixed(2)} / ${r.goal} · 已做种 ${r.time} · ${r.hours?r.hours+' 小时目标':'不限时'}</p>`:''}
      <p>文件位置 · ${location}</p>
      <small>${r.partial?'暂停上传不会暂停下载。':r.failed?'接收方已离线，可重试发送。':'仅预览，不会打开本机目录。'}</small><footer></footer>`);
    const add=(label,fn)=>dialog.querySelector('footer').append(action(label,()=>{dialog.close();fn();}));
    add('连接节点',()=>peers(r));
    if(r.goal) add('发布资源',()=>document.dispatchEvent(new CustomEvent('publish-file',{detail:{file:r.name,size:volume(r.size)}})));
    if(r.partial)add('查看下载任务',()=>document.dispatchEvent(new CustomEvent('open-download',{detail:r.resourceId})));
    if(r.goal){
      add('调整做种目标',()=>goals(r));
      add('停止做种',()=>stop(r));
    }
    if(!r.device)add('上传限速',()=>editLimit(r));
  }
  function draw(state,data) {
    const {page,past,filter,query}=state;
    if(!past){
      const empty=!data.length;
      page.classList.toggle('no-tasks',empty);
      if($('#emptyDemo').checked&&page.classList.contains('active')){
        $('#screens').value=empty?'empty-upload':'uploading';
      }
      $('#emptyUploads').hidden=!empty;
      if(empty){
        page.querySelector('.upl-results').replaceChildren();
        return;
      }
    }
    const seeds=!past&&kind.value===seedKind;
    if(state.cap)state.cap.textContent='全局限速 · '+limit(globalCap);
    const base=data.filter(r=>r.name.toLowerCase().includes(query.value.trim().toLowerCase())&&
      (past||((!kind.value||kindOf(r)===kind.value)&&(!protocol.value||r.type===protocol.value))));
    const matches=(r,f)=>f==='全部'||(past?r.type:r.status)===f;
    const rows=base.filter(r=>matches(r,filter));
    if(!past)$('#clearUploads').hidden=!(kind.value||protocol.value||query.value||filter!=='全部');
    for(const b of page.querySelectorAll('[data-filter]')){
      const f=b.dataset.filter;
      b.classList.toggle('active',f===filter);
      b.setAttribute('aria-pressed',String(f===filter));
      if(!past)b.textContent=f+' '+base.filter(r=>matches(r,f)).length;
    }
    const out=page.querySelector('.upl-results');
    if(!rows.length){
      out.innerHTML=`<div class="blank"><strong>${data.length?'没有匹配的资源':'暂无上传记录'}</strong></div>`;
      if(data.length) out.firstChild.append(action('清除筛选',()=>{
        if(!past)return reset();
        state.filter='全部';query.value='';render();
      }));
      return;
    }
    const headers=past?['资源名称','方式','已上传','持续时间','结束时间','结束原因']:
      seeds?['资源名称','分享率 / 目标','做种时长','上传速度','连接数','操作']:
      ['资源名称','上传速度','已上传','连接数','状态','操作'];
    out.innerHTML=`<div class="table-wrap"><table class="tbl"><thead><tr>${headers.map(h=>'<th>'+h+'</th>').join('')}</tr></thead><tbody></tbody></table></div>`;
    for(const r of rows){
      const tr=out.querySelector('tbody').insertRow();
      if(r.id&&!past)tr.dataset.resource=r.id;
      const cell=html=>{const td=tr.insertCell();td.innerHTML=html;return td;};
      const ext=r.name.split('.').pop().toUpperCase();
      const sub=past?'':seeds?r.status+' · 已上传 '+volume(r.mb):r.type+' · '+kindOf(r);
      cell(`<div class="upl-file"><span class="file-${ext}">${ext}</span><div><b title="${r.name}">${r.name}</b><small>${sub}</small></div></div>`);
      if(past){
        cell(r.type);cell(volume(r.mb));cell(r.time);cell(stamp(r.end));cell(r.result);
        continue;
      }
      if(seeds){
        const ratio=r.mb/r.size;
        cell(`${ratio.toFixed(2)} / ${r.goal.toFixed(2)}<div class="mini-progress"><i style="width:${Math.min(100,ratio/r.goal*100)}%"></i></div>`);
        cell(r.time+(r.hours?' / '+r.hours+' h':''));
      }
      const rate=cell(r.live?'<b class="upl-speed">'+speed(r.live)+'</b>':'—');
      if(!r.device)rate.append(action(r.cap?'上限 '+limit(r.cap):'不限速',()=>editLimit(r),'upl-limit'));
      if(!seeds)cell(volume(r.mb));
      cell(r.live?r.peers:0);
      if(!seeds)cell(`<span class="tag ${r.failed?'err':r.paused?'gray':r.live?'ok':'info'}">${r.status}</span>`);
      const controls=cell('');
      controls.append(action(r.failed?'重试':r.paused?'继续':'暂停',()=>{
        if(r.failed){r.failed=false;r.rate=256;r.peers=1;$('#condition').firstChild.textContent='已重新连接 · 正在发送';} else r.paused=!r.paused;
        render();
      }));
      const more=action('•••',()=>details(r),'btn sm ghost');
      more.setAttribute('aria-label','详情与更多操作 · '+r.name);
      controls.append(more);
      tr.oncontextmenu=e=>{e.preventDefault();details(r);};
    }
  }
  const device={name:'project-notes.pdf',type:'设备传输',device:true,failed:true,peers:0,rate:0,mb:2};
  function render(){
    const demo=$('#scenario').value==='sendFailed';
    if(!demo)Object.assign(device,{failed:true,rate:0,peers:0,paused:false});

    const live=resources.filter(r=>!r.result&&!r.removed);
    const seeds=live.filter(r=>r.goal);
    for(const r of live) r.live=r.paused?0:Math.min(r.rate,r.cap||Infinity);
    const scale=Math.min(1,(globalCap||Infinity)/(total(live,'live')||1));
    for(const r of live) r.live=Math.floor(r.live*scale);
    if(demo){device.live=device.paused?0:device.rate;live.push(device);}
    for(const r of live){
      r.status=r.failed?'失败':r.paused?'已暂停':r.live?'正在上传':'等待连接';
    }
    const active=live.filter(r=>r.live);
    $('#capEntry').textContent=limit(globalCap);
    for(const el of [$('#sideUp'),$('#upRate').parentElement]) el.classList.toggle('capped',!!globalCap);
    const unavailable=['offline','denied'].includes($('#scenario').value);
    $('#sideUp b').textContent=$('#upRate').textContent=unavailable?'—':speed(total(active,'live'));
    $('#uploadBadge').textContent=live.length;
    $('#upCount').textContent=active.length;
    $('#seedCount').textContent=seeds.length;
    for(const r of resources) if(r.id) syncCompleted(r);
    $('#sideUp').title=$('#upRate').parentElement.title='上传中 '+active.length+' 项 · 全局限速 '+limit(globalCap)+' · 当前资源已上传 '+volume(total(live,'mb'))+' · 点击调整';
    for(const state of pages) draw(state,state.past?history:live);
  }
  document.addEventListener('queue-change',e=>{
    for(const r of resources) if(r.partial) r.removed=!e.detail.includes(r.resourceId);
    render();
  });
  if(new URLSearchParams(location.search).get('screen')==='seeding')kind.value=seedKind;
  render();
})();
