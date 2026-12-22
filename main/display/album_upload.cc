#include "album_upload.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_http_server.h>
#include <esp_log.h>

#include "board.h"
#include "photo_album.h"
#include "wifi_manager.h"

#define TAG "AlbumUpload"

namespace {

// Single-page photo manager served at http://<board>:8080/. Kept in .rodata;
// all layout/cropping happens in the browser (canvas -> 480x480 JPEG), so the
// board only receives ready-to-store JPEGs.
const char kAlbumWebPage[] = R"ALBUMHTML(<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">
<meta name="theme-color" content="#0f151a">
<title>小智相册</title>
<style>
:root{--bg:#0f151a;--card:#18222a;--line:#24323d;--text:#e9f1f6;--muted:#8ba0ae;--accent:#5ad1b8;--danger:#ff7a7a}
*{box-sizing:border-box;-webkit-tap-highlight-color:transparent}
body{margin:0;background:var(--bg);color:var(--text);font:15px/1.5 -apple-system,BlinkMacSystemFont,"Segoe UI","PingFang SC","Microsoft YaHei",sans-serif}
.wrap{max-width:620px;margin:0 auto;padding:18px 14px 40px}
header{padding:6px 4px 14px}
h1{margin:0;font-size:22px;letter-spacing:.5px}
#stat{color:var(--muted);font-size:13px;margin-top:4px}
h2{font-size:15px;margin:0}
.panel{background:var(--card);border:1px solid var(--line);border-radius:16px;padding:14px;margin-bottom:14px}
.pick{position:relative;display:block;width:100%;text-align:center;padding:15px;border-radius:12px;background:linear-gradient(135deg,#39bfa4,#2c9d93);color:#06221d;font-size:16px;font-weight:600;cursor:pointer;user-select:none;overflow:hidden}
.pick:active{filter:brightness(.92)}
.pick input{position:absolute;inset:0;width:100%;height:100%;opacity:0;cursor:pointer;font-size:0}
.tip{color:var(--muted);font-size:12.5px;margin-top:9px;text-align:center;line-height:1.6}
.bar{height:6px;border-radius:3px;background:#0d1419;overflow:hidden;margin-top:8px}
.bar i{display:block;height:100%;width:0;background:var(--accent);transition:width .12s}
#queue{display:none;margin-top:10px;font-size:13px;color:var(--muted)}
.head{display:flex;align-items:center;justify-content:space-between;margin:20px 4px 10px}
button{font:inherit;color:var(--text);background:#22303a;border:1px solid var(--line);border-radius:10px;padding:7px 12px;cursor:pointer}
button:active{filter:brightness(1.15)}
button:disabled{opacity:.35;cursor:default}
button.primary{background:linear-gradient(135deg,#39bfa4,#2c9d93);color:#06221d;border:none;font-weight:600}
button.danger{color:var(--danger)}
.grid{display:grid;grid-template-columns:repeat(2,1fr);gap:10px}
@media(min-width:520px){.grid{grid-template-columns:repeat(3,1fr)}}
.card{background:var(--card);border:1px solid var(--line);border-radius:14px;overflow:hidden;display:flex;flex-direction:column}
.thumb{width:100%;aspect-ratio:1/1;background:#0a0f13;display:block;object-fit:cover}
.meta{padding:8px 10px 0;font-size:12.5px;min-width:0}
.meta .n{display:block;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.meta .s{color:var(--muted);font-size:11.5px}
.ops{display:flex;gap:6px;padding:8px 10px 10px}
.ops button{flex:1;padding:6px 0;font-size:14px}
.empty{color:var(--muted);font-size:13.5px;text-align:center;padding:22px 10px 8px;line-height:1.7}
.mask{position:fixed;inset:0;background:rgba(4,8,11,.86);display:none;align-items:center;justify-content:center;padding:14px;z-index:10}
.mask.show{display:flex}
.sheet{width:100%;max-width:360px;background:var(--card);border:1px solid var(--line);border-radius:18px;padding:14px}
.sheet .t{font-size:14.5px;margin:0 4px 10px;display:flex;justify-content:space-between;align-items:center}
#cvwrap{width:100%;aspect-ratio:1/1;max-width:332px;margin:0 auto;border-radius:12px;overflow:hidden;background:#000}
#cv{width:100%;height:100%;display:block;touch-action:none;cursor:grab}
.rng{width:100%;margin:12px 0 4px;accent-color:var(--accent)}
.row{display:flex;gap:10px;margin-top:10px}
.row button{flex:1;padding:11px 0;font-size:15px}
.toast{position:fixed;left:50%;bottom:26px;transform:translateX(-50%);background:#22303a;border:1px solid var(--line);color:var(--text);padding:10px 16px;border-radius:999px;font-size:13.5px;max-width:88vw;text-align:center;opacity:0;pointer-events:none;transition:opacity .2s;z-index:20}
.toast.show{opacity:1}
</style>
</head>
<body>
<div class="wrap">
<header><h1>小智相册</h1><div id="stat">读取中…</div></header>
<section class="panel">
  <label class="pick">选择照片上传<input id="file" type="file" accept="image/*" multiple></label>
  <div class="tip">照片会自动裁成方形 480×480 JPEG（约 40–80 KB）再传到板子上；可一次多选。</div>
  <div id="queue"><span id="qtext"></span><div class="bar"><i id="qbar"></i></div></div>
</section>
<div class="head"><h2>相册里的照片</h2><button id="reload">刷新</button></div>
<div id="grid" class="grid"></div>
<div id="empty" class="empty" style="display:none"></div>
</div>
<div id="crop" class="mask">
  <div class="sheet">
    <div class="t"><span id="croptitle">裁剪</span><span style="color:var(--muted);font-size:12px">拖动 / 缩放</span></div>
    <div id="cvwrap"><canvas id="cv" width="300" height="300"></canvas></div>
    <input id="zoom" class="rng" type="range" min="0" max="100" value="0">
    <div class="row"><button id="cancel">取消</button><button id="ok" class="primary">上传这张</button></div>
  </div>
</div>
<div id="toast" class="toast"></div>
<script>
(function(){
'use strict';
var $ = function(id){ return document.getElementById(id); };
var cv = $('cv'), ctx = cv.getContext('2d'), S = 300;
var lib = { photos: [], using_demo: true, max: 64, revision: 0 };
var libRev = -1, libCount = -1;
var crop = null;
var queue = [], qIndex = 0, uploading = false, toastTimer = 0;

function toast(msg){
  var t = $('toast'); t.textContent = msg; t.classList.add('show');
  clearTimeout(toastTimer); toastTimer = setTimeout(function(){ t.classList.remove('show'); }, 2400);
}
function kb(n){ return n >= 1048576 ? (n/1048576).toFixed(1)+' MB' : Math.max(1, Math.round(n/1024))+' KB'; }
function api(path, method){
  return fetch(path, { method: method || 'GET', cache: 'no-store' }).then(function(r){ return r.json(); });
}

var cards = [], cardsKeys = [];
function photoKey(p, i){ return i + ':' + p.crc + ':' + p.size + ':' + p.name; }
function makeCard(p, i, n){
  var card = document.createElement('div'); card.className = 'card';
  var img = document.createElement('img'); img.className = 'thumb'; img.loading = 'lazy';
  img.src = '/photo?index=' + i + '&v=' + p.crc; img.alt = p.name;
  var meta = document.createElement('div'); meta.className = 'meta';
  var nm = document.createElement('span'); nm.className = 'n'; nm.textContent = p.name; nm.title = p.name;
  var sz = document.createElement('span'); sz.className = 's'; sz.textContent = kb(p.size);
  meta.appendChild(nm); meta.appendChild(sz);
  var ops = document.createElement('div'); ops.className = 'ops';
  var up = document.createElement('button'); up.textContent = '↑'; up.title = '上移'; up.disabled = (i === 0);
  up.onclick = function(){ movePhoto(i, i - 1); };
  var dn = document.createElement('button'); dn.textContent = '↓'; dn.title = '下移'; dn.disabled = (i === n - 1);
  dn.onclick = function(){ movePhoto(i, i + 1); };
  var del = document.createElement('button'); del.textContent = '✕'; del.title = '删除'; del.className = 'danger';
  del.onclick = function(){ removePhoto(i, p.name); };
  ops.appendChild(up); ops.appendChild(dn); ops.appendChild(del);
  card.appendChild(img); card.appendChild(meta); card.appendChild(ops);
  return card;
}

function renderLib(){
  var n = lib.photos.length;
  $('stat').textContent = '已存 ' + n + ' / ' + lib.max + ' 张' + (lib.using_demo ? ' · 当前显示内置示例' : '');
  var grid = $('grid');
  var empty = $('empty');
  if (lib.using_demo) {
    empty.style.display = 'block';
    empty.textContent = '还没有上传照片，板子正在显示 3 张内置示例。选几张照片上传试试吧。';
  } else {
    empty.style.display = 'none';
  }
  // Keep cards whose photo, size and position did not change; uploading
  // appends one card at the end and its thumbnail URL (?v=<crc>) is stable,
  // so already-shown thumbnails come from the browser cache instead of being
  // re-fetched from the board on every upload.
  var keys = lib.photos.map(photoKey);
  var keep = 0;
  while (keep < cards.length && keep < keys.length && cardsKeys[keep] === keys[keep]) keep++;
  for (var k = cards.length - 1; k >= keep; --k) grid.removeChild(cards[k]);
  cards.length = keep; cardsKeys.length = keep;
  for (var i = keep; i < n; ++i) {
    var c = makeCard(lib.photos[i], i, n);
    grid.appendChild(c); cards.push(c); cardsKeys.push(keys[i]);
  }
}

function loadLib(force){
  return api('/api/list').then(function(r){
    if (!r || typeof r.count !== 'number') return;
    var dirty = force || r.revision !== libRev || r.count !== libCount;
    lib = r;
    if (dirty) { libRev = r.revision; libCount = r.count; renderLib(); }
  }).catch(function(){});
}

function movePhoto(i, to){
  if (to < 0 || to >= lib.photos.length) return;
  api('/api/move?from=' + i + '&to=' + to, 'POST').then(function(r){
    if (!r.ok) toast('移动失败');
    return loadLib(true);
  }).catch(function(){ toast('网络错误'); });
}

function removePhoto(i, name){
  if (!confirm('删除「' + name + '」？')) return;
  api('/api/delete?index=' + i, 'POST').then(function(r){
    if (!r.ok) { toast('删除失败'); return; }
    toast('已删除');
    return loadLib(true);
  }).catch(function(){ toast('网络错误'); });
}

function isImage(file){
  if (file.type && file.type.indexOf('image/') === 0) return true;
  return /\.(jpe?g|png|webp|gif|bmp|heic|heif)$/i.test(file.name);
}

$('file').addEventListener('change', function(e){
  var files = Array.prototype.slice.call(e.target.files || []).filter(isImage);
  e.target.value = '';
  if (!files.length) { toast('没有可用的图片文件'); return; }
  if (uploading) { toast('正在上传，请稍候'); return; }
  queue = files; qIndex = 0;
  openNext();
});

function updateQueueBar(pct){
  $('queue').style.display = 'block';
  $('qtext').textContent = '第 ' + Math.min(qIndex + 1, queue.length) + ' / ' + queue.length + ' 张' +
      (queue[qIndex] ? ' · ' + queue[qIndex].name : '');
  $('qbar').style.width = Math.max(0, Math.min(100, pct || 0)) + '%';
}

function closeCrop(){
  if (crop && crop.url) URL.revokeObjectURL(crop.url);
  crop = null;
  $('crop').classList.remove('show');
}

function openNext(){
  if (qIndex >= queue.length) { queue = []; $('queue').style.display = 'none'; return; }
  uploading = false;
  updateQueueBar(0);
  var file = queue[qIndex];
  var url = URL.createObjectURL(file);
  var img = new Image();
  img.onload = function(){
    if (!img.naturalWidth || !img.naturalHeight) { URL.revokeObjectURL(url); toast('图片为空'); qIndex++; openNext(); return; }
    crop = { img: img, url: url, file: file,
             base: Math.max(S / img.naturalWidth, S / img.naturalHeight), zoom: 1, ox: 0, oy: 0 };
    centerCrop();
    $('zoom').value = 0;
    $('croptitle').textContent = '裁剪 · 第 ' + (qIndex + 1) + ' / ' + queue.length + ' 张';
    $('ok').disabled = false; $('ok').textContent = '上传这张';
    $('crop').classList.add('show');
    drawCrop();
  };
  img.onerror = function(){ URL.revokeObjectURL(url); toast('无法读取这张图片（格式不支持）'); qIndex++; openNext(); };
  img.src = url;
}

function clampCrop(){
  var sc = crop.base * crop.zoom;
  crop.ox = Math.min(0, Math.max(S - crop.img.naturalWidth * sc, crop.ox));
  crop.oy = Math.min(0, Math.max(S - crop.img.naturalHeight * sc, crop.oy));
}
function centerCrop(){
  crop.ox = (S - crop.img.naturalWidth * crop.base) / 2;
  crop.oy = (S - crop.img.naturalHeight * crop.base) / 2;
  clampCrop();
}
function drawCrop(){
  if (!crop) return;
  var sc = crop.base * crop.zoom;
  ctx.fillStyle = '#000'; ctx.fillRect(0, 0, S, S);
  ctx.imageSmoothingEnabled = true; ctx.imageSmoothingQuality = 'high';
  ctx.drawImage(crop.img, crop.ox, crop.oy, crop.img.naturalWidth * sc, crop.img.naturalHeight * sc);
}
function zoomAt(newZ){
  if (!crop) return;
  var z = Math.min(3, Math.max(1, newZ));
  var oldSc = crop.base * crop.zoom, newSc = crop.base * z;
  var cx = (S / 2 - crop.ox) / oldSc, cy = (S / 2 - crop.oy) / oldSc;
  crop.zoom = z;
  crop.ox = S / 2 - cx * newSc; crop.oy = S / 2 - cy * newSc;
  clampCrop(); drawCrop();
  $('zoom').value = Math.round(((z - 1) / 2) * 100);
}
$('zoom').addEventListener('input', function(e){
  if (!crop) return;
  zoomAt(1 + (Number(e.target.value) / 100) * 2);
});

var pointers = new Map(), pinchDist = 0;
cv.addEventListener('pointerdown', function(e){
  if (!crop) return;
  cv.setPointerCapture(e.pointerId);
  pointers.set(e.pointerId, { x: e.clientX, y: e.clientY });
  if (pointers.size === 2) {
    var p = Array.from(pointers.values());
    pinchDist = Math.hypot(p[0].x - p[1].x, p[0].y - p[1].y);
  }
});
cv.addEventListener('pointermove', function(e){
  if (!crop || !pointers.has(e.pointerId)) return;
  var prev = pointers.get(e.pointerId);
  var cur = { x: e.clientX, y: e.clientY };
  pointers.set(e.pointerId, cur);
  if (pointers.size === 1) {
    var k = S / cv.getBoundingClientRect().width;
    crop.ox += (cur.x - prev.x) * k; crop.oy += (cur.y - prev.y) * k;
    clampCrop(); drawCrop();
  } else if (pointers.size === 2) {
    var p = Array.from(pointers.values());
    var d = Math.hypot(p[0].x - p[1].x, p[0].y - p[1].y);
    if (pinchDist > 0 && d > 0) zoomAt(crop.zoom * d / pinchDist);
    pinchDist = d;
  }
});
function endPointer(e){ pointers.delete(e.pointerId); pinchDist = 0; }
cv.addEventListener('pointerup', endPointer);
cv.addEventListener('pointercancel', endPointer);
cv.addEventListener('wheel', function(e){
  if (!crop) return;
  e.preventDefault();
  zoomAt(crop.zoom + (e.deltaY < 0 ? 0.08 : -0.08));
}, { passive: false });

$('cancel').addEventListener('click', function(){
  if (uploading) return;
  closeCrop(); queue = []; qIndex = 0; $('queue').style.display = 'none';
});

$('ok').addEventListener('click', function(){
  if (!crop || uploading) return;
  var out = document.createElement('canvas');
  out.width = 480; out.height = 480;
  var c = out.getContext('2d');
  c.fillStyle = '#000'; c.fillRect(0, 0, 480, 480);
  c.imageSmoothingEnabled = true; c.imageSmoothingQuality = 'high';
  var k = 480 / S, sc = crop.base * crop.zoom;
  c.drawImage(crop.img, crop.ox * k, crop.oy * k, crop.img.naturalWidth * sc * k, crop.img.naturalHeight * sc * k);
  out.toBlob(function(blob){
    if (!blob) { toast('导出失败，请重试'); return; }
    uploadBlob(blob, crop.file.name);
  }, 'image/jpeg', 0.85);
});

function uploadBlob(blob, origName){
  if (!crop) return;
  uploading = true;
  $('ok').disabled = true; $('ok').textContent = '上传中…';
  var name = (origName || 'photo').replace(/\.[^.]+$/, '') || 'photo';
  name = name.slice(0, 40) + '.jpg';
  var xhr = new XMLHttpRequest();
  xhr.open('POST', '/api/upload?name=' + encodeURIComponent(name));
  xhr.timeout = 30000;
  xhr.upload.onprogress = function(e){ if (e.lengthComputable) updateQueueBar(e.loaded / e.total * 100); };
  xhr.onload = function(){
    var r = {};
    try { r = JSON.parse(xhr.responseText || '{}'); } catch (err) {}
    uploading = false;
    if (r && r.ok) {
      updateQueueBar(100);
      toast('已上传：' + name + '（' + kb(blob.size) + '）');
      closeCrop();
      qIndex++; loadLib(true); openNext();
    } else {
      $('ok').disabled = false; $('ok').textContent = '上传这张';
      toast('上传失败：' + (r.error === 'store_failed' ? '板子存储已满或写入失败' : '请重试'));
    }
  };
  xhr.onerror = xhr.ontimeout = function(){
    uploading = false;
    $('ok').disabled = false; $('ok').textContent = '上传这张';
    toast('网络错误，上传失败');
  };
  xhr.send(blob);
}

$('reload').addEventListener('click', function(){ loadLib(true); });
loadLib(true);
setInterval(function(){ if (document.visibilityState === 'visible' && !uploading) loadLib(false); }, 4000);
})();
</script>
</body>
</html>
)ALBUMHTML";

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

esp_err_t SendJson(httpd_req_t* req, const char* json) {
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
}

void AppendJsonEscaped(std::string& out, const char* s) {
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p != '\0'; ++p) {
        const unsigned char c = *p;
        if (c == '"' || c == '\\') {
            out += '\\';
            out += static_cast<char>(c);
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (c < 0x20) {
            char esc[8];
            snprintf(esc, sizeof(esc), "\\u%04x", c);
            out += esc;
        } else {
            out += static_cast<char>(c);
        }
    }
}

int HexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void UrlDecode(const char* in, char* out, size_t cap) {
    if (out == nullptr || cap == 0) {
        return;
    }
    size_t n = 0;
    for (const char* p = in; *p != '\0' && n + 1 < cap; ++p) {
        if (*p == '%' && p[1] != '\0' && p[2] != '\0') {
            const int hi = HexDigit(p[1]);
            const int lo = HexDigit(p[2]);
            if (hi >= 0 && lo >= 0) {
                out[n++] = static_cast<char>((hi << 4) | lo);
                p += 2;
                continue;
            }
        }
        out[n++] = (*p == '+') ? ' ' : *p;
    }
    out[n] = '\0';
}

bool GetQueryInt(httpd_req_t* req, const char* key, int* out) {
    char query[128];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) {
        return false;
    }
    char val[24];
    if (httpd_query_key_value(query, key, val, sizeof(val)) != ESP_OK) {
        return false;
    }
    char* end = nullptr;
    const long v = strtol(val, &end, 10);
    if (end == val) {
        return false;
    }
    *out = static_cast<int>(v);
    return true;
}

bool GetQueryStr(httpd_req_t* req, const char* key, char* out, size_t cap) {
    char query[256];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) {
        return false;
    }
    char val[160];
    if (httpd_query_key_value(query, key, val, sizeof(val)) != ESP_OK) {
        return false;
    }
    UrlDecode(val, out, cap);
    return true;
}

// ---------------------------------------------------------------------------
// HTTP handlers
// ---------------------------------------------------------------------------

esp_err_t HandleIndex(httpd_req_t* req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, kAlbumWebPage, HTTPD_RESP_USE_STRLEN);
}

esp_err_t HandleList(httpd_req_t* req) {
    PhotoAlbum& album = PhotoAlbum::GetInstance();
    const int n = album.Count();
    const bool demo = album.UsingDemo();

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    char head[160];
    snprintf(head, sizeof(head),
             "{\"using_demo\":%s,\"count\":%d,\"max\":%d,\"revision\":%u,\"photos\":[",
             demo ? "true" : "false", n, PhotoAlbum::kMaxPhotos,
             static_cast<unsigned>(album.Revision()));
    esp_err_t err = httpd_resp_send_chunk(req, head, HTTPD_RESP_USE_STRLEN);
    // Stream one entry per chunk: with up to kMaxPhotos entries the whole JSON
    // no longer fits in the free internal heap, a single entry always does.
    for (int i = 0; i < n && err == ESP_OK; ++i) {
        char name[64] = {};
        size_t size = 0;
        uint32_t crc = 0;
        album.EntryName(i, name, sizeof(name));
        album.EntrySize(i, &size);
        album.EntryCrc(i, &crc);
        std::string item;
        item.reserve(128);
        if (i > 0) {
            item += ',';
        }
        item += "{\"index\":";
        item += std::to_string(i);
        item += ",\"name\":\"";
        AppendJsonEscaped(item, name);
        item += "\",\"size\":";
        item += std::to_string(static_cast<unsigned long>(size));
        item += ",\"crc\":";
        item += std::to_string(static_cast<unsigned long>(crc));
        item += "}";
        err = httpd_resp_send_chunk(req, item.c_str(), item.size());
    }
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, "]}", 2);
    }
    httpd_resp_send_chunk(req, nullptr, 0);
    return ESP_OK;
}

esp_err_t HandlePhoto(httpd_req_t* req) {
    int index = -1;
    if (!GetQueryInt(req, "index", &index)) {
        return SendJson(req, "{\"ok\":false,\"error\":\"bad_index\"}");
    }
    PhotoAlbum& album = PhotoAlbum::GetInstance();
    size_t size = 0;
    if (!album.EntrySize(index, &size) || size == 0 || size > PhotoAlbum::kMaxJpegBytes) {
        httpd_resp_set_status(req, "404 Not Found");
        return SendJson(req, "{\"ok\":false,\"error\":\"not_found\"}");
    }
    uint8_t* buf =
        static_cast<uint8_t*>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (buf == nullptr) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return SendJson(req, "{\"ok\":false,\"error\":\"no_memory\"}");
    }
    if (!album.ReadJpeg(index, buf, size)) {
        heap_caps_free(buf);
        httpd_resp_set_status(req, "404 Not Found");
        return SendJson(req, "{\"ok\":false,\"error\":\"read_failed\"}");
    }
    httpd_resp_set_type(req, "image/jpeg");
    // The page requests /photo?index=i&v=<crc>: one URL always names the same
    // bytes, so the browser may cache it forever and stop re-fetching every
    // thumbnail after each upload or reorder.
    httpd_resp_set_hdr(req, "Cache-Control", "public, max-age=31536000, immutable");
    const esp_err_t err = httpd_resp_send(req, reinterpret_cast<const char*>(buf), size);
    heap_caps_free(buf);
    return err;
}

esp_err_t HandleUpload(httpd_req_t* req) {
    const size_t total = req->content_len;
    if (total < 4 || total > PhotoAlbum::kMaxJpegBytes) {
        ESP_LOGW(TAG, "upload rejected: %u bytes", static_cast<unsigned>(total));
        return SendJson(req, "{\"ok\":false,\"error\":\"bad_size\"}");
    }
    uint8_t* buf =
        static_cast<uint8_t*>(heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (buf == nullptr) {
        ESP_LOGE(TAG, "no PSRAM for %u-byte upload", static_cast<unsigned>(total));
        return SendJson(req, "{\"ok\":false,\"error\":\"no_memory\"}");
    }
    size_t got = 0;
    int timeouts = 0;
    while (got < total) {
        const int r = httpd_req_recv(req, reinterpret_cast<char*>(buf) + got, total - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts > 3) {
                break;
            }
            continue;
        }
        if (r <= 0) {
            break;
        }
        got += static_cast<size_t>(r);
    }
    if (got != total) {
        heap_caps_free(buf);
        ESP_LOGW(TAG, "upload incomplete: %u/%u bytes", static_cast<unsigned>(got),
                 static_cast<unsigned>(total));
        return SendJson(req, "{\"ok\":false,\"error\":\"incomplete\"}");
    }

    char name[64] = "photo.jpg";
    GetQueryStr(req, "name", name, sizeof(name));
    const int index = PhotoAlbum::GetInstance().Add(buf, total, name);
    heap_caps_free(buf);
    if (index < 0) {
        return SendJson(req, "{\"ok\":false,\"error\":\"store_failed\"}");
    }
    char out[64];
    snprintf(out, sizeof(out), "{\"ok\":true,\"index\":%d}", index);
    return SendJson(req, out);
}

esp_err_t HandleDelete(httpd_req_t* req) {
    int index = -1;
    if (!GetQueryInt(req, "index", &index) || index < 0) {
        return SendJson(req, "{\"ok\":false,\"error\":\"bad_index\"}");
    }
    const bool ok = PhotoAlbum::GetInstance().Remove(index);
    return SendJson(req, ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"remove_failed\"}");
}

esp_err_t HandleMove(httpd_req_t* req) {
    int from = -1;
    int to = -1;
    if (!GetQueryInt(req, "from", &from) || !GetQueryInt(req, "to", &to) || from < 0 || to < 0) {
        return SendJson(req, "{\"ok\":false,\"error\":\"bad_args\"}");
    }
    const bool ok = PhotoAlbum::GetInstance().Move(from, to);
    return SendJson(req, ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"move_failed\"}");
}

void RegisterRoutes(httpd_handle_t server) {
    const httpd_uri_t routes[] = {
        {"/", HTTP_GET, HandleIndex, nullptr},
        {"/api/list", HTTP_GET, HandleList, nullptr},
        {"/photo", HTTP_GET, HandlePhoto, nullptr},
        {"/api/upload", HTTP_POST, HandleUpload, nullptr},
        {"/api/delete", HTTP_POST, HandleDelete, nullptr},
        {"/api/move", HTTP_POST, HandleMove, nullptr},
    };
    for (const httpd_uri_t& route : routes) {
        httpd_register_uri_handler(server, &route);
    }
}

}  // namespace

AlbumUpload& AlbumUpload::GetInstance() {
    static AlbumUpload instance;
    return instance;
}

bool AlbumUpload::Start(std::string* url) {
    if (url != nullptr) {
        url->clear();
    }
    if (server_ != nullptr) {
        if (url != nullptr) {
            *url = url_;
        }
        return true;
    }

    std::string ip;
    WifiManager& wm = WifiManager::GetInstance();
    if (wm.IsInitialized() && wm.IsConfigMode()) {
        // The provisioning hotspot is already up on 192.168.4.1; serve there.
        ip = "192.168.4.1";
    } else if (wm.IsInitialized() && wm.IsConnected() && !wm.GetIpAddress().empty()) {
        ip = wm.GetIpAddress();
    } else {
        ESP_LOGW(TAG, "upload server not started: Wi-Fi station not connected");
        return false;
    }

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = kPort;
    config.ctrl_port = kPort + 1;
    config.stack_size = 8192;
    config.max_uri_handlers = 12;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 6;
    config.send_wait_timeout = 6;
    // Run below the LVGL task (priority 4) so a burst of thumbnail requests
    // can never starve the display/touch loop.
    config.task_priority = 3;

    httpd_handle_t server = nullptr;
    const esp_err_t err = httpd_start(&server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return false;
    }
    RegisterRoutes(server);
    server_ = server;
    url_ = "http://" + ip + ":" + std::to_string(kPort);
    // The idle firmware runs Wi-Fi in MAX_MODEM power save, which makes every
    // request take ~0.5 s. While the photo manager is open (phone in hand,
    // USB power), trade battery for responsiveness: uploads and the web page
    // then answer in milliseconds.
    Board::GetInstance().SetPowerSaveLevel(PowerSaveLevel::PERFORMANCE);
    ESP_LOGI(TAG, "upload server listening at %s", url_.c_str());
    if (url != nullptr) {
        *url = url_;
    }
    return true;
}

void AlbumUpload::Stop() {
    if (server_ != nullptr) {
        httpd_stop(static_cast<httpd_handle_t>(server_));
        server_ = nullptr;
        // Back to the idle default the rest of the firmware expects.
        Board::GetInstance().SetPowerSaveLevel(PowerSaveLevel::LOW_POWER);
        ESP_LOGI(TAG, "upload server stopped");
    }
    url_.clear();
}
