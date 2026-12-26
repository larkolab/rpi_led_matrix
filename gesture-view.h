// Web page for gesture-test: the camera picture with the hand landmarks drawn
// on it, and the rules that passed or failed. Listens on 127.0.0.1 only.

#pragma once

#include "hand-gestures.h"
#include "view-server.h"

#include <sys/stat.h>

static const char kViewPage[] = R"HTML(<!DOCTYPE html>
<html lang="en"><meta charset="utf-8"><title>Gesture viewer</title>
<style>
body{margin:0;padding:20px;background:#14171c;color:#e6e9ee;font:16px/1.4 system-ui,sans-serif}
main{display:flex;flex-wrap:wrap;gap:24px;max-width:1200px;margin:auto}
#left{flex:2 1 480px}#right{flex:1 1 320px}
canvas{width:100%;background:#000;border-radius:6px;display:block}
#pose{font-size:34px;font-weight:700;margin:0}#fired{height:1.5em;color:#ffd24a;font-weight:600}
table{border-collapse:collapse;width:100%;margin:12px 0}
td,th{text-align:left;padding:6px 8px 6px 0;border-bottom:1px solid #303640}
td.v{font-variant-numeric:tabular-nums;font-weight:600}
.ok{color:#5fd38a}.no{color:#ff7b72}.dim{color:#9aa4b2}
button{font:inherit;padding:8px 14px;border-radius:6px;border:1px solid #4a5361;background:#232932;color:inherit;cursor:pointer}
button:hover{background:#2f3742}input{width:100%;margin:12px 0}
</style>
<main>
<div id="left"><canvas id="c" width="960" height="720"></canvas>
<input id="hist" type="range" min="0" max="0" value="0" aria-label="Recent looks">
<button id="freeze">Freeze</button> <button id="save">Save this look</button>
<span id="msg" class="dim">Live</span></div>
<div id="right"><p id="pose">Waiting for the camera</p><div id="fired"></div>
<table><tbody id="conf"></tbody></table>
<table><thead><tr><th>Thumb up/down rule<th>Now<th>Needs</thead><tbody id="rules"></tbody></table>
<p class="dim">The thumb is drawn in yellow, with an arrow for its direction. Drag the slider to go back over the last 150 looks.</p></div>
</main>
<script>
const $=i=>document.getElementById(i),g=$('c').getContext('2d');
let run=0,looks=[],frozen=false,last=0,shown=null,firedAt=0;
const fingers=[[0,5,6,7,8],[9,10,11,12],[13,14,15,16],[0,17,18,19,20],[5,9,13,17]];
// 640x480 picture on a 960x720 canvas, mirrored so that it moves like you do.
const X=q=>960-q[0]*1.5,Y=q=>q[1]*1.5;
function line(p,ids,col,w){g.strokeStyle=col;g.lineWidth=w;g.beginPath();
  ids.forEach((i,n)=>g[n?'lineTo':'moveTo'](X(p[i]),Y(p[i])));g.stroke();}
function row(t,cells,ok){const r=t.insertRow();cells.forEach((x,i)=>{const d=r.insertCell();d.textContent=x;
  if(i==1)d.className='v '+(ok?'ok':'no');});}
function show(l){shown=l;const im=new Image();im.onload=()=>{if(shown!==l)return;g.save();g.scale(-1,1);g.drawImage(im,-960,0,960,720);g.restore();
  const p=l.points;if(!p.length)return;
  fingers.forEach(f=>line(p,f,'#4db8ff',5));line(p,[0,1,2,3,4],'#ffd24a',8);
  p.forEach((q,i)=>{g.fillStyle=i&&i<5?'#ffd24a':'#fff';g.beginPath();g.arc(X(q),Y(q),6,0,7);g.fill();});
  const dx=X(p[4])-X(p[2]),dy=Y(p[4])-Y(p[2]),n=Math.hypot(dx,dy)||1,ux=dx/n,uy=dy/n;
  const x=X(p[4]),y=Y(p[4]),ex=x+ux*90,ey=y+uy*90;g.strokeStyle='#ff5fa2';g.lineWidth=7;g.beginPath();
  g.moveTo(x,y);g.lineTo(ex,ey);g.moveTo(ex-ux*25-uy*18,ey-uy*25+ux*18);g.lineTo(ex,ey);
  g.lineTo(ex-ux*25+uy*18,ey-uy*25-ux*18);g.stroke();};
  im.src='data:image/jpeg;base64,'+l.jpg;
  $('pose').textContent=l.pose[0].toUpperCase()+l.pose.slice(1);
  if(l.fired){$('fired').textContent='Clock reacts: '+l.fired;firedAt=Date.now();}
  else if(frozen||Date.now()-firedAt>2500)$('fired').textContent='';
  $('conf').replaceChildren();row($('conf'),['Palm found',Math.round(l.palm*100)+'%','50% or more'],l.palm>=.5);
  row($('conf'),['Hand landmarks',Math.round(l.sure*100)+'%','70% or more'],l.sure>=.7);
  $('rules').replaceChildren();l.checks.forEach(c=>row($('rules'),[c.name,+c.value.toFixed(2),c.need],c.ok));}
function freeze(f){frozen=f;$('freeze').textContent=f?'Go live':'Freeze';$('msg').textContent=f?'Frozen':'Live';}
$('freeze').onclick=()=>{freeze(!frozen);if(!frozen&&looks.length)$('hist').value=looks.length-1;};
$('hist').oninput=()=>{if(!frozen)freeze(true);const l=looks[+$('hist').value];if(l)show(l);};
$('save').onclick=async()=>{if(!shown)return;freeze(true);const l=shown;
  try{const r=await fetch('/save?'+l.id,{method:'POST',headers:{'X-Viewer':'1'}});$('msg').textContent=await r.text();}
  catch(e){$('msg').textContent='Not saved: no connection to the Pi';}};
async function poll(){for(;;){try{const r=await fetch('/look?'+last),l=await r.json();
  if(l.run){if(run&&run!==l.run)return location.reload();run=l.run;}  // the tool was restarted
  if(l.id&&l.id!==last){last=l.id;if(!frozen){looks.push(l);if(looks.length>150)looks.shift();
    $('hist').max=looks.length-1;$('hist').value=looks.length-1;show(l);}}
  if(!frozen)$('msg').textContent='Live';}
  catch(e){$('msg').textContent='No connection to the Pi';await new Promise(r=>setTimeout(r,1000));}}}
poll();
</script></html>)HTML";

class GestureView : public ViewServer {
 public:
  GestureView() : ViewServer(kViewPage, 160) {}

  void Add(const cv::Mat &rgb, const Reading &r, Pose pose, Gesture g) {
    cv::Mat bgr;
    cv::cvtColor(rgb, bgr, cv::COLOR_RGB2BGR);
    static const char *fired[] = {"", "rainbow gas", "Santa crashes", "burst of wind"};
    char b[200];
    std::string j;
    snprintf(b, sizeof(b), "\"pose\":\"%s\",\"fired\":\"%s\",\"palm\":%.3f,\"sure\":%.3f,",
             PoseName(pose), fired[int(g)], r.palm, r.sure);
    j = b;
    j += "\"points\":[";
    for (int i = 0; r.has_points && i < 21; ++i) {
      snprintf(b, sizeof(b), "%s[%.1f,%.1f]", i ? "," : "", r.points[i].x, r.points[i].y);
      j += b;
    }
    j += "],\"checks\":[";
    for (size_t i = 0; i < r.checks.size(); ++i) {
      const Reading::Check &c = r.checks[i];
      snprintf(b, sizeof(b), "%s{\"name\":\"%s\",\"value\":%.3f,\"need\":\"%s\",\"ok\":%s}",
               i ? "," : "", c.name, c.value, c.need, c.ok ? "true" : "false");
      j += b;
    }
    AddLook(bgr, j + "]");
  }

 protected:
  bool Handle(int fd, const std::string &q) override {
    if (q.rfind("POST /save?", 0) != 0 || q.find("\r\nX-Viewer: 1") == std::string::npos)
      return false;
    Save(fd, atol(q.c_str() + 11));
    return true;
  }

 private:
  // Keeps a picture in ~/gesture-looks, only when asked with the button.
  void Save(int fd, long id) {
    const cv::Mat bgr = Picture(id);
    if (bgr.empty()) return Reply(fd, "404 Not Found", "text/plain", "Too old to save");
    const char *home = getenv("HOME");
    const std::string dir = std::string(home ? home : ".") + "/gesture-looks";
    mkdir(dir.c_str(), 0700);
    const std::string file = dir + "/" + std::to_string(time(nullptr)) + "-" + std::to_string(id) + ".png";
    const bool ok = cv::imwrite(file, bgr);
    Reply(fd, ok ? "200 OK" : "500 Error", "text/plain", ok ? "Saved as " + file : "Couldn't save");
  }
};
