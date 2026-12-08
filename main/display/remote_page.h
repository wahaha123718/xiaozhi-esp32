// 手机遥控页面（内嵌在固件里，手机浏览器打开设备 IP 即可）
#pragma once

const char kRemotePageHtml[] = R"HTML(<!DOCTYPE html>
<html lang="zh-CN"><head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1">
<meta name="theme-color" content="#0f1720">
<title>小智屏幕遥控</title>
<style>
*{box-sizing:border-box;-webkit-tap-highlight-color:transparent}
body{margin:0;padding:16px 14px 28px;background:#0f1720;color:#e8f1f5;
     font:16px/1.5 -apple-system,"PingFang SC","Microsoft YaHei",sans-serif}
h1{font-size:19px;margin:0 0 4px;letter-spacing:.5px}
.sub{color:#7d92a3;font-size:13px;margin-bottom:14px}
.card{background:#16202b;border:1px solid #22303d;border-radius:14px;padding:14px;margin-bottom:14px}
.card h2{font-size:15px;margin:0 0 12px;color:#9fb3c4;font-weight:500}
.now{font-size:20px;color:#2ee6a8;font-weight:600}
.row{display:flex;gap:8px}
.row>*{flex:1;min-width:0}
select,button{width:100%;height:46px;border-radius:11px;font-size:16px;font-family:inherit}
select{background:#0f1720;color:#e8f1f5;border:1px solid #2c3d4d;padding:0 10px;
       appearance:none;background-image:linear-gradient(45deg,transparent 50%,#7d92a3 50%),linear-gradient(135deg,#7d92a3 50%,transparent 50%);
       background-position:calc(100% - 18px) 20px,calc(100% - 13px) 20px;background-size:5px 5px,5px 5px;background-repeat:no-repeat}
button{background:#2ee6a8;color:#08130f;border:0;font-weight:600;margin-top:12px}
button:active{background:#26c894}
button.ghost{background:#22303d;color:#cfe2ee}
input[type=range]{width:100%;height:44px;background:transparent;-webkit-appearance:none;margin:0}
input[type=range]::-webkit-slider-runnable-track{height:8px;border-radius:4px;background:#24333f}
input[type=range]::-webkit-slider-thumb{-webkit-appearance:none;width:28px;height:28px;border-radius:50%;
  background:#2ee6a8;margin-top:-10px;border:3px solid #0f1720}
.brv{display:flex;justify-content:space-between;color:#9fb3c4;font-size:13px;margin-top:2px}
#msg{min-height:20px;font-size:14px;color:#2ee6a8;text-align:center;margin-top:4px}
#msg.err{color:#ff7b72}
.tip{color:#5f7383;font-size:12px;line-height:1.6;margin-top:18px}
</style></head><body>
<h1>小智屏幕遥控</h1>
<div class="sub">同一 Wi-Fi 下打开，改完立即生效</div>

<div class="card">
  <h2>当前显示</h2>
  <div class="now" id="now">读取中…</div>
</div>

<div class="card">
  <h2>显示哪个城市的天气</h2>
  <div class="row">
    <select id="prov"></select>
    <select id="city"></select>
  </div>
  <div class="row" style="margin-top:8px">
    <select id="area"></select>
  </div>
  <button onclick="saveCity()">保存城市</button>
</div>

<div class="card">
  <h2>屏幕亮度</h2>
  <input type="range" id="br" min="10" max="100" step="5">
  <div class="brv"><span>暗</span><span id="brv">75%</span><span>亮</span></div>
  <button onclick="saveBr()">应用亮度</button>
</div>

<div id="msg"></div>
<div class="tip">城市数据来自中国天气网。保存后设备会马上重新拉一次天气。<br>亮度改完断电也记得住。</div>

<script>
var T=null,provS=null,cityS=null,areaS=null,msgT=null;
function $(id){return document.getElementById(id)}
function toast(t,err){var m=$('msg');m.textContent=t;m.className=err?'err':'';clearTimeout(msgT);
  msgT=setTimeout(function(){m.textContent=''},4000)}
function fill(sel,list,keep){sel.innerHTML='';for(var i=0;i<list.length;i++){sel.add(new Option(list[i],list[i]))}
  if(keep&&list.indexOf(keep)>=0)sel.value=keep}
function fillCity(keep){var p=$('prov').value;var c=T[p]?Object.keys(T[p]):[];
  fill($('city'),c,keep);fillArea()}
function fillArea(keep){var p=$('prov').value,c=$('city').value;
  var a=(T[p]&&T[p][c])?Object.keys(T[p][c]):[];fill($('area'),a,keep)}
function saveCity(){
  var p=$('prov').value,c=$('city').value,a=$('area').value;
  if(!a){toast('请先选到区县',true);return}
  var code=T[p][c][a];
  fetch('/api/city',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:'code='+code+'&name='+encodeURIComponent(a)})
  .then(function(r){return r.json()})
  .then(function(d){ if(d.ok){$('now').textContent=a+'（'+code+'）';toast('已保存，正在刷新天气…')}
    else toast('保存失败',true) })
  .catch(function(){toast('连不上设备',true)})
}
function saveBr(){
  var v=$('br').value;
  fetch('/api/brightness',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'v='+v})
  .then(function(r){return r.json()})
  .then(function(d){ if(d.ok)toast('亮度已设为 '+v+'%'); else toast('设置失败',true) })
  .catch(function(){toast('连不上设备',true)})
}
fetch('/api/state').then(function(r){return r.json()}).then(function(s){
  $('now').textContent=(s.name||'未知')+'（'+(s.code||'')+'）';
  $('br').value=s.brightness; $('brv').textContent=s.brightness+'%';
  fetch('/cities.json').then(function(r){return r.json()}).then(function(t){
    T=t;
    var ps=Object.keys(T); fill($('prov'),ps);
    // 尽量定位到当前城市
    for(var p in T)for(var c in T[p])for(var a in T[p][c]){
      if(T[p][c][a]===s.code){$('prov').value=p;fillCity(c);fillArea(a);return}
    }
    fillCity();
  });
});
$('prov').onchange=function(){fillCity()};
$('city').onchange=function(){fillArea()};
$('area').onchange=function(){};
$('br').oninput=function(){$('brv').textContent=this.value+'%'};
$('br').onchange=function(){saveBr()};
</script>
</body></html>)HTML";
