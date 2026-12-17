/**
 * @file console_html.cpp
 * @brief 调试台页面：单屏布局（MJPEG + 指标 + 热改）+ 实时日志 + 日志文件管理分页
 * @date 2026-12-06
 * @details 前端零依赖；轮询 /api/stats 与 /api/logs，写操作走 /api/config 与 /api/source
 * @history 2026-12-06 改为单屏三列布局，新增实时日志面板与日志文件管理分页
 */
// [AI-BEGIN]
#include "nawa/control/control_api.h"

#include <cstring>
#include <string>

namespace nawa {
namespace {

const char* kConsoleHtml = R"HTML(<!doctype html>
<html lang="zh">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>nawa 调试台</title>
<style>
:root{--bg:#0f1115;--panel:#171a21;--line:#2a2f3a;--fg:#d7dce5;--dim:#8b94a5;--ok:#3ddc84;--warn:#ffb020;--err:#ff5c5c;--acc:#4fc3f7}
*{box-sizing:border-box}
html,body{height:100%;margin:0}
body{display:flex;flex-direction:column;overflow:hidden;background:var(--bg);color:var(--fg);font:12.5px/1.45 system-ui,"Segoe UI",sans-serif}
header{flex:0 0 auto;display:flex;align-items:center;gap:10px;padding:6px 12px;background:var(--panel);border-bottom:1px solid var(--line)}
header h1{font-size:13.5px;margin:0;font-weight:600}
.dot{width:8px;height:8px;border-radius:50%;background:var(--dim);flex:0 0 auto}
.dot.ok{background:var(--ok)}
.dot.err{background:var(--err)}
.spacer{flex:1 1 auto}
a{color:var(--acc);text-decoration:none;font-size:11.5px}
.kv{color:var(--dim);font-size:11px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
nav{flex:0 0 auto;display:flex;gap:4px;padding:0 10px;background:var(--panel);border-bottom:1px solid var(--line)}
.tab{padding:5px 14px;margin-bottom:-1px;border:1px solid transparent;border-bottom:none;border-radius:6px 6px 0 0;color:var(--dim);cursor:pointer;user-select:none;font-size:12px}
.tab.active{background:var(--bg);border-color:var(--line);color:#fff}
main{flex:1 1 auto;min-height:0;overflow:hidden;padding:8px;display:none}
main.active{display:grid}
/* 三列五行的可拖拽布局：列/行之间插入 5px 的分隔条，尺寸由 CSS 变量驱动 */
#pane-monitor{
  --c1:48%;--c2:26%;--r1:1fr;--r2:1fr;--r3:30%;
  grid-template-columns:minmax(220px,var(--c1)) 5px minmax(190px,var(--c2)) 5px minmax(190px,1fr);
  grid-template-rows:minmax(90px,var(--r1)) 5px minmax(90px,var(--r2)) 5px minmax(120px,var(--r3));
  gap:0}
#pane-logs{--lgw:340px;grid-template-columns:minmax(200px,var(--lgw)) 5px minmax(0,1fr);gap:8px}
#split-logs{grid-column:2;grid-row:1}
.split{background:transparent;position:relative;touch-action:none}
.split::after{content:"";position:absolute;inset:0;margin:auto;background:var(--line);border-radius:2px}
.split:hover::after,.split.dragging::after{background:var(--acc)}
.split.v{cursor:col-resize}
.split.v::after{width:2px;height:100%}
.split.h{cursor:row-resize}
.split.h::after{width:100%;height:2px}
#split-v1{grid-column:2;grid-row:1/4}
#split-v2{grid-column:4;grid-row:1/4}
#split-h1{grid-column:3/6;grid-row:2}
#split-h2{grid-column:1/6;grid-row:4}
.card{min-height:0;min-width:0;overflow:auto;background:var(--panel);border:1px solid var(--line);border-radius:8px;padding:8px 10px;display:flex;flex-direction:column}
.card>h2{font-size:11px;margin:0 0 6px;color:var(--dim);font-weight:600;letter-spacing:.04em;flex:0 0 auto;display:flex;align-items:center;gap:8px;min-width:0}
#card-video{grid-column:1;grid-row:1/4}
#card-stats{grid-column:3;grid-row:1}
#card-source{grid-column:5;grid-row:1}
#card-detect{grid-column:3;grid-row:3}
#card-preview{grid-column:5;grid-row:3}
#card-log{grid-column:1/6;grid-row:5;padding:6px 10px;overflow:hidden}
#view{flex:1 1 auto;min-height:0;width:100%;object-fit:contain;background:#000;border-radius:6px}
.stats{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:3px 8px}
.stat span{display:block;font-size:10.5px;color:var(--dim)}
.stat b{font-size:13px;font-weight:600;font-variant-numeric:tabular-nums}
.row{display:flex;align-items:center;gap:6px;margin:4px 0;min-width:0}
.row>label{flex:0 0 76px;color:var(--dim);font-size:11.5px}
input[type=range]{flex:1 1 auto;min-width:0;accent-color:var(--acc)}
input[type=number],input[type=text],select{background:#0d1016;color:var(--fg);border:1px solid var(--line);border-radius:5px;padding:2px 6px;font:inherit;min-width:0}
input[type=number]{width:64px}
select{max-width:100%}
button{background:#243040;color:var(--fg);border:1px solid var(--line);border-radius:5px;padding:3px 10px;cursor:pointer;font:inherit;font-size:11.5px;flex:0 0 auto}
button:hover{border-color:var(--acc);color:#fff}
button.primary{background:#1d4e63;border-color:#2b6c88}
button.mini{padding:1px 7px;font-size:11px}
.val{width:42px;text-align:right;color:var(--acc);font-variant-numeric:tabular-nums;font-size:11.5px}
#spark{width:100%;height:34px;flex:0 0 auto;display:block;margin-top:2px}
#msg{font-size:11px;white-space:pre-wrap;color:var(--dim);overflow:auto;max-height:64px;flex:0 0 auto}
#liveLog{flex:1 1 auto;min-height:0;overflow:auto;font:11px/1.45 ui-monospace,Consolas,monospace;background:#0b0e13;border:1px solid var(--line);border-radius:6px;padding:4px 6px}
#liveLog .ln{white-space:pre-wrap;word-break:break-all}
#liveLog .L-WARN{color:var(--warn)}
#liveLog .L-ERROR{color:var(--err)}
#liveLog .L-DEBUG{color:#6b7484}
#logList{flex:1 1 auto;min-height:0;overflow:auto;display:flex;flex-direction:column;gap:2px}
.fitem{display:flex;align-items:center;gap:6px;padding:3px 5px;border-radius:5px;font-size:11.5px}
.fitem:hover{background:#1d232c}
.fitem .nm{flex:1 1 auto;min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;font-family:ui-monospace,Consolas,monospace}
.fitem .sz{color:var(--dim);font-size:10.5px;flex:0 0 auto}
.badge{font-size:10px;padding:0 5px;border-radius:8px;background:#1d4e63;color:#cfe9f5;flex:0 0 auto}
#logView{flex:1 1 auto;min-height:0;overflow:auto;font:11px/1.45 ui-monospace,Consolas,monospace;background:#0b0e13;border:1px solid var(--line);border-radius:6px;padding:4px 6px;white-space:pre-wrap;word-break:break-all}
@media(max-width:900px){#pane-monitor{grid-template-columns:1fr;grid-template-rows:none;overflow:auto;height:100%}#card-video,#card-stats,#card-source,#card-detect,#card-preview,#card-log{grid-column:auto;grid-row:auto}#card-video{min-height:200px}#card-log{min-height:160px}.split{display:none}}
#pane-dialog{grid-template-columns:minmax(190px,22%) minmax(0,1fr);gap:8px}
#pane-dialog h2{display:flex;align-items:center;gap:8px;flex-wrap:wrap}
#pane-dialog .card{padding:14px;gap:10px}
#pane-dialog pre,#pane-dialog textarea{margin:0;padding:10px;background:#10151d;color:#c8d5e7;border:1px solid var(--line);
  border-radius:6px;white-space:pre-wrap;overflow-wrap:anywhere;font:12px/1.65 Consolas,system-ui;flex:none}
#pane-dialog textarea{width:100%;height:210px;resize:vertical}
#turn-list button{display:block;width:100%;text-align:left;background:transparent;border:0;border-bottom:1px solid var(--line);padding:10px;overflow-wrap:anywhere}
#turn-list button:hover,#turn-list button.active{background:#20354a;color:var(--acc)}
#turn-list small{display:block;color:#9baec5;margin-bottom:4px}
#pane-dialog summary{cursor:pointer;padding:7px;color:var(--acc)}
#turn-data{display:flex;flex-direction:column;gap:8px}
#turn-reply{font-size:16px;line-height:1.6;overflow-wrap:anywhere}
#turn-stats{color:var(--ok);font-variant-numeric:tabular-nums}
#turn-alert{color:var(--warn);overflow-wrap:anywhere}
#dialog-ab{border-top:1px solid var(--line)}
#dialog-ab>summary{font-size:14px;padding:12px 0}
.dialog-pair{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:10px;margin:10px 0}
#dialog-input{width:100%;padding:8px;margin:8px 0}
@media(max-width:760px){#pane-dialog{grid-template-columns:100%;grid-template-rows:26% 1fr}.dialog-pair{grid-template-columns:1fr}}
</style>
</head>
<body>
<header>
  <span class="dot" id="dot"></span>
  <h1>nawa 调试台</h1>
  <span class="kv" id="uptime"></span>
  <span class="spacer"></span>
  <a href="/stream.sdp" target="_blank">SDP</a>
  <a href="/snapshot.jpg" target="_blank">快照</a>
  <a href="/api/stats" target="_blank">原始指标</a>
  <a href="/api/dialog/prompt" target="_blank">提示词</a>
  <button class="mini" id="btnResetLayout" title="恢复默认布局">重置布局</button>
</header>
<nav>
  <div class="tab" data-tab="monitor" onclick="switchTab('monitor')">采集与调参</div>
  <div class="tab" data-tab="dialog" onclick="switchTab('dialog')">对话调试</div>
  <div class="tab" data-tab="logs" onclick="switchTab('logs')">日志文件</div>
</nav>

<main id="pane-monitor">
  <div class="split v" id="split-v1"></div>
  <div class="split v" id="split-v2"></div>
  <div class="split h" id="split-h1"></div>
  <div class="split h" id="split-h2"></div>

  <section class="card" id="card-video">
    <h2>实时画面（MJPEG）</h2>
    <img id="view" src="/stream" alt="stream">
    <div class="kv" id="srcinfo" style="margin-top:4px">-</div>
  </section>

  <section class="card" id="card-stats">
    <h2>实时指标</h2>
    <div class="stats">
      <div class="stat"><span>采集 FPS</span><b id="s_cap">-</b></div>
      <div class="stat"><span>提交 FPS</span><b id="s_sub">-</b></div>
      <div class="stat"><span>端到端延迟</span><b id="s_e2e">-</b></div>
      <div class="stat"><span>预处理</span><b id="s_pre">-</b></div>
      <div class="stat"><span>推理</span><b id="s_inf">-</b></div>
      <div class="stat"><span>后处理</span><b id="s_post">-</b></div>
      <div class="stat"><span>检测框</span><b id="s_det">-</b></div>
      <div class="stat"><span>在途/队列</span><b id="s_inflight">-</b></div>
      <div class="stat"><span>丢弃</span><b id="s_drop">-</b></div>
      <div class="stat"><span>累计采集</span><b id="s_capn">-</b></div>
      <div class="stat"><span>预览编码</span><b id="s_penc">-</b></div>
      <div class="stat"><span>JPEG 大小</span><b id="s_pbytes">-</b></div>
    </div>
    <canvas id="spark" width="600" height="34"></canvas>
  </section>

  <section class="card" id="card-source">
    <h2>输入源</h2>
    <select id="dev"></select>
    <div class="row"><label>采集分辨率</label><span class="kv" id="srcRes">-</span></div>
    <div class="kv" id="srcModes" style="color:var(--dim)"></div>
    <div class="row"><label>帧率</label><input type="number" id="devfps" value="30" min="1" max="240">
      <span class="spacer"></span><button class="primary" id="btnSrc">切换</button></div>
    <div class="kv" id="srcState"></div>
    <div class="kv" id="srcErr" style="color:#e0a030;white-space:pre-wrap"></div>
    <div class="kv" style="color:var(--dim)">采集分辨率由配置文件 source.width/height 决定，改动需重启进程；只想改画面大小请用「预览与日志设置」卡片的预览宽/高</div>
  </section>

  <section class="card" id="card-detect">
    <h2>检测参数</h2>
    <div class="row"><label>置信度</label><input type="range" id="p_conf" min="0.01" max="0.95" step="0.01"><span class="val" id="v_conf"></span></div>
    <div class="row"><label>NMS IoU</label><input type="range" id="p_iou" min="0.05" max="0.95" step="0.01"><span class="val" id="v_iou"></span></div>
    <div class="row"><label>最大检测数</label><input type="range" id="p_maxdet" min="1" max="300" step="1"><span class="val" id="v_maxdet"></span></div>
    <div class="row"><label>抽帧间隔</label><input type="range" id="p_everyn" min="1" max="10" step="1"><span class="val" id="v_everyn"></span></div>
  </section>

  <section class="card" id="card-preview">
    <h2>预览与日志设置</h2>
    <div class="row"><label>叠加框</label><input type="checkbox" id="p_overlay"><span class="spacer"></span></div>
    <div class="row"><label>预览宽</label><input type="number" id="p_pw" min="0" max="7680" step="2">
      <label>高</label><input type="number" id="p_ph" min="0" max="4320" step="2"></div>
    <div class="kv" style="color:var(--dim)">0 = 跟随采集尺寸；填具体值只缩放预览输出（MJPEG/RTP），不影响采集与推理</div>
    <div class="kv" style="color:var(--dim)">注意：RTP 开启时改预览尺寸需重启（H.264 编码器与 SDP 已按旧尺寸固化）；只用网页 MJPEG 预览时可关掉 RTP 以便热改</div>
    <div class="row"><label>JPEG 质量</label><input type="range" id="p_quality" min="10" max="100" step="1"><span class="val" id="v_quality"></span></div>
    <div class="row"><label>推流帧率</label><input type="range" id="p_pfps" min="1" max="60" step="1"><span class="val" id="v_pfps"></span></div>
    <div class="row"><label>日志级别</label>
      <select id="p_loglevel" style="flex:1 1 auto">
        <option value="debug">debug</option>
        <option value="info">info</option>
        <option value="warn">warn</option>
        <option value="error">error</option>
      </select>
    </div>
    <div class="row"><span class="spacer"></span>
      <button id="btnReload">重新读取</button>
      <button class="primary" id="btnApply">应用参数</button></div>
    <div id="msg"></div>
  </section>

  <section class="card" id="card-log">
    <h2>实时日志
      <span class="kv" id="logFileHint"></span>
      <span class="spacer"></span>
      <select id="logLevel">
        <option value="ALL">全部级别</option>
        <option value="DEBUG">DEBUG</option>
        <option value="INFO">INFO</option>
        <option value="WARN">WARN</option>
        <option value="ERROR">ERROR</option>
      </select>
      <label class="kv"><input type="checkbox" id="logPause"> 暂停</label>
      <label class="kv"><input type="checkbox" id="autoScroll" checked> 自动滚动</label>
      <button class="mini" id="btnLogClear">清空</button>
    </h2>
    <div id="liveLog"></div>
  </section>
</main>

<main id="pane-dialog">
  <section class="card">
    <h2>最近 20 轮 <button id="turn-live">跟随最新</button></h2>
    <div id="turn-status"></div><div id="turn-list"></div>
  </section>
  <section class="card">
    <h2>对话详情 <span class="spacer"></span><button id="turn-refresh">刷新记录</button></h2>
    <div id="turn-data" hidden>
      <div id="turn-stats"></div><div id="turn-reply"></div><div id="turn-alert"></div>
      <details><summary>实际请求 · 人设、状态、历史与本轮输入</summary><pre id="turn-request"></pre></details>
      <details><summary>模型原始输出</summary><pre id="turn-raw"></pre></details>
      <details open><summary>校验后意图与工具回执</summary><pre id="turn-intent"></pre></details>
    </div>
    <details id="dialog-ab">
      <summary>提示词 A/B 对比</summary>
      <button id="ab-preview">载入当前提示词</button> <button id="ab-turn">载入所选回合</button>
      <div id="ab-note"></div>
      <details><summary>两组共用的历史</summary><pre id="ab-history"></pre></details>
      <input type="text" id="dialog-input" placeholder="两组共用的用户输入">
      <div class="dialog-pair">
        <label>A · 基准提示词<textarea id="ab-a"></textarea></label>
        <label>B · 修改后提示词<textarea id="ab-b"></textarea></label>
      </div>
      <button id="ab-run">发送两次模型请求</button> 仅测试，不播报、不执行工具、不写入记忆。可能产生模型费用。
      <div class="dialog-pair"><pre id="ab-left"></pre><pre id="ab-right"></pre></div>
    </details>
  </section>
</main>
<main id="pane-logs">
  <section class="card" id="card-logleft">
    <h2>日志文件</h2>
    <div class="kv" id="logDir" style="margin-bottom:4px"></div>
    <div class="row"><button class="mini" id="btnLogRefresh">刷新</button><span class="kv" id="logCount"></span></div>
    <div id="logList"></div>
  </section>
  <div class="split v" id="split-logs"></div>
  <section class="card">
    <h2>内容预览
      <span class="kv" id="logViewName"></span>
      <span class="spacer"></span>
      <select id="logTail">
        <option value="200">200 行</option>
        <option value="500" selected>500 行</option>
        <option value="2000">2000 行</option>
      </select>
      <button class="mini" id="btnLogView">重新读取</button>
    </h2>
    <div id="logView">（点击左侧文件名查看，或用「下载」保存）</div>
  </section>
</main><script>
const $ = (id) => document.getElementById(id);
const fpsHist = [];
let logSeq = 0, lastRenderedSeq = 0, logPaused = false, logFilter = 'ALL', curLogName = '';

async function getJson(url, opt) {
  const resp = await fetch(url, opt);
  return resp.json();
}
function fmt(v, unit) { return (v === undefined || v === null) ? '-' : (v + (unit || '')); }
function switchTab(name) {
  document.querySelectorAll('.tab').forEach((t) => t.classList.toggle('active', t.dataset.tab === name));
  document.querySelectorAll('main').forEach((m) => m.classList.toggle('active', m.id === 'pane-' + name));
  if (name === 'dialog') refreshTurns();
  if (name === 'logs') loadLogFiles();
}
let dialogTurns = [], selectedTurn = null, following = true, fetchingTurns = false;
let abHistory = [];
const prettyDialog = value => JSON.stringify(value,null,2);
const messageText = msgs => msgs.map(m => '[' + m.role + ']\n' + m.content).join('\n\n');
function displayTurn(turn) {
  selectedTurn = turn;
  $('turn-data').style.display = turn ? 'flex' : 'none';
  $('ab-turn').disabled = !turn?.messages.length;
  if (!turn) return;
  $('turn-stats').textContent = '#' + turn.id + '   ' + turn.act + '   置信度 ' + turn.confidence.toFixed(2)
    + (turn.source === 'face_detection' ? '   ·   本地人脸检测' : '   ·   LLM ' + turn.llm_ms + ' ms') + '   ·   播报 ' + turn.tts_ms + ' ms   ·   工具 ' + turn.tool_ms + ' ms';
  $('turn-reply').textContent = turn.user + '\n娜娃  ' + (turn.reply || (turn.error ? '请求失败' : '保持安静'));
  $('turn-reply').style.whiteSpace = 'pre-wrap';
  $('turn-alert').textContent = turn.error || turn.warnings.join(' · ');
  $('turn-request').textContent = turn.messages.length ? messageText(turn.messages) : (turn.state_block || '');
  $('turn-raw').textContent = turn.raw;
  const {messages,raw,user,ts_ms,id,llm_ms,tts_ms,tool_ms,...intent} = turn;
  $('turn-intent').textContent = prettyDialog(intent);
  Array.from($('turn-list').children).forEach(b => b.classList.toggle('active', b.dataset.id === String(id)));
}
async function refreshTurns() {
  if (fetchingTurns || !$('pane-dialog').classList.contains('active')) return;
  fetchingTurns = true;
  try {
    const turns = await getJson('/api/dialog/traces');
    if (!Array.isArray(turns)) throw Error(turns.error || '读取回合失败');
    $('turn-status').textContent = turns.length ? (following ? '跟随最新回合' : '已固定选中回合') : '等待首轮对话';
    if (turns.length && dialogTurns[0]?.id === turns[0].id && dialogTurns[0].ts_ms === turns[0].ts_ms) return;
    dialogTurns = turns;
    $('turn-list').replaceChildren(...turns.map(t => {
      const b = document.createElement('button'), meta = document.createElement('small');
      b.dataset.id = t.id;
      meta.textContent = '#' + t.id + ' · ' + (t.error ? '请求失败' : t.act) + ' · ' + t.llm_ms + ' ms';
      b.append(meta,t.user);
      b.onclick = () => { following = false; displayTurn(t); $('turn-status').textContent = '已固定选中回合'; };
      return b;
    }));
    if (!turns.some(t => t.id === selectedTurn?.id)) following = true;
    displayTurn(following ? turns[0] : selectedTurn);
  } catch(e) { $('turn-status').textContent = '读取失败 · ' + e.message; }
  finally { fetchingTurns = false; }
}
$('turn-refresh').onclick = refreshTurns;
$('turn-live').onclick = () => { following = true; displayTurn(dialogTurns[0]); refreshTurns(); };
displayTurn(null);
setInterval(refreshTurns,3000);
function loadComparison(msgs,label,input) {
  abHistory = msgs.slice(1,-1);
  $('ab-history').textContent = messageText(abHistory) || '无历史';
  $('ab-a').value = $('ab-b').value = msgs[0].content;
  $('dialog-input').value = input;
  $('ab-note').textContent = label + ' · 状态和历史已固定，编辑 B 后运行';
  $('ab-left').textContent = $('ab-right').textContent = '';
}
$('ab-turn').onclick = () => loadComparison(selectedTurn.messages,'#' + selectedTurn.id,selectedTurn.user);
$('ab-preview').onclick = async () => {
  try {
    const r = await getJson('/api/dialog/prompt');
    if (!r.preview?.length) throw Error(r.error || '无提示词');
    loadComparison(r.preview,'当前预览',$('dialog-input').value);
  } catch(e) { $('ab-note').textContent = e.message; }
};
$('ab-run').onclick = async () => {
  const input = $('dialog-input').value.trim(), systems = [$('ab-a').value,$('ab-b').value];
  if (!input || systems.some(s => !s.trim())) { $('ab-note').textContent = '请载入提示词并填写输入'; return; }
  const bodies = systems.map(content => JSON.stringify([{role:'system',content},...abHistory,{role:'user',content:input}]));
  const controls = $('dialog-ab').querySelectorAll('button,textarea,input');
  controls.forEach(c => c.disabled = true);
  $('ab-left').textContent = $('ab-right').textContent = '等待模型…';
  for (const [i,id] of ['ab-left','ab-right'].entries()) {
    try {
      const result = await getJson('/api/dialog/simulate',{method:'POST',headers:{'Content-Type':'application/json'},body:bodies[i]});
      $(id).textContent = prettyDialog(result);
    } catch(e) { $(id).textContent = e.message; }
  }
  controls.forEach(c => c.disabled = false);
  $('ab-turn').disabled = !selectedTurn?.messages.length;
};
function drawSpark() {
  const cv = $('spark'), ctx = cv.getContext('2d'), w = cv.width, h = cv.height;
  ctx.clearRect(0, 0, w, h);
  ctx.strokeStyle = '#2a2f3a'; ctx.beginPath(); ctx.moveTo(0, h - 1); ctx.lineTo(w, h - 1); ctx.stroke();
  if (fpsHist.length < 2) return;
  const max = Math.max(10, ...fpsHist);
  ctx.strokeStyle = '#4fc3f7'; ctx.lineWidth = 1.5; ctx.beginPath();
  fpsHist.forEach((v, i) => {
    const x = (i / (fpsHist.length - 1)) * w;
    const y = h - (v / max) * (h - 4) - 2;
    if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
  });
  ctx.stroke();
}
async function refreshStats() {
  try {
    const st = await getJson('/api/stats');
    $('dot').className = 'dot ' + (st.source && st.source.state === 'error' ? 'err' : 'ok');
    $('uptime').textContent = '运行 ' + fmt(st.uptime_s, 's');
    $('s_cap').textContent = fmt(st.fps && st.fps.capture);
    $('s_sub').textContent = fmt(st.fps && st.fps.submit);
    $('s_e2e').textContent = fmt(st.latency_ms && st.latency_ms.e2e, ' ms');
    $('s_pre').textContent = fmt(st.latency_ms && st.latency_ms.pre, ' ms');
    $('s_inf').textContent = fmt(st.latency_ms && st.latency_ms.infer, ' ms');
    $('s_post').textContent = fmt(st.latency_ms && st.latency_ms.post, ' ms');
    $('s_det').textContent = fmt(st.det && st.det.count);
    $('s_inflight').textContent = fmt(st.inflight) + ' / ' + fmt(st.queue && st.queue.depth);
    $('s_capn').textContent = fmt(st.frames && st.frames.captured);
    $('s_drop').textContent = fmt(st.frames && st.frames.dropped);
    $('s_penc').textContent = fmt(st.preview && st.preview.encoded);
    $('s_pbytes').textContent = (st.preview && st.preview.jpeg_bytes) ? Math.round(st.preview.jpeg_bytes / 1024) + ' KB' : '-';
    if (st.source) {
      const res = (st.source.width && st.source.height) ? (st.source.width + 'x' + st.source.height) : '-';
      $('srcinfo').textContent = '设备 ' + st.source.name + ' · ' + res + ' · ' + st.source.type + ' · ' + st.source.state;
      $('srcRes').textContent = res;
      const modes = Array.isArray(st.source.modes) ? st.source.modes : [];
      $('srcModes').textContent = modes.length
        ? ('设备原生模式：' + modes.map((m) => m[0] + 'x' + m[1]).join('、'))
        : '';
      $('srcErr').textContent = st.source.error ? ('上次请求：' + st.source.error) : '';
    }
    fpsHist.push(st.fps ? st.fps.submit : 0);
    if (fpsHist.length > 60) fpsHist.shift();
    drawSpark();
  } catch (e) {
    $('dot').className = 'dot err';
    $('uptime').textContent = '连接中断';
  }
}

/* ---------- 实时日志 ---------- */
function appendLogLine(l) {
  if (l.seq <= lastRenderedSeq) return;                 // 防御：同一行绝不重复渲染
  if (logFilter !== 'ALL' && l.level !== logFilter) { lastRenderedSeq = l.seq; return; }
  lastRenderedSeq = l.seq;
  const box = $('liveLog');
  const atBottom = box.scrollTop + box.clientHeight >= box.scrollHeight - 8;
  const div = document.createElement('div');
  div.className = 'ln L-' + l.level;
  div.textContent = l.text;
  box.appendChild(div);
  while (box.childElementCount > 400) box.removeChild(box.firstChild);
  if (atBottom && $('autoScroll').checked) box.scrollTop = box.scrollHeight;
}
async function pumpLogs() {
  if (logPaused) return;
  try {
    const r = await getJson('/api/logs?since=' + logSeq + '&max=300');
    const lines = r.lines || [];
    if (typeof r.seq === 'number' && r.seq < logSeq) logSeq = 0;   // 进程重启后缓冲重置
    lines.forEach(appendLogLine);
    if (typeof r.seq === 'number') logSeq = r.seq;
    $('logFileHint').textContent = r.file ? ('当前文件：' + r.file.split(/[\\/]/).pop()) : '未开启文件日志';
  } catch (e) { /* 静默重试 */ }
}

/* ---------- 日志文件管理 ---------- */
function humanSize(n) {
  if (n < 1024) return n + ' B';
  if (n < 1048576) return (n / 1024).toFixed(1) + ' KB';
  return (n / 1048576).toFixed(2) + ' MB';
}
async function loadLogFiles() {
  try {
    const r = await getJson('/api/logfiles');
    $('logDir').textContent = r.dir ? ('目录：' + r.dir) : '（未开启文件日志）';
    const list = $('logList');
    list.innerHTML = '';
    const files = (r.files || []).slice().sort((a, b) => (a.name < b.name ? 1 : -1));
    $('logCount').textContent = files.length + ' 个文件';
    if (files.length === 0) {
      list.innerHTML = '<div class="kv">暂无日志文件</div>';
      return;
    }
    files.forEach((f) => {
      const row = document.createElement('div');
      row.className = 'fitem';
      const nm = document.createElement('span');
      nm.className = 'nm';
      nm.textContent = f.name;
      nm.title = f.name;
      nm.style.cursor = 'pointer';
      nm.onclick = () => viewLogFile(f.name);
      const sz = document.createElement('span');
      sz.className = 'sz';
      sz.textContent = humanSize(f.size);
      row.appendChild(nm);
      if (f.current) {
        const b = document.createElement('span');
        b.className = 'badge';
        b.textContent = '当前';
        row.appendChild(b);
      }
      row.appendChild(sz);
      const bv = document.createElement('button');
      bv.className = 'mini'; bv.textContent = '查看'; bv.onclick = () => viewLogFile(f.name);
      const bd = document.createElement('a');
      bd.className = 'mini'; bd.textContent = '下载'; bd.style.cssText = 'color:var(--acc);font-size:11px;padding:1px 4px';
      bd.href = '/api/logfile?name=' + encodeURIComponent(f.name) + '&download=1';
      row.appendChild(bv); row.appendChild(bd);
      if (!f.current) {
        const bx = document.createElement('button');
        bx.className = 'mini'; bx.textContent = '删除';
        bx.onclick = () => deleteLogFile(f.name);
        row.appendChild(bx);
      }
      list.appendChild(row);
    });
  } catch (e) {
    $('logDir').textContent = '读取日志目录失败';
  }
}
async function viewLogFile(name) {
  curLogName = name;
  $('logViewName').textContent = name;
  $('logView').textContent = '读取中…';
  try {
    const resp = await fetch('/api/logfile?name=' + encodeURIComponent(name) + '&tail=' + $('logTail').value);
    const text = await resp.text();
    $('logView').textContent = text || '（空文件）';
    $('logView').scrollTop = $('logView').scrollHeight;
  } catch (e) {
    $('logView').textContent = '读取失败';
  }
}
async function deleteLogFile(name) {
  if (!confirm('删除日志文件 ' + name + ' ？')) return;
  try {
    const r = await getJson('/api/logfile?name=' + encodeURIComponent(name), { method: 'DELETE' });
    if (r.ok) {
      if (curLogName === name) { $('logView').textContent = '（已删除）'; $('logViewName').textContent = ''; }
      loadLogFiles();
    } else {
      alert(r.error || '删除失败');
    }
  } catch (e) { alert('删除失败'); }
}

/* ---------- 输入源 ---------- */
async function loadDevices() {
  try {
    const data = await getJson('/api/devices');
    const sel = $('dev');
    sel.innerHTML = '';
    (data.devices || []).forEach((d) => {
      const opt = document.createElement('option');
      opt.value = d.index; opt.textContent = d.index + ' · ' + d.name;
      sel.appendChild(opt);
    });
    if (!data.devices || data.devices.length === 0) sel.innerHTML = '<option value="0">未发现采集设备</option>';
    const st = await getJson('/api/stats');
    if (st.source) sel.value = String(st.source.index);
  } catch (e) { $('srcState').textContent = '设备枚举失败'; }
}
async function applySource() {
  const body = { index: Number($('dev').value), fps: Number($('devfps').value), type: 'camera' };
  $('srcState').textContent = '切换中…';
  try {
    const r = await getJson('/api/source', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) });
    $('srcState').textContent = r.accepted ? ('已受理 seq=' + r.seq + '，等待设备重开…') : ('失败：' + JSON.stringify(r));
  } catch (e) { $('srcState').textContent = '请求失败'; }
}

/* ---------- 参数热改 ---------- */
let stageId = '';
function bindRange(id, key) {
  const el = $(id), out = $('v_' + key);
  if (!el || !out) return;
  const sync = () => {
    const num = Number(el.value);
    out.textContent = (el.type === 'range') ? (Number.isInteger(num) ? String(num) : num.toFixed(2)) : el.value;
  };
  if (!el._bound) { el._bound = true; el.addEventListener('input', sync); }
  sync();
}
async function loadConfig() {
  try {
    const data = await getJson('/api/config');
    const cfg = data.config || {};
    const stages = (cfg.pipeline && cfg.pipeline.stages) || [];
    const det = stages.find((s) => s.type === 'yolo_detect') || stages[0];
    if (det) {
      stageId = det.id;
      $('p_conf').value = det.conf;
      $('p_iou').value = det.iou;
      $('p_maxdet').max = 1000;
      $('p_maxdet').value = det.max_det;
      $('p_everyn').value = det.every_n_frames;
    }
    const pv = cfg.preview || {};
    $('p_overlay').checked = !!pv.overlay;
    $('p_pw').value = pv.width || 0;
    $('p_ph').value = pv.height || 0;
    $('p_quality').value = pv.jpeg_quality || 70;
    $('p_pfps').value = pv.fps || 30;
    $('p_loglevel').value = (cfg.logging && cfg.logging.level) || 'info';
    ['conf','iou','maxdet','everyn','quality','pfps'].forEach((k) => {
      const el = $('p_' + k);
      if (el) el.dispatchEvent(new Event('input'));
    });
  } catch (e) { $('msg').textContent = '读取配置失败'; }
}
async function applyTunables() {
  const patch = {
    pipeline: { stages: [{ id: stageId, conf: Number($('p_conf').value), iou: Number($('p_iou').value),
                           max_det: Number($('p_maxdet').value), every_n_frames: Number($('p_everyn').value) }] },
    preview: { overlay: $('p_overlay').checked, jpeg_quality: Number($('p_quality').value), fps: Number($('p_pfps').value),
               width: Number($('p_pw').value), height: Number($('p_ph').value) },
    logging: { level: $('p_loglevel').value }
  };
  try {
    const r = await getJson('/api/config', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ patch }) });
    const lines = [];
    if (r.ok) lines.push('已应用 ' + (r.applied || []).length + ' 项');
    (r.applied || []).forEach((p) => lines.push('  + ' + p));
    (r.requires_restart || []).forEach((p) => lines.push('  ! 需重启：' + p));
    (r.rejected || []).forEach((p) => lines.push('  x ' + p));
    $('msg').textContent = lines.join('\n');
  } catch (e) { $('msg').textContent = '应用失败'; }
}

/* ---------- 可拖拽布局（尺寸存 localStorage） ---------- */
const LAYOUT_KEY = 'nawa.layout.v2';
let savedLayout = {};
try { savedLayout = JSON.parse(localStorage.getItem(LAYOUT_KEY) || '{}'); } catch (e) { savedLayout = {}; }
function applyLayout() {
  // 变量名带 --g/--l 前缀的只在对应页生效，统一设置到两页上也无害
  ['pane-monitor', 'pane-logs', 'pane-graph'].forEach((id) => {
    const pane = $(id);
    if (!pane) return;
    Object.keys(savedLayout).forEach((k) => pane.style.setProperty(k, savedLayout[k]));
  });
}
function saveLayout() {
  try { localStorage.setItem(LAYOUT_KEY, JSON.stringify(savedLayout)); } catch (e) { /* 隐私模式忽略 */ }
}
// 架构图页的分栏是脚本后注入的，需要它能回填已保存的尺寸
window.nawaApplyLayout = applyLayout;
window.nawaSavedLayout = function () { return savedLayout; };
function bindSplitterIn(paneId, id, axis, cssVar, refId, sign, minPx, minRest) {
  const el = $(id), ref = $(refId), pane = $(paneId);
  if (!el || !ref || !pane) return;
  // 监听挂在 window 上：拖动过程中分隔条自身会移动，挂在元素上会丢失后续事件
  el.addEventListener('pointerdown', (ev) => {
    const paneRect = pane.getBoundingClientRect();
    const refRect = ref.getBoundingClientRect();
    const startPos = (axis === 'x') ? ev.clientX : ev.clientY;
    const baseSize = (axis === 'x') ? refRect.width : refRect.height;
    const total = (axis === 'x') ? paneRect.width : paneRect.height;
    const maxSize = Math.max(minPx, total - minRest);
    const onMove = (mev) => {
      const delta = ((axis === 'x') ? mev.clientX : mev.clientY) - startPos;
      const next = Math.min(Math.max(minPx, baseSize + sign * delta), maxSize);
      savedLayout[cssVar] = Math.round(next) + 'px';
      applyLayout();
    };
    const onUp = () => {
      window.removeEventListener('pointermove', onMove);
      window.removeEventListener('pointerup', onUp);
      window.removeEventListener('pointercancel', onUp);
      el.classList.remove('dragging');
      saveLayout();
    };
    ev.preventDefault();
    el.classList.add('dragging');
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
    window.addEventListener('pointercancel', onUp);
  });
}
function bindSplitter(id, axis, cssVar, refId, sign, minPx) {
  bindSplitterIn('pane-monitor', id, axis, cssVar, refId, sign, minPx,
                 (axis === 'x') ? 420 : 210);
}
function initLayout() {
  applyLayout();
  bindSplitter('split-v1', 'x', '--c1', 'card-video', 1, 220);
  bindSplitter('split-v2', 'x', '--c2', 'card-stats', 1, 190);
  bindSplitter('split-h1', 'y', '--r1', 'card-stats', 1, 90);
  bindSplitter('split-h2', 'y', '--r3', 'card-log', -1, 120);
  bindSplitterIn('pane-logs', 'split-logs', 'x', '--lgw', 'card-logleft', 1, 200, 260);
}

/* ---------- 初始化：轮询优先，绑定随后 ---------- */
$('view').onerror = () => { setTimeout(() => { $('view').src = '/stream?t=' + Date.now(); }, 1500); };
$('btnSrc').onclick = applySource;
$('btnApply').onclick = applyTunables;
$('btnReload').onclick = () => { loadConfig(); loadDevices(); };
$('logLevel').onchange = (e) => { logFilter = e.target.value; };
$('logPause').onchange = (e) => { logPaused = e.target.checked; };
$('btnLogClear').onclick = () => { $('liveLog').innerHTML = ''; lastRenderedSeq = logSeq; };
$('btnLogRefresh').onclick = loadLogFiles;
$('btnLogView').onclick = () => { if (curLogName) viewLogFile(curLogName); };
$('logTail').onchange = () => { if (curLogName) viewLogFile(curLogName); };
$('btnResetLayout').onclick = () => {
  savedLayout = {};
  ['pane-monitor', 'pane-logs', 'pane-graph'].forEach((id) => {
    const pane = $(id);
    if (!pane) return;
    ['--c1', '--c2', '--r1', '--r3', '--lgw', '--gdw'].forEach((k) => pane.style.removeProperty(k));
  });
  saveLayout();
};

initLayout();
refreshStats();
setInterval(refreshStats, 1000);
pumpLogs();
setInterval(pumpLogs, 700);
loadDevices();
[['p_conf','conf'],['p_iou','iou'],['p_maxdet','maxdet'],['p_everyn','everyn'],
 ['p_quality','quality'],['p_pfps','pfps']].forEach(([id, key]) => bindRange(id, key));
loadConfig();
</script>
<!--GRAPH-INJECT-->
</body>
</html>
)HTML";

}  // namespace

std::string buildConsoleHtml() {
    static std::string sHtml;
    const char* pTag = nullptr;
    const char* pAt = nullptr;
    std::string sSrc = kConsoleHtml;

    sHtml.reserve(sSrc.size() + 24000);
    pTag = "<!--GRAPH-INJECT-->";
    pAt = std::strstr(sSrc.c_str(), pTag);
    if (nullptr != pAt) {
        sHtml.append(sSrc.c_str(), static_cast<size_t>(pAt - sSrc.c_str()));
        sHtml += getGraphScript();
        sHtml += (pAt + std::strlen(pTag));
    } else {
        sHtml = sSrc;
    }
    return sHtml;
}

/**
 * @fn getConsoleHtml
 * @brief 获取调试台页面 HTML（含架构图引用）
 * @return HTML 字符串
 */
const char* getConsoleHtml() {
    static const std::string sHtml = buildConsoleHtml();

    return sHtml.c_str();
}

}  // namespace nawa
// [AI-END]