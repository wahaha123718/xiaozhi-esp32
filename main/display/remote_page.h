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
.song{display:flex;justify-content:space-between;gap:10px;padding:11px 12px;border-radius:10px;
  background:#0f1720;border:1px solid #22303d;margin-bottom:8px;font-size:15px}
.song:active{background:#1d2a37}
.song b{font-weight:500;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.song span{color:#7d92a3;font-size:13px;flex:none}
.playbar{display:flex;align-items:center;gap:8px;margin-top:6px}
.playbar button{margin-top:0;height:42px}
.playbar .mini{flex:1;background:#22303d;color:#cfe2ee;font-size:15px}
.np{font-size:15px;color:#2ee6a8;margin-bottom:2px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.np small{color:#7d92a3;font-size:12px;margin-left:6px}
input[type=text]{width:100%;height:46px;border-radius:11px;background:#0f1720;color:#e8f1f5;
  border:1px solid #2c3d4d;padding:0 12px;font-size:16px;font-family:inherit}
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
  <h2>在线音乐</h2>
  <div class="np" id="np">没在放歌</div>
  <div class="row" style="margin-top:8px">
    <input type="text" id="q" placeholder="歌名或歌手，比如 晴天">
    <button style="flex:0 0 88px;margin-top:0" onclick="searchMusic()">搜索</button>
  </div>
  <div id="results" style="margin-top:10px"></div>
  <div class="playbar">
    <button class="mini" onclick="prevSong()">上一首</button>
    <button class="mini" onclick="togglePause()" id="btnPause">暂停</button>
    <button class="mini" onclick="nextSong()">下一首</button>
  </div>
  <input type="range" id="mv" min="0" max="100" step="5">
  <div class="brv"><span>音量</span><span id="mvv">70%</span><span></span></div>
  <details style="margin-top:12px">
    <summary style="color:#7d92a3;font-size:13px">音乐源设置（网易云哪天关了改这里）</summary>
    <div style="margin-top:10px">
      <input type="text" id="srcSearch" placeholder="搜索地址">
      <input type="text" id="srcStream" placeholder="取歌地址" style="margin-top:8px">
      <input type="text" id="srcLyric" placeholder="歌词地址" style="margin-top:8px">
      <button class="ghost" onclick="saveSource()">保存地址</button>
      <div class="brv" style="margin-top:6px"><span>地址里用 {q} 表示歌名、{id} 表示歌曲 ID</span></div>
    </div>
  </details>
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

var list=[],idx=-1,mvT=null;
function fmt(ms){var t=Math.floor(ms/1000);return Math.floor(t/60)+':'+('0'+(t%60)).slice(-2)}
function searchMusic(){
  var q=$('q').value.trim();
  if(!q){toast('先输歌名或歌手',true);return}
  $('results').innerHTML='<div class="brv"><span>搜索中…</span></div>';
  fetch('/api/music/search',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:'q='+encodeURIComponent(q)})
  .then(function(r){return r.json()})
  .then(function(d){
    var songs=(d&&d.result&&d.result.songs)||[];
    if(!songs.length){$('results').innerHTML='<div class="brv"><span>没搜到，换个词试试</span></div>';return}
    list=songs.map(function(x){
      return {id:x.id,name:x.name,artist:(x.artists&&x.artists[0]?x.artists[0].name:''),dur:x.duration};
    });
    var h='';
    for(var i=0;i<list.length;i++){
      h+='<div class="song" onclick="playSong('+i+')"><b>'+esc(list[i].name)+'</b>'
        +'<span>'+esc(list[i].artist)+'</span></div>';
    }
    $('results').innerHTML=h;
  })
  .catch(function(){toast('搜歌失败，可能设备连不上网易云',true);
    $('results').innerHTML='<div class="brv"><span>搜索失败</span></div>'});
}
function esc(s){return String(s||'').replace(/[&<>"]/g,function(c){
  return {'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]})}
function playSong(i){
  if(i<0||i>=list.length)return;
  idx=i;var s=list[i];
  fetch('/api/music/play',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:'id='+s.id+'&name='+encodeURIComponent(s.name)+'&artist='+encodeURIComponent(s.artist)+'&dur='+(s.dur||0)})
  .then(function(r){return r.json()})
  .then(function(d){ if(d.ok)toast('正在播放：'+s.name); else toast('这首放不出来（可能版权限制）',true) })
  .catch(function(){toast('连不上设备',true)});
}
function nextSong(){ if(idx>=0&&idx+1<list.length)playSong(idx+1); else toast('后面没有了',true) }
function prevSong(){ if(idx>0)playSong(idx-1); else toast('前面没有了',true) }
function ctl(a,extra){
  fetch('/api/music/ctl',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:'action='+a+(extra||'')})
  .then(function(r){return r.json()}).then(function(){pollMusic()})
  .catch(function(){toast('连不上设备',true)});
}
function togglePause(){ ctl(paused?'resume':'pause') }
var paused=false;
function pollMusic(){
  fetch('/api/music/state').then(function(r){return r.json()}).then(function(s){
    paused=!!s.paused;
    $('btnPause').textContent=s.paused?'继续':'暂停';
    if(s.active){
      $('np').innerHTML=esc(s.title)+'<small>'+esc(s.artist)+'</small>';
      $('np').title=s.active?fmt(s.pos)+' / '+fmt(s.dur):'';
    }else{
      $('np').textContent='没在放歌';
    }
    if(s.volume!==undefined&&document.activeElement!==$('mv')){
      $('mv').value=s.volume;$('mvv').textContent=s.volume+'%';
    }
  }).catch(function(){});
}
function saveSource(){
  var b='search='+encodeURIComponent($('srcSearch').value.trim())
    +'&stream='+encodeURIComponent($('srcStream').value.trim())
    +'&lyric='+encodeURIComponent($('srcLyric').value.trim());
  fetch('/api/music/source',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:b})
  .then(function(r){return r.json()}).then(function(d){
    if(d.ok)toast('音乐源已保存'); else toast('保存失败',true)})
  .catch(function(){toast('连不上设备',true)});
}
fetch('/api/music/source').then(function(r){return r.json()}).then(function(d){
  $('srcSearch').value=d.search||'';$('srcStream').value=d.stream||'';$('srcLyric').value=d.lyric||''
}).catch(function(){});
setInterval(pollMusic,2000);pollMusic();
$('mv').oninput=function(){$('mvv').textContent=this.value+'%'};
$('mv').onchange=function(){ctl('volume','&v='+this.value)};
$('q').onkeydown=function(e){if(e.key==='Enter')searchMusic()};

$('prov').onchange=function(){fillCity()};
$('city').onchange=function(){fillArea()};
$('area').onchange=function(){};
$('br').oninput=function(){$('brv').textContent=this.value+'%'};
$('br').onchange=function(){saveBr()};
</script>
</body></html>)HTML";
