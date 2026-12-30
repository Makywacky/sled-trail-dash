// The phone page. It lives in its own tab so the Arduino IDE doesn't trip over the JavaScript.
#pragma once
const char PAGE[] = R"HTML(<!doctype html><html><head><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1"><title>Trail Dash</title><style>
body{margin:0;background:#000;color:#fff;font:18px system-ui,sans-serif;text-align:center}
#b{padding:12px;font-size:22px;font-weight:600}#s{font-size:110px;font-weight:700;line-height:1.1}
.r{display:flex;justify-content:space-around;margin:14px 0}svg{width:120px;height:120px;display:block;margin:auto}
pre{text-align:left;font-size:14px;color:#bbb;padding:0 14px;white-space:pre-wrap}input,button{font:inherit;padding:10px;border-radius:8px;border:1px solid #555;background:#222;color:#fff}input{width:9em}</style></head><body>
<div id=b>Connecting</div><div id=s>--</div>km/h
<div class=r><div>Top<br><b id=top></b></div><div>Trip<br><b id=trip></b></div><div>Alt<br><b id=alt></b></div></div>
<div class=r><div>Buddy<svg viewBox="-50 -50 100 100"><circle r=46 fill=none stroke=#555 /><path id=a1 fill=#0f0 d="M0-40L22 30 0 14-22 30Z"/></svg><b id=d1></b></div>
<div>Start<svg viewBox="-50 -50 100 100"><circle r=46 fill=none stroke=#555 /><path id=a2 fill=#0ff d="M0-40L22 30 0 14-22 30Z"/></svg><b id=d2></b></div></div>
<p><input id=nm maxlength=11 aria-label="Your name"> <button onclick="post('/name',$('nm').value)">Save name</button></p>
<p><button onclick="post('/pair','')">Pair with buddy</button></p><p id=msg></p>
<pre id=dbg></pre><script>
const $=i=>document.getElementById(i),dist=m=>m<0?'--':m<1000?m+' m':(m/1000).toFixed(1)+' km';
function arrow(e,deg,on){e.style.display=on?'':'none';e.setAttribute('transform','rotate('+deg+')')}
let named=false;async function post(u,b){try{const r=await fetch(u,{method:'POST',headers:{'Content-Type':'text/plain'},body:b});$('msg').textContent=await r.text()}catch(e){$('msg').textContent='That did not go through, try again'}}
async function tick(){try{
 const c=new AbortController(),k=setTimeout(()=>c.abort(),2000);
 const j=await(await fetch('/data',{signal:c.signal,cache:'no-store'})).json();clearTimeout(k);
 if(!named){$('nm').value=j.name;named=true}
 $('b').textContent=j.banner;$('b').style.background=j.bg;$('b').style.color=j.fg;
 $('s').textContent=j.fix?j.kmh:'--';$('top').textContent=j.top+' km/h';$('trip').textContent=j.trip+' km';
 $('alt').textContent=j.fix?j.alt+' m':'--';
 arrow($('a1'),j.buddyDeg,j.buddyM>=0&&j.hdgOk);arrow($('a2'),j.startDeg,j.startM>=0&&j.hdgOk);
 $('d1').textContent=dist(j.buddyM);$('d2').textContent=dist(j.startM);
 $('dbg').textContent=Object.entries(j.debug).map(([k,v])=>k+': '+v).join('\n');
}catch(e){$('b').textContent='No connection to the dash';$('b').style.background='#a00';$('b').style.color='#fff'}
setTimeout(tick,300)}tick();</script></body></html>)HTML";
