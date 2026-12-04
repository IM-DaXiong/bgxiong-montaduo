'use strict';
const layoutStore = 'nord-cut-layout-v1';
const viewPrefs = JSON.parse(localStorage.getItem(layoutStore) || '{}');
const smallLayout = matchMedia('(max-width:700px)');
const rootStyle = document.documentElement.style;
function saveLayout() { localStorage.setItem(layoutStore, JSON.stringify(viewPrefs)); }
function measure(key) {
  const mobile = smallLayout.matches;
  const main = $('main').getBoundingClientRect();
  const decks = $('#decks').getBoundingClientRect();
  if (key === 'pool' && mobile) return {axis:'y', css:'--pool-mobile', unit:'px', size:1, default:205, min:120, max:420};
  if (key === 'pool') return {axis:'x', css:'--pool-width', unit:'%', size:main.width/100, default:21, min:15000/main.width, max:100-36000/main.width};
  if (key === 'monitors') return {axis:'x', css:'--source-width', unit:'%', size:decks.width/100, default:50, min:9500/decks.width, max:100-9500/decks.width};
  if (key === 'top' && mobile) return {axis:'y', css:'--stage-mobile', unit:'px', size:1, default:130, min:85, max:360};
  if (key === 'top') return {axis:'y', css:'--top-height', unit:'%', size:main.height/100, default:55.56, min:24000/main.height, max:100-16500/main.height};
  return {axis:'x', css:'--rail', unit:'px', size:1, default:mobile?85:132, min:75, max:Math.min(320,main.width*.45)};
}
function divider(key,title) {
  const el = document.createElement('div');
  el.className='splitter'; el.dataset.split=key; el.tabIndex=0;
  el.setAttribute('role','separator'); el.setAttribute('aria-label',title); el.title=title;
  function draw(value, update=false) {
    const m=measure(key), v=clamp(value??viewPrefs[m.css]??m.default,m.min,m.max);
    el.dataset.axis=m.axis;
    el.setAttribute('aria-orientation',m.axis==='x'?'vertical':'horizontal');
    for(const [attr,n] of [['now',v],['min',m.min],['max',m.max]])el.setAttribute('aria-value'+attr,Math.round(n));
    rootStyle.setProperty(m.css,v+m.unit);
    if(update)viewPrefs[m.css]=v;
  }
  let dragStart=null;
  el.onpointerdown=e=>{
    if(e.button!==0)return;
    e.stopPropagation();e.preventDefault(); const m=measure(key);
    dragStart={m, at:m.axis==='x'?e.clientX:e.clientY, value:parseFloat(rootStyle.getPropertyValue(m.css))};
    el.setPointerCapture(e.pointerId);el.classList.add('active');
  };
  el.onpointermove=e=>{
    if(!dragStart)return;
    const {m,at,value}=dragStart;
    draw(value+((m.axis==='x'?e.clientX:e.clientY)-at)/m.size,true);alignPlayline();
  };
  el.onlostpointercapture=()=>{if(!dragStart)return;dragStart=null;el.classList.remove('active');saveLayout();alignPlayline()};
  el.onclick=e=>e.stopPropagation();
  el.ondblclick=e=>{e.stopPropagation();draw(measure(key).default,true);saveLayout();alignPlayline()};
  el.onkeydown=e=>{
    if(!e.key.startsWith('Arrow'))return;
    e.preventDefault();e.stopPropagation();const m=measure(key);
    draw(parseFloat(rootStyle.getPropertyValue(m.css))+(['ArrowRight','ArrowDown'].includes(e.key)?8:-8)/m.size,true);saveLayout();alignPlayline();
  };
  el.refresh=()=>draw();draw();return el;
}
function alignPlayline() {
  const r=$('#ruler'),line=$('.playline');
  if(r&&line)line.style.left=(r.offsetLeft+r.offsetWidth*pf/span())+'px';
}
$('aside').append(divider('pool','调整素材区大小'));
$('.deck').append(divider('monitors','调整左右预览比例'));
$('.timeline').append(divider('top','调整预览与时间线高度'));
function restoreTrackView(){
  $('.ruler .trackName').append(divider('rail','调整轨道名称栏宽度'));
  const heights=viewPrefs.heights?.[board]||{};
  for(const lane of all('[data-lane]')) if(heights[lane.dataset.lane])lane.style.height=heights[lane.dataset.lane]+'px';
}
$('#tracks').addEventListener('tracksrendered',restoreTrackView);
restoreTrackView();
window.addEventListener('resize',()=>{all('[data-split]').forEach(s=>s.refresh());alignPlayline()});
$('#trackScroll').addEventListener('wheel',e=>{
  if(e.ctrlKey||e.metaKey||e.altKey)return;
  const delta=e.deltaY||e.deltaX;
  if(!delta)return;
  if(e.shiftKey){
    const lane=e.target.closest('.row')?.querySelector('[data-lane]');
    if(!lane)return;
    e.preventDefault();
    const height=clamp(lane.offsetHeight-Math.sign(delta)*8,28,200);
    lane.style.height=height+'px';
    viewPrefs.heights??={};viewPrefs.heights[board]??={};
    viewPrefs.heights[board][lane.dataset.lane]=height; saveLayout();
  } else {
    e.preventDefault();
    adjust(zoom*(delta<0?1.15:1/1.15),e.clientX);
  }
},{passive:false});
const trackArea=$('#tracks');
let rulerPointer=null;
trackArea.addEventListener('pointerdown',e=>{
  if(e.button!==0||!e.target.closest('#ruler'))return;
  rulerPointer=e.pointerId;trackArea.setPointerCapture(e.pointerId);e.preventDefault();
  seek('p',frameAt(e,$('#ruler')));
});
trackArea.addEventListener('pointermove',e=>{if(rulerPointer===e.pointerId)seek('p',frameAt(e,$('#ruler')))});
trackArea.addEventListener('lostpointercapture',()=>{rulerPointer=null});
