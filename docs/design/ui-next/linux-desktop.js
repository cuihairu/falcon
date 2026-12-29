// All data and actions stay in this page. One queue, multiple desktop layouts.
(() => {
  const $=s=>document.querySelector(s);
  const profiles={
    ubuntu:['Ubuntu · GNOME','活动','顶部面板与左侧 Dock，点击鹰标打开任务菜单。','#bd400a','#ff8545','#ea551b','#852351','#2b113c'],
    gnome:['GNOME','活动','默认预览无状态图标的环境，使用窗口内操作和活动概览。','#215fc1','#8fbaff','#649cff','#395daf','#442472'],
    plasma:['Kubuntu · KDE Plasma','◆   应用程序','底部浮动面板，任务按钮与系统托盘分开。','#096fa9','#77c7fb','#44c7ef','#30507d','#43216c'],
    xfce:['Xubuntu · Xfce','应用程序','紧凑的顶栏通知区与底部快捷启动栏。','#245f9a','#91c8ff','#4fa8ed','#2e6296','#102b4e'],
    mate:['Ubuntu MATE','应用程序　位置　系统','上面板放指示器，下方窗口列表用于恢复 Falcon。','#466b24','#a7d477','#96be60','#436d47','#172d2f'],
    cinnamon:['Ubuntu Cinnamon','☰　菜单','底部任务列表与通知区，深色窗口标题栏。','#467b29','#9fda7a','#7abe4f','#27534b','#15222b'],
    lxqt:['Lubuntu · LXQt','☰　应用','紧凑底栏与轻量窗口，保留文字任务按钮。','#196994','#80cfea','#47bbe1','#276891','#1a2847'],
    dde:['深度桌面 · DDE','启动器','底部居中 Dock，右侧状态图标展开操作菜单。','#155bb9','#82bbff','#5b99ff','#3758cb','#402082']
  };
  const scene=$('.scene'),picker=$('#desktop'),available=$('#available');
  const panel=$('#popup'),indicator=$('#indicator'),win=$('.app-window');
  let running=true,jobs=[],finished=0;
  for(const [id,[name]] of Object.entries(profiles))picker.add(new Option(name,id));
  function menu(open){
    panel.hidden=!(open&&available.checked&&running);
    indicator.setAttribute('aria-expanded',String(!panel.hidden));
  }
  function theme(){
    const dark=document.documentElement.dataset.mode==='dark';
    const [, , ,light,night,glow,sky,end]=profiles[picker.value];
    for(const [k,v] of Object.entries({accent:dark?night:light,glow,sky,night:end}))document.documentElement.style.setProperty('--'+k,v);
    $('#mode').textContent=dark?'切换浅色':'切换深色';
  }
  function selectProfile(){
    const id=picker.value;
    const [name,launcher,desc]=profiles[id];
    scene.className='scene '+id+(['plasma','cinnamon','lxqt','dde'].includes(id)?' bottom':'');
    $('#desktopName').textContent=name;
    $('#description').textContent=desc;
    $('#launcher').textContent=launcher;
    $('#clock').textContent=['ubuntu','gnome'].includes(id)?'12 月 30 日　13:41':'13:41';
    $('#workspaces').hidden=!['mate','xfce','lxqt','plasma'].includes(id);
    $('#task').hidden=id==='dde';
    available.checked=id!=='gnome';
    theme();
    win.classList.remove('maximized');
    showWindow(true);
    availability();
  }
  new ResizeObserver(()=>scene.style.setProperty('--scene-height',scene.offsetHeight+'px')).observe(scene);
  picker.onchange=selectProfile;
  $('#mode').onclick=()=>{
    const root=document.documentElement;
    root.dataset.mode=root.dataset.mode==='dark'?'light':'dark';theme();
  };
  function availability(){
    indicator.hidden=!available.checked||!running;
    $('.fallback').hidden=available.checked;
    if(!available.checked&&running)showWindow(true);
    $('#close').title=available.checked?'隐藏到状态图标':'退出 Falcon';
    menu(available.checked&&scene.clientWidth>750);
  }
  available.onchange=availability;
  function showWindow(visible){
    if(visible)running=true;
    win.hidden=!visible;
    $('#restore').hidden=visible;
    $('#restore span').textContent=running?'恢复 Falcon':'打开 Falcon';
    $('#dockApp').classList.toggle('running',running);
    $('#showApp').textContent=visible?'隐藏主窗口':'显示主窗口';
    indicator.hidden=!running||!available.checked;
    menu(false);
  }
  function samples(state){
    jobs=[];
    finished=state==='done'?3:0;
    if(state==='active'||state==='paused'){
      jobs=[
        {name:'ubuntu-24.04.3-desktop-amd64.iso',pct:57,size:'5.7 GB',speed:10.7},
        {name:'fedora-workstation-live.x86_64.iso',pct:35,size:'2.7 GB',speed:3.9},
        {name:'source-code.tar.gz',pct:72,size:'463 MB',speed:1.2,paused:true}
      ];
      if(state==='paused')jobs.forEach(j=>j.paused=true);
    }
    if(!running)showWindow(true);
    render();
  }
  function setPaused(paused){
    jobs.forEach(j=>j.paused=paused);render();
  }
  function render(){
    const active=jobs.filter(j=>!j.paused),paused=jobs.length-active.length;
    const speed=active.reduce((n,j)=>n+j.speed,0);
    const state=active.length?'active':paused?'paused':finished?'done':'idle';
    const summary=active.length?active.length+' 项下载中 · '+(speed?speed.toFixed(1)+' MB/s':'连接中'):paused?paused+' 项已暂停':finished?finished+' 项已完成':'暂无下载任务';
    $('#menuSummary').textContent=$('#summary').textContent=summary;
    indicator.title='Falcon · '+summary;indicator.setAttribute('aria-label',indicator.title);
    const badge=$('.status');
    badge.hidden=state==='idle';
    badge.textContent=({active:'↓',paused:'Ⅱ',done:'✓'})[state]||'';
    badge.style.setProperty('--badge',({active:'#1560bf',paused:'#996008',done:'#147344'})[state]||'transparent');
    for(const b of document.querySelectorAll('[data-state]'))b.setAttribute('aria-pressed',String(b.dataset.state===state));
    $('#pause').disabled=!active.length;$('#resume').disabled=!paused;
    $('#pause').textContent='全部暂停（'+active.length+'）';
    $('#resume').textContent='继续已暂停任务（'+paused+'）';
    $('#batch').hidden=!jobs.length;
    $('#batch').textContent=active.length?'全部暂停':'全部继续';
    $('#batch').onclick=()=>setPaused(!!active.length);
    const queue=$('#queue');queue.replaceChildren();
    if(!jobs.length){
      const empty=document.createElement('div');empty.className='empty';
      empty.innerHTML='<img src="falcon.svg" width="52" alt=""><b></b><a class="action"></a>';
      empty.querySelector('b').textContent=finished?'下载已完成':'还没有下载任务';
      const link=empty.querySelector('a');
      link.href='index.html?screen='+(finished?'completed':'discovery');
      link.textContent=finished?'查看已完成文件':'资源搜索';
      queue.append(empty);
    }
    for(const j of jobs){
      const row=document.createElement('div');row.className='job';
      row.innerHTML='<span class="ext"></span><div class="body"><strong></strong><progress max="100"></progress><small class="flex"><span></span><span class="push"></span></small></div><button class="action"></button>';
      row.querySelector('.ext').textContent=j.name.split('.').pop().slice(0,4).toUpperCase();
      const title=row.querySelector('strong');title.textContent=title.title=j.name;
      const meter=row.querySelector('progress');meter.value=j.pct;meter.setAttribute('aria-label',j.name);
      meter.style.setProperty('--bar',j.paused?'var(--muted)':'var(--accent)');
      row.querySelector('small span').textContent=j.pct+'% · '+j.size;
      row.querySelector('.push').textContent=j.paused?'已暂停':j.speed?j.speed+' MB/s':'连接中';
      const b=row.querySelector('button');b.textContent=j.paused?'继续':'暂停';
      b.onclick=()=>{j.paused=!j.paused;render();};queue.append(row);
    }
  }
  for(const b of document.querySelectorAll('[data-state]'))b.onclick=()=>samples(b.dataset.state);
  scene.addEventListener('click',e=>{
    if(!e.target.closest('#indicator,#popup'))menu(false);
  });
  indicator.onclick=()=>menu(panel.hidden);
  indicator.oncontextmenu=e=>{e.preventDefault();menu(true);};
  $('#pause').onclick=()=>setPaused(true);$('#resume').onclick=()=>setPaused(false);
  $('#showApp').onclick=()=>showWindow(win.hidden);
  $('#minimize').onclick=()=>showWindow(false);
  $('#maximize').onclick=()=>{win.classList.toggle('maximized');menu(false);};
  for(const b of [$('#task'),$('#dockApp'),$('#restore')])b.onclick=()=>showWindow(true);
  const exit=$('#exitDialog');
  $('#quit').onclick=()=>{exit.returnValue='';exit.showModal();};
  $('#close').onclick=()=>available.checked?showWindow(false):$('#quit').click();
  exit.onclose=()=>{
    if(exit.returnValue==='exit'){running=false;showWindow(false);}
    if(exit.returnValue==='min')showWindow(false);
  };
  for(const b of document.querySelectorAll('.add'))b.onclick=()=>$('#addDialog').showModal();
  $('#cancel').onclick=()=>$('#addDialog').close();
  $('#create').onsubmit=e=>{
    e.preventDefault();
    const url=new URL($('#url').value);
    const name=url.protocol==='magnet:'?'磁力链接任务':url.pathname.split('/').pop()||url.hostname||'新下载任务';
    jobs.unshift({name,pct:0,size:'等待元数据',speed:0});
    $('#create').reset();$('#addDialog').close();showWindow(true);render();
  };
  document.addEventListener('keydown',e=>{if(e.key==='Escape'&&!document.querySelector('dialog[open]'))menu(false);});
  const params=new URLSearchParams(location.search);
  picker.value=Object.hasOwn(profiles,params.get('desktop'))?params.get('desktop'):'ubuntu';
  if(params.get('mode')==='dark')document.documentElement.dataset.mode='dark';
  selectProfile();samples('active');
})();
