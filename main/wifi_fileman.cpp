#include "wifi_fileman.h"
#include "wifi_fileman_utils.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs.h"

static const char * TAG = "c64_wifi_fm";

static constexpr const char * SOFTAP_SSID       = "C64-VGA32";
static constexpr const char * SOFTAP_PASS       = "commodore64";
static constexpr int64_t      STA_TIMEOUT_US    = 10000000LL; // 10 seconds
static constexpr int          STA_MAX_RETRIES   = 3;
static constexpr size_t       IO_CHUNK_SIZE     = 4096;

static void * wifi_psram_malloc(size_t sz)
{
    void * p = heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(sz);
}

static SemaphoreHandle_t  s_statusMutex      = nullptr;
static WifiFilemanStatus  s_status           = {};
static bool               s_netifInitialized = false;
static bool               s_wifiInitialized  = false;
static bool               s_handlersReg      = false;
static esp_netif_t *      s_apNetif          = nullptr;
static esp_netif_t *      s_staNetif         = nullptr;
static httpd_handle_t     s_httpd            = nullptr;
static esp_event_handler_instance_t s_wifiEvtInst = nullptr;
static esp_event_handler_instance_t s_ipEvtInst   = nullptr;

static char               s_defaultDir[256]  = "/sdcard/c64";
static volatile bool      s_active           = false;
static volatile bool      s_pendingStaHttpd  = false;
static volatile bool      s_pendingApFallback = false;
static volatile int       s_staRetryCount    = 0;
static int64_t            s_staStartUs       = 0;

/* =========================================================================
 * Self-Contained Offline Web File Manager UI (C64 Retro Blue Theme)
 * ========================================================================= */
static const char kIndexHtml[] = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>C64 VGA32 SD File Manager</title>
<style>
:root{--bg:#282c64;--panel:#353a82;--fg:#b8c8ff;--hi:#ffffff;--acc:#78e08f;--warn:#ff7979;--bd:#6c75d6}
*{box-sizing:border-box}
body{margin:0;padding:16px;font-family:ui-monospace,SFMono-Regular,Consolas,monospace;background:var(--bg);color:var(--fg)}
.wrap{max-width:900px;margin:0 auto}
header{display:flex;flex-wrap:wrap;justify-content:space-between;align-items:center;gap:8px;padding:12px 16px;background:var(--panel);border:2px solid var(--bd);border-radius:6px;margin-bottom:12px}
h1{margin:0;font-size:18px;color:var(--hi)}
.btn{background:#4850a8;color:var(--hi);border:1px solid var(--bd);padding:6px 10px;border-radius:4px;cursor:pointer;font-family:inherit;font-size:13px;text-decoration:none;display:inline-block}
.btn:hover{background:#5a63c4}
.btn-del{background:#7d3240;border-color:#b84b5f}
.btn-del:hover{background:#9c3d4f}
.card{background:var(--panel);border:2px solid var(--bd);border-radius:6px;padding:12px 16px;margin-bottom:12px}
.row{display:flex;flex-wrap:wrap;gap:8px;align-items:center}
.path{font-weight:bold;color:var(--acc);word-break:break-all;flex:1}
#drop{border:2px dashed var(--bd);border-radius:6px;padding:18px;text-align:center;cursor:pointer;transition:.15s}
#drop.over{border-color:var(--acc);background:rgba(120,224,143,.1)}
#progWrap{display:none;margin-top:10px}
#progBar{width:100%;height:14px;background:#1d204a;border:1px solid var(--bd);border-radius:4px;overflow:hidden}
#progFill{height:100%;width:0%;background:var(--acc);transition:width .1s}
#progTxt{font-size:12px;margin-top:4px;color:var(--hi)}
table{width:100%;border-collapse:collapse;font-size:14px}
th,td{padding:7px 6px;border-bottom:1px solid rgba(184,200,255,.18);text-align:left}
th{color:var(--hi);font-size:12px;text-transform:uppercase}
td.sz{text-align:right;white-space:nowrap;width:90px}
td.act{text-align:right;white-space:nowrap}
.tag{display:inline-block;padding:1px 5px;border-radius:3px;font-size:11px;font-weight:bold;margin-right:6px;background:#202454;color:#ffd866}
.tag.dir{color:var(--acc)}
.tag.crt{color:#70e8ff}
.tag.t64{color:#ff9ff3}
a.name{color:var(--hi);text-decoration:none;font-weight:bold;word-break:break-all}
a.name:hover{text-decoration:underline;color:var(--acc)}
input[type=text],input[type=password]{background:#1e224e;color:var(--hi);border:1px solid var(--bd);padding:6px 8px;border-radius:4px;font-family:inherit;font-size:13px}
#wifiPanel{display:none;margin-top:10px;padding-top:10px;border-top:1px solid var(--bd)}
#toast{font-size:13px;margin-top:8px;min-height:18px;color:var(--acc)}
@media(max-width:600px){.hide-sm{display:none}}
</style>
</head>
<body>
<div class="wrap">
<header>
  <h1>** C64 FABGL2 FILE MANAGER **</h1>
  <div class="row">
    <button class="btn" onclick="toggleWifi()">Wi-Fi Settings</button>
    <button class="btn" onclick="loadDir(curDir)">Refresh</button>
  </div>
</header>

<div class="card">
  <div class="row">
    <span class="path" id="curPath">/sdcard/c64</span>
    <button class="btn" id="upBtn" onclick="goUp()">[..] Up</button>
    <button class="btn" onclick="mkFolder()">New Folder</button>
  </div>
  <div id="wifiPanel">
    <div class="row" style="margin-bottom:8px">
      <span id="wifiInfo" style="font-size:12px"></span>
    </div>
    <div class="row">
      <input type="text" id="wSsid" placeholder="Home Wi-Fi SSID" maxlength="32">
      <input type="password" id="wPass" placeholder="Password (min 8 chars)" maxlength="63">
      <button class="btn" onclick="saveWifi()">Save STA</button>
      <button class="btn btn-del" onclick="clearWifi()">Clear (AP Only)</button>
    </div>
  </div>
  <div id="toast"></div>
</div>

<div class="card">
  <div id="drop" onclick="document.getElementById('fileIn').click()">
    Drop <b>.prg / .d64 / .d81 / .t64 / .crt</b> files here or <u>click to upload</u>
    <input type="file" id="fileIn" multiple style="display:none" onchange="uploadFiles(this.files)">
  </div>
  <div id="progWrap">
    <div id="progBar"><div id="progFill"></div></div>
    <div id="progTxt"></div>
  </div>
</div>

<div class="card" style="overflow-x:auto">
  <table>
    <thead><tr><th>Name</th><th class="sz">Size</th><th class="act">Actions</th></tr></thead>
    <tbody id="list"></tbody>
  </table>
</div>
</div>
<script>
const rootDir='/sdcard/c64';
let curDir=rootDir;
function msg(t,err){const e=document.getElementById('toast');e.style.color=err?'var(--warn)':'var(--acc)';e.textContent=t;}
function fmtSize(n){if(n<1024)return n+' B';if(n<1048576)return (n/1024).toFixed(1)+' KB';return (n/1048576).toFixed(2)+' MB';}
function extTag(name,isDir){if(isDir)return ['DIR','dir'];const i=name.lastIndexOf('.');const e=i>0?name.slice(i+1).toUpperCase():'FILE';return [e,e==='CRT'?'crt':e==='T64'?'t64':''];}
function joinPath(d,n){return (d==='/'?'':d)+'/'+n;}

async function loadDir(dir){
  try{
    const r=await fetch('/api/list?dir='+encodeURIComponent(dir));
    const j=await r.json();
    if(!r.ok){msg(j.error||'Error reading directory',true);return;}
    curDir=j.dir;
    document.getElementById('curPath').textContent=curDir;
    document.getElementById('upBtn').disabled=(curDir===rootDir);
    const tb=document.getElementById('list');
    tb.textContent='';
    if(!j.entries.length){
      const tr=document.createElement('tr'),td=document.createElement('td');
      td.colSpan=3;td.textContent='Directory is empty';tr.appendChild(td);tb.appendChild(tr);return;
    }
    for(const it of j.entries){
      const tr=document.createElement('tr');
      const tdN=document.createElement('td'),tdS=document.createElement('td'),tdA=document.createElement('td');
      tdS.className='sz';tdA.className='act';
      const [tg,cls]=extTag(it.name,it.isDir);
      const sp=document.createElement('span');sp.className='tag '+cls;sp.textContent=tg;tdN.appendChild(sp);
      const full=joinPath(curDir,it.name);
      const a=document.createElement('a');a.className='name';a.textContent=it.name;
      if(it.isDir){a.href='#';a.onclick=(ev)=>{ev.preventDefault();loadDir(full);};tdS.textContent='-';}
      else{a.href='/api/download?path='+encodeURIComponent(full);tdS.textContent=fmtSize(it.size);}
      tdN.appendChild(a);
      if(!it.isDir){
        const dl=document.createElement('a');dl.className='btn';dl.textContent='DL';
        dl.href='/api/download?path='+encodeURIComponent(full);dl.style.marginRight='4px';tdA.appendChild(dl);
      }
      const rn=document.createElement('button');rn.className='btn';rn.textContent='Ren';rn.style.marginRight='4px';
      rn.onclick=()=>renameItem(it.name);tdA.appendChild(rn);
      const rm=document.createElement('button');rm.className='btn btn-del';rm.textContent='Del';
      rm.onclick=()=>deleteItem(full,it.name,it.isDir);tdA.appendChild(rm);
      tr.appendChild(tdN);tr.appendChild(tdS);tr.appendChild(tdA);tb.appendChild(tr);
    }
  }catch(e){msg('Connection error: '+e,true);}
}
function goUp(){if(curDir===rootDir)return;const i=curDir.lastIndexOf('/');const p=i>0?curDir.slice(0,i):rootDir;loadDir(p.startsWith(rootDir)?p:rootDir);}
async function mkFolder(){
  const n=prompt('New folder name:');if(!n||!n.trim())return;
  const r=await fetch('/api/mkdir?dir='+encodeURIComponent(curDir)+'&name='+encodeURIComponent(n.trim()),{method:'POST'});
  const j=await r.json();if(!r.ok){msg(j.error||'mkdir failed',true);return;}
  msg('Created folder '+n.trim());loadDir(curDir);
}
async function renameItem(oldName){
  const n=prompt('New name:',oldName);if(!n||!n.trim()||n.trim()===oldName)return;
  const r=await fetch('/api/rename?from='+encodeURIComponent(joinPath(curDir,oldName))+'&to='+encodeURIComponent(joinPath(curDir,n.trim())),{method:'POST'});
  const j=await r.json();if(!r.ok){msg(j.error||'Rename failed',true);return;}
  msg('Renamed to '+n.trim());loadDir(curDir);
}
async function deleteItem(full,name,isDir){
  if(!confirm((isDir?'Delete empty folder ':'Delete ')+name+'?'))return;
  const r=await fetch('/api/delete?path='+encodeURIComponent(full),{method:'POST'});
  const j=await r.json();if(!r.ok){msg(j.error||'Delete failed',true);return;}
  msg('Deleted '+name);loadDir(curDir);
}
function uploadOne(file,idx,total){
  return new Promise((res,rej)=>{
    const x=new XMLHttpRequest();
    x.open('POST','/api/upload?dir='+encodeURIComponent(curDir)+'&name='+encodeURIComponent(file.name));
    x.upload.onprogress=(ev)=>{
      if(ev.lengthComputable){
        const pct=Math.round((ev.loaded/ev.total)*100);
        document.getElementById('progFill').style.width=pct+'%';
        document.getElementById('progTxt').textContent=`Uploading (${idx}/${total}): ${file.name} (${pct}%)`;
      }
    };
    x.onload=()=>{if(x.status>=200&&x.status<300)res();else rej(x.responseText||('HTTP '+x.status));};
    x.onerror=()=>rej('Network error');
    x.send(file);
  });
}
async function uploadFiles(files){
  if(!files||!files.length)return;
  const pw=document.getElementById('progWrap');pw.style.display='block';
  let ok=0;
  for(let i=0;i<files.length;++i){
    try{await uploadOne(files[i],i+1,files.length);++ok;}
    catch(e){msg('Upload failed: '+e,true);}
  }
  document.getElementById('fileIn').value='';
  pw.style.display='none';
  if(ok)msg('Uploaded '+ok+' file(s)');
  loadDir(curDir);
}
const drp=document.getElementById('drop');
drp.ondragover=(e)=>{e.preventDefault();drp.classList.add('over');};
drp.ondragleave=()=>drp.classList.remove('over');
drp.ondrop=(e)=>{e.preventDefault();drp.classList.remove('over');uploadFiles(e.dataTransfer.files);};

async function toggleWifi(){
  const p=document.getElementById('wifiPanel');
  const show=p.style.display!=='block';p.style.display=show?'block':'none';
  if(show){
    const r=await fetch('/api/wifi');const j=await r.json();
    document.getElementById('wSsid').value=j.savedSsid||'';
    document.getElementById('wifiInfo').textContent='Active: '+j.mode+' | Saved STA SSID: '+(j.savedSsid||'(none, AP only)');
  }
}
async function saveWifi(){
  const s=document.getElementById('wSsid').value.trim(),p=document.getElementById('wPass').value;
  if(!s){msg('Enter an SSID',true);return;}
  const r=await fetch('/api/wifi?ssid='+encodeURIComponent(s)+'&pass='+encodeURIComponent(p),{method:'POST'});
  const j=await r.json();if(!r.ok){msg(j.error||'Save failed',true);return;}
  msg('Saved Wi-Fi STA ('+s+'). Restart Wi-Fi from OSD to connect.');
}
async function clearWifi(){
  const r=await fetch('/api/wifi?clear=1',{method:'POST'});
  if(r.ok){document.getElementById('wSsid').value='';document.getElementById('wPass').value='';msg('Cleared STA credentials (AP mode C64-VGA32 only).');}
}
(async()=>{
  const r=await fetch('/api/wifi');const j=await r.json();
  loadDir(j.defaultDir||rootDir);
})();
</script>
</body>
</html>
)HTML";

/* =========================================================================
 * Thread-Safe Status Helpers
 * ========================================================================= */
static void ensure_status_mutex(void)
{
    if (!s_statusMutex) {
        s_statusMutex = xSemaphoreCreateMutex();
    }
}

static void status_set_action(const char * action)
{
    ensure_status_mutex();
    if (s_statusMutex) xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    snprintf(s_status.lastAction, sizeof(s_status.lastAction), "%s", action ? action : "");
    ++s_status.revision;
    if (s_statusMutex) xSemaphoreGive(s_statusMutex);
}

static void status_update(WifiFilemanState st, const char * mode, const char * ssid,
                          const char * passHint, const char * ip, const char * action)
{
    ensure_status_mutex();
    if (s_statusMutex) xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_status.state = st;
    if (mode)     snprintf(s_status.modeStr, sizeof(s_status.modeStr), "%s", mode);
    if (ssid)     snprintf(s_status.ssid, sizeof(s_status.ssid), "%s", ssid);
    if (passHint) snprintf(s_status.passHint, sizeof(s_status.passHint), "%s", passHint);
    if (ip)       snprintf(s_status.ipStr, sizeof(s_status.ipStr), "%s", ip);
    if (action)   snprintf(s_status.lastAction, sizeof(s_status.lastAction), "%s", action);
    ++s_status.revision;
    if (s_statusMutex) xSemaphoreGive(s_statusMutex);
}

/* =========================================================================
 * Path, URL & JSON Helpers
 * ========================================================================= */
static bool get_query_param(httpd_req_t * req, const char * key, char * out, size_t outCap)
{
    if (!out || outCap == 0) return false;
    out[0] = '\0';
    const size_t qLen = httpd_req_get_url_query_len(req);
    if (qLen == 0 || qLen >= 1024) return false;

    char * qBuf = static_cast<char *>(wifi_psram_malloc(qLen + 1));
    if (!qBuf) return false;
    bool ok = false;
    if (httpd_req_get_url_query_str(req, qBuf, qLen + 1) == ESP_OK &&
        httpd_query_key_value(qBuf, key, out, outCap) == ESP_OK) {
        wifi_url_decode_in_place(out);
        ok = true;
    }
    free(qBuf);
    return ok;
}

static esp_err_t send_json_error(httpd_req_t * req, const char * statusCode, const char * msg)
{
    httpd_resp_set_status(req, statusCode);
    httpd_resp_set_type(req, "application/json");
    char escaped[128];
    wifi_json_escape_str(msg ? msg : "Error", escaped, sizeof(escaped));
    char buf[160];
    snprintf(buf, sizeof(buf), "{\"error\":\"%.120s\"}", escaped);
    return httpd_resp_sendstr(req, buf);
}

static esp_err_t send_json_ok(httpd_req_t * req)
{
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

struct JsonChunkWriter {
    httpd_req_t * req;
    char *        buf;
    size_t        cap;
    size_t        pos;
    esp_err_t     err;
    char          smallBuf[128];

    explicit JsonChunkWriter(httpd_req_t * r)
        : req(r), buf(nullptr), cap(0), pos(0), err(ESP_OK)
    {
        buf = static_cast<char *>(wifi_psram_malloc(1024));
        if (buf) {
            cap = 1024;
        } else {
            buf = smallBuf;
            cap = sizeof(smallBuf);
        }
    }

    ~JsonChunkWriter()
    {
        if (buf && buf != smallBuf) {
            free(buf);
        }
    }

    void flush(void)
    {
        if (err == ESP_OK && pos > 0) {
            err = httpd_resp_send_chunk(req, buf, pos);
            pos = 0;
        }
    }

    void writeRaw(const char * s, size_t len)
    {
        size_t off = 0;
        while (err == ESP_OK && off < len) {
            const size_t space = cap - pos;
            if (space == 0) {
                flush();
                continue;
            }
            const size_t take = (len - off < space) ? (len - off) : space;
            memcpy(buf + pos, s + off, take);
            pos += take;
            off += take;
        }
    }

    void writeStr(const char * s)
    {
        if (s) {
            writeRaw(s, strlen(s));
        }
    }

    void writeEscaped(const char * s)
    {
        if (!s) return;
        for (const uint8_t * p = reinterpret_cast<const uint8_t *>(s); *p && err == ESP_OK; ++p) {
            const uint8_t c = *p;
            if (c == '"' || c == '\\') {
                char esc[2] = { '\\', static_cast<char>(c) };
                writeRaw(esc, 2);
            } else if (c < 0x20 || c == 0x7F) {
                char sp = ' ';
                writeRaw(&sp, 1);
            } else {
                char ch = static_cast<char>(c);
                writeRaw(&ch, 1);
            }
        }
    }

    esp_err_t finish(void)
    {
        flush();
        if (err != ESP_OK) {
            return err;
        }
        return httpd_resp_send_chunk(req, nullptr, 0);
    }
};

/* =========================================================================
 * NVS & /sdcard/c64/wifi.txt Credentials
 * ========================================================================= */
static void load_sta_credentials(char * outSsid, size_t ssidCap, char * outPass, size_t passCap)
{
    outSsid[0] = '\0';
    outPass[0] = '\0';

    nvs_handle_t h;
    if (nvs_open("c64wifi", NVS_READONLY, &h) == ESP_OK) {
        size_t sLen = ssidCap;
        size_t pLen = passCap;
        nvs_get_str(h, "ssid", outSsid, &sLen);
        nvs_get_str(h, "pass", outPass, &pLen);
        nvs_close(h);
    }

    if (outSsid[0] != '\0') {
        return;
    }

    /* Optional fallback: two-line /sdcard/c64/wifi.txt (line 1 = SSID, line 2 = password) */
    FILE * f = fopen("/sdcard/c64/wifi.txt", "r");
    if (!f) return;
    if (fgets(outSsid, (int)ssidCap, f)) {
        size_t n = strlen(outSsid);
        while (n > 0 && (outSsid[n - 1] == '\r' || outSsid[n - 1] == '\n' || outSsid[n - 1] == ' ')) {
            outSsid[--n] = '\0';
        }
    }
    if (fgets(outPass, (int)passCap, f)) {
        size_t n = strlen(outPass);
        while (n > 0 && (outPass[n - 1] == '\r' || outPass[n - 1] == '\n')) {
            outPass[--n] = '\0';
        }
    }
    fclose(f);
}

static bool save_sta_credentials(const char * ssid, const char * pass)
{
    nvs_handle_t h;
    if (nvs_open("c64wifi", NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    if (!ssid || ssid[0] == '\0') {
        nvs_erase_key(h, "ssid");
        nvs_erase_key(h, "pass");
    } else {
        nvs_set_str(h, "ssid", ssid);
        nvs_set_str(h, "pass", pass ? pass : "");
    }
    nvs_commit(h);
    nvs_close(h);
    return true;
}

/* =========================================================================
 * HTTP Endpoints
 * ========================================================================= */
static esp_err_t handle_index(httpd_req_t * req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, kIndexHtml, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t handle_favicon(httpd_req_t * req)
{
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, nullptr, 0);
}

struct DirListEntry {
    char     name[256];
    bool     isDir;
    uint32_t size;
};

static bool dir_entry_less(const DirListEntry & ea, const DirListEntry & eb)
{
    if (ea.isDir != eb.isDir) return ea.isDir;
    return strcasecmp(ea.name, eb.name) < 0;
}

static esp_err_t handle_api_list(httpd_req_t * req)
{
    char * dirPath = static_cast<char *>(wifi_psram_malloc(256));
    char * full    = static_cast<char *>(wifi_psram_malloc(520));
    if (!dirPath || !full) {
        free(full);
        free(dirPath);
        return send_json_error(req, "500 Internal Server Error", "Out of memory");
    }

    if (!get_query_param(req, "dir", dirPath, 256) || dirPath[0] == '\0') {
        snprintf(dirPath, 256, "%s", s_defaultDir);
    }
    const size_t dlen = strlen(dirPath);
    if (dlen > 11 && dirPath[dlen - 1] == '/') {
        dirPath[dlen - 1] = '\0';
    }
    if (!wifi_is_safe_sdcard_path(dirPath)) {
        free(full);
        free(dirPath);
        return send_json_error(req, "400 Bad Request", "Invalid directory path");
    }

    DIR * dir = opendir(dirPath);
    if (!dir) {
        free(full);
        free(dirPath);
        return send_json_error(req, "404 Not Found", "Directory not found");
    }

    constexpr int MAX_LIST = 256;
    DirListEntry * items = static_cast<DirListEntry *>(
        heap_caps_calloc(MAX_LIST, sizeof(DirListEntry), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
    );
    if (!items) {
        items = static_cast<DirListEntry *>(calloc(MAX_LIST, sizeof(DirListEntry)));
    }
    uint16_t * order = static_cast<uint16_t *>(wifi_psram_malloc(MAX_LIST * sizeof(uint16_t)));
    if (!items || !order) {
        free(order);
        free(items);
        closedir(dir);
        free(full);
        free(dirPath);
        return send_json_error(req, "500 Internal Server Error", "Out of memory");
    }

    int count = 0;
    struct dirent * de;
    while ((de = readdir(dir)) != nullptr && count < MAX_LIST) {
        if (de->d_name[0] == '.') {
            continue;
        }
        snprintf(full, 520, "%s/%s", dirPath, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) {
            continue;
        }
        snprintf(items[count].name, sizeof(items[count].name), "%.255s", de->d_name);
        items[count].isDir = S_ISDIR(st.st_mode);
        items[count].size  = items[count].isDir ? 0u : (uint32_t)st.st_size;
        ++count;
    }
    free(full);
    closedir(dir);

    for (int i = 0; i < count; ++i) {
        order[i] = static_cast<uint16_t>(i);
    }
    for (int i = 1; i < count; ++i) {
        const uint16_t key = order[i];
        int j = i - 1;
        while (j >= 0 && dir_entry_less(items[key], items[order[j]])) {
            order[j + 1] = order[j];
            --j;
        }
        order[j + 1] = key;
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    JsonChunkWriter jw(req);
    jw.writeStr("{\"dir\":\"");
    jw.writeEscaped(dirPath);
    free(dirPath);
    jw.writeStr("\",\"entries\":[");

    char numBuf[64];
    for (int i = 0; i < count && jw.err == ESP_OK; ++i) {
        const DirListEntry & ent = items[order[i]];
        if (i > 0) jw.writeStr(",");
        jw.writeStr("{\"name\":\"");
        jw.writeEscaped(ent.name);
        const int n = snprintf(numBuf, sizeof(numBuf), "\",\"isDir\":%s,\"size\":%u}",
                               ent.isDir ? "true" : "false", (unsigned)ent.size);
        if (n > 0) {
            const size_t nlen = (n < (int)sizeof(numBuf)) ? (size_t)n : (sizeof(numBuf) - 1);
            jw.writeRaw(numBuf, nlen);
        }
    }

    free(order);
    free(items);
    jw.writeStr("]}");
    const esp_err_t res = jw.finish();

    static bool s_loggedStackHwm = false;
    if (!s_loggedStackHwm) {
        s_loggedStackHwm = true;
        ESP_LOGI(TAG, "httpd stack high-water mark: %u B free",
                 (unsigned)(uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t)));
    }
    return res;
}

static esp_err_t handle_api_upload(httpd_req_t * req)
{
    char dirPath[256], fileName[256];
    if (!get_query_param(req, "dir", dirPath, sizeof(dirPath)) ||
        !get_query_param(req, "name", fileName, sizeof(fileName))) {
        return send_json_error(req, "400 Bad Request", "Missing dir or name");
    }
    if (!wifi_is_safe_sdcard_path(dirPath) || !wifi_is_safe_filename_component(fileName)) {
        return send_json_error(req, "400 Bad Request", "Invalid target path");
    }

    char * fullPath = static_cast<char *>(wifi_psram_malloc(520));
    uint8_t * ioBuf = static_cast<uint8_t *>(wifi_psram_malloc(IO_CHUNK_SIZE));
    if (!fullPath || !ioBuf) {
        free(fullPath);
        free(ioBuf);
        return send_json_error(req, "500 Internal Server Error", "Out of memory");
    }
    snprintf(fullPath, 520, "%s/%s", dirPath, fileName);

    FILE * f = fopen(fullPath, "wb");
    if (!f) {
        free(fullPath);
        free(ioBuf);
        return send_json_error(req, "500 Internal Server Error", "Cannot open file for write");
    }

    size_t remaining = (size_t)req->content_len;
    size_t written   = 0;
    bool writeErr    = false;

    while (remaining > 0) {
        const size_t toRead = (remaining < IO_CHUNK_SIZE) ? remaining : IO_CHUNK_SIZE;
        const int r = httpd_req_recv(req, reinterpret_cast<char *>(ioBuf), toRead);
        if (r <= 0) {
            if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
            writeErr = true;
            break;
        }
        if (fwrite(ioBuf, 1, (size_t)r, f) != (size_t)r) {
            writeErr = true;
            break;
        }
        remaining -= (size_t)r;
        written   += (size_t)r;
    }

    fclose(f);
    free(ioBuf);

    if (writeErr) {
        unlink(fullPath);
        free(fullPath);
        return send_json_error(req, "500 Internal Server Error", "Upload interrupted or SD write failed");
    }
    free(fullPath);

    char action[41];
    snprintf(action, sizeof(action), "Uploaded %.18s (%u KB)", fileName, (unsigned)((written + 1023u) / 1024u));
    status_set_action(action);
    ESP_LOGI(TAG, "%s", action);
    return send_json_ok(req);
}

static esp_err_t handle_api_download(httpd_req_t * req)
{
    char path[384];
    if (!get_query_param(req, "path", path, sizeof(path)) || !wifi_is_safe_sdcard_path(path)) {
        return send_json_error(req, "400 Bad Request", "Invalid path");
    }

    FILE * f = fopen(path, "rb");
    if (!f) {
        return send_json_error(req, "404 Not Found", "File not found");
    }

    uint8_t * ioBuf = static_cast<uint8_t *>(wifi_psram_malloc(IO_CHUNK_SIZE));
    if (!ioBuf) {
        fclose(f);
        return send_json_error(req, "500 Internal Server Error", "Out of memory");
    }

    const char * base = strrchr(path, '/');
    const char * fname = base ? (base + 1) : "download.bin";
    char dispHdr[300];
    snprintf(dispHdr, sizeof(dispHdr), "attachment; filename=\"%.255s\"", fname);
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Content-Disposition", dispHdr);

    size_t n;
    while ((n = fread(ioBuf, 1, IO_CHUNK_SIZE, f)) > 0) {
        if (httpd_resp_send_chunk(req, reinterpret_cast<const char *>(ioBuf), n) != ESP_OK) {
            break;
        }
    }
    free(ioBuf);
    fclose(f);

    char action[41];
    snprintf(action, sizeof(action), "Sent %.30s", fname);
    status_set_action(action);
    return httpd_resp_send_chunk(req, nullptr, 0);
}

static esp_err_t handle_api_mkdir(httpd_req_t * req)
{
    char dirPath[256], folderName[128];
    if (!get_query_param(req, "dir", dirPath, sizeof(dirPath)) ||
        !get_query_param(req, "name", folderName, sizeof(folderName))) {
        return send_json_error(req, "400 Bad Request", "Missing dir or name");
    }
    if (!wifi_is_safe_sdcard_path(dirPath) || !wifi_is_safe_filename_component(folderName)) {
        return send_json_error(req, "400 Bad Request", "Invalid folder path");
    }
    char fullPath[400];
    snprintf(fullPath, sizeof(fullPath), "%s/%s", dirPath, folderName);
    if (mkdir(fullPath, 0775) != 0) {
        return send_json_error(req, "500 Internal Server Error", strerror(errno));
    }
    char action[41];
    snprintf(action, sizeof(action), "Created dir %.26s", folderName);
    status_set_action(action);
    return send_json_ok(req);
}

static esp_err_t handle_api_rename(httpd_req_t * req)
{
    char fromPath[384], toPath[384];
    if (!get_query_param(req, "from", fromPath, sizeof(fromPath)) ||
        !get_query_param(req, "to", toPath, sizeof(toPath)) ||
        !wifi_is_safe_sdcard_path(fromPath) || !wifi_is_safe_sdcard_path(toPath)) {
        return send_json_error(req, "400 Bad Request", "Invalid path");
    }
    if (strcmp(fromPath, "/sdcard/c64") == 0 || strcmp(toPath, "/sdcard/c64") == 0) {
        return send_json_error(req, "400 Bad Request", "Cannot rename root");
    }
    if (rename(fromPath, toPath) != 0) {
        return send_json_error(req, "500 Internal Server Error", strerror(errno));
    }
    const char * base = strrchr(toPath, '/');
    char action[41];
    snprintf(action, sizeof(action), "Renamed -> %.28s", base ? (base + 1) : toPath);
    status_set_action(action);
    return send_json_ok(req);
}

static esp_err_t handle_api_delete(httpd_req_t * req)
{
    char path[384];
    if (!get_query_param(req, "path", path, sizeof(path)) ||
        !wifi_is_safe_sdcard_path(path) || strcmp(path, "/sdcard/c64") == 0) {
        return send_json_error(req, "400 Bad Request", "Invalid path");
    }
    struct stat st;
    if (stat(path, &st) != 0) {
        return send_json_error(req, "404 Not Found", "Path not found");
    }
    const int rc = S_ISDIR(st.st_mode) ? rmdir(path) : unlink(path);
    if (rc != 0) {
        return send_json_error(req, "500 Internal Server Error", strerror(errno));
    }
    const char * base = strrchr(path, '/');
    char action[41];
    snprintf(action, sizeof(action), "Deleted %.30s", base ? (base + 1) : path);
    status_set_action(action);
    return send_json_ok(req);
}

static esp_err_t handle_api_wifi_get(httpd_req_t * req)
{
    char ssid[33], pass[65];
    load_sta_credentials(ssid, sizeof(ssid), pass, sizeof(pass));

    WifiFilemanStatus st;
    wifi_fileman_get_status(&st);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    JsonChunkWriter jw(req);
    jw.writeStr("{\"mode\":\"");
    jw.writeEscaped(st.modeStr);
    jw.writeStr("\",\"defaultDir\":\"");
    jw.writeEscaped(s_defaultDir);
    jw.writeStr("\",\"savedSsid\":\"");
    jw.writeEscaped(ssid);
    jw.writeStr("\"}");
    return jw.finish();
}

static esp_err_t handle_api_wifi_post(httpd_req_t * req)
{
    char clr[8], ssid[33], pass[65];
    if (get_query_param(req, "clear", clr, sizeof(clr)) && strcmp(clr, "1") == 0) {
        save_sta_credentials("", "");
        status_set_action("Cleared STA Wi-Fi credentials");
        return send_json_ok(req);
    }
    if (!get_query_param(req, "ssid", ssid, sizeof(ssid)) || ssid[0] == '\0') {
        return send_json_error(req, "400 Bad Request", "Missing ssid");
    }
    get_query_param(req, "pass", pass, sizeof(pass));
    if (!save_sta_credentials(ssid, pass)) {
        return send_json_error(req, "500 Internal Server Error", "Failed to save NVS");
    }
    char action[41];
    snprintf(action, sizeof(action), "Saved STA SSID %.24s", ssid);
    status_set_action(action);
    return send_json_ok(req);
}

static bool start_http_server(void)
{
    if (s_httpd) {
        return true;
    }
    const size_t freeInt = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    constexpr size_t HTTPD_HEADROOM_MIN = 4096;

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.core_id          = 0;
    if (freeInt >= 7168 + HTTPD_HEADROOM_MIN && largest >= 7168) {
        cfg.stack_size = 7168;
    } else if (freeInt >= 6144 + HTTPD_HEADROOM_MIN && largest >= 6144) {
        cfg.stack_size = 6144;
    } else {
        ESP_LOGE(TAG, "httpd_start aborted: low internal DRAM (free=%u, largest=%u)",
                 (unsigned)freeInt, (unsigned)largest);
        return false;
    }
    cfg.max_open_sockets = 4;
    cfg.max_uri_handlers = 12;
    cfg.lru_purge_enable = true;

    esp_err_t err = httpd_start(&s_httpd, &cfg);
    if (err == ESP_ERR_HTTPD_TASK || err == ESP_ERR_HTTPD_ALLOC_MEM) {
        ESP_LOGW(TAG, "httpd_start(%u) failed (%s), retrying with 6144 stack",
                 (unsigned)cfg.stack_size, esp_err_to_name(err));
        cfg.stack_size = 6144;
        err = httpd_start(&s_httpd, &cfg);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s (int free=%u, largest=%u)",
                 esp_err_to_name(err),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        s_httpd = nullptr;
        return false;
    }
    ESP_LOGI(TAG, "httpd started (stack=%u, int free=%u, largest=%u)",
             (unsigned)cfg.stack_size,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));

    static const httpd_uri_t uris[] = {
        { "/",             HTTP_GET,  handle_index,         nullptr },
        { "/favicon.ico",  HTTP_GET,  handle_favicon,       nullptr },
        { "/api/list",     HTTP_GET,  handle_api_list,      nullptr },
        { "/api/upload",   HTTP_POST, handle_api_upload,    nullptr },
        { "/api/download", HTTP_GET,  handle_api_download,  nullptr },
        { "/api/mkdir",    HTTP_POST, handle_api_mkdir,     nullptr },
        { "/api/rename",   HTTP_POST, handle_api_rename,    nullptr },
        { "/api/delete",   HTTP_POST, handle_api_delete,    nullptr },
        { "/api/wifi",     HTTP_GET,  handle_api_wifi_get,  nullptr },
        { "/api/wifi",     HTTP_POST, handle_api_wifi_post, nullptr },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); ++i) {
        httpd_register_uri_handler(s_httpd, &uris[i]);
    }
    return true;
}

static void stop_http_server(void)
{
    if (s_httpd) {
        httpd_stop(s_httpd);
        s_httpd = nullptr;
    }
}

/* =========================================================================
 * Wi-Fi Stack Management (On-Demand, Core 0 Only)
 * ========================================================================= */
static void wifi_event_handler(void * arg, esp_event_base_t base, int32_t id, void * data)
{
    (void)arg;
    if (!s_active) return;

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_status.state == WIFI_FM_CONNECTING_STA) {
            if (s_staRetryCount < STA_MAX_RETRIES) {
                s_staRetryCount = s_staRetryCount + 1;
                esp_wifi_connect();
            } else {
                s_pendingApFallback = true;
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t * ev = static_cast<const ip_event_got_ip_t *>(data);
        char ipBuf[20];
        snprintf(ipBuf, sizeof(ipBuf), IPSTR, IP2STR(&ev->ip_info.ip));
        status_update(WIFI_FM_RUNNING_STA, "Home Wi-Fi", nullptr, "(saved)", ipBuf, "Connected! Starting HTTP...");
        s_pendingStaHttpd = true;
    }
}

static bool start_softap_mode(const char * actionMsg)
{
    stop_http_server();
    if (s_wifiInitialized) {
        esp_wifi_stop();
    }
    if (!s_apNetif) {
        s_apNetif = esp_netif_create_default_wifi_ap();
    }

    wifi_config_t apCfg = {};
    snprintf(reinterpret_cast<char *>(apCfg.ap.ssid), sizeof(apCfg.ap.ssid), "%s", SOFTAP_SSID);
    snprintf(reinterpret_cast<char *>(apCfg.ap.password), sizeof(apCfg.ap.password), "%s", SOFTAP_PASS);
    apCfg.ap.ssid_len       = (uint8_t)strlen(SOFTAP_SSID);
    apCfg.ap.channel        = 6;
    apCfg.ap.max_connection = 2;
    apCfg.ap.authmode       = WIFI_AUTH_WPA_WPA2_PSK;

    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_AP);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_AP, &apCfg);
    if (err == ESP_OK) err = esp_wifi_start();
    if (err != ESP_OK || !start_http_server()) {
        status_update(WIFI_FM_ERROR, "Error", SOFTAP_SSID, SOFTAP_PASS, "0.0.0.0", "Failed to start AP/HTTP");
        return false;
    }

    status_update(WIFI_FM_RUNNING_AP, "SoftAP", SOFTAP_SSID, SOFTAP_PASS, "192.168.4.1",
                  actionMsg ? actionMsg : "AP ready! Open browser");
    ESP_LOGI(TAG, "Wi-Fi SoftAP active: SSID=%s IP=192.168.4.1", SOFTAP_SSID);
    return true;
}

extern "C" {

bool wifi_fileman_start(const char * defaultDir, bool forceAp)
{
    if (s_active) {
        wifi_fileman_stop();
    }

    ensure_status_mutex();
    mkdir("/sdcard/c64", 0775);
    if (defaultDir && wifi_is_safe_sdcard_path(defaultDir)) {
        snprintf(s_defaultDir, sizeof(s_defaultDir), "%s", defaultDir);
    } else {
        snprintf(s_defaultDir, sizeof(s_defaultDir), "/sdcard/c64");
    }

    if (!s_netifInitialized) {
        if (esp_netif_init() != ESP_OK) {
            status_update(WIFI_FM_ERROR, "Error", "-", "-", "0.0.0.0", "esp_netif_init failed");
            return false;
        }
        esp_err_t evErr = esp_event_loop_create_default();
        if (evErr != ESP_OK && evErr != ESP_ERR_INVALID_STATE) {
            status_update(WIFI_FM_ERROR, "Error", "-", "-", "0.0.0.0", "event_loop_create failed");
            return false;
        }
        s_netifInitialized = true;
    }

    if (!s_handlersReg) {
        esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, nullptr, &s_wifiEvtInst);
        esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, nullptr, &s_ipEvtInst);
        s_handlersReg = true;
    }

    ESP_LOGI(TAG, "Before esp_wifi_init: int free=%u, largest=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));

    wifi_init_config_t initCfg = WIFI_INIT_CONFIG_DEFAULT();
    initCfg.static_rx_buf_num  = 2;  // Kconfig min 2 (~1.6 KB saved vs 3)
    initCfg.static_tx_buf_num  = 2;  // Kconfig min 1 (~3.2 KB saved vs 4)
    initCfg.rx_mgmt_buf_num    = 2;  // Kconfig min 1 (~4.8 KB saved vs 5)
    initCfg.mgmt_sbuf_num      = 8;  // Kconfig min 6 (~2-3 KB saved vs 32)
    initCfg.dynamic_rx_buf_num = 8;
    initCfg.cache_tx_buf_num   = 16;
    initCfg.ampdu_rx_enable    = 0;  // Saves BA tables; safe with static_rx_buf_num=2
    initCfg.ampdu_tx_enable    = 0;
    initCfg.rx_ba_win          = 0;
    initCfg.nvs_enable         = 0;  // Keep credentials in our explicit "c64wifi" NVS namespace
    if (esp_wifi_init(&initCfg) != ESP_OK) {
        status_update(WIFI_FM_ERROR, "Error", "-", "-", "0.0.0.0", "esp_wifi_init failed (low RAM?)");
        return false;
    }
    ESP_LOGI(TAG, "After esp_wifi_init: int free=%u, largest=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    s_wifiInitialized   = true;
    s_active            = true;
    s_pendingStaHttpd   = false;
    s_pendingApFallback = false;
    s_staRetryCount     = 0;

    char staSsid[33], staPass[65];
    load_sta_credentials(staSsid, sizeof(staSsid), staPass, sizeof(staPass));

    if (!forceAp && staSsid[0] != '\0') {
        if (!s_staNetif) {
            s_staNetif = esp_netif_create_default_wifi_sta();
        }
        wifi_config_t staCfg = {};
        /* Wi-Fi SSID (32) / password (64) fields need not be NUL-terminated when full-length */
        memcpy(staCfg.sta.ssid, staSsid, strnlen(staSsid, sizeof(staCfg.sta.ssid)));
        memcpy(staCfg.sta.password, staPass, strnlen(staPass, sizeof(staCfg.sta.password)));
        staCfg.sta.threshold.authmode = (staPass[0] != '\0') ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;

        if (esp_wifi_set_mode(WIFI_MODE_STA) == ESP_OK &&
            esp_wifi_set_config(WIFI_IF_STA, &staCfg) == ESP_OK &&
            esp_wifi_start() == ESP_OK) {
            s_staStartUs = esp_timer_get_time();
            status_update(WIFI_FM_CONNECTING_STA, "Connecting...", staSsid, "(saved)", "waiting...",
                          "Joining home Wi-Fi (10s max)");
            ESP_LOGI(TAG, "Connecting STA to \"%s\"...", staSsid);
            return true;
        }
    }

    return start_softap_mode("AP ready! Open browser");
}

void wifi_fileman_stop(void)
{
    if (!s_active && !s_wifiInitialized && !s_httpd) {
        return;
    }
    s_active            = false;
    s_pendingStaHttpd   = false;
    s_pendingApFallback = false;
    stop_http_server();

    if (s_wifiInitialized) {
        esp_wifi_stop();
        esp_wifi_deinit();
        s_wifiInitialized = false;
    }
    if (s_handlersReg) {
        esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, s_wifiEvtInst);
        esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, s_ipEvtInst);
        s_wifiEvtInst = nullptr;
        s_ipEvtInst   = nullptr;
        s_handlersReg = false;
    }
    status_update(WIFI_FM_OFF, "OFF", "-", "-", "-", "Wi-Fi stopped");
    ESP_LOGI(TAG, "Wi-Fi File Manager stopped");
}

bool wifi_fileman_is_active(void)
{
    return s_active;
}

void wifi_fileman_poll(void)
{
    if (!s_active) {
        return;
    }
    if (s_pendingStaHttpd) {
        s_pendingStaHttpd = false;
        if (start_http_server()) {
            status_update(WIFI_FM_RUNNING_STA, "Home Wi-Fi", nullptr, "(saved)", nullptr,
                          "HTTP ready! Open browser");
            ESP_LOGI(TAG, "Wi-Fi STA HTTP server ready at http://%s/", s_status.ipStr);
        } else {
            const size_t freeInt = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            status_update(WIFI_FM_ERROR, "Error", nullptr, nullptr, nullptr,
                          (freeInt < 6144 + 4096) ? "Low internal RAM" : "HTTP start failed");
        }
        return;
    }
    if (s_status.state == WIFI_FM_CONNECTING_STA) {
        if (s_pendingApFallback || (esp_timer_get_time() - s_staStartUs) >= STA_TIMEOUT_US) {
            s_pendingApFallback = false;
            ESP_LOGW(TAG, "STA connection failed/timed out, switching to SoftAP");
            start_softap_mode("STA failed -> SoftAP active");
        }
    }
}

void wifi_fileman_get_status(WifiFilemanStatus * out)
{
    if (!out) return;
    ensure_status_mutex();
    if (s_statusMutex) xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    memcpy(out, &s_status, sizeof(WifiFilemanStatus));
    if (s_statusMutex) xSemaphoreGive(s_statusMutex);
}

} // extern "C"
