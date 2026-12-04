// Packaged example metadata. Each generated version owns its prompt and intent.
'use strict';
const shotNotes = [
  ['湖水 倒影 木屋','清晨薄雾掠过水面，缓慢推向湖畔木屋。','沿湖岸低机位前移，让木屋留在暗处。','宁静','不安','交代主人公出发前的故乡'],
  ['山脉 冰川 远景','从高处缓缓推进，山谷引导视线向远方延伸。','远处山体被阴影遮住，保持固定机位。','开阔','压抑','从湖畔转入漫长的旅途'],
  ['树林 光束 树叶','逆光穿过叶隙，镜头缓慢深入树林。','手持视角扫过树干，树影遮住前路。','期待','紧张','让观众跟随主人公进入未知'],
  ['草地 动物 山坡','低机位观察山野，突出草地上的生命。','在远处静候，留下空旷的前景。','亲近','孤独','给旅程一次短暂的喘息'],
  ['夜空 星光 雪山','星空下仰望雪峰轮廓，冷色调，固定镜头。','月光勾勒雪峰轮廓，暗部留白。','敬畏','压抑','在高潮前拉开人与自然的尺度'],
  ['日落 暖光 山谷','金色霞光漫过山谷，在余晖中缓慢拉远。','暮色铺满山谷，天空渐暗，延长停留。','释然','惆怅','收束旅程，回应开场的故乡'],
  ['森林 苔藓 小径','贴近地面沿林中小径前行，尽头渐亮。','雾气封住小径尽头，保持静止。','好奇','警觉','为下一处转折留下悬念']
];
function assetInfo(a,v) {
  const [keywords,current,history,mood,oldMood,intent]=shotNotes[a];
  return {keywords,prompt:v===2?current:history,mood:v===2?mood:oldMood,intent,
    generation:'原型示例 · 风景照片平移缩放'+(v===1?'，暖色调版本':'，原色版本')};
}
const normalizeQuery = str=>str.normalize('NFKC').toLowerCase().trim();
function findPoolAssets() {
  const terms=normalizeQuery($('#search').value).split(/\s+/).filter(Boolean);
  const hits=[];
  for(const a of groups[board]){
    const v=tab==='history'?1:2, meta=assetInfo(a,v);
    const fields=[alias(a),meta.keywords,meta.mood,meta.intent,meta.prompt,meta.generation].map(normalizeQuery);
    let score=0;
    for(const term of terms){
      const index=fields.findIndex(f=>f.includes(term));
      if(index===-1){score=-1;break}
      score+=index===0&&fields[0]===term?12:8-index;
    }
    if(score>=0)hits.push({a,score});
  }
  return hits.sort((a,b)=>b.score-a.score).map(x=>x.a);
}
