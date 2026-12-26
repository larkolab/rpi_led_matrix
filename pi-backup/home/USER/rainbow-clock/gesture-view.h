// Web page for gesture-test: the camera picture with the hand landmarks drawn
// on it, and the rules that passed or failed. Listens on 127.0.0.1 only.

#pragma once

#include "hand-gestures.h"

#include <netinet/in.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include <opencv2/imgcodecs.hpp>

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

class GestureView {
 public:
  bool Start(int port) {
    signal(SIGPIPE, SIG_IGN);  // browsers hang up
    server_ = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const int one = 1;
    setsockopt(server_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(server_, (sockaddr *)&a, sizeof(a)) != 0 || listen(server_, 8) != 0) return false;
    std::thread([this] {
      for (;;) {
        const int fd = accept4(server_, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0) { usleep(100000); continue; }
        std::thread([this, fd] { Serve(fd); close(fd); }).detach();
      }
    }).detach();
    return true;
  }

  void Add(const cv::Mat &rgb, const Reading &r, Pose pose, Gesture g) {
    Look look;
    cv::cvtColor(rgb, look.bgr, cv::COLOR_RGB2BGR);
    std::vector<uint8_t> jpg;
    cv::imencode(".jpg", look.bgr, jpg, {cv::IMWRITE_JPEG_QUALITY, 85});
    static const char *fired[] = {"", "rainbow gas", "Santa crashes", "burst of wind"};
    char b[200];
    std::string &j = look.json;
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
    j += "],\"jpg\":\"" + Base64(jpg) + "\"}";
    {
      std::lock_guard<std::mutex> l(mu_);
      look.id = ++last_id_;
      j = "{\"run\":" + std::to_string(run_) + ",\"id\":" + std::to_string(look.id) + "," + j;
      looks_.push_back(std::move(look));
      if (looks_.size() > 160) looks_.erase(looks_.begin());
    }
    cv_.notify_all();
  }

 private:
  struct Look { long id = 0; cv::Mat bgr; std::string json; };

  static std::string Base64(const std::vector<uint8_t> &d) {
    static const char *abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    for (size_t i = 0; i < d.size(); i += 3) {
      const uint32_t v = d[i] << 16 | (i + 1 < d.size() ? d[i + 1] << 8 : 0) |
                         (i + 2 < d.size() ? d[i + 2] : 0);
      o += abc[v >> 18];
      o += abc[v >> 12 & 63];
      o += i + 1 < d.size() ? abc[v >> 6 & 63] : '=';
      o += i + 2 < d.size() ? abc[v & 63] : '=';
    }
    return o;
  }

  static void Reply(int fd, const char *status, const char *type, const std::string &body) {
    std::string out = std::string("HTTP/1.1 ") + status + "\r\nContent-Type: " + type +
                      "\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: " +
                      std::to_string(body.size()) + "\r\n\r\n" + body;
    for (size_t n = 0; n < out.size();) {
      const ssize_t k = write(fd, out.data() + n, out.size() - n);
      if (k <= 0) return;
      n += k;
    }
  }

  void Serve(int fd) {
    timeval tv = {5, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    std::string q;
    char b[2048];
    while (q.find("\r\n\r\n") == std::string::npos && q.size() < 16384) {
      const ssize_t k = read(fd, b, sizeof(b));
      if (k <= 0) return;
      q.append(b, k);
    }
    // Other web sites must not reach this page through a name of their own.
    if (q.find("\r\nHost: localhost:") == std::string::npos &&
        q.find("\r\nHost: 127.0.0.1:") == std::string::npos)
      return Reply(fd, "403 Forbidden", "text/plain", "open it as localhost");
    if (q.rfind("GET / ", 0) == 0)
      return Reply(fd, "200 OK", "text/html; charset=utf-8", kViewPage);
    if (q.rfind("GET /look?", 0) == 0) {
      const long seen = atol(q.c_str() + 10);
      std::unique_lock<std::mutex> l(mu_);
      cv_.wait_for(l, std::chrono::seconds(3), [&] { return last_id_ != seen && last_id_ > 0; });
      const std::string json = last_id_ != seen && last_id_ > 0 ? looks_.back().json : "{}";
      l.unlock();
      return Reply(fd, "200 OK", "application/json", json);
    }
    if (q.rfind("POST /save?", 0) == 0 && q.find("\r\nX-Viewer: 1") != std::string::npos)
      return Save(fd, atol(q.c_str() + 11));
    Reply(fd, "404 Not Found", "text/plain", "not found");
  }

  // Keeps a picture in ~/gesture-looks, only when asked with the button.
  void Save(int fd, long id) {
    cv::Mat bgr;
    {
      std::lock_guard<std::mutex> l(mu_);
      for (const Look &k : looks_)
        if (k.id == id) bgr = k.bgr;
    }
    if (bgr.empty()) return Reply(fd, "404 Not Found", "text/plain", "Too old to save");
    const char *home = getenv("HOME");
    const std::string dir = std::string(home ? home : ".") + "/gesture-looks";
    mkdir(dir.c_str(), 0700);
    const std::string file = dir + "/" + std::to_string(time(nullptr)) + "-" + std::to_string(id) + ".png";
    const bool ok = cv::imwrite(file, bgr);
    Reply(fd, ok ? "200 OK" : "500 Error", "text/plain", ok ? "Saved as " + file : "Couldn't save");
  }

  int server_ = -1;
  std::mutex mu_;
  std::condition_variable cv_;
  std::vector<Look> looks_;
  long last_id_ = 0;
  const long run_ = time(nullptr);  // tells open pages that the tool restarted
};
