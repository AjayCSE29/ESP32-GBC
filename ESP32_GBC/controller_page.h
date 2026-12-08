#pragma once

#include <Arduino.h>

// Self-contained controller UI served directly from flash (PROGMEM).
// No SPIFFS access, no CDN, no external fonts or images.
static const char CONTROLLER_PAGE[] PROGMEM = R"PAGE(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no,viewport-fit=cover">
<meta name="theme-color" content="#070a09">
<meta name="mobile-web-app-capable" content="yes">
<meta name="apple-mobile-web-app-capable" content="yes">
<title>ESP32-GBC Controller</title>
<style>
:root{
  --bg:#070a09;
  --panel:#111713;
  --edge:#35443a;
  --ink:#dbe8dc;
  --muted:#7b8d7e;
  --ok:#8cff8a;
  --warn:#ffd166;
  --bad:#ff6b6b;
  --d:clamp(46px,min(16vh,15vw),88px);
  --a:clamp(58px,min(21vh,19vw),108px);
  --gap:clamp(10px,2.5vmin,28px);
  --radius:clamp(10px,2.2vmin,20px);
}
*{box-sizing:border-box;-webkit-tap-highlight-color:transparent;}
html,body{
  height:100%;margin:0;overflow:hidden;background:var(--bg);color:var(--ink);
  font-family:"Courier New",ui-monospace,monospace;
  user-select:none;-webkit-user-select:none;-webkit-touch-callout:none;
  touch-action:none;overscroll-behavior:none;
}
body{position:fixed;inset:0;}
#app{
  position:relative;display:flex;flex-direction:column;width:100%;
  height:100vh;height:100dvh;
  padding:calc(env(safe-area-inset-top,0px) + 6px) calc(env(safe-area-inset-right,0px) + 10px) calc(env(safe-area-inset-bottom,0px) + 6px) calc(env(safe-area-inset-left,0px) + 10px);
  background:radial-gradient(circle at 50% 0%,#1a241d 0%,#0a0d0b 55%,#070a09 100%);
}
header{
  display:flex;align-items:center;justify-content:space-between;gap:10px;
  height:clamp(38px,7vh,58px);flex:0 0 auto;padding:0 4px;
  border-bottom:1px solid #26352b;letter-spacing:.12em;
}
.brand{display:flex;align-items:center;gap:.6em;font-size:clamp(13px,2.6vmin,20px);font-weight:700;text-shadow:0 0 14px #8cff8a33;}
.brand-dot{width:.62em;height:.62em;border-radius:2px;background:var(--ok);box-shadow:0 0 10px var(--ok);}
.conn{display:flex;align-items:center;gap:.55em;font-size:clamp(10px,1.9vmin,14px);color:var(--muted);}
.dot{width:9px;height:9px;border-radius:50%;background:#556;box-shadow:0 0 0 2px #0006 inset;transition:background .15s,box-shadow .15s;}
.dot.ok{background:var(--ok);box-shadow:0 0 10px var(--ok);}
.dot.warn{background:var(--warn);box-shadow:0 0 10px var(--warn);}
.dot.bad{background:var(--bad);box-shadow:0 0 10px var(--bad);}
main{
  flex:1 1 auto;display:flex;align-items:center;justify-content:space-between;
  gap:var(--gap);min-height:0;padding:calc(var(--gap)*.6) 0;
}
.side{display:flex;align-items:center;justify-content:center;min-width:0;min-height:0;}
.right{flex-direction:column;gap:clamp(10px,2.4vmin,24px);}
.dpad{
  display:grid;grid-template-columns:repeat(3,var(--d));grid-template-rows:repeat(3,var(--d));
  gap:2px;filter:drop-shadow(0 10px 14px #0008);
}
.key{
  appearance:none;border:0;margin:0;padding:0;outline:0;color:var(--ink);
  font:inherit;user-select:none;-webkit-user-select:none;touch-action:none;cursor:pointer;
  position:relative;
  background:linear-gradient(145deg,#26332a,#131a15 60%,#0c100d);
  box-shadow:inset 0 2px 0 #ffffff12,inset 0 -4px 0 #00000055,0 2px 0 #0008,0 6px 10px #0006;
  transition:transform .06s,box-shadow .06s,background .06s;
}
.key.active{
  transform:translateY(2px) scale(.975);
  background:linear-gradient(145deg,#3d5644,#223127 60%,#111812);
  box-shadow:inset 0 2px 0 #ffffff1a,inset 0 -2px 0 #00000066,0 2px 4px #0006;
}
.pad{border-radius:var(--radius);display:flex;align-items:center;justify-content:center;}
.pad.up{grid-area:1/2;border-radius:var(--radius) var(--radius) 4px 4px;}
.pad.left{grid-area:2/1;border-radius:var(--radius) 4px 4px var(--radius);}
.pad.right{grid-area:2/3;border-radius:4px var(--radius) var(--radius) 4px;}
.pad.down{grid-area:3/2;border-radius:4px 4px var(--radius) var(--radius);}
.hub{grid-area:2/2;margin:22%;border-radius:50%;background:radial-gradient(circle at 35% 30%,#2f4034,#0c110e 70%);box-shadow:inset 0 0 8px #000a;}
.arrow{font-size:calc(var(--d)*.34);line-height:1;opacity:.9;transform:translateY(-1px);}
.ab{position:relative;width:calc(var(--a)*2.02);height:calc(var(--a)*1.48);flex:0 0 auto;}
.round{
  position:absolute;width:var(--a);height:var(--a);border-radius:50%;
  font-size:calc(var(--a)*.32);font-weight:700;letter-spacing:.04em;
  background:linear-gradient(145deg,#d7e2d8,#879789 55%,#465448);color:#111a13;
}
.round.a{right:0;top:0;}
.round.b{left:0;bottom:0;}
.round.active{background:linear-gradient(145deg,#ffffff,#c9d8ca 55%,#748476);}
.sys{display:flex;gap:clamp(8px,2vmin,18px);flex:0 0 auto;}
.pill{
  height:calc(var(--a)*.44);min-height:38px;padding:0 clamp(12px,2.6vmin,24px);
  border-radius:999px;font-size:clamp(9px,1.7vmin,13px);letter-spacing:.12em;font-weight:700;
  background:linear-gradient(145deg,#27342b,#141b16 60%,#0d110e);
}
.pill.active{background:linear-gradient(145deg,#3b523f,#223026 60%,#121914);}
footer{
  flex:0 0 auto;display:flex;align-items:center;justify-content:space-between;
  height:clamp(20px,4vh,32px);border-top:1px solid #1c2820;color:#5f7063;
  font-size:clamp(8px,1.5vmin,11px);letter-spacing:.18em;padding:0 4px;
}
@media (orientation:portrait){
  :root{--d:clamp(52px,17.5vw,94px);--a:clamp(66px,22vw,120px);}
  main{padding-bottom:calc(var(--gap)*.5);}
}
@media (max-height:430px){
  :root{--d:clamp(40px,15.5vh,66px);--a:clamp(50px,20vh,78px);--gap:8px;}
  header{height:34px;}
  .brand{font-size:12px;}
  footer{height:18px;}
  .conn{font-size:9px;}
}
@media (max-width:340px){
  :root{--d:clamp(46px,16vw,76px);--a:clamp(58px,20vw,92px);--gap:6px;}
  .pill{min-height:34px;padding:0 10px;}
}
</style>
</head>
<body>
<div id="app">
  <header>
    <div class="brand"><span class="brand-dot"></span>ESP32-GBC</div>
    <div class="conn"><span id="dot" class="dot"></span><span id="status">CONNECTING</span></div>
  </header>
  <main>
    <section class="side left">
      <div class="dpad" aria-label="Directional pad">
        <button class="key pad up" data-btn="up" aria-label="Up"><span class="arrow">&#9650;</span></button>
        <button class="key pad left" data-btn="left" aria-label="Left"><span class="arrow">&#9664;</span></button>
        <div class="hub"></div>
        <button class="key pad right" data-btn="right" aria-label="Right"><span class="arrow">&#9654;</span></button>
        <button class="key pad down" data-btn="down" aria-label="Down"><span class="arrow">&#9660;</span></button>
      </div>
    </section>
    <section class="side right">
      <div class="ab">
        <button class="key round b" data-btn="b" aria-label="B">B</button>
        <button class="key round a" data-btn="a" aria-label="A">A</button>
      </div>
      <div class="sys">
        <button class="key pill" data-btn="select" aria-label="Select">SELECT</button>
        <button class="key pill" data-btn="start" aria-label="Start">START</button>
      </div>
    </section>
  </main>
  <footer><span>HOLD TO PLAY</span><span>WS :81</span></footer>
</div>
<script>
(function(){
  "use strict";
  var WS_PORT = 81;
  var bits = {a:1,b:2,select:4,start:8,right:16,left:32,up:64,down:128};
  var statusEl = document.getElementById("status");
  var dotEl = document.getElementById("dot");
  var keys = Array.prototype.slice.call(document.querySelectorAll("[data-btn]"));
  var byName = new Map();
  keys.forEach(function(k){ byName.set(k.dataset.btn, k); });
  var pressedBy = new Map();
  var idToName = new Map();
  var active = new Set();
  var ws = null;
  var lastMask = -1;
  var reconnectTimer = 0;
  var visible = !document.hidden;
  var packet = new Uint8Array(1);

  function setStatus(text, cls){
    statusEl.textContent = text;
    dotEl.className = "dot " + (cls || "");
  }
  function mask(){
    var m = 0;
    active.forEach(function(n){ m |= (bits[n] || 0); });
    return m & 255;
  }
  function visual(name){
    var el = byName.get(name);
    if(el) el.classList.toggle("active", active.has(name));
  }
  function send(force){
    var m = mask();
    if(!force && m === lastMask) return;
    lastMask = m;
    if(ws && ws.readyState === 1){
      packet[0] = m;
      try { ws.send(packet); } catch(e) {}
    }
  }
  function press(name, id){
    if(!bits[name]) return;
    var s = pressedBy.get(name);
    if(!s){ s = new Set(); pressedBy.set(name, s); }
    if(s.has(id)) return;
    s.add(id);
    idToName.set(id, name);
    active.add(name);
    visual(name);
    send(false);
  }
  function release(name, id){
    var s = pressedBy.get(name);
    if(s){ s.delete(id); if(!s.size) active.delete(name); }
    if(idToName.get(id) === name) idToName.delete(id);
    visual(name);
    send(false);
  }
  function releaseId(id){
    var n = idToName.get(id);
    if(n) release(n, id);
  }
  function releaseAll(){
    active.clear();
    pressedBy.forEach(function(s){ s.clear(); });
    idToName.clear();
    keys.forEach(function(k){ k.classList.remove("active"); });
    send(true);
  }
  function schedule(){
    clearTimeout(reconnectTimer);
    if(visible) reconnectTimer = setTimeout(connect, 1200);
  }
  function connect(){
    if(!visible) return;
    if(ws && (ws.readyState === 0 || ws.readyState === 1)) return;
    clearTimeout(reconnectTimer);
    setStatus("CONNECTING", "warn");
    var socket;
    try {
      socket = new WebSocket("ws://" + location.hostname + ":" + WS_PORT);
      socket.binaryType = "arraybuffer";
    } catch(e) {
      setStatus("WS ERROR", "bad");
      schedule();
      return;
    }
    ws = socket;
    socket.onopen = function(){
      if(ws !== socket) return;
      lastMask = -1;
      setStatus("CONNECTED", "ok");
      send(true);
    };
    socket.onclose = function(){
      if(ws !== socket) return;
      lastMask = -1;
      releaseAll();
      setStatus("DISCONNECTED", "bad");
      schedule();
    };
    socket.onerror = function(){
      if(ws !== socket) return;
      try { socket.close(); } catch(e) {}
    };
  }

  if(window.PointerEvent){
    keys.forEach(function(el){
      el.addEventListener("pointerdown", function(e){
        if(e.pointerType === "mouse" && e.button !== 0) return;
        e.preventDefault();
        press(el.dataset.btn, e.pointerId);
      }, {passive:false});
      el.addEventListener("pointerleave", function(e){
        if(e.pointerType === "mouse") releaseId(e.pointerId);
      }, {passive:true});
      el.addEventListener("contextmenu", function(e){ e.preventDefault(); });
    });
    window.addEventListener("pointerup", function(e){ releaseId(e.pointerId); }, {passive:true});
    window.addEventListener("pointercancel", function(e){ releaseId(e.pointerId); }, {passive:true});
  } else {
    keys.forEach(function(el){
      el.addEventListener("touchstart", function(e){
        e.preventDefault();
        for(var i=0;i<e.changedTouches.length;i++)
          press(el.dataset.btn, e.changedTouches[i].identifier);
      }, {passive:false});
      el.addEventListener("touchend", function(e){
        for(var i=0;i<e.changedTouches.length;i++) releaseId(e.changedTouches[i].identifier);
      }, {passive:true});
      el.addEventListener("touchcancel", function(e){
        for(var i=0;i<e.changedTouches.length;i++) releaseId(e.changedTouches[i].identifier);
      }, {passive:true});
      el.addEventListener("mousedown", function(e){
        if(e.button === 0){ e.preventDefault(); press(el.dataset.btn, "mouse"); }
      });
      el.addEventListener("mouseup", function(e){ if(e.button === 0) releaseId("mouse"); });
      el.addEventListener("mouseleave", function(){ releaseId("mouse"); });
      el.addEventListener("contextmenu", function(e){ e.preventDefault(); });
    });
  }

  window.addEventListener("blur", releaseAll);
  window.addEventListener("pagehide", function(){
    releaseAll();
    try { if(ws) ws.close(); } catch(e) {}
  });
  document.addEventListener("visibilitychange", function(){
    visible = !document.hidden;
    if(!visible){
      releaseAll();
      try { if(ws) ws.close(); } catch(e) {}
    } else {
      connect();
    }
  });
  document.addEventListener("contextmenu", function(e){ e.preventDefault(); });
  document.addEventListener("gesturestart", function(e){ e.preventDefault(); });
  var lastTouch = 0;
  document.addEventListener("touchend", function(e){
    var now = Date.now();
    if(now - lastTouch < 300) e.preventDefault();
    lastTouch = now;
  }, {passive:false});

  connect();
})();
</script>
</body>
</html>
)PAGE";
