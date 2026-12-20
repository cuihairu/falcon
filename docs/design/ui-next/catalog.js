// Local preview. Only explicit publications enter this directory.
function setupCatalog({screen,showScreen,message,download}) {
  const $=s=>document.querySelector(s);
  const esc=v=>String(v??'').replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
  const icon=id=>`<svg class="ico" viewBox="0 0 24 24" aria-hidden="true"><use href="#i-${id}"/></svg>`;
  const people={
    me:{name:'Falcon 用户',handle:'falcon',id:'8f2c…9a1d',bio:'记录常用的开源工具和使用笔记。',searchable:true},
    zhang:{name:'zhang',handle:'zhang',id:'100086',bio:'整理 Linux 发行版与安装指南，偏爱轻量、实用的工具。'},
    chen:{name:'chen',handle:'chen',id:'100108',bio:'分享开源设计工具和三维创作素材。'},
    wang:{name:'wang',handle:'wang',id:'100132',bio:'喜欢摄影，也喜欢整理自己的数字档案。'}
  };
  const categories=['操作系统','开发工具','设计素材','文档','其他'];
  const collections=[
    {id:'linux',owner:'zhang',name:'Linux 系统镜像',bio:'从桌面系统到轻量服务器。'},
    {id:'tools',owner:'chen',name:'开源创作工具',bio:'三维建模与图像处理。'},
    {id:'notes',owner:'me',name:'使用手册',bio:'我整理的操作指南。'}
  ];
  const scopes={private:'仅自己',public:'公开',friends:'全部好友',friend:'指定好友',group:'指定分享组',link:'仅链接'};
  const groups={'家庭共享':['zhang','wang','chen'],'项目组':['chen']};
  const entries=[];
  function sample(owner,title,file,size,category,group,description,tags,peers,version,mirror=false){
    entries.push({owner,title,file,size,category,description,tags,peers,version,mirror,
      id:String(entries.length+1),scope:'public',published:true,listed:true,indexed:true,p2sp:true,
      date:'2026-12-'+(18-entries.length),sets:group?[group]:[]});
  }
  sample('zhang','Ubuntu 24.04 LTS 桌面版','ubuntu-24.04-desktop.iso','5.7 GB','操作系统','linux','适用于 64 位电脑的长期支持版，包含图形安装向导。安装前请备份原有系统。','Linux, Ubuntu, 桌面',12,'24.04.3',true);
  sample('chen','Blender 创作工具','blender-4.3.zip','340 MB','开发工具','tools','用于建模、材质和渲染练习的桌面工具。','3D, Blender',6,'4.3');
  sample('zhang','Debian 服务器安装镜像','debian-server.iso','672 MB','操作系统','linux','精简网络安装版。安装过程中需要联网获取软件包。','Linux, Debian',0,'12.8',true);
  sample('me','Falcon 使用手册','Falcon_User_Guide.pdf','18.4 MB','文档','notes','包含下载任务、上传限速和局域网传送的操作说明。','Falcon, 指南',1,'1.0');
  sample('zhang','Linux 入门笔记','linux-notes.pdf','3.2 MB','文档','','常用命令和磁盘分区笔记。','Linux',0,'1.2');
  const likes=new Set(['1','2']),following=new Set(['zhang','chen']),editor=$('#libraryEditor');
  let page,owner='me',visitor='',selected='1',tab='',term='',category='',album='',sort='最新发布';
  const stack=[];
  const ownNav=$('.nav-item[data-screen="profile"]');
  const shareCounter=$('[data-status="分享"]');
  shareCounter.removeAttribute('data-go');
  shareCounter.onclick=()=>go('share-management',{tab:'分享链接'});
  const today=()=>new Date().toLocaleDateString('sv-SE');
  const valid=r=>r.published&&(!r.until||r.until>=today());
  const mine=r=>r.owner==='me';
  function visible(r){
    if(!valid(r))return false;
    if(r.scope==='public')return true;
    if(!mine(r)||!visitor||visitor==='guest')return false;
    return r.scope==='friends'||(r.scope==='friend'&&r.recipient===visitor)||
      (r.scope==='group'&&groups[r.group]?.includes(visitor));
  }
  const indexed=r=>valid(r)&&r.scope==='public'&&r.indexed;
  const available=r=>r.mirror||(r.p2sp&&r.peers>0);
  const canManage=()=>owner==='me'&&!visitor;
  function option(value,label,current){
    return `<option value="${esc(value)}" ${value===current?'selected':''}>${esc(label)}</option>`;
  }
  const options=(values,current)=>values.map(v=>option(v,v,current)).join('');
  function btn(label,act,id='',style=''){
    return `<button type="button" class="btn sm ${style}" data-action="${act}" data-id="${esc(id)}">${esc(label)}</button>`;
  }
  function reset(){
    term=category=album=visitor=tab='';
    sort='最新发布';
  }
  let internal=false;
  function go(next,params={}){
    stack.push({page,owner,visitor,selected,tab,term,category,album,sort});
    reset();
    restore(params);
    internal=true;
    showScreen(next,true);
    internal=false;
  }
  function restore(x){
    owner=x.owner??owner; visitor=x.visitor??''; selected=x.selected??selected;
    tab=x.tab??'';term=x.term??'';category=x.category??'';album=x.album??'';sort=x.sort??'最新发布';
  }
  function enter(name){
    page=name;
    if(!internal){
      reset();stack.length=0;
      owner=name==='resource'?'zhang':'me';selected='1';
    }
    if(name==='profile'&&owner!=='me')ownNav.classList.remove('active');
    if(screen(name)?.classList.contains('library'))draw();
  }
  const profile=id=>go('profile',{owner:id});
  function tabs(items){
    if(!tab)tab=items[0];
    return '<div class="lib-tabs">'+items.map(t=>btn(t,'tab',t,t===tab?'chosen':'ghost')).join('')+'</div>';
  }
  function who(id){
    const p=people[id];
    return `<button class="publisher" data-action="author" data-id="${id}"><span class="avatar">${esc(p.name[0].toUpperCase())}</span>${esc(p.name)}</button>`;
  }
  function updateCounts(){
    $('#followingCount').textContent=following.size;
    $('#favoritesCount').textContent=entries.filter(r=>likes.has(r.id)&&visible(r)).length;
  }
  function followButton(id){
    return btn(following.has(id)?'取消关注':'关注','follow',id,following.has(id)?'ghost':'');
  }
  function favoriteButton(id){
    const saved=likes.has(id);
    return `<button class="btn sm ghost lib-star" data-action="save" data-id="${id}" aria-pressed="${saved}" title="${saved?'取消收藏':'收藏资源'}">${icon('star')}${saved?(page==='favorites'?'取消收藏':'已收藏'):'收藏'}</button>`;
  }
  function person(id){
    const p=people[id],own=id==='me';
    return `<div class="lib-person">${who(id)}<div class="lib-copy"><small>@${esc(p.handle)} · ${p.id} · ${entries.filter(r=>r.owner===id&&r.listed&&visible(r)).length} 个可见资源</small><p>${esc(p.bio)}</p></div>${own?'':followButton(id)}${btn('查看主页','author',id)}</div>`;
  }
  const empty=text=>`<div class="lib-empty">${icon('folder')}<p>${text}</p></div>`;
  function status(r){
    if(!r.published)return r.withdrawn?'已撤销':'草稿';
    if(!valid(r))return '已过期';
    return available(r)?r.p2sp&&r.peers?r.peers+' 个来源':'镜像可用':'暂无来源';
  }
  function cards(rows){
    if(!rows.length)return empty('暂无匹配的资源');
    return '<div class="lib-grid">'+rows.map(r=>`
      <article class="lib-card">
        <div class="lib-line"><span class="lib-ext">${esc(r.file.split('.').pop().slice(0,5).toUpperCase())}</span>
        <div class="lib-copy"><button class="lib-title" data-action="detail" data-id="${r.id}">${esc(r.title)}</button>
        <small>${esc(r.category)} · ${esc(r.size)} · ${r.date}</small></div></div>
        <p>${esc(r.description||r.file)}</p>
        <div class="lib-line">${['catalog','favorites','following'].includes(page)?who(r.owner):'<span class="tag '+(available(r)?'ok':'gray')+'">'+status(r)+'</span>'}
        <div class="spacer"></div>${favoriteButton(r.id)}${btn(available(r)?'下载':'详情',available(r)?'download':'detail',r.id,available(r)?'primary':'')}</div>
      </article>`).join('')+'</div>';
  }
  function albums(rows,manage){
    const sets=collections.filter(c=>c.owner===owner&&(manage||rows.some(r=>r.sets.includes(c.id))));
    return sets.map(c=>`<div class="lib-person">${icon('folder')}<div class="lib-copy"><b>${esc(c.name)} · ${rows.filter(r=>r.sets.includes(c.id)).length} 项</b><p>${esc(c.bio)}</p></div>${manage?btn('编辑','collection',c.id):''}${btn('查看合集','album',c.id)}</div>`).join('')||empty('暂无可见合集');
  }
  function filters(){
    const users=tab==='搜索用户'||tab==='关注的人';
    const placeholder=users?'搜索昵称、用户名或 Falcon ID':'搜索资源、标签或用户';
    return `<div class="lib-line lib-filters"><input type="search" class="input" placeholder="${placeholder}" aria-label="${placeholder}"  value="${esc(term)}">
    ${users?'':`<select class="input" aria-label="资源分类" data-filter="category">${option('','全部分类',category)+options(categories,category)}</select><select class="input" aria-label="资源排序" data-filter="sort">${options(['最新发布','名称排序'],sort)}</select>`}
    ${album?btn('退出合集','album'):''}</div>`;
  }
  function profileRows(){
    return entries.filter(r=>r.owner===owner&&r.listed&&visible(r));
  }
  function results(){
    const match=v=>v.toLowerCase().includes(term.trim().toLowerCase());
    if(page==='following'&&!following.size)return empty('还没有关注任何人')+btn('发现用户','findUsers');
    if(tab==='搜索用户'||tab==='关注的人'){
      const ids=tab==='关注的人'?[...following].reverse():Object.keys(people).filter(id=>people[id].searchable!==false);
      return ids.filter(id=>{
        const p=people[id];
        return match([p.name,'@'+p.handle,p.id].join(' '));
      }).map(person).join('')||empty('没有匹配的用户');
    }
    let rows;
    if(page==='profile')rows=profileRows();
    else if(page==='favorites'){
      rows=entries.filter(r=>likes.has(r.id)&&visible(r));
      if(!rows.length)return empty('还没有收藏可见的资源')+btn('浏览公开资源','browse');
    }else if(page==='following'||tab==='关注动态')rows=entries.filter(r=>following.has(r.owner)&&indexed(r));
    else if(page==='catalog')rows=entries.filter(indexed);
    else rows=entries.filter(mine);
    if(tab==='资源合集')return albums(rows,page==='share-management');
    if(tab==='关于'){
      const p=people[owner];
      return `<div class="section-card"><h3>关于 ${esc(p.name)}</h3><p>${esc(p.bio)}</p><p>Falcon ID　${esc(p.id)}</p><p>${esc(p.site||'')}</p></div>`;
    }
    if(page==='share-management')rows=rows.filter(r=>tab==='草稿箱'?!r.published&&!r.withdrawn:tab==='分享链接'?valid(r)&&r.scope==='link':tab==='已撤销或过期'?r.withdrawn||r.published&&!valid(r):valid(r)&&r.scope!=='link');
    rows=rows.filter(r=>(!album||r.sets.includes(album))&&(!category||r.category===category)&&match([r.title,r.file,r.tags,r.description,people[r.owner].name].join(' ')));
    if(sort==='名称排序')rows.sort((a,b)=>a.title.localeCompare(b.title));
    const heading=album?'<h3>'+esc(collections.find(c=>c.id===album)?.name)+'</h3>':'';
    if(page!=='share-management')return heading+cards(rows);
    return heading+(rows.map(r=>`<div class="lib-person"><span class="lib-ext">${esc(r.file.split('.').pop().slice(0,5))}</span>
      <div class="lib-copy"><button class="lib-title" data-action="detail" data-id="${r.id}">${esc(r.title)}</button>
      <small>${esc(r.size)} · ${scopes[r.scope]} · ${status(r)}${r.until?' · '+r.until+' 到期':''}</small></div>
      ${valid(r)&&r.scope==='link'?btn('复制示例链接','copy',r.id):''}
      ${btn(valid(r)?'编辑':'继续编辑','publish',r.id)}
      ${valid(r)?btn('撤销','withdraw',r.id,'ghost danger'):''}</div>`).join('')||empty('暂无'+esc(tab)+'资源'));
  }
  function detail(r){
    const canEdit=mine(r)&&!visitor;
    if(!canEdit&&!visible(r))return empty('资源已失效或无访问权限');
    const others=entries.filter(x=>x.owner===r.owner&&x!==r&&x.listed&&visible(x));
    return `<div class="lib-hero"><div class="lib-copy"><small>${esc(r.category)} · ${r.date} ${r.version?' · v'+esc(r.version):''}</small>
    <h2>${esc(r.title)}</h2>${who(r.owner)}</div>
    ${canEdit?btn('编辑发布','publish',r.id):btn(likes.has(r.id)?'取消收藏':'收藏','save',r.id)}
    ${available(r)&&valid(r)?btn('新建下载','download',r.id,'primary'):'<span class="tag gray">'+status(r)+'</span>'}</div>
    <section class="section-card"><h3>资源介绍</h3><p class="lib-description">${esc(r.description||'暂无介绍')}</p>
    <div class="lib-line">${r.tags.split(/[,，]/).filter(t=>t.trim()).map(t=>'<span class="tag gray">'+esc(t.trim())+'</span>').join('')}</div>
    <p>${r.source?'来源说明　'+esc(r.source):''}</p></section>
    <section class="section-card"><h3>文件与来源</h3><div class="lib-line">${icon('folder')}<b>${esc(r.file)}</b><div class="spacer"></div>${esc(r.size)}</div>
    <p>P2SP　${r.p2sp?r.peers+' 个可用节点':'已关闭'}　·　镜像　${r.mirror?'可用':'未提供'}</p>
    <small>来源为模拟数据 · 未获取文件校验值</small></section>
    ${others.length?'<h3>发布者的其他资源</h3>'+cards(others):''}`;
  }
  function draw(){
    updateCounts();
    const p=people[owner],own=canManage();
    const peoplePreview=owner==='me'&&visitor;
    let title,tools='',body='';
    if(page==='profile'){
      title=peoplePreview?'访客预览':owner==='me'?'我的主页':'个人主页';
      tools=owner==='me'?`<select class="input" id="previewAs" aria-label="预览身份">${option('','本人视角',visitor)+option('guest','陌生人视角',visitor)+['zhang','wang','chen'].map(x=>option(x,x+' 的视角',visitor)).join('')}</select>`:'';
      body=`<div class="lib-hero"><span class="avatar lg">${esc(p.name[0].toUpperCase())}</span><div class="lib-copy">
        <h2>${esc(p.name)}</h2><small>@${esc(p.handle)} · ID ${p.id}</small><p>${esc(p.bio)}</p>
        <small>${profileRows().length} 个可见资源 · ${new Set(profileRows().flatMap(r=>r.sets)).size} 个合集</small></div>
        <div class="lib-line">${own?btn('编辑主页','edit')+btn('发布资源','publish','','primary'):owner==='me'?btn('退出预览','self'):followButton(owner)+btn('发消息','chat',owner,'primary')}</div></div>`;
      body+=tabs(['资源','资源合集','关于']);
    }else if(page==='following'){
      title='我的关注';
      tools=btn('发现用户','findUsers');
      body=tabs(['关注的人','关注动态']);
    }else if(page==='favorites'){
      title='我的收藏';
      tools=btn('浏览公开资源','browse');
    }else if(page==='catalog'){
      title='公开资源与用户';
      tools=btn('我的主页','self')+btn('发布资源','publish','','primary');
      body=tabs(['公开资源','搜索用户','关注动态']);
      tools=btn('我的关注','following')+btn('我的收藏','favorites')+tools;
    }else if(page==='share-management'){
      title='分享管理';
      tools=btn('我的主页','self')+btn('新建合集','collection')+btn('发布资源','publish','','primary');
      body=tabs(['已发布','分享链接','资源合集','草稿箱','已撤销或过期']);
    }else if(page==='resource'){
      title='资源详情';body=detail(entries.find(r=>r.id===selected));
    }else return;
    if(page!=='resource')body+=(!['资源合集','关于'].includes(tab)?filters():'')+'<div class="lib-results">'+results()+'</div>';
    screen(page).innerHTML=`<div class="page-head">${stack.length?btn('‹ 返回','back','','ghost'):''}<h1>${title}</h1><div class="spacer"></div>${tools}</div>${body}
      <p class="lib-note">本地预览 · 发布、关注与授权仅在本次预览中生效</p>`;
    $('[data-status="分享"]').lastChild.textContent='分享 '+entries.filter(r=>mine(r)&&valid(r)&&r.scope==='link').length;
  }
  function dialog(title,body,submit,save,extra=''){
    editor.innerHTML=`<form><div class="lib-line"><h2 id="editorTitle">${title}</h2><div class="spacer"></div>${btn('关闭','close','','ghost')}</div>
    <div class="lib-fields">${body}</div><footer>${extra}<div class="spacer"></div>${btn('取消','close')}<button class="btn primary">${submit}</button></footer></form>`;
    editor.querySelector('form').onsubmit=e=>{
      e.preventDefault();
      if(save(new FormData(e.target),e.submitter?.value)==false)return;
      editor.close();
    };
    editor.showModal();
  }
  const field=(name,label,value='',attrs='')=>`<label>${label}<input class="input" name="${name}" value="${esc(value)}" ${attrs}></label>`;
  const note=(name,label,text)=>`<label class="full">${label}<textarea class="input" name="${name}" rows="3" maxlength="1200">${esc(text)}</textarea></label>`;
  const check=(name,label,on)=>`<label class="lib-check"><input type="checkbox" name="${name}" ${on?'checked':''}>${esc(label)}</label>`;
  function editProfile(){
    const p=people.me;
    dialog('编辑个人主页',field('name','昵称',p.name,'required maxlength="32"')+field('site','个人网站',p.site,'type="url" placeholder="https://"')+
      note('bio','个人简介',p.bio)+check('searchable','允许他人搜索我的主页',p.searchable),'保存',f=>{
      p.name=f.get('name').trim()||p.name;p.site=f.get('site');p.bio=f.get('bio');p.searchable=f.has('searchable');
      $('.screen[data-screen=edit-profile] .m-group input').value=p.name;
      $('.profile-card .p-info b').textContent=p.name;
      $('.profile-card .avatar').textContent=p.name[0].toUpperCase();
      draw();
    });
  }
  function editCollection(id){
    const c=collections.find(x=>x.id===id)||{id:crypto.randomUUID(),owner:'me'};
    const mineRows=entries.filter(mine);
    dialog('资源合集',field('name','合集名称',c.name,'required maxlength="50"')+note('bio','合集介绍',c.bio)+
      '<div class="full">选择资源 · 访客只看得到已授权且展示在主页的条目</div>'+mineRows.map(r=>check(r.id,r.title,r.sets.includes(c.id))).join(''),'保存',f=>{
      c.name=f.get('name');c.bio=f.get('bio');
      if(!id)collections.push(c);
      for(const r of mineRows)r.sets=r.sets.filter(x=>x!==c.id).concat(f.has(r.id)?[c.id]:[]);
      go('share-management',{tab:'资源合集'});
    });
  }
  const files=Array.from(screen('completed').querySelectorAll('tbody tr'),tr=>({file:tr.cells[0].textContent,size:tr.cells[1].textContent}));
  function publish(id,source){
    const existing=entries.find(x=>x.id===id&&mine(x));
    const r=existing||{scope:'private',sets:[],category:'其他',tags:'',...source};
    const choices=[...(r.file?[r]:[]),...files.filter(x=>x.file!==r.file)];
    dialog(existing?'编辑发布':'发布资源',`
      <label>选择已完成文件<select class="input" name="pick">${option('','请选择',null)}${choices.map((x,i)=>option(String(i),x.file,r.file===x.file?String(i):null)).join('')}</select></label>
      <label>或从本机选择<input type="file" name="local"></label>
      ${field('title','资源名称',r.title||r.file,'required maxlength="100"')}
      <label>分类<select class="input" name="category">${options(categories,r.category)}</select></label>
      ${note('description','资源介绍',r.description)}
      ${field('tags','标签（逗号分隔）',r.tags)}${field('version','版本',r.version)}
      <label class="full">来源说明<input class="input" name="source" value="${esc(r.source)}" placeholder="可选，填写公开来源或项目名称，请勿填写私密链接"></label>
      <label>可见范围<select class="input" name="scope">${Object.entries(scopes).map(([k,v])=>option(k,v,r.scope)).join('')}</select></label>
      ${field('until','有效期至（留空永久）',r.until,'type="date" min="'+today()+'"')}
      <label>指定好友<select name="recipient" class="input">${options(['zhang','wang','chen'],r.recipient)}</select></label>
      <label>选择分享组<select name="group" class="input">${options(Object.keys(groups),r.group)}</select></label>
      <div class="full">资源合集</div>
      ${collections.filter(c=>c.owner==='me').map(c=>check('set-'+c.id,c.name,r.sets.includes(c.id))).join('')}
      <div class="full">展示与分发</div>
      ${check('listed','展示在个人主页',r.listed)}${check('indexed','允许公开搜索',r.indexed)}
      ${check('p2sp','允许 P2SP 加速',r.p2sp)}${check('relay','允许授权节点协助分发',r.relay)}
      <small class="full">仅使用文件名和大小。启用 P2SP 时模拟一个在线来源，关闭后仅展示介绍。不会实际上传文件。</small>
      <div class="full danger" role="alert"></div>`,'确认发布',(f,mode)=>{
      const file=choices[f.get('pick')]||local;
      if(!file||!f.get('title').trim()){editor.querySelector('[role=alert]').textContent='请选择文件并填写资源名称';return false;}
      const scope=f.get('scope'),published=mode!=='draft';
      const record={id:r.id||crypto.randomUUID(),owner:'me',title:f.get('title').trim(),description:f.get('description'),tags:f.get('tags'),version:f.get('version'),
        file:file.file,size:file.size,source:f.get('source'),category:f.get('category'),date:today(),scope,published,group:f.get('group'),recipient:f.get('recipient'),
        listed:f.has('listed'),indexed:f.has('indexed'),p2sp:f.has('p2sp'),relay:f.has('relay'),peers:f.has('p2sp')?1:0,until:f.get('until'),
        sets:collections.filter(c=>c.owner==='me'&&f.has('set-'+c.id)).map(c=>c.id)};
      if(existing)entries.splice(entries.indexOf(existing),1);
      entries.unshift(record);
      go('share-management',{tab:!published?'草稿箱':scope==='link'?'分享链接':'已发布'});
    },!existing?.published?'<button class="btn sm" value="draft">保存草稿</button>':'');
    const form=editor.querySelector('form'),el=form.elements;
    let local;
    el.local.onchange=()=>{
      const file=el.local.files[0];
      if(!file)return;
      local={file:file.name,size:(file.size/1048576).toFixed(2)+' MB'};
      el.pick.value='';el.title.value=file.name;
    };
    el.pick.onchange=()=>{local=null;el.local.value='';el.title.value=choices[el.pick.value]?.file||'';};
    function permissions(){
      const scope=el.scope.value;
      el.group.parentElement.hidden=scope!=='group';
      el.recipient.parentElement.hidden=scope!=='friend';
      el.indexed.disabled=scope!=='public';
      el.listed.disabled=['private','link'].includes(scope);
      el.relay.disabled=!el.p2sp.checked;
    }
    el.scope.onchange=()=>{
      permissions();
      el.listed.checked=!el.listed.disabled;
      el.indexed.checked=false;
    };
    el.p2sp.onchange=permissions;
    permissions();
  }
  function handle(e){
    const b=e.target.closest('[data-action]');
    if(!b)return;
    const {action,id}=b.dataset;
    const r=entries.find(x=>x.id===id);
    switch(action){
      case 'back':{
        const x=stack.pop();restore(x);
        internal=true;showScreen(x.page,true);internal=false;return;
      }
      case 'following':case 'favorites':return go(action);
      case 'findUsers':return go('catalog',{tab:'搜索用户'});
      case 'browse':return go('catalog');
      case 'self':return profile('me');
      case 'author':return go('profile',{owner:id,visitor:id==='me'?visitor:''});
      case 'chat':return message(id);
      case 'edit':return editProfile();
      case 'collection':return editCollection(id);
      case 'publish':return publish(id);
      case 'close':return editor.close();
      case 'follow':following.has(id)?following.delete(id):following.add(id);break;
      case 'save':likes.has(id)?likes.delete(id):likes.add(id);break;
      case 'detail':return go('resource',{owner:r.owner,selected:id,visitor});
      case 'download':if(available(r)&&valid(r)&&(visible(r)||mine(r)&&!visitor))download(r);return;
      case 'withdraw':return dialog('撤销发布','<p class="full">'+esc(r.title)+' 将从主页和搜索移除，示例链接失效。保留本地文件，已下载的副本无法收回。</p>','确认撤销',()=>{
        r.published=false;r.withdrawn=true;likes.delete(id);draw();
      });
      case 'copy':{
        const link='https://preview.invalid/share/'+id;
        if(!navigator.clipboard){b.textContent=link;return;}
        navigator.clipboard.writeText(link).then(()=>b.textContent='已复制示例链接').catch(()=>b.textContent=link);
        return;
      }
      case 'album':album=id;tab=page==='profile'?'资源':'已发布';break;
      case 'tab':tab=id;album='';break;
    }
    if(action==='tab'||action==='album')category=term='';
    draw();
  }
  for(const root of document.querySelectorAll('.library')){
    root.addEventListener('click',handle);
    root.addEventListener('input',e=>{
      if(!e.target.matches('.lib-filters input'))return;
      term=e.target.value;root.querySelector('.lib-results').innerHTML=results();
    });
    root.addEventListener('change',e=>{
      if(e.target.id==='previewAs'){visitor=e.target.value;album=term=category='';draw();}
      if(e.target.dataset.filter){
        if(e.target.dataset.filter==='category')category=e.target.value;else sort=e.target.value;
        draw();
      }
    });
  }
  editor.onkeydown=e=>e.stopPropagation();
  document.querySelectorAll('.friend-row .f-info b,.g-members .chip').forEach(el=>{
    const id=el.textContent.trim();
    if(!Object.hasOwn(people,id))return;
    const b=document.createElement('button');
    b.className='lib-title';b.textContent=id;b.title='查看个人主页';b.onclick=()=>profile(id);
    el.replaceChildren(b);
  });
  screen('completed').querySelectorAll('tbody tr').forEach((tr,i)=>{
    const b=document.createElement('button');
    b.className='btn sm ghost';b.textContent='发布';b.onclick=()=>publish('',files[i]);
    tr.lastElementChild.append(b);
  });
  screen('cloud').querySelectorAll('tbody tr').forEach(tr=>{
    const b=document.createElement('button');
    b.className='btn sm ghost';b.textContent='发布预览';
    b.onclick=()=>publish('',{file:tr.cells[0].textContent,size:tr.cells[1].textContent});
    tr.lastElementChild.append(b);
  });
  document.addEventListener('publish-file',e=>publish('',e.detail));
  const accountForm=screen('edit-profile');
  accountForm.querySelector('.m-foot .primary').onclick=()=>{
    const p=people.me;
    p.name=accountForm.querySelector('.m-group input').value.trim()||p.name;
    $('.profile-card .p-info b').textContent=p.name;
    $('.profile-card .avatar').textContent=p.name[0].toUpperCase();
    showScreen('account');
  };
  updateCounts();
  return {enter,profile,isPublicProfile:()=>internal && owner!=='me'};
}
