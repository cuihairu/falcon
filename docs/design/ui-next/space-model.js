/* Shared in-memory fixtures. Only a complete item on a distinct storage target counts.
   Opening the prototype again starts a new session. No device, account or storage APIs. */
(() => {
  const samples = [675764, 417074, 1266810, 459225, 2662116, 210186,
    1680140, 386025, 1535162, 457882, 237272, 1532771,
    1366919, 417173, 355423, 1323550, 3408744, 355465, 1107717, 3757144];
  const albums = ['山间假日', '海边漫步', '雪山与星空', '周末随拍'];
  const formats = {photo:'照片',live:'实况照片',video:'视频',file:'文件'};
  const templates = {
    nas: {name:'书房 NAS', icon:'nas', hint:'RAID 5 · 局域网', room:'1.8 TB', path:'/volume1/Falcon', online:true},
    pc: {name:'工作电脑', icon:'pc', hint:'本机磁盘 · 家中', room:'128 GB', path:'D:/Falcon', online:false},
    cloud: {name:'异地云盘', icon:'cloud', hint:'异地 · 仅保存密文', room:'640 GB', path:'私有存储桶 / 归档', online:true}
  };
  const targets = ['','单份保存','跨设备保护','异地保护'];
  const roles = ['仅提交','仅预览','读取原件','保管密文','管理策略','移入回收站','永久清除'];
  const variants = ['ok','offline','quota','expired','limited','damaged'];
  const reasons = {ok:'在线', offline:'离线', quota:'空间不足', expired:'授权过期', limited:'限流中', damaged:'副本损坏'};
  const defaults = () => ({
    automatic:false, wifi:true, charging:false, scope:'limited', retention:30, passphrase:false,
    kit:true, paused:false, network:'wifi'
  });
  function sample(index) {
    const i = index % samples.length;
    const stamp = new Date(Date.UTC(2026,11,29 - Math.floor(index/6) * 3,18 - index%6, 48 - index%5*8));
    const date = stamp.toISOString().slice(0,10);
    const time = stamp.toISOString().slice(11,16);
    const kind = i%6===0 ? 'live' : i%6===3 ? 'video' : 'photo';
    const name = 'IMG_' + (8246 - index) + (kind==='video'?'.MOV':i%4===2?'.JPG':'.HEIC');
    // Interleave the three backup states so the latest photos show each condition.
    const unprotected = index===0 || (index>=20 && index<39);
    const single = index===2 || (index>=40 && index<99);
    return {
      id:'asset-'+index, name, date, time, kind, album:albums[Math.floor(i/6)],
      image:'space-photos/'+samples[i]+'.jpg', source:'我的 iPhone', favorite:index===1||index===8,
      size:kind==='video'?(52+i*3)+' MB':(kind==='live'?'8.6':(2.5+i/10).toFixed(1))+' MB',
      copies: unprotected ? [] : single ? ['nas'] : ['nas','pc'],
      partial:index===0, previous:index===1, duration:'0:'+(18+i), trashed:false
    };
  }
  function create({empty=false}={}) {
    const devices = Object.fromEntries(Object.entries(templates).map(([id,entry]) =>
      [id,{...entry,id,state:entry.online?'ok':'offline'}]));
    const spaces = [];
    let active;
    let serial = 0;
    function createSpace({name,goal=2,locations=['nas'],settings={}}) {
      active = {id:'library-'+(++serial),name,goal,locked:false,locations:[...locations],settings:{...defaults(),...settings},
        items:[],members:[{name:'我的 iPhone',role:settings.automatic?'仅提交':'',icon:'mobile'},
          {name:'家庭平板',role:'',icon:'tablet'}]};
      spaces.push(active);
      return active;
    }
    if(!empty) {
      createSpace({name:'家庭照片', locations:['nas','pc'], settings:{automatic:true}});
      active.members[1].role='仅预览';
      active.items = Array.from({length:1000},(_,i)=>sample(i));
      active.items.push({...sample(1001),trashed:true,deletedOn:'昨天'});
    }
    const files = () => active ? active.items.filter(item=>!item.trashed) : [];
    const usable = id => ['ok','quota'].includes(devices[id].state);
    const writable = id => devices[id].state==='ok';
    function inspect(item) {
      const saved = [...new Set(item.copies)].filter(id=>devices[id].state!=='damaged');
      const damaged = item.copies.length>0 && !saved.length;
      const live = saved.filter(usable);
      const meets = ids => ids.length>=active.goal && (active.goal<3 || ids.includes('cloud'));
      const state = damaged ? 'damaged' : !saved.length ? 'missing' : !meets(saved) ? 'short' : !meets(live) ? 'pending' : 'safe';
      return {saved, live, state, readable:live.length>0, unavailable:!live.length && saved.length>0};
    }
    function summary(items=files()) {
      const stats = {total:items.length,readable:0,missing:0,damaged:0,pending:0,short:0,safe:0,unavailable:0};
      for(const item of items) {
        const result = inspect(item);
        stats[result.state]++;
        if (result.readable) stats.readable++;
        if (result.unavailable) stats.unavailable++;
      }
      return stats;
    }
    function add(item) {
      if(active.items.some(x=>!x.trashed && x.key && x.key===item.key)) return false;
      active.items.unshift({...item,id:'new-'+(++serial),copies:[],trashed:false,favorite:false});
      return true;
    }
    function file(name,size,source) {
      const kind=/\.(mp4|mov|m4v|webm|mkv)$/i.test(name)?'video':/\.(png|jpe?g|webp|heic)$/i.test(name)?'photo':'file';
      const item={key:source+'/'+name,name,size,source,kind,date:'2026-12-30',time:'09:41',album:'下载成品'};
      if(!add(item))return null;
      return active.items[0];
    }
    function sourceIssue() {
      const phone=active.members[0];
      if(phone.revoked)return '来源设备的提交授权已撤销';
      if(phone.role && phone.role!=='仅提交')return '来源设备没有提交权限';
      if(active.settings.scope==='denied')return '照片访问权限已关闭';
      return '';
    }
    function waitReason() {
      const s=active.settings;
      if(sourceIssue())return sourceIssue();
      if(s.paused)return '已手动暂停';
      if(s.network==='offline')return '手机网络已断开';
      if(s.wifi && s.network==='mobile')return '等待 Wi-Fi';
      if(s.charging && s.network!=='plugged')return '等待充电';
      return '';
    }
    // Imported samples have a stable source identity even when their display name changes.
    function discoverPhoto() {
      if(sourceIssue())return;
      const n=++serial;
      const photo=sample(2+6*(n%3));
      add({...photo, name:'IMG_'+(8250+n)+'.JPG',key:'photo-'+n,kind:'photo',date:'2026-12-31',
        time:'09:41',incoming:true});
      return active.items[0];
    }
    function flushPhotos() {
      if(active.locked || !active.settings.automatic || waitReason())return 0;
      const queued=files().filter(a=>a.incoming && !a.copies.length);
      return backup(queued).changed;
    }
    // Confirmed targets are distinct backends, never protocol aliases.
    function backup(items) {
      const result = {newCopies:0,changed:0,waiting:0};
      for (const item of items) {
        if(item.trashed || !active.items.includes(item)) continue;
        const {saved,live} = inspect(item);
        if(!live.length && (saved.length || (item.source==='我的 iPhone' && waitReason()))) {
          result.waiting++;
          continue;
        }
        const before = saved.length;
        for (const id of active.locations) {
          if(saved.length>=active.goal)break;
          if(!writable(id) || saved.includes(id))continue;
          saved.push(id);
        }
        if(saved.length>before) {
          item.copies = saved;
          item.incoming=false;
          item.partial=false;
          result.newCopies+=saved.length-before;
          result.changed++;
        }
        if(saved.length<active.goal)result.waiting++;
      }
      return result;
    }
    return {
      devices, spaces, targets, formats, roles, reasons, variants, defaults, createSpace, sample, summary, inspect,
      get current(){return active;},
      select(id){active=spaces.find(x=>x.id===id)||active;},
      files, file, add, backup, sourceIssue, waitReason, usable, writable, discoverPhoto, flushPhotos
    };
  }
  window.createSpaceDemoState = create;
})();
