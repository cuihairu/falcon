// Offline fixtures. No network, filesystem or credential access.
window.createTransferDemo = function(api) {
  'use strict';
  const $=s=>document.querySelector(s);
  const escape=s=>String(s).replace(/[&<>"']/g,c=>'&#'+c.charCodeAt(0)+';');
  const opts=(items,selected)=>items.map(t=>`<option ${t===selected?'selected':''}>${escape(t)}</option>`).join('');
  const btn=(id,label,primary=false)=>`<button id="${id}" class="btn ${primary?'primary':''}">${label}</button>`;
  const foot=(id,label)=>`<div class="dxfoot">${btn('cancel'+id,'取消')}${btn(id,label,true)}</div>`;
  const field=(label,id,value,type='text')=>`<label>${label}<input class="input" id="${id}" type="${type}" value="${escape(value)}" required></label>`;
  const select=(label,id,values,current)=>`<label>${label}<select class="input" id="${id}">${opts(values,current)}</select></label>`;
  const val=id=>$('#'+id).value.trim();
  const on=(id,fn)=>$('#'+id).onclick=fn;
  function tabs(root,labels,i,change){
    root.innerHTML=labels.map((label,k)=>`<button aria-pressed="${i===k}">${label}</button>`).join('');
    [...root.children].forEach((b,k)=>b.onclick=()=>change(k));
  }
  function notify(text,open){
    const el=$('#dxNotice');
    el.textContent=text;el.hidden=false;
    if(open){
      const link=document.createElement('button');
      link.textContent='查看任务';link.onclick=()=>{el.hidden=true;open();};
      el.append(link);
    }
    clearTimeout(el.timer); el.timer=setTimeout(()=>el.hidden=true,open?8000:3600);
  }
  document.body.insertAdjacentHTML('beforeend','<div id="dxNotice" role="status" hidden></div>');
  function finish(id,action){
    on('cancel'+id,api.back);
    on(id,()=>{if(api.blocked())return notify('当前设备不可用，请恢复连接后重试');action();});
  }
  const plans=[
    {name:'默认队列',start:'08:00',end:'20:00',days:[0,1,2,3,4,5,6],max:3,cap:0,scheduled:false},
    {name:'夜间大文件',start:'23:00',end:'07:00',days:[0,1,2,3,4],max:2,cap:12,scheduled:true}
  ];
  let planIndex=1;
  function syncPlans(){
    document.querySelectorAll('.dx-filter').forEach(el=>{
      const old=el.value;
      el.innerHTML='<option value="">全部队列</option>'+opts(plans.map(p=>p.name),old);
      el.onchange=()=>api.list(el.value);
    });
    const old=$('#sendPlan').value;
    $('#sendPlan').innerHTML=opts(plans.map(p=>p.name),old);
  }
  const period=p=>p.scheduled?p.start+' – '+p.end+(p.start>p.end?' · 次日':''):'随时执行';
  function planPage(index){
    planIndex=index;
    const fresh=index===plans.length;
    const p=fresh?{...plans[1],name:''}:plans[index];
    const count=q=>api.tasks().filter(t=>(t.plan||plans[0].name)===q.name).length;
    $('#plans').innerHTML=`<div class="dxcols"><div class="dxbox dxlist"><h3>我的队列</h3>
      ${plans.map((q,i)=>`<button aria-pressed="${i===index}"><b>${escape(q.name)}</b><span>${count(q)} 项任务 · ${q.scheduled?q.start+' 启动':'立即执行'}</span></button>`).join('')}
      </div><div class="dxbox">
      <div class="dxline">${fresh?field('队列名称','planName','新队列'):`<h3>${escape(p.name)}</h3>${btn('viewPlan','查看任务 · '+count(p))}`}</div>
      <label class="dxcheck"><input type="checkbox" id="timed" ${p.scheduled?'checked':''}>按计划运行</label>
      <fieldset id="planTime"><legend>每周重复</legend><div class="dxdays">${[...'一二三四五六日'].map((d,i)=>`<label><input type="checkbox" ${p.days.includes(i)?'checked':''}><span>${d}</span></label>`).join('')}</div>
      <div class="dxpair">${field('开始时间','timeStart',p.start,'time')}${field('结束时间','timeEnd',p.end,'time')}</div></fieldset>
      <div class="dxpair">${field('同时下载任务数','maxPlan',p.max,'number')}${field('限速 MB/s · 0 不限速','ratePlan',p.cap,'number')}</div>
      <div class="dxnote" id="planNote"></div><div class="dxfoot">${btn('revertPlan',fresh?'取消':'还原')}${btn('savePlan','保存计划',true)}</div></div></div>`;
    document.querySelectorAll('#plans .dxlist button').forEach((b,i)=>b.onclick=()=>planPage(i));
    if(!fresh)on('viewPlan',()=>api.list(p.name));
    const read=()=>({...p,name:fresh?val('planName'):p.name,scheduled:$('#timed').checked,
      days:[...document.querySelectorAll('.dxdays input')].flatMap((c,i)=>c.checked?[i]:[]),
      start:val('timeStart'),end:val('timeEnd'),max:+val('maxPlan'),cap:+val('ratePlan')});
    function preview(){
      const q=read();
      $('#planTime').disabled=!q.scheduled;
      $('#planNote').textContent=period(q)+' · 手动暂停的任务保持暂停';
      $('#savePlan').disabled=!q.name||(fresh&&plans.some(t=>t.name===q.name))||!Number.isInteger(q.max)||q.max<1||q.cap<0||!val('ratePlan')||(q.scheduled&&(!q.days.length||!q.start||!q.end||q.start===q.end));
    }
    $('#plans').oninput=preview;preview();
    on('revertPlan',()=>planPage(fresh?0:index));
    on('savePlan',()=>{
      const q=read();plans[index]=q;
      for(const task of api.tasks())if(task.plan===q.name&&task.follow)task.hold=q.scheduled?'计划 '+q.start:'';
      syncPlans();api.refresh();planPage(index);notify('计划已保存 · 当前演示会话');
    });
  }
  on('newPlan',()=>planPage(plans.length));

  const feeds=[
    [{name:'Linux 发行版',path:'https://example.org/linux.xml',match:'Ubuntu',enabled:true},{name:'开源软件更新',path:'https://example.org/releases.xml',match:'',enabled:false}],
    [{name:'NAS 种子目录',path:'/volume1/incoming',match:'.torrent',enabled:true}]
  ];
  const history=[];
  let feedTab=0;
  const sample=[['Ubuntu Desktop.iso','Ubuntu Server.iso','Fedora.iso'],['镜像合集.torrent','桌面系统.torrent','未完成.part']];
  function imports(i=0){
    const k=feedTab,rows=feeds[k],f=rows?.[i]||{name:'',path:'',match:'',enabled:true};
    $('#newFeed').hidden=k===2;
    $('#newFeed').textContent=k?'＋ 添加目录':'＋ 添加订阅';
    $('#feeds').innerHTML='<div class="dxtabs"></div><div id="feedBody"></div>';
    tabs($('#feeds .dxtabs'),['RSS 订阅','监控目录','导入记录'],k,n=>{feedTab=n;imports();});
    if(k===2){
      $('#feedBody').innerHTML='<div class="dxbox"><h3>最近导入</h3>'+ (history.map(t=>`<div class="dxline">${escape(t.name)}<span>${escape(t.result)}</span></div>`).join('')||'<p>暂无导入记录。选择订阅或目录，预览匹配项后导入。</p>')+'</div>';return;
    }
    const r=rows[i];
    $('#feedBody').innerHTML=`<div class="dxcols"><div class="dxbox dxlist"><h3>${k?'监控位置':'订阅源'}</h3>
      ${rows.map((v,j)=>`<button aria-pressed="${j===i}"><b>${escape(v.name)}</b><span>${escape(v.device||(k?nas:local))} · ${v.enabled?'已启用':'已停用'} · ${v.last||'尚未检查'}</span></button>`).join('')}</div>
      <div class="dxbox"><div class="dxline"><h3>${k?'目录监控':'订阅设置'}</h3><label class="dxcheck"><input id="feedOn" type="checkbox" ${f.enabled?'checked':''}>启用</label></div>
      <div class="dxpair">${field('名称','feedName',f.name)}${select('执行设备','feedDevice',['本机','书房 NAS'],f.device||(k?'书房 NAS':'本机'))}</div>
      ${field(k?'目录路径':'RSS 地址','feedUrl',f.path)}
      <div class="dxpair">${field('包含关键词','inc',f.match)}${field('排除关键词','exc',f.exclude||'')}</div>
      <div id="feedPreview" class="dxnote"></div>
      <div class="dxfoot">${btn('feedTry','导入匹配项')}${btn('feedSave','保存设置',true)}</div></div></div>`;
    document.querySelectorAll('#feedBody .dxlist button').forEach((b,j)=>b.onclick=()=>imports(j));
    function preview(){
      let matches=[];
      const labels=sample[k].map(name=>{
        const reason=name.endsWith('.part')?'写入中':!name.toLowerCase().includes(val('inc').toLowerCase())||val('exc')&&name.toLowerCase().includes(val('exc').toLowerCase())?'已排除':history.some(t=>t.name===name&&t.result==='已导入')?'已导入':'匹配';
        if(reason==='匹配')matches.push(name);
        return `<div class="dxline">${name}<b>${reason}</b></div>`;
      });
      $('#feedPreview').innerHTML='<strong>匹配预览 · 示例数据</strong>'+labels.join('');
      $('#feedTry').disabled=!matches.length||!$('#feedOn').checked;
      return matches;
    }
    $('#feedBody').oninput=preview;preview();
    function save(add){
      if(!val('feedName')||!(k?/^(\/|[A-Za-z]:)/:/^https?:\/\/.+/).test(val('feedUrl')))return notify('请填写名称和有效的'+(k?'目录路径':'RSS 地址'));
      const names=add?preview():[];
      const device=val('feedDevice');
      rows[i]={name:val('feedName'),path:val('feedUrl'),match:val('inc'),exclude:val('exc'),enabled:$('#feedOn').checked,device,last:add?'刚刚 · 新增 '+names.length:f.last};
      names.forEach(name=>{api.add({name,device,directory:device===nas?remote:localPath,url:'https://example.org/'+encodeURIComponent(name)});history.unshift({name,result:'已导入'});});
      api.refresh();imports(i);notify(add?'已导入 '+names.length+' 项':'设置已保存');
    }
    on('feedTry',()=>api.blocked()?notify('设备不可用'):save(true));on('feedSave',()=>save(false));
  }
  on('newFeed',()=>imports(feeds[feedTab].length));

  const local='本机',nas='书房 NAS',remote='/volume1/downloads';
  $('#sendTarget').innerHTML=`<div class="dxpair dx-destinations">${select('执行设备','sendDevice',[local,nas,'客厅 NAS · 离线'])}${select('加入队列','sendPlan',[])}${select('完成后加入空间','sendSpace',[])}</div>
    <div class="dxline"><span id="targetNote"></span>${btn('ruleLink','命名规则')}</div>`;
  syncPlans();
  on('ruleLink',api.rules);
  $('#namingRules').innerHTML=`<div class="dxbox"><h3>按扩展名归档</h3>
    <div class="dxpair">${field('匹配扩展名','suffix','iso, img')}${field('子目录','folderRule','系统镜像')}</div>
    <div class="dxpair">${field('文件名模板','nameRule','{name}.{ext}')}${select('同名处理','conflictRule',['询问','自动编号','跳过'])}</div>
    ${field('试算文件名','exampleRule','Ubuntu.iso')}<div class="dxnote" id="ruleResult"></div>${btn('applyRule','保存规则',true)}</div>`;
  const readRule=()=>({ext:val('suffix').toLowerCase().split(',').map(x=>x.trim()),folder:val('folderRule'),pattern:val('nameRule'),conflict:val('conflictRule')});
  let rule=readRule();
  function resolve(name,r,path){
    const dot=name.lastIndexOf('.');
    const ext=dot>0?name.slice(dot+1):'';
    const match=!!ext&&r.ext.includes(ext.toLowerCase());
    return {conflict:r.conflict,name:match?r.pattern.replaceAll('{name}',()=>name.slice(0,dot)).replaceAll('{ext}',()=>ext):name,
      directory:path.replace(/\/$/,'')+(match?'/'+r.folder:''),match};
  }
  function rulePreview(){
    const r=readRule(),v=resolve(val('exampleRule'),r,'Downloads');
    const invalid=[r.folder,r.pattern,v.name].some(s=>!s||/[/\\:*?"<>|]|^\.+$/.test(s));
    $('#applyRule').disabled=invalid;
    $('#ruleResult').textContent=invalid?'请检查目录或文件名中的非法字符':(v.match?'命中规则':'默认目录')+' · '+v.directory+'/'+v.name;
  }
  $('#namingRules').oninput=rulePreview;rulePreview();
  on('applyRule',()=>{rule=readRule();targetPreview();notify('规则已保存');});
  let localPath=api.dest.value,serial=100;
  const selectedPlan=()=>plans.find(p=>p.name===val('sendPlan'));
  function targetPreview(){
    const v=resolve(api.filename.value,rule,api.dest.value),d=val('sendDevice');
    $('#targetNote').textContent=d.includes('离线')?'未送达 · 设备离线，请恢复连接后重试':
      (d===nas?'可用 1.8 TB · ':'')+period(selectedPlan())+' · '+v.directory+'/'+v.name;
  }
  function switchDevice(){
    const isLocal=val('sendDevice')===local;
    if(!api.dest.readOnly)localPath=api.dest.value;
    api.dest.value=isLocal?localPath:remote;api.dest.readOnly=!isLocal;
    api.dest.nextElementSibling.disabled=!isLocal;targetPreview();
  }
  $('#sendDevice').onchange=switchDevice;
  $('#sendPlan').onchange=targetPreview;
  for(const el of [api.url,api.filename,api.dest])el.addEventListener('input',targetPreview);
  document.querySelectorAll('.sendNas').forEach(b=>b.onclick=()=>{api.show('add-task');$('#sendDevice').value=nas;switchDevice();});

  function details(t,i){
    $('#detailTabs').classList.add('dxtabs');
    tabs($('#detailTabs'),['概览','来源与分段','连接管理','传输记录'],i,k=>details(t,k));
    $('#taskFields').hidden=i!==0;
    const out=$('#detailExtra'),vol=api.formatVolume;
    const live=t.state==='下载中'&&!api.blocked();
    const actual=()=>live?Math.min(t.limit||12,8):0;
    const summary=()=>`目标 ${t.limit||12} 路 · 实际 ${actual()} 路${!live?' · 当前未传输':actual()<(t.limit||12)?' · 服务端上限 8 路':''}`;
    out.innerHTML='';
    if(i===1){
      if(t.origin==null||t.p2p==null){out.textContent='此任务暂无来源明细';return;}
      out.innerHTML=`<div class="dxnote">${summary()}</div><div class="dxdata"><b>来源</b><b>有效数据</b><b>速度</b><b>重传示例</b>
        ${[t.origin,t.p2p].map((n,k)=>`<span>${k?'P2P':'原站'}</span><span>${vol(n)}</span><span>${(n/(t.origin+t.p2p||1)*(live?t.live||0:0)).toFixed(1)} MB/s</span><span>${n?k?'768 KB':'2 MB':'—'}</span>`).join('')}</div>
        <div class="dxline"><b>文件分段</b>${t.progress}% 已完成</div><div class="dxpieces">${Array.from({length:100},(_,j)=>`<i class="${j<t.progress?'done':j<t.progress+actual()?'busy':''}"></i>`).join('')}</div>
        <div class="dxkey"><i class="done"></i>完成 <i class="busy"></i>传输中 <i></i>等待</div>`;
    }else if(i===2){
      out.innerHTML='<label>目标连接数<input type="range" min="1" max="16" value="'+(t.limit||12)+'"></label><div class="dxnote"></div>慢分段由引擎自动接管。';
      const slider=out.querySelector('input');
      slider.oninput=()=>{t.limit=+slider.value;out.querySelector('.dxnote').textContent=summary();};slider.oninput();
    }else if(i===3){
      out.innerHTML=`<div class="dxline">执行设备<b>${escape(t.device||local)}</b></div><div class="dxline">加入队列<b>${escape(t.plan||plans[0].name)}</b></div><div class="dxnote">${escape(t.hold||t.state)} · ${t.progress}% ${t.receipt?' · #'+t.receipt:''}</div>`;
      if(t.space) {
        const line=document.createElement('div');
        line.className='dxline';
        line.textContent='完成后加入空间 · '+t.space.name;
        if(t.state!=='已完成'&&api.tasks().includes(t)){
          const simulate=document.createElement('button');
          simulate.className='btn sm';
          simulate.textContent='模拟下载完成';
          simulate.disabled=api.blocked();
          simulate.onclick=()=>api.completeForSpace(t);
          line.append(simulate);
        }
        out.append(line);
      }
    }
  }

  function valid(s){
    try{return /^https?:\/\/\S+$/i.test(s)&&!!new URL(s).hostname;}catch{return false;}
  }
  function refreshLink(task){
    const box=$('#refresh-linkBody'),t=task?.state==='失败'?task:api.tasks().find(x=>x.state==='失败');
    if(!t){box.innerHTML='暂无失败任务'+btn('returnLink','返回下载');on('returnLink',()=>api.list());return;}
    box.innerHTML=`<h3>刷新下载地址</h3><div class="dxline"><b>${escape(t.name)}</b>已下载 ${api.formatVolume((t.origin||0)+(t.p2p||0))} · ${t.progress}%</div>
      ${field('新下载地址','replacement','https://example.org/new/'+encodeURIComponent(t.name),'url')}
      ${select('模拟校验结果','identity',['文件一致','无法确认','文件已变化'])}<div id="checkLink" class="dxnote"></div>${foot('resumeLink','继续原任务')}`;
    function preview(){
      const same=$('#identity').selectedIndex===0,ok=valid(val('replacement'));
      $('#checkLink').textContent=!ok?'请输入有效的 HTTP 或 HTTPS 地址':same?'校验通过 · 保留现有分段，从 '+t.progress+'% 继续':'无法安全续传。保留原任务和已下载数据，另建副本。';
      $('#resumeLink').disabled=!ok;$('#resumeLink').textContent=same?'继续原任务':'另建任务';
    }
    box.oninput=preview;preview();
    finish('resumeLink',()=>{
      if($('#identity').selectedIndex){
        api.show('add-task');api.url.value=val('replacement');api.url.dispatchEvent(new Event('input'));
        api.filename.value=t.name.replace(/(\.[^.]+)?$/,' (副本)$1');targetPreview();return;
      }
      t.url=val('replacement');t.state='下载中';delete t.failure;api.list();notify('已更新地址，保留 '+t.progress+'% 进度');
    });
  }
  function batch(){
    const box=$('#batch-addBody');
    box.innerHTML=`<div class="dxline"><h3>批量添加</h3>本机 · 默认队列</div>
      <label>每行一个下载地址<textarea class="input" rows="4" id="links">https://example.org/Fedora.iso
https://example.org/manual.pdf
https://example.org/manual.pdf
https://example.org/Ubuntu.img
无效地址</textarea></label><div id="batchList"></div>${foot('addBatch','添加')}`;
    let items=[];
    const checked=()=>items.filter((v,i)=>$('#pick'+i).checked);
    function count(){
      const n=checked().length;
      $('#addBatch').disabled=!n;$('#addBatch').textContent='添加 '+n+' 项';
    }
    function preview(){
      const seen=new Set(api.tasks().map(t=>t.name));
      items=val('links').split(/\r?\n/).map(s=>s.trim()).filter(Boolean).map(url=>{
        const file=valid(url)?new URL(url).pathname.split('/').pop():'';
        const v=resolve(file,rule,localPath);
        const issue=!file?'地址无效':seen.has(v.name)?'同名或重复':'可添加';
        seen.add(v.name);return {...v,url,issue};
      });
      $('#batchList').innerHTML=items.map((v,i)=>`<label class="dxcheck"><input id="pick${i}" type="checkbox" ${v.issue==='可添加'?'checked':'disabled'}><span>${escape(v.name?v.directory+'/'+v.name:v.url)}</span><b>${v.issue}</b></label>`).join('');
      count();
    }
    $('#links').oninput=preview;$('#batchList').onchange=count;preview();
    finish('addBatch',()=>{const list=checked();list.forEach(v=>api.add(v));api.list();notify('已添加 '+list.length+' 项');});
  }
  function media(){
    const box=$('#media-choiceBody');
    box.innerHTML=`<h3>选择媒体版本</h3><div class="dxline">season-01.m3u8 · 12:30<span>本机</span></div>
    <div class="dxpair">${select('画质','quality',['1080p','720p','2160p'])}${select('音轨','audioTrack',['普通话','英语'])}
    ${select('字幕','caption',['简体中文','英文','无'])}${select('输出格式','container',['MP4','MKV'])}</div>
    <label class="dxcheck"><input id="merge" type="checkbox" checked>模拟设备已安装合并组件</label>
    <div id="mediaNote" class="dxnote"></div>${foot('addMedia','添加下载')}`;
    const name=()=>['season-01',val('quality'),val('audioTrack'),val('caption')==='无'?'无字幕':val('caption')+'字幕'].join(' - ')+'.'+val('container').toLowerCase();
    function preview(){
      const msg=!$('#merge').checked?'缺少合并组件，请先在执行设备安装。':api.tasks().some(t=>t.name===name())?'此版本已在任务列表中':'';
      $('#mediaNote').textContent=msg||name();$('#addMedia').disabled=!!msg;
    }
    box.oninput=preview;preview();
    finish('addMedia',()=>{api.add({name:name(),url:"https://example.com/season-01.m3u8",directory:localPath,device:local});api.list();});
  }
  return {
    skipped:()=>notify('已按规则跳过同名文件'),
    ready(){
      if(val('sendDevice').includes('离线')){notify('设备离线，已保留表单');return false;}
      return true;
    },
    output:()=>resolve(api.filename.value.trim()||'新任务',rule,api.dest.value),
    submit(name,url){
      const device=val('sendDevice'),p=selectedPlan(),receipt=++serial;
      const space=api.destinations().find(s=>s.id===val('sendSpace'));
      api.add({name,url,device,receipt,space,directory:this.output().directory,plan:p.name,follow:true,hold:p.scheduled?'计划 '+p.start:''});
      notify(device+' · 已接收 #'+receipt+' · '+p.name,()=>api.locate(receipt));
    },
    enter(name,task,tab){
      if(name==='queue-plan')planPage(planIndex);
      if(name==='auto-import')imports();
      if(name==='task-detail'&&task)details(task,tab);
      if(name==='refresh-link')refreshLink(task);
      if(name==='batch-add')batch();
      if(name==='media-choice')media();
      if(name==='add-task'){
        switchDevice();
        const spaces=api.destinations();
        $('#sendSpace').replaceChildren(new Option(spaces.length?'不加入':'请先创建空间',''),...spaces.map(s=>new Option(s.name,s.id)));
        $('#sendSpace').disabled=!spaces.length;
      }
    }
  };
};
