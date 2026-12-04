'use strict';
const $=s=>document.querySelector(s), all=s=>[...document.querySelectorAll(s)], fps=24, clamp=(n,a,b)=>Math.max(a,Math.min(b,n)), uid=()=>crypto.randomUUID(), esc=t=>String(t).replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
const icons={prev:'M16 5L8 12l8 7 M5 5v14',next:'M8 5l8 7-8 7 M19 5v14',play:'M8 5l11 7-11 7z',pause:'M8 5v14 M16 5v14',split:'M4 4l15 16 M4 20L19 4 M5 13a3 3 0 1 0 .1 0 M5 5a3 3 0 1 0 .1 0',del:'M3 6h18 M9 6V3h6v3 M6 6l1 15h10l1-15 M10 10v7 M14 10v7',undo:'M9 5L4 10l5 5 M4 10h9a7 7 0 0 1 7 7',redo:'M15 5l5 5-5 5 M20 10h-9a7 7 0 0 0-7 7'};
const icon=k=>'<svg class="icon" viewBox="0 0 24 24" aria-hidden="true"><path d="'+icons[k]+'"/></svg>';
const assets=[['lake','雾湖初醒'],['ridge','山脊远眺'],['forest','林间天光'],['valley','山野生息'],['peak','雪峰夜色'],['dusk','落日余晖'],['mist','密林深处']];
const names=['片段画布 · 第一集','自由画布 · 山林拾景'], groups=[[0,1,2,3,4,5],[2,6,3,5]], num=n=>String(n).padStart(2,'0');
const tc=f=>[Math.floor(f/86400),Math.floor(f/1440)%60,Math.floor(f/24)%60,f%24].map(num).join(':');
let board=Number(localStorage.getItem('nord-board'))===1?1:0,proj,undo=[],redo=[],active,ver=2,sf=30,markIn=0,markOut=192,pf=147,selected,tab='current',play='',raf=0,origin=0,from=0,zoom=100,drag=null,trim=null;
const clip=(a,t,start,len,v=2)=>({id:uid(),a,t,start,len,v,src:0,scale:100,rot:0,x:0,y:0,gain:75});
function initial(){const ids=groups[board],tracks=[{id:'v2',type:'v',name:'叠加画面'},{id:'v1',type:'v',name:'主画面'},{id:'a1',type:'a',name:'环境声'},{id:'a2',type:'a',name:'配乐'}];let end=0;const clips=ids.map((a,i)=>{const len=[120,150,108,128,112,126][i],c=clip(a,'v1',end,len);end+=len;return c});const overlay=clip(ids[2],'v2',280,72);overlay.scale=42;overlay.x=24;overlay.y=20;return {tracks,clips:[...clips,overlay,clip('air','a1',0,end),clip('score','a2',48,end-60)],aliases:{}}}
function openBoard(){stop();proj=JSON.parse(localStorage.getItem('nord-cut-5-'+board)||'null')||initial();active=groups[board][0];ver=2;tab='current';undo=[];redo=[];pf=Math.min(147,length());selected=(proj.clips.find(c=>c.t==='v1'&&c.start<=pf&&pf<c.start+c.len)||proj.clips.find(c=>c.t==='v1'))?.id;sf=30;markIn=0;markOut=192;$('#search').value='';$('#canvasName').textContent=names[board];render()}
function save(){localStorage.setItem('nord-cut-5-'+board,JSON.stringify(proj));$('#saved').textContent='已存于本机'}
function change(fn,msg){stop();undo.push(JSON.stringify(proj));if(undo.length>50)undo.shift();redo=[];fn();pf=clamp(pf,0,length());save();render();status(msg)}
function travel(back){const take=back?undo:redo,give=back?redo:undo;if(!take.length)return;stop();give.push(JSON.stringify(proj));proj=JSON.parse(take.pop());pf=Math.min(pf,length());save();render();status(back?'已撤销':'已重做')}
const alias=a=>a==='air'?'山谷风声':a==='score'?'北境 · 弦乐':proj.aliases[a]||assets[a][1], length=()=>Math.max(0,...proj.clips.map(c=>c.start+c.len)),span=()=>Math.round(Math.max(768,Math.ceil((length()+24)/96)*96)*100/Math.min(100,zoom)),chosen=()=>proj.clips.find(c=>c.id===selected),media=a=>'media/'+assets[a][0],tint=v=>v===1?'sepia(.2) saturate(.78) contrast(1.12)':'none';
function status(t){$('#status').textContent=t||'就绪'}
function makeDeck(k,title){return '<section class="deck" aria-label="'+title+'"><div class="stage"><div class="frame"><div class="frameBound" id="'+k+'frame"></div></div></div><div class="deckInfo"><strong id="'+k+'name"></strong><span class="clock" id="'+k+'tc"></span></div><input class="seek" type="range" min="0" step="1" id="'+k+'seek" aria-label="'+title+'播放头"><div class="transport">'+(k==='s'?'<button class="io" data-m="in" title="标记入点 I">I</button>':'')+['prev','play','next'].map((b,i)=>'<button data-k="'+k+'" data-b="'+b+'" title="'+['后退一帧','播放或暂停','前进一帧'][i]+'">'+icon(b)+'</button>').join('')+(k==='s'?'<button class="io" data-m="out" title="标记出点 O">O</button>':'')+'</div></section>'}
$('#decks').innerHTML=makeDeck('s','原素材监视器')+makeDeck('p','时间线监视器');
for(const k of ['undo','redo','split','del'])$('#'+k).innerHTML=icon(k);
function pick(a,v){stop();active=a;ver=v;sf=0;markIn=0;markOut=192;pool();sync()}
function pool(){const group=findPoolAssets();$('#count').textContent=group.length+' 项';all('[data-tab]').forEach(b=>b.classList.toggle('on',b.dataset.tab===tab));$('#pool').innerHTML=group.map(a=>{const v=tab==='history'?1:2;return '<button class="asset '+(a===active&&ver===v?'on':'')+'" draggable="true" data-a="'+a+'" data-v="'+v+'" title="双击编辑别名"><img style="filter:'+tint(v)+'" src="'+media(a)+'.jpg" alt=""><span><strong>'+esc(alias(a))+'</strong><small>V0'+v+' · 00:08 · 24 fps</small></span></button>'}).join('')||'<p>没有匹配的节点</p>'}
function row(track,index){const aud=track.type==='a',vtracks=proj.tracks.filter(t=>t.type==='v'),at=proj.tracks.filter(t=>t.type==='a'),code=aud?'A'+(at.indexOf(track)+1):'V'+(vtracks.length-vtracks.indexOf(track));return '<div class="row '+(aud?'audio':track.id==='v1'?'':'overlay')+'"><div class="trackName"><b>'+code+'</b><span>'+esc(track.name)+'</span><button class="mute" data-mute="'+track.id+'" title="'+(aud?'静音':'隐藏轨道')+'">'+(track.off?'○':'●')+'</button></div><div class="lane" data-lane="'+track.id+'">'+proj.clips.filter(c=>c.t===track.id).map(c=>'<div tabindex="0" draggable="true" data-id="'+c.id+'" class="clip '+(c.id===selected?'sel':'')+'" style="left:'+100*c.start/span()+'%;width:'+100*c.len/span()+'%;opacity:'+(track.off?.45:1)+'">'+(aud?'<canvas data-wave="'+c.a+'"></canvas>':'<div class="film" style="background-image:url('+media(c.a)+'.jpg);filter:'+tint(c.v)+'"></div>')+'<span class="label">'+esc(alias(c.a))+(aud?'':' · V0'+c.v)+'</span><div class="handle l" data-edge="l"></div><div class="handle r" data-edge="r"></div></div>').join('')+'</div></div>'}
function timeline(){const tr=$('#tracks');tr.style.width=Math.max(100,zoom)+'%';tr.innerHTML='<div class="row ruler"><div class="trackName" ><span id="rulerTime"></span></div><div class="lane" id="ruler">'+Array.from({length:8},(_,i)=>'<label style="left:calc('+i*12.5+'% + 4px)">'+tc(Math.round(span()*i/8)).slice(3,8)+'</label>').join('')+'</div></div>'+proj.tracks.map(row).join('')+'<div class="playline"></div>';all('[data-wave]').forEach(c=>{const w=c.width=Math.max(2,c.clientWidth),h=c.height=32,g=c.getContext('2d');g.fillStyle='#80bda9';for(let x=0;x<w;x+=3){let y=3+Math.abs(Math.sin(x*.8)*Math.cos(x*.035+Number(c.dataset.wave==='air')))*21;g.fillRect(x,(h-y)/2,1.8,y)}});$('#undo').disabled=!undo.length;$('#redo').disabled=!redo.length;displayProperties();$('#del').disabled=!chosen();$('#replace').disabled=!chosen()||typeof chosen().a!=='number';$('#zoom').value=zoom;tr.dispatchEvent(new Event('tracksrendered'))}
function render(){pool();timeline();sync()}
const elements=new Map;
function output(key,root,a,v,frame,transform={},running=false){let el=elements.get(key);if(!el){el=document.createElement('video');el.muted=true;el.playsInline=true;el.preload='auto';elements.set(key,el)}if(!el.isConnected)root.append(el);if(el.dataset.a!==String(a)){el.dataset.a=a;el.poster=media(a)+'.jpg';el.src=media(a)+'.mp4'}el.style.filter=tint(v);el.style.transform='translate('+(transform.x||0)+'%,'+(transform.y||0)+'%) rotate('+(transform.rot||0)+'deg) scale('+((transform.scale??100)/100)+')';const time=frame/fps;if(!running||Math.abs(el.currentTime-time)>.16){if(Math.abs(el.currentTime-time)>.015)el.currentTime=time}if(running&&el.paused)el.play().catch(()=>{});if(!running&&!el.paused)el.pause();return el}
const sounds=new Map;
function syncSound(){const live=new Set;for(const t of proj.tracks.filter(t=>t.type==='a'&&!t.off)){const c=proj.clips.find(c=>c.t===t.id&&pf>=c.start&&pf<c.start+c.len);if(!c||play!=='p')continue;live.add(c.id);let el=sounds.get(c.id);if(!el){el=new Audio('media/'+c.a+'.wav');el.loop=true;sounds.set(c.id,el)}el.volume=c.gain/100;const pos=((pf-c.start+c.src)/fps)%8;if(Math.abs(el.currentTime-pos)>.18)el.currentTime=pos;if(el.paused)el.play().catch(()=>{})}for(const [id,el] of sounds)if(!live.has(id))el.pause()}
function sync(){if(!proj)return;output('source',$('#sframe'),active,ver,sf,{},play==='s');let top='',layer=0,visible=new Set;for(const t of proj.tracks.filter(t=>t.type==='v'&&!t.off).reverse()){const c=proj.clips.find(c=>c.t===t.id&&pf>=c.start&&pf<c.start+c.len);if(!c)continue;const key='track'+t.id;visible.add(key);let el=output(key,$('#pframe'),c.a,c.v,c.src+pf-c.start,c,play==='p');el.style.zIndex=++layer;top=alias(c.a)}
for(const [k,el] of elements)if(k!=='source'&&!visible.has(k)&&el.isConnected){el.pause();el.remove()}syncSound();$('#sname').textContent=alias(active)+' · V0'+ver;$('#pname').textContent=top||'空画面';$('#stc').textContent=tc(sf);$('#ptc').textContent=tc(pf);$('#sseek').max=191;$('#sseek').value=sf;$('#pseek').max=length();$('#pseek').value=pf;$('#sourceLabel').textContent=alias(active);$('#rangeLabel').textContent='选区 '+tc(markIn).slice(3)+' – '+tc(markOut).slice(3);$('#rulerTime').textContent=tc(pf);const ruler=$('#ruler');$('.playline').style.left=(ruler.offsetLeft+ruler.offsetWidth*pf/span())+'px';all('[data-b="play"]').forEach(b=>b.innerHTML=icon(play===b.dataset.k?'pause':'play'))}
function stop(){cancelAnimationFrame(raf);play='';elements.forEach(el=>el.pause());sounds.forEach(el=>el.pause())}
function toggle(k){const was=play;stop();if(was===k){sync();return}const end=k==='s'?191:length();if(k==='p'&&!end)return;if(k==='s'&&sf>=end)sf=0;if(k==='p'&&pf>=end)pf=0;play=k;from=k==='s'?sf:pf;origin=performance.now();function tick(now){const n=Math.min(end,from+Math.floor((now-origin)*fps/1000));if(k==='s')sf=n;else pf=n;if(n>=end)stop();sync();if(play)raf=requestAnimationFrame(tick)}tick(origin)}
function seek(k,n){stop();if(k==='s')sf=clamp(n,0,191);else pf=clamp(n,0,length());sync()}
function mark(isIn){if(isIn){markIn=sf;markOut=Math.max(markOut,sf+1)}else{markOut=sf+1;markIn=Math.min(markIn,sf)}sync();status(isIn?'已标记入点':'已标记出点')}
function fits(t,start,len,skip){return !proj.clips.some(c=>c.t===t&&c.id!==skip&&start<c.start+c.len&&start+len>c.start)}
function add(a,v,t,start,src,len){if(!fits(t,start,len)){status('该位置已有片段，请拖至轨道空位');return}change(()=>{const c=clip(a,t,start,len,v);c.src=src;proj.clips.push(c);selected=c.id;pf=start},'已加入时间线')}
function splice(){const c=chosen();if(!c||pf<=c.start||pf>=c.start+c.len){status('请将播放头移到所选片段内部');return}change(()=>{const left=pf-c.start,right={...c,id:uid(),src:c.src+left,start:pf,len:c.len-left};c.len=left;proj.clips.push(right);selected=right.id},'已在播放头分割')}
function remove(){const c=chosen();if(!c)return;change(()=>{proj.clips=proj.clips.filter(x=>x!==c);proj.clips.filter(x=>x.t===c.t&&x.start>=c.start+c.len).forEach(x=>x.start-=c.len);selected=null},'已波纹删除，其他轨道保持原位')}
function modal(title,html,bind){stop();sync();$('#dialogBody').innerHTML='<h2>'+title+'</h2>'+html;$('#dialog').showModal();bind?.();const b=$('#dialogBody .primary');if(b)b.focus()}
const propertyDefaults = {scale:100, rot:0, x:0, y:0, gain:75};
let propertyGesture = null;

function displayProperties() {
  const c = chosen();
  const audio = c && typeof c.a !== 'number';
  for (const group of all('[data-field]')) {
    const key = group.dataset.field;
    group.hidden = (key === 'gain') !== Boolean(audio);
    for (const input of group.querySelectorAll('input')) {
      input.disabled = !c;
      input.value = c?.[key] ?? propertyDefaults[key];
    }
  }
  $('#resetProps').disabled = !c;
}

function previewProperty(event) {
  const input = event.target, key = input.dataset.prop, c = chosen();
  if (!key || !c || !input.validity.valid || !Number.isFinite(input.valueAsNumber)) return;
  const value = input.valueAsNumber;
  if (value === c[key]) return;
  if (!propertyGesture || propertyGesture.id !== c.id || propertyGesture.input !== input) {
    undo.push(JSON.stringify(proj));
    if (undo.length > 50) undo.shift();
    redo = [];
    propertyGesture = {id:c.id, input};
    if (pf < c.start || pf >= c.start + c.len) { stop(); pf = c.start; }
  }
  c[key] = value;
  for (const peer of input.closest('[data-field]').querySelectorAll('input')) {
    if (peer !== input) peer.value = value;
  }
  $('#undo').disabled = false;
  $('#redo').disabled = true;
  sync();
  save();
}

function finishProperty(event) {
  const input = event.target, key = input.dataset.prop;
  if (!key) return;
  propertyGesture = null;
  input.value = chosen()?.[key] ?? propertyDefaults[key];
}

$('#clipProperties').addEventListener('input', previewProperty);
$('#clipProperties').addEventListener('change', finishProperty);
$('#clipProperties').addEventListener('focusout', finishProperty);
$('#clipProperties').addEventListener('keydown', e => {
  if (e.key === 'Enter' && e.target.type === 'number') e.target.blur();
});
$('#resetProps').onclick = () => {
  const c = chosen();
  if (!c) return;
  change(() => {
    if (typeof c.a === 'number') Object.assign(c, {scale:100, rot:0, x:0, y:0});
    else c.gain = propertyDefaults.gain;
    if (pf < c.start || pf >= c.start + c.len) pf = c.start;
  }, '已复位所选片段');
};
function rename(a){modal('编辑文件别名','<label>节点别名<input id="aliasInput" maxlength="50"></label><button class="primary" id="ok">保存别名</button>',()=>{$('#aliasInput').value=alias(a);$('#ok').onclick=()=>{const n=$('#aliasInput').value.trim();if(!n)return;change(()=>proj.aliases[a]=n,'已更新工程内文件别名');$('#dialog').close()}})}
function frameAt(e,lane){const b=lane.getBoundingClientRect();return Math.max(0,Math.round((e.clientX-b.left)/b.width*span()))}
function setPoolView(view) {
  $('#pool').classList.toggle('cards',view==='cards');
  all('[data-view]').forEach(b=>b.setAttribute('aria-pressed',String(b.dataset.view===view)));
  localStorage.setItem('nord-pool-view',view);
}
all('[data-view]').forEach(b=>b.onclick=()=>setPoolView(b.dataset.view));
setPoolView(localStorage.getItem('nord-pool-view')==='cards'?'cards':'list');
$('#assetInfo').onclick=()=>{
  const m=assetInfo(active,ver);
  const lines=[['关键词',m.keywords],['目标情绪',m.mood],['分镜意图',m.intent],['示例提示词',m.prompt],['素材生成方式',m.generation]];
  modal(esc(alias(active))+' · V0'+ver,'<dl class="metadata">'+lines.map(([l,v])=>'<dt>'+l+'</dt><dd>'+esc(v)+'</dd>').join('')+'</dl>');
};
$('#pool').onclick=e=>{const a=e.target.closest('[data-a]');if(a)pick(+a.dataset.a,+a.dataset.v)};
$('#pool').ondblclick=e=>{const a=e.target.closest('[data-a]');if(a)rename(+a.dataset.a)};
all('[data-tab]').forEach(b=>b.onclick=()=>{tab=b.dataset.tab;pool()});$('#search').oninput=pool;
all('[data-k]').forEach(b=>b.onclick=()=>{const k=b.dataset.k; b.dataset.b==='play'?toggle(k):seek(k,(k==='s'?sf:pf)+(b.dataset.b==='prev'?-1:1))});all('[data-m]').forEach(b=>b.onclick=()=>mark(b.dataset.m==='in'));for(const k of ['s','p'])$('#'+k+'seek').oninput=e=>seek(k,+e.target.value);
$('#insert').onclick=()=>add(active,ver,'v1',Math.max(0,...proj.clips.filter(c=>c.t==='v1').map(c=>c.start+c.len)),markIn,markOut-markIn);
$('#replace').onclick=()=>{const c=chosen();if(!c||typeof c.a!=='number')return;if(markOut-markIn<c.len){status('选区短于所选镜头，请延长选区或先修短镜头');return}change(()=>{c.a=active;c.v=ver;c.src=markIn;pf=c.start},'已替换画面，剪点与音轨已保留')};
$('#arrange').onclick=()=>modal('按分镜铺轨','<p>用当前画布的最新版本重新排列主画面轨。其他轨道保留，可撤销本次铺轨。</p><button class="primary" id="ok">确认铺轨</button>',()=>$('#ok').onclick=()=>{change(()=>{proj.clips=proj.clips.filter(c=>c.t!=='v1');groups[board].forEach((a,i)=>proj.clips.push(clip(a,'v1',i*192,192)));selected=proj.clips.find(c=>c.t==='v1').id;pf=0},'已按画布分镜顺序铺轨');$('#dialog').close()});
$('#tracks').onclick=e=>{const mute=e.target.closest('[data-mute]');if(mute){change(()=>{const t=proj.tracks.find(t=>t.id===mute.dataset.mute);t.off=!t.off},'已更新轨道状态');return}const c=e.target.closest('[data-id]');const l=e.target.closest('.lane'),f=l?frameAt(e,l):null;if(c){selected=c.dataset.id;timeline()}if(f!==null)seek('p',f)};
document.ondragstart=e=>{const a=e.target.closest('[data-a]'),c=e.target.closest('[data-id]');if(trim||(!a&&!c)){e.preventDefault();return}drag=a?{a:+a.dataset.a,v:+a.dataset.v}:{id:c.dataset.id,offset:frameAt(e,c.parentNode)-proj.clips.find(x=>x.id===c.dataset.id).start};e.dataTransfer.setData('text/plain',JSON.stringify(drag));e.dataTransfer.effectAllowed='copyMove'};
$('#tracks').ondragover=e=>{if(drag&&e.target.closest('[data-lane]'))e.preventDefault()};
$('#tracks').ondrop=e=>{e.preventDefault();const l=e.target.closest('[data-lane]'),d=drag;drag=null;if(!l||!d)return;const track=proj.tracks.find(t=>t.id===l.dataset.lane),start=Math.max(0,frameAt(e,l)-(d.offset||0));if(d.id){const c=proj.clips.find(x=>x.id===d.id);if(track.type!==(typeof c.a==='number'?'v':'a')||!fits(track.id,start,c.len,c.id)){status('请选择同类型轨道的空位');return}change(()=>{c.t=track.id;c.start=start;selected=c.id;pf=start},'已移动片段')}else if(track.type==='v')add(d.a,d.v,track.id,start,d.a===active&&d.v===ver?markIn:0,d.a===active&&d.v===ver?markOut-markIn:192);else status('视频素材请拖到视频轨道')};document.ondragend=()=>drag=null;
$('#tracks').onpointerdown=e=>{const h=e.target.closest('[data-edge]');if(!h)return;e.preventDefault();e.stopPropagation();stop();const box=h.parentNode,c=proj.clips.find(x=>x.id===box.dataset.id);selected=c.id;trim={c,edge:h.dataset.edge,start:c.start,len:c.len,src:c.src,base:e.clientX,px:box.parentNode.clientWidth,before:JSON.stringify(proj)};h.setPointerCapture(e.pointerId)};
document.onpointermove=e=>{if(!trim)return;const q=trim,c=q.c,step=Math.round((e.clientX-q.base)/q.px*span()),audio=typeof c.a!=='number';let d=q.edge==='l'?clamp(step,Math.max(-q.src,-q.start),q.len-1):clamp(step,1-q.len,audio?span():192-q.src-q.len);let st=q.start+(q.edge==='l'?d:0),len=q.len+(q.edge==='l'?-d:d);if(!fits(c.t,st,len,c.id))return;c.start=st;c.len=len;c.src=q.src+(q.edge==='l'?d:0);const b=$('[data-id="'+c.id+'"]');b.style.left=100*st/span()+'%';b.style.width=100*len/span()+'%';status('修剪后时长 '+tc(len))};
document.onpointerup=()=>{if(!trim)return;if(trim.before!==JSON.stringify(proj)){undo.push(trim.before);redo=[];save()}trim=null;render()};
$('#undo').onclick=()=>travel(true);$('#redo').onclick=()=>travel(false);$('#split').onclick=splice;$('#del').onclick=remove;
function adjust(n, pointerX) {
  const viewport = $('#trackScroll'), ruler = $('#ruler');
  const before = ruler.getBoundingClientRect();
  const x = pointerX ?? (viewport.getBoundingClientRect().right + Math.max(viewport.getBoundingClientRect().left, before.left)) / 2;
  const frame = clamp((x - before.left) / before.width, 0, 1) * span();
  zoom = clamp(Math.round(n), 65, 600);
  timeline(); sync();
  const after = $('#ruler').getBoundingClientRect();
  viewport.scrollLeft += after.left + after.width * frame / span() - x;
}$('#zoom').oninput=e=>adjust(+e.target.value);$('#plus').onclick=()=>adjust(zoom+10);$('#minus').onclick=()=>adjust(zoom-10);
$('#addTrack').onclick=()=>modal('添加轨道','<label>轨道类型<select id="trackType"><option value="v">视频</option><option value="a">音频</option></select></label><button class="primary" id="ok">添加</button>',()=>$('#ok').onclick=()=>{const type=$('#trackType').value;change(()=>{const t={id:uid(),type,name:type==='v'?'叠加画面':'音频'};type==='v'?proj.tracks.unshift(t):proj.tracks.push(t)},'已添加轨道');$('#dialog').close()});
$('#switchCanvas').onclick=()=>modal('切换画布',names.map((n,i)=>'<button data-board="'+i+'" class="'+(i===board?'primary':'')+'">'+n+'</button>').join(''),()=>all('[data-board]').forEach(b=>b.onclick=()=>{save();board=+b.dataset.board;localStorage.setItem('nord-board',board);openBoard();$('#dialog').close();status('已打开画布工程')}));
$('#agentConnect').onclick = async () => {
  const button = $('#agentConnect');
  button.disabled = true;
  try {
    const response = await fetch('mcp-handoff.txt');
    if (!response.ok) throw new Error('handoff unavailable');
    const text = (await response.text()).trim();
    try {
      await navigator.clipboard.writeText(text);
      status('已复制 MontaDuo 接入说明');
    } catch {
      modal('复制给智能体','<textarea id="agentHandoff" readonly rows="7" aria-label="接入说明"></textarea>',()=>{
        const field = $('#agentHandoff');
        field.value = text;
        field.focus(); field.select();
      });
    }
  } catch {
    status('接入说明读取失败，请重试');
  } finally {
    button.disabled = false;
  }
};
$('#export').onclick=()=>{const blob=new Blob([JSON.stringify({schema:1,project:'北境来信',canvas:names[board],fps,media:groups[board].map(a=>({id:a,alias:alias(a),demo:assets[a][0],versions:[1,2].map(version=>({version,...assetInfo(a,version)}))})),...proj},null,2)],{type:'application/json'});const link=document.createElement('a');link.href=URL.createObjectURL(blob);link.download='北境来信-剪辑工程.json';link.click();setTimeout(()=>URL.revokeObjectURL(link.href),1000);status('已导出剪辑工程 JSON')};
$('#keys').onclick=()=>modal('快捷键','<p>滚轮　横向缩放时间线</p><p>Shift＋滚轮　调整指针下的单条轨道高度</p><p>拖动面板分界线调整布局，双击恢复默认。</p><p>空格　播放或暂停时间线</p><p>← / →　时间线逐帧</p><p>I / O　标记原素材入点和出点</p><p>S　分割所选片段</p><p>Delete　波纹删除</p><p>Ctrl + Z / Ctrl + Shift + Z　撤销 / 重做</p><p>双击媒体池节点可编辑文件别名。拖动片段两端可修剪。</p>');
document.onkeydown=e=>{if($('#dialog').open||e.target.matches('input,select,textarea'))return;if(e.code==='Space'&&e.target.closest('button'))return;const k=e.key.toLowerCase();if(![' ','arrowleft','arrowright','i','o','s','delete','z'].includes(k))return;e.preventDefault();if((e.ctrlKey||e.metaKey)&&k==='z')travel(!e.shiftKey);else if(k===' ')toggle('p');else if(k.startsWith('arrow'))seek('p',pf+(k==='arrowleft'?-1:1));else if(k==='i'||k==='o')mark(k==='i');else if(k==='s')splice();else if(k==='delete')remove()};
window.addEventListener('resize',()=>{timeline();sync()});openBoard();save();
