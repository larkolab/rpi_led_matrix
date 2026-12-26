// Web page for evil-eyes -p: the camera picture with what was found in it, the
// eyes as they are on the panel, and why they look like that.

#pragma once

static const char kEyesPage[] = R"HTML(<!DOCTYPE html>
<html lang="en"><meta charset="utf-8"><title>Evil eyes viewer</title>
<style>
body{margin:0;padding:20px;background:#14171c;color:#e6e9ee;font:16px/1.4 system-ui,sans-serif}
main{display:flex;flex-wrap:wrap;gap:24px;max-width:1280px;margin:auto}
#left{flex:2 1 480px}#right{flex:1 1 400px}
canvas{width:100%;background:#000;border-radius:6px;display:block}
#panel{image-rendering:pixelated}
#title{font-size:30px;font-weight:700;margin:14px 0 0}#why{margin:2px 0 14px;min-height:2.8em}
table{border-collapse:collapse;width:100%;margin:12px 0}
td,th{text-align:left;padding:6px 10px 6px 8px;border-bottom:1px solid #303640;vertical-align:top}
tr.on{background:#4a2020}tr.on td:first-child{font-weight:700}
.v{font-variant-numeric:tabular-nums;font-weight:600}.dim{color:#9aa4b2}
button{font:inherit;padding:8px 14px;border-radius:6px;border:1px solid #4a5361;background:#232932;color:inherit;cursor:pointer}
button:hover{background:#2f3742}input{width:100%;margin:12px 0}
.key{display:inline-block;width:12px;height:12px;border-radius:3px;margin:0 5px 0 12px}
</style>
<main>
<div id="left"><canvas id="c" width="960" height="720"></canvas>
<input id="hist" type="range" min="0" max="0" value="0" aria-label="Recent looks">
<button id="freeze">Freeze</button> <span id="msg" class="dim">Live</span>
<p class="dim"><span class="key" style="background:#5fd38a;margin-left:0"></span>face
<span class="key" style="background:#4db8ff"></span>area searched
<span class="key" style="background:#ff9f43"></span>movement
<span class="key" style="background:#ff3b3b"></span>where the eyes aim</p>
<canvas id="bar" width="960" height="130"></canvas></div>
<div id="right"><canvas id="panel" width="64" height="32"></canvas>
<p id="title">Waiting for the camera</p><p id="why" class="dim"></p>
<table><tbody id="nums"></tbody></table>
<table><thead><tr><th>Mood<th>When<th>What the eyes do</thead><tbody id="moods"></tbody></table></div>
</main>
<script>
const $=i=>document.getElementById(i),g=$('c').getContext('2d'),b=$('bar').getContext('2d');
const MOODS={asleep:['Asleep','Nobody for a while','Shut'],
 peek:['Peeking','Now and then while asleep','A narrow crack, sliding sideways'],
 suspicious:['Suspicious','Something moves, but no face','Half open, looking at the movement'],
 watch:['Watching you','A face in two looks in a row','Snap open, follow the face, squint when it is very close'],
 search:['Searching','The face or movement has gone','Open, darting around the room'],
 drowsy:['Drowsy','The search found nobody','Slowly closing']};
for(const m in MOODS){const r=$('moods').insertRow();r.id='m-'+m;MOODS[m].forEach(x=>r.insertCell().textContent=x);}
let run=0,last=0,looks=[],frozen=false,state=null,shown=null,times=[];
const cm=s=>s>0?Math.round(13.3/s):0;  // face width in the picture -> rough distance
const S=1.5,box=r=>[960-(r[0]+r[2])*S,r[1]*S,r[2]*S,r[3]*S];  // mirrored, like a mirror
function label(t,x,y,col){g.font='600 24px system-ui';const w=g.measureText(t).width+16;
  x=Math.max(0,Math.min(960-w,x));y=Math.max(32,y);g.fillStyle='#000b';g.fillRect(x,y-32,w,32);g.fillStyle=col;g.fillText(t,x+8,y-8);}
function why(l,s){const d=cm(l.size);
  if(s.mood=='watch'){
    if(l.found=='close')return 'Your face is too close to be recognised, but it was there and something still moves: full squint.';
    if(l.found=='face')return s.squint>.95?'Face at about '+d+' cm: full squint.':s.squint>.02?
      'Face at about '+d+' cm: squinting '+Math.round(s.squint*100)+'%. Come closer for more.':
      'Face at about '+d+' cm: too far to squint, that starts at about '+cm(s.from)+' cm.';
    return 'The face was lost just now.';}
  if(l.found=='once')return 'A face in one look: it needs a second one to count.';
  return MOODS[s.mood][1]+'.';}
function draw(l,s){shown=l;const im=new Image();im.onload=()=>{if(shown!==l)return;
  g.save();g.scale(-1,1);g.drawImage(im,-960,0,960,720);g.restore();
  g.fillStyle='#ff9f4377';for(const i of l.cells)g.fillRect(960-(i%40+1)*24,Math.floor(i/40)*24,23,23);
  g.lineWidth=3;g.strokeStyle='#4db8ff';g.setLineDash([12,9]);
  g.strokeRect(...(l.area?box(l.area):[2,2,956,716]));g.setLineDash([]);
  if(l.face){const r=box(l.face);g.lineWidth=6;g.strokeStyle='#5fd38a';g.strokeRect(...r);
    label(Math.round(l.face[2]/6.4)+'% of the picture, about '+cm(l.face[2]/640)+' cm',r[0],r[1],'#5fd38a');}
  if(l.aim){const x=960-l.aim[0]*S,y=l.aim[1]*S;g.lineWidth=5;g.strokeStyle='#ff3b3b';g.beginPath();
    g.arc(x,y,20,0,7);g.moveTo(x-34,y);g.lineTo(x+34,y);g.moveTo(x,y-34);g.lineTo(x,y+34);g.stroke();}
 };im.src='data:image/jpeg;base64,'+l.jpg;if(s)drawState(l,s);}
function drawState(l,s){
  $('title').textContent=MOODS[s.mood][0]+(s.mood=='watch'&&s.squint>.02?', squinting':'');
  $('why').textContent=why(l,s);
  for(const m in MOODS)$('m-'+m).className=m==s.mood?'on':'';
  const n=$('nums');n.replaceChildren();
  [['Face width in the picture',l.size?Math.round(l.size*100)+'%':'no face'],
   ['Squint',Math.round(s.squint*100)+'%'],['Eyes open',Math.round(Math.max(0,s.open)*100)+'%'],
   ['Movement',(l.moved*100).toFixed(1)+'% of the picture'],['Looks per second',times.length>1?((times.length-1)*1000/(times.at(-1)-times[0])).toFixed(1):'-']]
   .forEach(a=>{const r=n.insertRow();r.insertCell().textContent=a[0];const v=r.insertCell();v.textContent=a[1];v.className='v';});
  const raw=atob(s.panel),im=new ImageData(64,32);
  for(let i=0;i<2048;i++){for(let k=0;k<3;k++)im.data[i*4+k]=raw.charCodeAt(i*3+k);im.data[i*4+3]=255;}
  $('panel').getContext('2d').putImageData(im,0,0);
  // Distance scale, 15 to 120 cm
  const X=d=>30+(Math.min(120,Math.max(15,d))-15)/105*900,a=cm(s.from),f=cm(s.full);
  b.fillStyle='#1c2129';b.fillRect(0,0,960,130);b.font='600 22px system-ui';b.textAlign='left';
  b.fillStyle='#7d1f1f';b.fillRect(X(15),50,X(f)-X(15),26);
  const gr=b.createLinearGradient(X(f),0,X(a),0);gr.addColorStop(0,'#7d1f1f');gr.addColorStop(1,'#303640');
  b.fillStyle=gr;b.fillRect(X(f),50,X(a)-X(f),26);b.fillStyle='#303640';b.fillRect(X(a),50,X(120)-X(a),26);
  b.fillStyle='#e6e9ee';b.fillText('full squint',X(15),36);b.fillText('starts',X(a)-28,36);b.fillText('just follows you',X(75),36);
  b.fillStyle='#9aa4b2';b.textAlign='center';for(const d of [f,a,60,80,100])b.fillText(d+' cm',X(d),108);
  if(l.size){const x=X(l.found=='close'?15:cm(l.size));b.fillStyle='#5fd38a';b.beginPath();b.moveTo(x,46);b.lineTo(x-13,24);b.lineTo(x+13,24);b.fill();b.fillRect(x-3,46,6,34);}
}
function freeze(f){frozen=f;$('freeze').textContent=f?'Go live':'Freeze';$('msg').textContent=f?'Frozen':'Live';}
$('freeze').onclick=()=>freeze(!frozen);
$('hist').oninput=()=>{if(!frozen)freeze(true);const h=looks[+$('hist').value];if(h)draw(h.l,h.s);};
async function pollLooks(){for(;;){try{const l=await(await fetch('/look?'+last)).json();
  if(l.run){if(run&&run!==l.run)return location.reload();run=l.run;}
  if(l.id&&l.id!==last){last=l.id;times.push(performance.now());if(times.length>12)times.shift();
    if(!frozen){looks.push({l,s:state});if(looks.length>150)looks.shift();
      $('hist').max=looks.length-1;$('hist').value=looks.length-1;draw(l,state);}}
  if(!frozen)$('msg').textContent='Live';}
  catch(e){$('msg').textContent='No connection to the Pi';await new Promise(r=>setTimeout(r,1000));}}}
async function pollState(){for(;;){try{const s=await(await fetch('/state')).json();
  if(s.mood){state=s;const h=looks.at(-1);if(!frozen&&h){h.s=s;drawState(h.l,s);}}}catch(e){}
  await new Promise(r=>setTimeout(r,100));}}
pollLooks();pollState();
</script></html>)HTML";
