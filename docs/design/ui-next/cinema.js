// Static fixtures only. No filesystem, API keys or network requests.
window.setupCinema=function(show,configure){
  const $=s=>document.querySelector(s);
  const root=$('#cinema'),settings=$('#scraping'),search=$('#filmSearch');
  const films=[
    ['远星来信','2026','科幻 · 116 分钟','在极夜的最后一天，山顶的观测站收到一封来自未来的信。','movie-2026.mkv','#143962','#ec9569'],
    ['山野之间','2025','自然纪录片 · 2 季','沿四季更替的足迹，走入雪线下的原始森林。','nature-4k-s01e03.mp4','#116453','#f9da88'],
    ['潮汐以南','2024','剧情 · 99 分钟','一位灯塔守望者回到阔别多年的小岛。','Tides.2024.mkv','#004462','#74d7da'],
    ['落日航线','2025','冒险 · 104 分钟','一场横跨沙海的飞行，寻找消失的古城。','Sunset.2025.mp4','#892f44','#ffa94b'],
    ['夜行电台','2023','悬疑 · 97 分钟','深夜的城市里，一个久已停播的频道再次响起。','Radio.2023.mkv','#371e63','#da88c5'],
    ['雪线','2024','旅行 · 82 分钟','两名摄影师在冬季穿越北方群山。','Snow.2024.mkv','#1a4054','#dae8e2']
  ];
  const state={local:true,online:false,movies:false,series:false,auto:false,art:false};
  const enabled=i=>state.online&&(i===1?state.series:state.movies);
  let tab=0,scene=0,current=-1,season=1,confirmed='',language='简体中文';
  const stars=new Set();
  let scanMessage='';
  function simulateImport(){
    const movie=enabled(0)&&state.auto;
    const series=enabled(1)&&state.auto;
    const count=Number(movie)+Number(series);
    const target=[movie?'电影库':'',series?'电视剧库':''].filter(Boolean).join('、');
    scanMessage=scene===2?'离线 · 文件已入库，未联网。':
      !count?'未触发在线匹配 · 请检查授权及自动匹配设置。':
      target+' · 模拟查询 '+count+' 次 · '+(state.art?'同时获取海报':'仅获取文字资料')+'。其余库未联网。';
    draw();
  }
  function art(i,wide=false){
    const [, , , , ,sky,light]=films[i],w=wide?800:200,h=wide?220:280,x=w*(wide?.73:.5),y=h*.35;
    const id='art'+i+(wide?'wide':'');
    const seq=(n,fn)=>Array.from({length:n},(_,k)=>fn(k)).join('');
    const hills=seq(4,k=>{
      const count=w/10;
      const ridge=seq(count+1,j=>j*10+','+Math.round(h*(.58+k*.102)+18*Math.sin(j*.38+k+i)+11*Math.cos(j*.19+i*k)+5*Math.sin(j*8))+' ');
      return '<polygon fill="#091627" opacity="'+(.24+k*.13)+'" points="0,'+h+' '+ridge+w+','+h+'"/>';
    });
    const city=seq(16,j=>'<rect x="'+j*14+'" y="'+(122+Math.sin(j*12)*39)+'" width="12" height="200" fill="#170f39"/>');
    return `<svg aria-hidden="true" viewBox="0 0 ${w} ${h}" preserveAspectRatio="xMidYMid slice">
      <defs><linearGradient id="${id}" x2="0" y2="1"><stop stop-color="${sky}"/><stop offset=".66" stop-color="${light}"/><stop offset="1" stop-color="${sky}"/></linearGradient></defs>
      <rect width="100%" height="100%" fill="url(#${id})"/>
      ${seq(w/2,j=>`<circle cx="${j*71%w}" cy="${(j*j+7*j)%137}" r="${j%5?.55:1}" fill="white" opacity=".65"/>`)}
      <circle cx="${x}" cy="${y}" r="${wide?52:27+i*3}" fill="#fff6cb" opacity=".91"/>
      ${i===0?`<ellipse cx="${x}" cy="${y}" rx="${wide?127:65}" ry="9" fill="none" stroke="#fff5da" stroke-width="2" transform="rotate(-18 ${x} ${y})"/>`:''}
      ${i===4&&!wide?city:hills}
      ${i===2||i===5?`<path fill="${sky}" d="M0 177H${w}V300H0Z"/>${seq(20,j=>`<path stroke="white" opacity=".35" d="M${x-25+17*Math.sin(j)} ${180+j*4}h${50-j*2}"/>`)}`:''}
    </svg>`;
  }
  const button=(id,label,primary=false)=>`<button class="btn ${primary?'primary':''}" id="${id}">${label}</button>`;
  const on=(id,fn)=>{const el=$('#'+id);if(el)el.onclick=fn;};
  function toggle(key,label,desc){
    return `<div class="filmSetting"><div><b>${label}</b><small>${desc}</small></div>
      <button role="switch" class="filmSwitch" id="film-${key}" aria-label="${label}" aria-checked="${state[key]}"></button></div>`;
  }
  function config(){
    settings.innerHTML=toggle('local','本地识别','读取同目录 NFO 与海报，无需联网。')+
      toggle('online','在线刮削',state.online?'仅授权的库可查询在线资料。':'已关闭 · 不发送查询，不下载图片。')+
      (state.online?`<div class="dxnote">模拟提供商 · TMDB<br>只发送片名、年份、季集或作品 ID，不发送路径、下载链接和视频内容。关闭后停止新查询，保留已有资料。</div>
      <div class="dxline"><b>允许联网的媒体库</b><small>家庭录像始终仅本地</small></div>
      ${toggle('movies','电影库','影片简介、年份与演员')+toggle('series','电视剧库','季集信息与单集简介')}
      <label>资料语言<select class="input" id="filmLang"><option>简体中文</option><option>繁體中文</option><option>English</option></select></label>
      ${toggle('auto','入库时自动匹配','关闭时仅手动查询。')+toggle('art','下载在线图片','仅对已授权的库获取海报和背景图。')}`:
      '<p class="dxnote">开启后还需逐个授权媒体库。家庭录像仅在本地处理。</p>')+
      '<div class="dxfoot">'+button('seeFilms','返回片库',true)+'</div>';
    for(const key of Object.keys(state))on('film-'+key,()=>{
      state[key]=!state[key];
      if(!state.online)Object.assign(state,{movies:false,series:false,auto:false,art:false});
      scanMessage='';config();draw();$('#film-'+key).focus();
    });
    if($('#filmLang')){$('#filmLang').value=language;$('#filmLang').onchange=e=>language=e.target.value;}
    on('seeFilms',()=>show('cinema'));
  }
  function title(i){return i===0&&confirmed?confirmed:films[i][state.local?0:4];}
  function draw(){
    const q=search.value.trim().toLowerCase(),detail=current>=0;
    const items=films.map((_,i)=>i).filter(i=>[true,i!==1,i===1,stars.has(i),i===0&&!confirmed][tab]&&
      [title(i),films[i][4],films[i][1]].some(s=>s.toLowerCase().includes(q)));
    const i=detail?current:items[0];
    let html=`<div class="dxline"><div class="dxtabs">${['推荐','电影','电视剧','收藏','待识别'].map((t,k)=>`<button data-tab="${k}" aria-pressed="${tab===k}">${t}</button>`).join('')}</div>
      <div class="row">${button('filmImport','模拟入库')}<select id="filmDemo" class="input" aria-label="模拟片库状态">${['示例片库','空片库','网络离线'].map((t,k)=>`<option ${scene===k?'selected':''}>${t}</option>`).join('')}</select></div></div>`;
    if(scanMessage)html+='<div class="dxnote" role="status" id="filmScanStatus">'+scanMessage+'</div>';
    if(scene===2)html+='<div class="dxnote">网络离线 · 暂停在线查询，仍可浏览本地文件。</div>';
    if(scene===1||i===undefined){
      html+=`<div class="dxbox filmBlank"><h3>${scene===1?'片库还是空的':q?'没有匹配的影片':tab===3?'还没有收藏':'没有待识别的文件'}</h3>
      <p>${scene===1?'下载完成的视频会出现在这里。':'试试查看全部影片。'}</p>${button('filmReset',scene===1?'载入示例影片':'显示全部')}</div>`;
    }else{
      const [name,year,genre,plot,file]=films[i],known=state.local||i===0&&confirmed;
      if(detail)html+=button('filmBack','‹ 返回片库');
      if(detail||tab===0&&!q){
        html+=`<div class="filmHero">${known?art(i,true):''}<div>
        <small>${known?(confirmed&&i===0?'手动匹配':state.local?'本地资料':'')+'　/　'+year+'　·　'+genre:'本地文件'}</small>
        <h2>${title(i)}</h2><p>${known?plot:'本地识别已关闭。可在刮削设置中重新开启。'}</p>
        ${button('filmOpen',detail?'▶ 播放':'查看详情',true)} ${button('filmStar',stars.has(i)?'★ 已收藏':'☆ 收藏')}</div></div>`;
      }
      if(detail){
        html+=`<div class="dxbox"><div class="dxline"><b>${file}</b><span>${enabled(i)?'已授权 · '+language:'仅本地'}</span></div>
         <p role="status" id="filmStatus"></p>`;
        if(i===1)html+=`<div class="dxtabs">${[1,2].map(k=>`<button data-season="${k}" aria-pressed="${season===k}">第 ${k} 季</button>`).join('')}</div>
          ${[1,2,3].map(k=>`<div class="dxline">第 ${k} 集 · ${['峡谷','湿地','林海','群岛','冰原','河流'][(season-1)*3+k-1]}<span>${season===1&&k===3?'已入库':'暂未入库'}</span></div>`).join('')}`;
        if(i===0)html+=`<div class="dxline"><span>${confirmed?'已锁定 · '+confirmed:'示例文件名不明确，请核对匹配结果。'}</span>${button('filmMatch',enabled(i)?'重新匹配':'设置在线匹配')}</div><div id="filmCandidates"></div>`;
        html+='</div>';
      }else{
        html+=`<div class="dxline"><h3>${q?'搜索结果':tab===0?'最近入库':['','电影','电视剧','我的收藏','待识别'][tab]} · ${items.length}</h3><small>${state.online?'在线刮削 · '+[state.movies,state.series].filter(Boolean).length+' 个库已授权':'在线刮削已关闭'}</small></div>
          <div class="filmGrid">${items.map(j=>`<button data-film="${j}"><span>${state.local||!j&&confirmed?art(j):'VIDEO'}<em>${j===1?'剧集':'电影'}</em></span><b>${title(j)}</b><small>${state.local?films[j][1]:'本地文件'}</small></button>`).join('')}</div>`;
      }
    }
    root.innerHTML=html;
    $('#filmDemo').onchange=e=>{scene=e.target.selectedIndex;scanMessage='';current=-1;draw();};
    on('filmImport',()=>{if(scene===1)scene=0;simulateImport();});
    root.querySelectorAll('[data-tab]').forEach(b=>b.onclick=()=>{current=-1;tab=+b.dataset.tab;draw();});
    root.querySelectorAll('[data-season]').forEach(b=>b.onclick=()=>{season=+b.dataset.season;draw();});
    root.querySelectorAll('[data-film]').forEach(b=>b.onclick=()=>{current=+b.dataset.film;season=1;draw();$('#content').scrollTop=0;});
    on('filmReset',()=>{search.value='';scene=tab=0;current=-1;draw();});
    on('filmBack',()=>{current=-1;draw();});
    on('filmOpen',()=>{if(detail)$('#filmStatus').textContent='模拟播放 · '+films[i][4];else{current=i;draw();}});
    on('filmStar',()=>{if(stars.has(i))stars.delete(i);else stars.add(i);draw();});
    on('filmMatch',()=>{
      if(!enabled(i))return configure();
      if(scene===2){$('#filmStatus').textContent='离线，恢复后可重试';return;}
      $('#filmCandidates').innerHTML='<label>模拟匹配候选<select class="input" id="filmPick"><option>远星来信</option><option>远星来信 · 特别版</option></select></label>'+button('filmConfirm','确认并锁定',true);
      on('filmConfirm',()=>{confirmed=$('#filmPick').value;draw();});
    });
  }
  search.oninput=()=>{current=-1;draw();};
  on('filmConfig',configure);
  config();draw();
};
