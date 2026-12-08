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
button.ghost.danger{background:#3a2530;color:#ffb4a8}
input[type=file]{width:100%;font-size:14px;color:#9fb3c4;background:#0f1720;
  border:1px dashed #2c3d4d;border-radius:11px;padding:12px}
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

<div class="card">
  <h2>待机背景图</h2>
  <input type="file" id="bgfile" accept="image/*">
  <button onclick="uploadBg()">上传并应用</button>
  <button class="ghost danger" onclick="resetBg()">恢复默认背景</button>
  <div class="brv" style="margin-top:8px"><span id="bgtip">选一张照片，会自动裁成 240×320</span></div>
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
function toRgb565(file,cb){
  var img=new Image(),url=URL.createObjectURL(file);
  img.onload=function(){
    var W=240,H=320,cv=document.createElement('canvas');
    cv.width=W;cv.height=H;
    var g=cv.getContext('2d');
    var s=Math.max(W/img.width,H/img.height);   // 等比铺满，多余部分裁掉
    g.drawImage(img,(W-img.width*s)/2,(H-img.height*s)/2,img.width*s,img.height*s);
    var d=g.getImageData(0,0,W,H).data,out=new Uint8Array(W*H*2);
    for(var i=0,j=0;i<d.length;i+=4){
      var v=((d[i]>>3)<<11)|((d[i+1]>>2)<<5)|(d[i+2]>>3);
      out[j++]=v&255;out[j++]=v>>8;
    }
    URL.revokeObjectURL(url);
    cb(out);
  };
  img.onerror=function(){URL.revokeObjectURL(url);$('bgtip').textContent='这张图片读不出来，换一张'};
  img.src=url;
}
function uploadBg(){
  var f=$('bgfile').files[0];
  if(!f){toast('先选一张图片',true);return}
  $('bgtip').textContent='正在转换…';
  toRgb565(f,function(bytes){
    $('bgtip').textContent='上传中，大约 3~8 秒…';
    fetch('/api/bg',{method:'POST',headers:{'Content-Type':'application/octet-stream'},body:bytes})
      .then(function(r){return r.json()})
      .then(function(d){
        if(d.ok){$('bgtip').textContent='已应用，断电重启也还在';toast('背景已换')}
        else {$('bgtip').textContent='上传失败，换张小一点的图片试试';toast('上传失败',true)}
      })
      .catch(function(){$('bgtip').textContent='连不上设备，确认手机和屏幕在同一个 Wi-Fi';toast('连不上设备',true)});
  });
}
function resetBg(){
  fetch('/api/bg/reset',{method:'POST'})
    .then(function(r){return r.json()})
    .then(function(d){ if(d.ok){$('bgtip').textContent='已恢复固件自带的那张背景';toast('已恢复默认')} })
    .catch(function(){toast('连不上设备',true)});
}

$('prov').onchange=function(){fillCity()};
$('city').onchange=function(){fillArea()};
$('area').onchange=function(){};
$('br').oninput=function(){$('brv').textContent=this.value+'%'};
$('br').onchange=function(){saveBr()};
</script>
</body></html>)HTML";
