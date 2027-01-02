/* My Space and Photos share one state per prototype tab. No networking or persistence. */
(() => {
  const paths = {
    shield:'M12 2 3 6v6q0 6 9 10 9-4 9-10V6ZM8 12l3 3 5-6',
    plus:'M12 5v14M5 12h14',
    import:'M12 3v13m-5-5 5 5 5-5M4 16v3a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2v-3',
    restore:'M3 11a9 9 0 1 1 3 8M3 5v6h6m3-4v6l3 2',
    close:'m6 6 12 12M6 18 18 6',
    prev:'m15 6-6 6 6 6',next:'m9 6 6 6-6 6',down:'m6 9 6 6 6-6',
    check:'m4 12 5 5L20 6',up:'M12 21V4M6 10l6-6 6 6',
    mobile:'M7 2h10q2 0 2 2v16q0 2-2 2H7q-2 0-2-2V4q0-2 2-2Zm4 17h2',
    tablet:'M5 3h14q2 0 2 2v14q0 2-2 2H5q-2 0-2-2V5q0-2 2-2Zm6 15h2',
    pc:'M4 4h16q2 0 2 2v9q0 2-2 2H4q-2 0-2-2V6q0-2 2-2Zm8 13v4m-4 0h8',
    nas:'M5 3h14a2 2 0 0 1 2 2v14a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2ZM3 12h18M7 7h6m4 0h.1M7 16h6m4 0h.1',
    cloud:'M6 19a5 5 0 0 1-.5-10 7 7 0 0 1 13.4 1A4.6 4.6 0 0 1 18 19Z',
    sliders:'M3 7h4m4 0h10M3 17h10m4 0h4M11 7a2 2 0 1 1-4 0 2 2 0 0 1 4 0Zm6 10a2 2 0 1 1-4 0 2 2 0 0 1 4 0Z',
    lock:'M6 10h12q2 0 2 2v7q0 2-2 2H6q-2 0-2-2v-7q0-2 2-2ZM8 10V7a4 4 0 0 1 8 0v3m-4 5v2',
    photo:'M5 3h14q2 0 2 2v14q0 2-2 2H5q-2 0-2-2V5q0-2 2-2ZM4 18l5-5 3 3 5-6 4 5M10 8.5a1.5 1.5 0 1 1-3 0 1.5 1.5 0 0 1 3 0Z',
    live:'M22 12a10 10 0 1 1-10-10m3 .5.1.1M18 4l.1.1M20.5 6l.1.1m.9 2.9.1.1M18 12a6 6 0 1 1-12 0 6 6 0 0 1 12 0Zm-4 0a2 2 0 1 1-4 0 2 2 0 0 1 4 0Z',
    video:'M8 5v14l11-7Z',
    favorite:'M12 21 3.5 12A5.6 5.6 0 0 1 12 4.9 5.6 5.6 0 0 1 20.5 12Z',
    search:'M17 10a7 7 0 1 1-14 0 7 7 0 0 1 14 0Zm-2 5 6 6',
    file:'M6 2h8l5 5v15H5V2Zm8 0v6h5M9 12h6m-6 4h4',
    trash:'M3 6h18M9 6V3h6v3M6 6l1 15h10l1-15M10 11v5m4-5v5',
    notice:'M22 12a10 10 0 1 1-20 0 10 10 0 0 1 20 0ZM12 7v6m0 3.5v.2',
    pause:'M8 5v14m8-14v14'
  };
  const icon = name => name ? `<svg viewBox="0 0 24 24" class="ms-icon" aria-hidden="true"><path d="${paths[name]}"/></svg>` : '';
  const escape = value => String(value).replaceAll('&','&amp;').replaceAll('<','&lt;').replaceAll('>','&gt;').replaceAll('"','&quot;');
  const num = n => n.toLocaleString('en-US');
  // Use the sample sizes for estimates. Never turn unknown task sizes into zero.
  function estimate(items, copies=1) {
    const units=['B','KB','MB','GB','TB'];
    let bytes=0, unit=0;
    for(const item of items) {
      const match=/^(\d+(?:\.\d+)?)\s*([KMGT]?B)$/i.exec(item.size.trim());
      if(!match)return '待获取大小';
      bytes+=Number(match[1])*1024**units.indexOf(match[2].toUpperCase());
    }
    bytes*=copies;
    while(bytes>=1024 && unit<units.length-1){bytes/=1024;unit++;}
    return '约 '+num(Math.round(bytes*10)/10)+' '+units[unit];
  }
  const action = (key,text,style='',symbol='',id='',disabled=false) =>
    `<button type="button" class="ms-btn ${style}" data-ms="${key}" data-id="${escape(id)}"${disabled?' disabled':''}>${icon(symbol)}${escape(text)}</button>`;
  const symbolButton = (key,label,symbol,id='') =>
    `<button type="button" class="ms-btn is-icon" data-ms="${key}" data-id="${escape(id)}" title="${escape(label)}" aria-label="${escape(label)}">${icon(symbol)}</button>`;
  const option = (value,label,selected) => `<option value="${escape(value)}"${value===selected?' selected':''}>${escape(label)}</option>`;
  const select = (name,label,options,value) => `<select class="ms-select" name="${name}" aria-label="${escape(label)}">${options.map(([key,title])=>option(key,title,value)).join('')}</select>`;
  const check = (name,label,checked=false,hint='') =>
    `<label class="ms-check"><input name="${name}" type="checkbox"${checked?' checked':''}><span>${escape(label)}${hint?`<small>${escape(hint)}</small>`:''}</span></label>`;
  const toggle = (name,label,checked,hint='') =>
    `<label class="ms-switch"><span>${escape(label)}${hint?`<small>${escape(hint)}</small>`:''}</span><input type="checkbox" role="switch" name="${name}"${checked?' checked':''}></label>`;
  const empty = (title,hint,cta='',symbol='photo') =>
    `<div class="ms-empty"><i>${icon(symbol)}</i><strong>${escape(title)}</strong><p>${escape(hint)}</p><div class="ms-row">${cta}</div></div>`;
  const note = (message,tone='') => `<div class="ms-note ${tone}">${icon(tone==='ok'?'check':'notice')}<span>${escape(message)}</span></div>`;
  const heading = (text,extra='') => `<div class="ms-line"><h2>${text}</h2>${extra}</div>`;
  const ticket = (label,content) => `<div class="ms-pair"><span>${escape(label)}</span><b>${escape(content)}</b></div>`;
  const tabs = {overview:'概览',content:'全部文件',storage:'存储与副本',members:'成员权限',trash:'回收站'};
  const filters = {all:'全部',photo:'照片',live:'实况',video:'视频',favorite:'收藏',missing:'未备份',short:'待补齐',pending:'待复核',unavailable:'暂不可取回'};
  const progressNames = {missing:'未备份',damaged:'需修复',short:'待补齐',pending:'待复核',safe:'已达标',unavailable:'暂不可取回'};

  window.setupSpaceDemo = ({overview,photos,scroll,navigate,phone=false,onDevice}) => {
    if(phone) {
      document.querySelector('#openSpace').insertAdjacentHTML('afterbegin',icon('shield'));
      document.querySelector('#openPhotos').insertAdjacentHTML('afterbegin',icon('photo'));
    }
    const params = new URLSearchParams(location.search);
    const demo = window.createSpaceDemoState({empty:params.get('space')==='empty'});
    if(params.get('space')==='locked')demo.current.locked=true;
    let firstUse=false;
    const current = () => firstUse?undefined:demo.current;
    const all = () => demo.files();
    const get = id => current()?.items.find(item=>item.id===id);
    const dialog = document.createElement('dialog');
    dialog.className='ms ms-modal'+(phone?' ms-phone':'');
    dialog.setAttribute('aria-labelledby','msTitle');
    document.body.append(dialog);
    const $ = selector => dialog.querySelector(selector);
    const value = key => $('[name="'+key+'"]').value;
    const checked = key => $('[name="'+key+'"]').checked;
    const spaceChoice = () => select('space','当前空间',demo.spaces.map(s=>[s.id,s.name]),current().id);
    const node = id=>demo.devices[id];
    let root=overview, tab='overview', filter='all', album='', query='', limit=24;
    let message='', deepLink=true, wizard, restore, pendingFile, selectedId='', initialFocus;
    let onSubmit=null;
    let internalTab=false;

    function modal(title,body,footer='',handle=null,wide=false) {
      if(!dialog.open)initialFocus=document.activeElement;
      onSubmit=handle;
      dialog.classList.toggle('is-wide',wide);
      dialog.innerHTML=`<form>
        <div class="ms-dialog-heading"><h2 id="msTitle" tabindex="-1">${escape(title)}</h2>${symbolButton('close','关闭','close')}</div>
        <div class="ms-dialog-body">${body}<div class="ms-error" role="alert"></div></div>
        ${footer?`<div class="ms-dialog-footer">${footer}</div>`:''}
      </form>`;
      $('form').onsubmit=e=>{e.preventDefault();onSubmit?.();};
      if(!dialog.open) dialog.showModal();
      $('#msTitle').focus({preventScroll:true});
      $('.ms-dialog-body').scrollTop=0;
    }
    const submit = (title,disabled=false) =>
      `<button type="submit" class="ms-btn primary"${disabled?' disabled':''}>${escape(title)}</button>`;
    const footer = (ok,cancel='取消',previous='close',disabled=false) => action(previous,cancel,'quiet')+submit(ok,disabled);
    function error(text) {
      const box=$('.ms-error');
      box.textContent=text;
      box.scrollIntoView({block:'nearest'});
    }
    function resetView(next='all') {
      filter=next; album='';query='';limit=24;scroll.scrollTop=0;
    }
    function showTab(next,kind='all'){
      tab=next;resetView(kind);message='';
      if(root!==overview){internalTab=true;navigate('my-space');}
      else render();
    }
    function finish(text,next) {
      if(dialog.open)dialog.close();
      if(next){tab=next;resetView();}
      message=text;
      if(next && (root!==overview || !overview.getClientRects().length)){internalTab=true;navigate('my-space');}
      else render();
      if(message)scroll.scrollTop=0;
    }
    function setOnline(id,online){
      node(id).state=online?'ok':'offline';
      if(current()){
        if(online)demo.flushPhotos();
        render();
      }
    }
    function enter(name) {
      firstUse=false;
      if(!['my-space','space-photos'].includes(name))return;
      root=name==='my-space'?overview:photos;
      if(!internalTab){resetView();tab='overview';message='';}
      internalTab=false;
      if(deepLink && Object.hasOwn(tabs,params.get('tab')))tab=params.get('tab');
      render();
      if(deepLink){
        deepLink=false;
        const panel=params.get('panel');
        if(current()?.locked)return;
        if(panel==='create')startCreate();
        else if(panel==='restore')startRestore();
        else if(current()&&panel==='backup')settings();
        else if(current()&&panel==='detail'&&all().length)inspectItem(all()[0]);
      }
    }

    function head() {
      const gallery=root===photos;
      const controls=!current()||current().locked?'':gallery ? action('backup-settings','备份设置','quiet','sliders')
        : action('restore',phone?'恢复':'恢复已有空间','quiet','restore')+action('create',phone?'创建':'创建空间','primary','plus');
      return `<div class="ms-head">
        <h1>${gallery?'照片与视频':'我的空间'}</h1>
        ${current() && !phone?spaceChoice():''}
        <div class="ms-row">${controls}</div>
      </div>${phone&&current()?`<div class="ms-phone-space">${spaceChoice()}<small>${icon('lock')} 端到端加密</small></div>`:''}`;
    }
    function render(){
      const s=current();
      let html=head();
      if(!s){
        html+=`<div class="ms-empty ms-first">
          <svg class="ms-intro" viewBox="0 0 240 112" fill="none" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">
            <ellipse cx="120" cy="54" rx="94" ry="47" fill="var(--ms-inset)"/>
            <g stroke="var(--text-2)" stroke-width="2" fill="var(--card)">
              <rect x="26" y="30" width="39" height="68" rx="7"/>
              <path d="M42 90h7M41 36h9"/>
              <rect x="157" y="38" width="59" height="52" rx="6"/>
              <path d="M157 64h59M168 52h21m-21 24h21"/>
              <path stroke="var(--ok)" stroke-width="4" d="M204 52h.4m-.4 24h.4"/>
            </g>
            <path stroke="var(--accent)" stroke-dasharray="3 4" stroke-width="2" d="M66 65h91"/>
            <g transform="rotate(-7 111 40)">
              <rect x="79" y="13" width="64" height="48" rx="6" fill="var(--accent-soft)" stroke="var(--accent)" stroke-width="1.8"/>
              <circle cx="126" cy="25" r="4" fill="var(--accent)"/>
              <path d="M85 50l16-18 12 13 8-7 14 14" stroke="var(--accent)" stroke-width="2.4"/>
            </g>
            <path d="M115 50l21 9v13q0 13-21 23Q94 85 94 72V59z" stroke="var(--card)" stroke-width="4" fill="var(--accent)"/>
            <path d="M106 72l6 6 12-13" stroke="var(--accent-text)" stroke-width="3.5"/>
          </svg>
          <strong>把第一份备份放在哪里？</strong>
          <p>先选一台电脑或 NAS，随时可以增加副本。<br>换了设备也能从已有备份恢复，无需登录。</p>
          <div class="ms-row">${action('create','创建空间','primary','plus')}${action('restore','恢复已有空间','quiet','restore')}</div></div>`;
      }else if(s.locked){
        html+=empty('此设备上的空间已锁定','当前可取回 0 项。解锁后才能查看目录、照片和副本状态。',action('unlock','解锁空间','primary','lock'),'lock');
      }else{
        if(root===overview){
          html+=`<div class="ms-tabs" aria-label="空间页面">${Object.entries(tabs).map(([id,title])=>
            `<button data-ms="tab" data-id="${id}" aria-pressed="${tab===id}">${title}</button>`).join('')}</div>`;
        }
        if(message)html+=`<div class="ms-notice" role="status">${escape(message)}${symbolButton('dismiss','收起提示','close')}</div>`;
        html+=root===photos ? collection(true) :
          ({overview:home,content:()=>collection(false),storage:storagePage,members:membersPage,trash:trashPage})[tab]();
      }
      root.innerHTML=html;
    }

    function home(){
      const s=current(), items=all(), cards=items.filter(x=>x.image), stats=demo.summary(items);
      if(!items.length)return empty('空间已准备好','添加照片或下载成品。来源文件留在原处，空间只保管你选中的内容。',
          action('add','添加内容','primary','plus')+action('backup-settings','备份设置','quiet','sliders'),'shield')+locations(false);
      const state = stats.missing ? 'missing' : stats.damaged ? 'damaged' : stats.unavailable ? 'unavailable' : stats.short ? 'short' : stats.pending?'pending':'safe';
      const text = {missing:'尚未备份',damaged:'需修复',short:'待补第二份',safe:'已达标',pending:'待复核'};
      if(s.goal!==2)text.short='待补齐';
      const parts=['safe','pending','short','damaged','missing'].filter(k=>stats[k]);
      const agenda = stats.missing ? action('filter',`查看未备份的 ${num(stats.missing)} 项`,'primary','',state) :
        state==='damaged'?action('filter','查看损坏条目','primary','notice','damaged'):
        state==='short' ? action('backup','补齐副本','primary','shield') :
        state==='safe'?action('restore','试恢复','primary','restore'):action('tab','检查存储位置','primary','nas','storage');
      const rate = parts.map(k=>`<span class="ms-${k}" style="flex-grow:${stats[k]}"></span>`).join('');
      const labels=parts.map(k=>`<button data-ms="filter" data-id="${k}"><i class="ms-${k}"></i>${text[k]} <b>${num(stats[k])}</b></button>`).join('');
      const featured = [1,14,8].map(i=>cards.find(x=>x.id==='asset-'+i)).filter(Boolean);
      const coverPhotos=[...new Set([...featured,...cards])].slice(0,3);
      const cover=cards.length ? `<button data-ms="photos" class="ms-mosaic" aria-label="浏览照片与视频">
        ${coverPhotos.map(item=>`<img src="${item.image}" alt="">`).join('')}
        <span>${icon('photo')} ${num(cards.length)} 项</span></button>`:'';
      const alerts=[
        stats.unavailable && action('filter',`${stats.unavailable} 项已有备份，暂不可取回`,'link','notice','unavailable'),
        demo.waitReason() && action('backup-settings',demo.waitReason(),'link','pause'),
        !s.settings.kit && !s.settings.passphrase && action('backup-settings','尚未设置离线恢复方式','link','lock')
      ].filter(Boolean);
      return `<div class="ms-hero">
        ${cover}
        <div class="ms-health">
          <div class="ms-kicker">${icon('shield')} ${demo.targets[s.goal]} · 目标 ${s.goal} 份<span>上次核验 11:20</span></div>
          <div class="ms-amount"><strong data-available>${num(stats.readable)}</strong><span>/ ${num(stats.total)}</span> 项可取回</div>
          <div class="ms-track" aria-hidden="true">${rate}</div>
          <div class="ms-legend">${labels}</div>
          <div class="ms-row">${agenda}${action('backup-settings','备份设置','quiet','sliders')}</div>
        </div></div>
        ${alerts.length?`<div class="ms-row ms-alerts">${alerts.join('')}</div>`:''}
        ${locations(false)}
        ${heading('最近加入',action('add','添加内容','link','plus')+action('photos','照片与视频','link','next'))}
        <div class="ms-grid ms-recent">${items.slice(0,phone?3:6).map(tile).join('')}</div>`;
    }
    function locations(detailed) {
      const s=current();
      const devices=s.locations.map(id=>{
        const d=node(id), count=all().filter(x=>x.copies.includes(id)).length;
        const online=demo.usable(id);
        const label=demo.reasons[d.state];
        const change=select('state-'+id,'模拟'+d.name+'状态',demo.variants.filter(v=>id==='cloud'||!['expired','limited'].includes(v)).map(v=>[v,demo.reasons[v]]),d.state);
        return `<div class="ms-device">
          <div class="ms-node-icon ${online?'is-online':''}">${icon(d.icon)}<i></i></div>
          <div class="ms-node-name"><b>${d.name}</b><small>${num(count)} ${d.state==='damaged'?'项需复核':'项'} · ${d.state==='ok'?d.room+' 可用':label}</small></div>
          ${detailed?change:action('node',label,'state-button '+(d.state==='ok'?'ok':''),'down',id)}
          ${detailed?`<div class="ms-node-details"><span>${d.hint} · ${d.path}</span><span>${id==='cloud'?'密文与加密清单':'独立位置 · 1 份'}${id==='nas'&&online?' · 阵列正常':''}</span></div>`:''}
        </div>`;
      }).join('');
      return `${heading(detailed?'存储位置 · 模拟设备状态':'存储位置',detailed?'':action('tab','管理副本','link','next','storage'))}
        <div class="ms-devices ${detailed?'expanded':''}">${devices}</div>`;
    }
    function storagePage(){
      const s=current(), stats=demo.summary();
      const other=Object.values(demo.devices).filter(d=>!s.locations.includes(d.id));
      return `<div class="ms-card ms-storage">
        <div class="ms-line"><div><h2>${demo.targets[s.goal]} · ${s.goal} 份</h2>
          <small>${num(stats.readable)} 项可取回 · ${num(stats.missing)} 项未备份 · ${num(stats.short)} 项待补齐 · ${num(stats.pending)} 项待复核${stats.damaged?' · '+num(stats.damaged)+' 项需修复':''}</small></div>
          ${action('backup-settings','调整目标','quiet','sliders')}${action('backup','检查并补齐','primary','shield')}</div>
        <p>同一 NAS 的多个目录或挂载路径合计 1 份。手机只提供来源，不计入副本。</p>
      </div>
      ${locations(true)}
      ${other.length?heading('可添加的位置')+other.map(d=>`<div class="ms-line ms-card">${icon(d.icon)}<div><b>${d.name}</b>
        <small>${d.id==='cloud'?'默认关闭 · 需单独授权 · 仅上传密文':d.hint+' · '+demo.reasons[d.state]}</small></div>
        ${action('enable-node','添加','quiet','plus',d.id)}</div>`).join(''):''}
      ${heading('恢复检查')}
      <div class="ms-card ms-line"><div><b>${s.settings.kit?'已确认离线恢复材料':'未确认离线恢复材料'}</b>
        <small>${s.settings.passphrase?'已设置空间口令':'未设置空间口令'} · 可在新设备上试恢复一项</small></div>
        ${action('lock','锁定本机','quiet','lock')}${action('restore','试恢复','quiet','restore')}</div>`;
    }

    function tile(item) {
      const info=demo.inspect(item);
      const state=info.unavailable?'unavailable':info.state;
      const media=item.image ? `<img src="${item.image}" loading="lazy" alt="">` : `<span class="ms-filepic">${icon(item.kind)}${escape(item.name)}</span>`;
      const tag=state==='missing'?`<span class="ms-unsaved">${icon('up')} 未备份</span>`:
        state==='damaged'?'<span class="ms-unsaved">需修复</span>':
        info.unavailable?'<span class="ms-unsaved">暂不可取回</span>':'';
      const type=item.kind==='video'&&item.image?icon('video')+item.duration:item.kind==='live'?icon('live')+' 实况':'';
      return `<button class="ms-tile" data-ms="detail" data-id="${item.id}" aria-label="${escape(item.name)} · ${progressNames[state]}">
        ${media}${tag}<span class="ms-photo-type">${type}</span>${item.favorite?`<i>${icon('favorite')}</i>`:''}</button>`;
    }
    function filtered(gallery){
      return all().filter(item=>{
        if(gallery && item.kind==='file')return false;
        if(album && item.album!==album)return false;
        if(query && ![item.name,item.album,item.date,item.source].join(' ').toLowerCase().includes(query.toLowerCase()))return false;
        if(filter==='all')return true;
        if(filter==='favorite')return item.favorite;
        if(filter==='unavailable')return demo.inspect(item).unavailable;
        return item.kind===filter || demo.inspect(item).state===filter;
      });
    }
    function collection(gallery){
      const media=all().filter(x=>x.kind!=='file');
      const albums=[...new Set(media.map(x=>x.album))];
      const options=gallery ? ['all','photo','live','video','favorite','missing'] : ['all','missing','short','pending','unavailable','safe',...(demo.summary().damaged?['damaged']:[])];
      const buttons=options.map(id=>`<button type="button" data-ms="chip" data-id="${id}" aria-pressed="${filter===id}">${filters[id]||progressNames[id]}</button>`).join('');
      return `<div class="ms-filters">
        <div class="ms-chips" aria-label="筛选条目">${buttons}</div>
        <label class="ms-search">${icon('search')}<input type="search" name="query" aria-label="查找条目" placeholder="日期、名称或相册" value="${escape(query)}"></label>
        ${gallery?select('album','选择相册',[['','全部相册'],...albums.map(title=>[title,title])],album):''}
        </div>
        <div data-collection>${results(gallery)}</div>`;
    }
    function results(gallery){
      const found=filtered(gallery), shown=found.slice(0,limit);
      const missing=found.filter(item=>demo.inspect(item).state==='missing').length;
      const tools=['missing','short','damaged'].includes(filter)
        ? action('backup',filter==='missing'?'备份这些项目':filter==='damaged'?'从来源修复':'补齐副本','primary','up','filtered',!found.length)
        : gallery?action('cleanup','释放空间检查','quiet','shield')+action('add','添加照片','primary','plus')
        :action('add','添加内容','primary','plus');
      let out=`<div class="ms-result-head"><span aria-live="polite">${num(found.length)} 项${missing?' · '+num(missing)+' 项未备份':''}${gallery && current().settings.scope==='limited'?' · 仅已授权范围':''}</span>
        <div class="ms-row">${tools}</div></div>`;
      if(!shown.length){
        const populated=gallery?all().some(x=>x.kind!=='file'):all().length;
        if(!populated)return empty(gallery?'还没有照片或视频':'还没有添加内容',
          gallery?'选择照片后，可按时间和相册浏览。':'选择要备份的照片或文件。',
          action('add',gallery?'添加照片':'添加内容','primary','plus'));
        return out+empty('没有符合条件的内容','换个关键词、相册或筛选条件再试。',action('chip','清除筛选','quiet','','all'));
      }
      if(gallery){
        const dates=new Map();
        for(const item of shown){
          if(!dates.has(item.date))dates.set(item.date,[]);
          dates.get(item.date).push(item);
        }
        for(const [date,items] of dates){
          const [year,month,day]=date.split('-');
          out+=`<div class="ms-date"><b>${year}年${Number(month)}月${Number(day)}日</b><small>${[...new Set(items.map(i=>i.album))].map(escape).join(' · ')}</small></div>
            <div class="ms-grid">${items.map(tile).join('')}</div>`;
        }
      }else{
        out+='<div class="ms-card ms-list">'+shown.map(listRow).join('')+'</div>';
      }
      if(found.length>limit)out+=`<div class="ms-more">${action('more',`再显示 ${Math.min(24,found.length-limit)} 项`,'quiet','down')}</div>`;
      return out;
    }
    function listRow(item) {
      const info=demo.inspect(item), state=info.unavailable?'unavailable':info.state;
      return `<div class="ms-entry">
        <span class="ms-thumb">${item.image?`<img src="${item.image}" loading="lazy" alt="">`:icon('file')}</span>
        <div class="ms-entry-title"><b>${escape(item.name)}</b><small>${escape(item.source)} · ${escape(item.size)} · ${item.trashed?'删除于'+item.deletedOn:item.date}</small></div>
        ${item.trashed?action('undelete','恢复','quiet','restore',item.id)+symbolButton('purge','永久删除','trash',item.id):
        `<span class="ms-state is-${state}">${progressNames[state]}<small>${info.saved.length}/${current().goal} 份</small></span>${action('detail','详情','quiet','',item.id)}`}
        </div>`;
    }
    function trashPage(){
      const trash=current().items.filter(item=>item.trashed);
      return heading('空间回收站')+note(`保留 ${current().settings.retention} 天。删除空间条目不会删除手机或下载目录中的原件。`)+
        (trash.length?`<div class="ms-card ms-list">${trash.map(listRow).join('')}</div>`:empty('回收站是空的','近期从此空间删除的文件会出现在这里。','','trash'));
    }
    function membersPage(){
      return heading('空间成员与配对设备')+note('仅对当前空间生效。配对设备需要单独授权，保管密文的节点无法查看原件。')+
        `<div class="ms-card ms-list"><div class="ms-entry">${icon('shield')}<div class="ms-entry-title"><b>我的设备</b><small>空间管理 · 我</small></div>${action('recovery','恢复方式','quiet','lock')}</div>
        ${current().members.map((m,i)=>`<div class="ms-entry">${icon(m.icon)}<div class="ms-entry-title"><b>${m.name}</b><small>${m.revoked?'已撤销 · 重连时复核':m.role||'已配对 · 未授权'}</small></div>${action('grant',m.revoked?'重新授权':m.role?'调整权限':'授权设备','quiet','',i)}</div>`).join('')}
        </div>`;
    }

    function nodeSettings(id) {
      const d=node(id);
      modal(d.name,`<div class="ms-stack">
        ${ticket('存储路径',d.path)}${ticket('介质与位置',d.hint)}${ticket('可用容量',d.room)}
        <label>模拟设备状态${select('device-state','模拟设备状态',demo.variants.filter(v=>id==='cloud'||!['expired','limited'].includes(v)).map(v=>[v,demo.reasons[v]]),d.state)}</label>
        ${note('离线时保留上次核验记录。重新上线后先复核副本，再决定是否补齐。')}</div>`,
        footer('应用'),()=>changeState(id,value('device-state')));
    }
    function changeState(id,state) {
      const d=node(id);
      d.state=state;
      onDevice?.(id,demo.usable(id));
      const added=demo.flushPhotos();
      finish(d.name+' · '+demo.reasons[state]+'。'+(state==='ok'?'已复核当前副本。':'已更新可取回的数量。')+
        (added?'已自动备份 '+added+' 项。':''));
    }
    function enableNode(id) {
      const d=node(id), cloud=id==='cloud';
      modal('添加'+d.name,`<div class="ms-stack">${ticket('专用位置',d.path)}${ticket('可用容量',d.room)}
        ${note(cloud?'只上传加密内容和恢复清单，凭据留在执行设备。此次演示不会连接真实云盘。':'这是一个独立存储位置，加入后可以用来补齐目标副本。')}
        ${check('consent',cloud?'允许保存加密副本，确认此位置在异地':'允许此节点保存加密副本')}
        </div>`,footer('确认添加'),()=>{
          if(!checked('consent'))return error('请先明确授权存储位置。');
          const s=current();
          if(!s.locations.includes(id))s.locations.push(id);
          finish('已添加'+d.name+'。可在「调整目标」选择需要的份数。','storage');
        });
    }
    function adjustMember(i) {
      const m=current().members[i];
      modal('设备授权',`<div class="ms-stack">
        ${ticket('当前空间',current().name)}${ticket('设备',m.name)}
        <label>授权范围${select('role','授权范围',demo.roles.map(role=>[role,role]),m.role)}</label>
        ${note('各项能力独立授予。撤销会终止后续请求，无法追回已经导出的文件。')}
        ${m.revoked||!m.role?'':check('revoke','撤销此设备的授权')}</div>`,footer('确认'),()=>{
          m.revoked=checkedIfPresent('revoke');m.role=value('role');
          if(m.icon==='mobile' && (m.revoked||m.role!=='仅提交'))current().settings.automatic=false;
          finish(m.name+(m.revoked?'已撤销访问权限。':'已获得「'+m.role+'」权限。'));
        });
    }
    function checkedIfPresent(key){return !!$('[name="'+key+'"]')?.checked;}
    const goalSelect = goal=>select('goal','保护目标',demo.targets.slice(1).map((name,i)=>[i+1,name+' · '+(i+1)+' 份']),goal);
    const retentionSelect = days=>select('retention','历史与回收站保留时间',[7,30,90].map(n=>[n,n+' 天']),days);
    function settings(){
      const s=current(), b=s.settings;
      modal('备份设置',`<div class="ms-stack">
        <div class="ms-field-pair"><label>保护目标${goalSelect(s.goal)}</label><label>版本与回收站保留时间${retentionSelect(b.retention)}</label></div>
        <small id="msGoalNote"></small>
        <h3>手机照片</h3>
        <label>访问范围${select('scope','照片访问范围',[['limited','仅选中的照片与视频'],['full','整个照片库'],['denied','停止读取照片']],b.scope)}</label>
        ${toggle('automatic','自动备份',b.automatic,'仅备份授权的新增内容，手机删除不影响空间副本。')}
        ${toggle('wifi','仅 Wi-Fi',b.wifi)}${toggle('charging','仅在充电时',b.charging)}
        ${toggle('paused','暂停照片备份',b.paused,'手动暂停后，网络恢复也不会自动开始。')}
        <label>模拟手机环境${select('network','模拟手机环境',[['wifi','Wi-Fi · 未充电'],['plugged','Wi-Fi · 充电中'],['mobile','蜂窝数据'],['offline','无网络']],b.network)}</label>
        ${check('discover','模拟发现一张新照片',false,'保存时演示一次增量发现，不读取手机相册。')}
        </div>`,footer('保存设置'),()=>{
          const discover=checked('discover');
          if(discover&&value('scope')==='denied')return error('请先允许访问照片。');
          const phone=s.members[0];
          if((discover||checked('automatic'))&&(phone.revoked || phone.role&&phone.role!=='仅提交'))return error('请先在「成员权限」中授权我的 iPhone 提交内容。');
          s.goal=Number(value('goal'));
          Object.assign(b,{scope:value('scope'),retention:Number(value('retention')),automatic:checked('automatic'),
            wifi:checked('wifi'),charging:checked('charging'),paused:checked('paused'),network:value('network')});
          if(b.scope==='denied')b.automatic=false;
          if(b.automatic&&!phone.role)phone.role='仅提交';
          const newPhoto=discover&&demo.discoverPhoto();
          const resumed=demo.flushPhotos(), why=demo.waitReason();
          if(newPhoto) resetView();
          finish(resumed?'已自动备份 '+resumed+' 项。':
            newPhoto?'发现 '+newPhoto.name+' · '+(why||(!b.automatic?'自动备份已关闭，等待手动备份':'等待可用存储位置'))+'。':
            why?'设置已保存 · '+why:'已保存「'+s.name+'」的备份设置。');
        });
      const updateNote=()=>{
        const goal=Number(value('goal'));
        $('#msGoalNote').textContent=goal>s.locations.length?'还需添加 '+(goal-s.locations.length)+' 个独立位置。目标将为你保留。':
          goal===3?'需 3 个独立位置，其中 1 份在异地。':'不会因调低目标自动删除已有副本。';
      };
      $('[name=goal]').onchange=updateNote;
      updateNote();
    }
    function recoveryOptions(){
      const s=current(), b=s.settings;
      modal('恢复方式',`<div class="ms-stack">
        ${ticket('空间',s.name)}${toggle('passphrase','设置空间口令',b.passphrase,'独立于登录密码，改口令只重新包裹密钥。')}
        ${check('kit','已将演示恢复材料单独保存',b.kit,'新设备仍需访问存储位置和加密清单。')}
        ${note('仅演示选项，不创建真实密钥。若未设置口令且没有离线恢复材料，丢失全部设备后无法恢复。','warn')}
        </div>`,footer('保存'),()=>{
          b.kit=checked('kit');b.passphrase=checked('passphrase');
          finish(b.kit||b.passphrase?'已更新恢复方式。':'目前只能依赖已授权设备解锁。');
        });
    }

    function unlockOptions(method) {
      return `<label>选择演示方式${select('method','解锁方式',[['kit','使用离线恢复材料'],['device','由可信设备确认'],['password','输入空间口令'],['lost','没有可用的解锁材料']],method)}</label>`;
    }
    function canUnlock(method,settings,external=false) {
      if(method==='lost')return error('当前无法解锁。若所有解锁材料均丢失，内容将不可恢复。');
      if(method==='kit'&&!settings.kit)return error('此空间未保存离线恢复材料，请尝试其他方式。');
      if(method==='password'&&!settings.passphrase)return error('此空间未设置口令，请尝试其他方式。');
      if(method==='device'&&external)return error('可信设备不可用，请使用演示离线恢复材料。');
      return true;
    }
    function unlock(){
      const s=current();
      modal('解锁空间',`<div class="ms-stack">${ticket('空间',s.name)}
        ${unlockOptions('device')}${note('本次仅模拟本机解锁，不收集真实口令或恢复码。')}</div>`,
        footer('演示解锁'),()=>{
          if(!canUnlock(value('method'),s.settings))return;
          s.locked=false;
          demo.flushPhotos();
          finish('已在本机解锁。');
        });
    }

    function startCreate(){
      wizard={name:'',goal:2,locations:['nas'],settings:demo.defaults()};
      createStep(1);
    }
    function createStep(step) {
      const w=wizard, settings=w.settings;
      const missing=Math.max(0,w.goal-w.locations.length);
      const content=step===1?`
        <label>空间名称<input name="library" placeholder="例如，旅行照片" maxlength="32" value="${escape(w.name)}" required></label>
        <h3>先选择保存位置</h3>
        ${['nas','pc'].map(id=>check(id,node(id).name,w.locations.includes(id),node(id).hint+' · '+demo.reasons[node(id).state]+' · '+node(id).room+' 可用')).join('')}
        ${note('可以先保存一份。云盘默认关闭，创建后可单独添加。')}`:step===2?`
        <label>保护目标${goalSelect(w.goal)}</label>
        <label>版本与回收站保留时间${retentionSelect(settings.retention)}</label>
        <label>空间口令 · 仅演示选择${select('passphrase','空间口令',[['','请选择'],['yes','设置独立空间口令'],['no','不设置口令，使用设备密钥']],settings.explicit?settings.passphrase?'yes':'no':'')}</label>
        ${check('kit','我会独立保存离线恢复材料',!!settings.confirmed)}
        ${note('不设口令也会加密。若只依赖设备解锁，所有设备丢失后内容将无法找回。','warn')}`:`
        ${ticket('空间名称',w.name)}${ticket('保存位置',w.locations.map(id=>node(id).name).join('、'))}
        ${ticket('目标',demo.targets[w.goal]+' · '+w.goal+' 份')+ticket('保留时间',settings.retention+' 天')}
        ${ticket('解锁方式',['设备密钥',settings.passphrase?'空间口令':'',settings.kit?'离线恢复材料':''].filter(Boolean).join('、'))}
        ${missing?note('还差 '+missing+' 个独立存储位置。不会自动降低目标。','warn'):''}
        ${toggle('automatic','自动备份选中的照片',settings.automatic,'默认仅 Wi-Fi。先创建空空间，再选择要加入的内容。')}
        ${!settings.kit&&!settings.passphrase?check('risk','我已了解丢失全部设备后无法恢复'):''}`;
      modal('创建空间',`<div class="ms-stack"><div class="ms-steps">${['名称与位置','保护与恢复','确认创建'].map((name,i)=>
        `<span class="${step===i+1?'current':''}">${i+1} · ${name}</span>`).join('')}</div>${content}</div>`,
        footer(step===3?'确认创建':'下一步',step===1?'取消':'上一步',step===1?'close':'prev-'+step),()=>{
          if(step===1){
            w.name=value('library').trim();
            if(!w.name)return error('请输入空间名称。');
            if(demo.spaces.some(s=>s.name===w.name))return error('已有同名空间，请换一个名称。');
            w.locations=['nas','pc'].filter(checked);
            if(!w.locations.length)return error('至少选择一个保存位置。');
          }else if(step===2){
            if(!value('passphrase'))return error('请选择是否设置空间口令。');
            w.goal=Number(value('goal'));
            Object.assign(settings,{passphrase:value('passphrase')==='yes',explicit:true,retention:Number(value('retention')),kit:checked('kit'),confirmed:checked('kit')});
          }else{
            if($('[name=risk]')&&!checked('risk'))return error('请确认恢复风险或返回设置恢复方式。');
            settings.automatic=checked('automatic');
            demo.createSpace(w);
            if(firstUse)navigate('my-space');
            if(pendingFile)return importDialog();
            finish('已创建「'+w.name+'」。','overview');
            return;
          }
          createStep(step+1);
        });
    }
    function capacityPreview(items,space) {
      if(!items.length)return note('尚未选择文件。');
      const targets=space.locations.slice(0,space.goal);
      const writable=space.locations.filter(demo.writable).slice(0,space.goal);
      const names=[...writable,...targets.filter(t=>!writable.includes(t))].slice(0,space.goal);
      const summary=names.map(id=>node(id).name+(demo.writable(id)?'':' · '+demo.reasons[node(id).state])).join('、');
      return ticket('备份位置',summary)+ticket('单份传输',num(items.length)+' 项 · '+estimate(items))+
        ticket('预计总占用',names.length+' 份 · '+estimate(items,names.length))+
        (writable.length<space.goal?note('当前可写 '+writable.length+' 个位置，目标 '+space.goal+' 份。暂不可用的位置留待补齐。','warn'):'');
    }
    function importFile(name,size,source){
      pendingFile={name,size,source};
      if(!current())startCreate();
      else importDialog();
    }
    function importDialog(){
      const f=pendingFile;
      modal('加入空间',`<div class="ms-stack">${ticket('文件',f.name)+ticket('大小',f.size)+ticket('来自',f.source)}
        <label>保存至${spaceChoice()}</label><div class="ms-estimate" aria-live="polite"></div>
        ${note('保留来源文件。备份独立于下载任务，清除任务记录不会删除空间副本。')}
        </div>`,footer('确认加入'),()=>{
          const next=value('space');
          if(demo.spaces.find(s=>s.id===next).locked)return error('请先在「我的空间」解锁此空间。');
          if(demo.spaces.find(s=>s.id===next).items.some(item=>!item.trashed&&item.key===f.source+'/'+f.name))return error('此文件已加入该空间。');
          demo.select(next);
          const item=demo.file(f.name,f.size,f.source);
          const backup=demo.backup([item]);
          pendingFile=null;
          finish(backup.changed?'文件已加入「'+current().name+'」，已保存 '+backup.newCopies+' 份。':'已登记文件，正在等待存储位置可用。','content');
        });
      const update=()=>{
        const space=demo.spaces.find(s=>s.id===value('space'));
        $('.ms-estimate').innerHTML=space.locked?note('请先在「我的空间」解锁此空间。','warn'):capacityPreview([f],space);
        $('[type=submit]').disabled=space.locked;
        $('.ms-error').textContent='';
      };
      $('[name=space]').onchange=update;
      update();
    }
    function addItems(){
      const sampleSet=[12,4,10].map((n,i)=>({...demo.sample(n),key:'camera-'+n,
        name:['IMG_8250.HEIC','IMG_8249.HEIC','IMG_8248.JPG'][i],date:'2026-12-30',partial:false}));
      const s=current();
      const available=sampleSet.filter(a=>!s.items.some(x=>x.key===a.key&&!x.trashed));
      const allow=!demo.sourceIssue();
      const doc={name:'旅行清单.pdf',size:'846 KB',source:'本机下载'};
      const selected=()=>available.filter(a=>checkedIfPresent(a.key));
      modal('添加内容',`<div class="ms-stack">
        <h3>手机照片 · 选择演示样本</h3>
        ${!allow?note(demo.sourceIssue()+'，请检查备份设置或成员权限。','warn'):
          !available.length?note('这批示例照片已加入空间。'):
          available.map(a=>`<label class="ms-pick"><input type="checkbox" name="${a.key}" checked>
            <img src="${a.image}" alt=""><span>${a.name}<small>${demo.formats[a.kind]} · ${a.size}</small></span></label>`).join('')}
        ${root!==photos&&!s.items.some(x=>!x.trashed&&x.key===doc.source+'/'+doc.name)?check('example-file',doc.name,false,doc.source+' · '+doc.size):''}
        <div class="ms-estimate" aria-live="polite"></div>
        <small>只使用示例，保留来源文件。${allow&&!s.members[0].role?'选择照片会授权我的 iPhone 提交内容。':''}</small>
        </div>`,footer('确认加入'),()=>{
          const chosen=selected();
          if(chosen.length&&!s.members[0].role)s.members[0].role='仅提交';
          const added=[];
          for(const a of chosen){
            if(demo.add(a))added.push(s.items[0]);
          }
          if(checkedIfPresent('example-file')){
            const file=demo.file(doc.name,doc.size,doc.source);
            if(file)added.push(file);
          }
          if(!added.length)return error('请选择尚未加入的示例。');
          const {changed}=demo.backup(added);
          resetView();
          finish('已添加 '+added.length+' 项，完成首次备份 '+changed+' 项。'+
            (changed<added.length?(demo.waitReason()||'等待可用存储位置')+'。':''));
        });
      const update=()=>{
        const items=selected();
        if(checkedIfPresent('example-file'))items.push(doc);
        $('.ms-estimate').innerHTML=capacityPreview(items,s);
        $('[type=submit]').disabled=!items.length;
      };
      $('form').onchange=update;
      update();
    }

    function startRestore(item=null,version='current'){
      const ids= item ? demo.inspect(item).saved : current()?.locations || ['nas'];
      const source=ids.find(demo.usable)||ids[0];
      restore={item,version,ids,source,method:'kit',dest:'new',scope:item?'one':'sample'};
      restoreStep(1);
    }
    function restoreStep(step) {
      const r=restore, s=current(), sample=!s;
      const settings=s?.settings||demo.defaults();
      const candidates=sample?Array.from({length:12},(_,i)=>demo.sample(i+1)):r.item?[r.item]:all();
      // On a new device the backup manifest is the only catalog.
      const fromSource=()=>sample?candidates:candidates.filter(a=>demo.inspect(a).saved.includes(r.source));
      if(step===1){
        const nodes=select('source','恢复位置',r.ids.map(id=>[id,node(id).name+' · '+demo.reasons[node(id).state]]),r.source);
        modal(r.item?'取回原件':'恢复已有空间',`<div class="ms-stack">
          <div class="ms-steps"><span class="current">1 · 位置</span><span>2 · 解锁</span><span>3 · 导出</span></div>
          ${ticket('空间',s?.name||'旅行影像 · 演示备份')}
          ${r.item?ticket('文件',r.item.name)+ticket('版本',r.version==='old'?'历史版本':'当前版本'):''}
          <label>存储位置${nodes}</label><div id="msManifest"></div>
          ${check('missing-manifest','模拟清单缺失')}
          ${note('恢复只需要能访问备份位置和有效的解锁材料。未连接旧设备也可使用离线恢复材料。')}
          </div>`,footer('检查清单'),()=>{
            if(!demo.usable(r.source))return error('该位置'+demo.reasons[node(r.source).state]+'，请选择其他可访问的位置。');
            if(checked('missing-manifest'))return error('找不到有效的恢复清单。请换一个独立位置，原有内容未改动。');
            if(!fromSource().length)return error('该位置没有可恢复的完整副本。');
            restoreStep(2);
          });
        const update=()=>{
          r.source=value('source');
          $('#msManifest').innerHTML=ticket('专用目录',node(r.source).path)+ticket('清单内完整条目',num(fromSource().length)+' 项');
        };
        $('[name=source]').onchange=update;update();
      }else if(step===2){
        modal('验证解锁方式',`<div class="ms-stack">
          <div class="ms-steps"><span>1 · 位置</span><span class="current">2 · 解锁</span><span>3 · 导出</span></div>
          ${ticket('清单已核验',node(r.source).name+' · '+num(fromSource().length)+' 项')}
          ${unlockOptions(r.method)}
          ${note('这里不收集真实口令或恢复码。存储登录和内容解锁分开验证。恢复内容不会取得原空间的管理权。')}
          </div>`,footer('演示解锁','上一步','restore-prev-2'),()=>{
            r.method=value('method');
            if(!canUnlock(r.method,settings,sample))return;
            restoreStep(3);
          });
      }else{
        const items=fromSource(), item=items[0];
        const albums=[...new Set(items.filter(a=>a.kind!=='file').map(a=>a.album))];
        const scopes=[['sample','先试恢复一项 · '+item.name],
          ...(albums.length?[['album','按相册']]:[]),['dates','按日期范围'],['all','此位置全部 '+num(items.length)+' 项']];
        const dates=items.map(a=>a.date).sort();
        modal('恢复到新位置',`<div class="ms-stack">
          <div class="ms-steps"><span>1 · 位置</span><span>2 · 解锁</span><span class="current">3 · 导出</span></div>
          ${r.item?ticket(r.version==='old'?'历史原件':'原件',item.name):`<label>恢复范围${select('scope','恢复范围',scopes,r.scope)}</label>`}
          <div id="msScope"></div>
          <div id="msEstimate" aria-live="polite"></div>
          ${ticket('目标',phone?'文件 / Falcon 恢复 / 新文件夹':'下载 / Falcon 恢复 / 新文件夹')}
          ${ticket('同名文件','保留两份，不覆盖')}
          ${check('interrupt','模拟最后一项传输中断')}
          ${note('导出原始文件和清单，实况照片保留配对视频。此演示不写入系统相册，也不会创建真实文件。')}
          </div>`,footer('模拟恢复','上一步','restore-prev-3'),()=>{
            const chosen=filteredItems();
            if(!chosen.length)return error('此范围没有可恢复的内容，请检查日期或相册。');
            r.chosen=chosen;
            restoreResult(checked('interrupt'));
          });
        function filteredItems() {
          if(r.item)return [item];
          if(value('scope')==='album')return items.filter(a=>a.album===value('restore-album'));
          if(value('scope')==='dates')return items.filter(a=>a.date>=value('from') && a.date<=value('until'));
          return value('scope')==='all'?items:[item];
        }
        const updateEstimate=()=>{
          const chosen=filteredItems();
          $('#msEstimate').innerHTML=ticket('预计占用',num(chosen.length)+' 项 · '+estimate(chosen));
          $('.ms-error').textContent='';
        };
        const updateScope=()=>{
          const box=$('#msScope');
          if(!r.item)r.scope=value('scope');
          const dateField=(name,title)=>`<label>${title}<input type="date" name="${name}" min="${dates[0]}" max="${dates.at(-1)}" value="${dates.at(-1)}"></label>`;
          box.innerHTML=r.scope==='album'?`<label>相册${select('restore-album','要恢复的相册',albums.map(a=>[a,a]),albums[0])}</label>`:
            r.scope==='dates'?`<div class="ms-field-pair">${dateField('from','开始日期')}${dateField('until','结束日期')}</div>`:'';
          box.oninput=updateEstimate;
          updateEstimate();
        };
        if(!r.item)$('[name=scope]').onchange=updateScope;
        updateScope();
      }
    }
    function restoreResult(interrupted) {
      const {chosen,source,version}=restore, n=chosen.length;
      const desc=chosen[0].kind==='live'?'静态原图 + 配对视频 + 清单':version==='old'?'历史原件 + 清单':'原件 + 清单';
      modal('恢复结果',`<div class="ms-stack">
        ${interrupted?note(chosen.at(-1).name+' 传输中断。重试将跳过已通过校验的文件。','warn'):
          note(`演示完成 · ${num(n)} 项已导出并通过校验。`,'ok')}
        ${ticket('来源',node(source).name)}${ticket('目标','Falcon 恢复 / 新文件夹')}
        ${ticket('成功',num(n-Number(interrupted))+' 项')}${ticket('失败',interrupted?'1 项':'0 项')}
        ${n===1?ticket('内容',desc):''}
        </div>`,interrupted?action('close','关闭','quiet')+action('retry-restore','重试失败的 1 项','primary','restore'):
          action('close','完成','primary'));
    }

    function inspectItem(item) {
      selectedId=item.id;
      const s=current(), info=demo.inspect(item);
      const status=info.unavailable?'unavailable':info.state;
      const present=info.saved.map(id=>node(id).name);
      const preview=item.image?`<img src="${item.image}" alt="${escape(item.name)}">`:icon('file');
      const paired=item.kind==='live'?ticket('实况资源',item.partial?'已接收静态图 · 缺配对视频':'静态图 + 配对视频'):'';
      const locations=info.saved.map(id=>ticket(node(id).name,demo.usable(id)?'已核验 · 可取回':demo.reasons[node(id).state]+' · 待复核')).join('');
      modal(item.name,`<div class="ms-detail">
        <div class="ms-preview">${preview}${!info.readable&&item.image?'<span>缓存预览</span>':''}</div>
        <div class="ms-stack">
          <div class="ms-line"><h3>${demo.formats[item.kind]}</h3>
            <button class="ms-btn is-icon" type="button" data-ms="favorite" aria-label="${item.favorite?'取消收藏':'收藏'}" aria-pressed="${item.favorite}">${icon('favorite')}</button>
          </div>
          ${ticket('来自',item.source)}${ticket('时间',item.date+'  '+item.time)}
          ${ticket('大小',item.size)}${paired}
          <div class="ms-rule"></div>
          <b>${progressNames[status]} · ${present.length}/${s.goal} 份</b>
          ${present.length?ticket('上次核验 11:20',present.length+' 份 · 现在可取回 '+info.live.length+' 份'):''}
          ${locations}
          ${!present.length?note(status==='damaged'?'现有副本均未通过核验，需要从来源设备重新备份。':item.partial?'动态照片还缺配对视频，不计作完整副本。':'原件仍在来源设备上，尚未备份。','warn'):''}
          ${item.previous?action('version','查看历史版本','link','restore','',!info.readable):''}
        </div></div>`,
        symbolButton('delete','移入空间回收站','trash',item.id)+
        (['missing','short','damaged'].includes(status)?action('backup','立即备份','quiet','up',item.id):'')+
        action('restore-item','取回原件','primary','import',item.id,!info.readable),null,true);
    }
    function version(){
      const item=get(selectedId);
      modal('历史版本',`<div class="ms-stack">${ticket('文件',item.name)}
        ${ticket('当前版本',item.date+' · 已编辑')}
        ${ticket('原始版本',item.date+' · 原件')}
        ${note('选定版本将恢复到新的位置，保留当前文件及其他版本。')}</div>`,
        action('detail','返回','quiet','',selectedId)+action('old','取回原始版本','primary','restore',selectedId));
    }
    function removeItem(item,purge=false) {
      const s=current();
      modal(purge?'永久删除空间副本？':'移入空间回收站？',`<div class="ms-stack">
        ${ticket('条目',item.name)}
        ${note(purge?'仅清除此空间中不再被引用的内容。离线节点须待重连确认，来源文件保留。':
          '在空间回收站中保留 '+s.settings.retention+' 天。不会删除手机相册或下载目录中的原件。','warn')}
        ${purge?check('confirmed','确认永久清除此条目及其空间历史'):''}
        </div>`,footer(purge?'确认永久删除':'移入回收站'),()=>{
          if(purge){
            if(!checked('confirmed'))return error('请确认要永久清除该条目。');
            s.items=s.items.filter(x=>x!==item);
          }else{
            item.trashed=true;item.deletedOn='刚刚';
          }
          finish(purge?(item.copies.every(demo.usable)?'已从此空间清除。':'已移除条目，离线副本待清理。'):'已移入空间回收站。来源文件未改动。');
        });
    }
    function runBackup(id) {
      const items=id==='filtered'?filtered(root===photos):id?[get(id)]:all();
      const blocked=demo.waitReason();
      const result=demo.backup(items);
      const info=demo.summary(items);
      const text=result.changed?`新增 ${result.newCopies} 份副本，涉及 ${result.changed} 项。`:
        info.safe===info.total?'已有足够的完整副本，无需重复写入。':'没有新增副本。';
      const why=(info.missing||info.damaged)&&blocked?blocked+'。':info.short||info.missing||info.damaged?'请检查目标位置是否在线、容量充足。':info.pending?'有位置暂时不可用，保留上次核验记录。':'';
      finish(text+why);
    }
    function cleanup(){
      const s=current(), photos=all().filter(item=>item.image&&item.source==='我的 iPhone');
      const good=(s.settings.kit||s.settings.passphrase)&&!demo.sourceIssue();
      const ready=!good?0:photos.filter(item=>!item.partial&&demo.inspect(item).state==='safe').length;
      modal('释放手机空间检查',`<div class="ms-stack">
        ${ticket('来自手机的照片',num(photos.length)+' 项')}${demo.sourceIssue()?note(demo.sourceIssue(),'warn'):''}
        ${ticket('完整副本达标且可取回',num(photos.filter(x=>demo.inspect(x).state==='safe').length)+' 项')}
        ${ticket('离线恢复方式',s.settings.kit||s.settings.passphrase?'已配置':'待确认')}
        ${note(`${num(ready)} 项可进一步检查。其余 ${num(photos.length-ready)} 项请保留手机原件。`,ready?'ok':'warn')}
        <p>请先试恢复。开启 iCloud 照片时，从系统相册删除可能影响其他同步设备。Falcon 不会自动清理手机原件。</p>
        </div>`,action('close','知道了','quiet')+action('restore','先试恢复','primary','restore','',!demo.summary(photos).readable));
    }

    const actions={
      'close':()=>dialog.close(),
      'photos':()=>{message='';navigate('space-photos');},
      'dismiss':()=>{message='';render();},
      'create':()=>{pendingFile=null;startCreate();},
      'prev-2':()=>createStep(1),
      'prev-3':()=>createStep(2),
      'tab':id=>showTab(id),
      'filter':id=>showTab('content',id),
      'node':nodeSettings,
      'enable-node':enableNode,
      'restore':()=>startRestore(),
      'restore-item':id=>startRestore(get(id)),
      'restore-prev-2':()=>restoreStep(1),
      'restore-prev-3':()=>restoreStep(2),
      'retry-restore':()=>restoreResult(false),
      'backup-settings':settings,
      'lock':()=>{current().locked=true;showTab('overview');},
      'unlock':unlock,
      'recovery':recoveryOptions,
      'backup':runBackup,
      'grant':adjustMember,
      'detail':id=>inspectItem(get(id)),
      'favorite':()=>{
        const item=get(selectedId);
        item.favorite=!item.favorite;render();inspectItem(item);
      },
      'version':version,
      'old':id=>startRestore(get(id),'old'),
      'delete':id=>removeItem(get(id)),
      'purge':id=>removeItem(get(id),true),
      'undelete':id=>{
        const item=get(id);
        item.trashed=false;
        finish('已恢复 '+item.name+'。','content');
      },
      'chip':id=>{
        if(id==='all')resetView();
        filter=id;limit=24;message='';render();
      },
      'more':()=>{limit+=24;root.querySelector('[data-collection]').innerHTML=results(root===photos);},
      'cleanup':cleanup,
      'add':addItems
    };
    function handleClick(event){
      const button=event.target.closest('button[data-ms]');
      if(!button||button.disabled)return;
      const {ms,id}=button.dataset;
      actions[ms](id);
      if(!dialog.open&&!button.isConnected) {
        const replacement=[...root.querySelectorAll('[data-ms]')].find(b=>b.dataset.ms===ms && b.dataset.id===id);
        replacement?.focus({preventScroll:true});
      }
    }
    for(const host of [overview,photos]){
      host.addEventListener('click', handleClick);
      host.addEventListener('input',({target})=>{
        if(target.name!=='query')return;
        query=target.value.trim();limit=24;
        host.querySelector('[data-collection]').innerHTML=results(host===photos);
      });
      host.addEventListener('change',({target})=>{
        if(target.name==='space'){
          demo.select(target.value);resetView();message='';tab='overview';render();
        } else if(target.name==='album'){
          album=target.value;limit=24;render();
        } else if(target.name.startsWith('state-')){
          changeState(target.name.slice(6),target.value);
        }
      });
    }
    dialog.addEventListener('click',e=>{
      if(e.target===dialog){
        const rect=dialog.getBoundingClientRect();
        if(e.clientX<rect.left||e.clientX>rect.right||e.clientY<rect.top||e.clientY>rect.bottom)dialog.close();
      }else handleClick(e);
    });
    dialog.addEventListener('close',()=>{
      if(dialog.open)return;
      dialog.replaceChildren();
      onSubmit=null;pendingFile=null;
      if(initialFocus?.isConnected)initialFocus.focus({preventScroll:true});
      else if(root.getClientRects().length){
        const back=root.querySelector('[data-ms=detail][data-id="'+selectedId+'"]') || root.querySelector('button');
        back?.focus({preventScroll:true});
      }
    });
    function saveCompleted(task) {
      demo.select(task.space.id);
      const file=demo.file(task.name,task.size,task.directory);
      if(!file)return finish('下载已完成，该文件已在空间中。','content');
      const result=demo.backup([file]);
      finish('下载已完成。'+(result.changed?
        `已保存到「${current().name}」 · ${result.newCopies}/${current().goal} 份。`:
        '暂无可写位置，文件仍在下载目录中，可稍后重试备份。'),'content');
    }
    const destinations=()=>demo.spaces.filter(s=>!s.locked).map(({id,name})=>({id,name}));
    return {enter,importFile,setOnline,destinations,saveCompleted,
      previewFirst(){firstUse=true;render();}
    };
  };
})();
