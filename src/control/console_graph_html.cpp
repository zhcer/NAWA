/**
 * @file console_graph_html.cpp
 * @brief 调试台「架构图」页：六层 × 线程泳道的可视化 + 节点输入输出面板
 * @date 2026-12-13
 * @details 前端零依赖，全部代码包在 IIFE 里，避免与主页面同名符号冲突；
 *          DOM 由脚本自行注入，因此 console_html.cpp 只需留一个占位注释。
 *          节点详情用「标签 + 只读输入框」呈现，比裸 JSON 更易扫读；
 *          原始 JSON 保留在一键切换的折叠区里，方便复制。
 */
// [AI-BEGIN]
#include "nawa/control/control_api.h"

namespace nawa {
namespace {

const char* kGraphScript = R"GRAPHHTML(
<style>
#pane-graph{--gdw:372px;grid-template-columns:minmax(0,1fr) 5px minmax(240px,var(--gdw));gap:0}
/* 未选中节点时收起详情面板，把宽度全让给画布（否则空面板白占 370px） */
#pane-graph:not(.has-sel){grid-template-columns:minmax(0,1fr) 0 0}
#pane-graph:not(.has-sel) #graph-split,#pane-graph:not(.has-sel) #graph-drawer{display:none}
#graph-split{grid-column:2;grid-row:1}
#graph-canvas{grid-column:1;grid-row:1;display:flex;flex-direction:column;min-height:0;
  overflow:hidden;background:#12151c;border:1px solid var(--line);border-radius:8px;padding:0}
#graph-canvas>h2{padding:6px 10px 4px;margin:0}
#graph-tools{display:flex;align-items:center;gap:6px;padding:0 10px 5px;flex:0 0 auto;
  font-size:10.5px;color:var(--dim)}
#graph-tools .gt-sep{width:1px;height:13px;background:var(--line);flex:0 0 auto}
#graph-tools .gt-item{display:flex;align-items:center;gap:4px;white-space:nowrap}
#graph-tools b{color:var(--fg);font-weight:600;font-variant-numeric:tabular-nums}
#graph-search{width:118px;background:#0d1016;color:var(--fg);border:1px solid var(--line);
  border-radius:5px;padding:1px 6px;font:inherit}
.g-lg{display:inline-block;width:9px;height:9px;border-radius:2px;border:1px solid var(--line);
  border-left-width:3px;flex:0 0 auto}
.g-lg.ok{border-left-color:var(--ok)}
.g-lg.warn{border-left-color:var(--warn)}
.g-lg.error{border-left-color:var(--err)}
.g-lg.dash{background:#131820;border-style:dashed;border-left-width:1px}
.g-line{display:inline-block;width:16px;height:0;border-top:1.4px solid #39414f;flex:0 0 auto}
.g-line.dash{border-top-style:dashed}
#graph-scroll{flex:1 1 auto;min-height:0;overflow:auto;cursor:grab;user-select:none}
#graph-scroll.panning{cursor:grabbing}
#graph-inner{position:relative}
#graph-edges{position:absolute;left:0;top:0;pointer-events:none;overflow:visible}
.g-edge{stroke:#39414f;stroke-width:1.4;fill:none}
.g-edge.q{stroke-dasharray:5 3}
.g-edge.hl{stroke:var(--acc);stroke-width:2.2}
.g-lyr{position:absolute;color:var(--dim);font-size:10.5px;letter-spacing:.05em;white-space:nowrap}
.g-lane{position:absolute;color:#7f8b9e;font-size:10.5px;writing-mode:vertical-rl;
  text-orientation:mixed;letter-spacing:.12em;opacity:.75}
.g-lane-band{position:absolute;left:0;right:0;background:#161a22;
  border-top:1px solid #1e242e;border-bottom:1px solid #1e242e}
.gn{position:absolute;width:150px;border:1px solid var(--line);border-left:3px solid #4a566a;
  border-radius:7px;background:var(--panel);padding:5px 7px;cursor:pointer;user-select:none;
  transition:border-color .12s}
.gn:hover{border-color:var(--acc)}
.gn.sel{border-color:var(--acc);box-shadow:0 0 0 1px var(--acc) inset}
.gn[data-health="ok"]{border-left-color:var(--ok)}
.gn[data-health="warn"]{border-left-color:var(--warn)}
.gn[data-health="error"]{border-left-color:var(--err)}
.gn.dim{opacity:.22}
.gn.hit{box-shadow:0 0 0 2px #ffb02066 inset}
.gn .gt{font-size:11.5px;font-weight:600;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.gn .gs{font-size:10px;color:var(--dim);white-space:nowrap;overflow:hidden;
  text-overflow:ellipsis;font-variant-numeric:tabular-nums}
.gn[data-kind="queue"]{width:96px;background:#131820;border-style:dashed}
.gn .gbar{height:3px;border-radius:2px;background:#2a2f3a;margin-top:3px;overflow:hidden}
.gn .gbar>i{display:block;height:100%;background:var(--acc);width:0}
.gn[data-kind="queue"] .gt{font-size:10.5px}
.gn[data-kind="queue"] .gs{font-size:9.5px}
#graph-drawer{grid-column:3;grid-row:1;display:flex;flex-direction:column;min-height:0;
  background:var(--panel);border:1px solid var(--line);border-radius:8px;padding:8px 10px}
#graph-drawer h2{font-size:11px;margin:0 0 6px;color:var(--dim);font-weight:600;
  display:flex;align-items:center;gap:8px;flex:0 0 auto}
#gd-body{flex:1 1 auto;min-height:0;overflow:auto;display:flex;flex-direction:column;gap:10px}
.gd-sec{display:flex;align-items:center;gap:6px;font-size:10.5px;color:var(--dim);
  letter-spacing:.05em;margin:0 0 4px}
.gd-sec .spacer{flex:1 1 auto}
.gd-badge{font-size:10px;padding:0 6px;border-radius:8px;background:#1d4e63;color:#cfe9f5}
.g-kv{display:grid;grid-template-columns:minmax(64px,98px) minmax(0,1fr);gap:3px 8px;
  align-items:center;font-size:11.5px}
.g-kv>label{color:var(--dim);overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.g-kv>label i{display:block;font-style:normal;font-size:9.5px;opacity:.65;
  overflow:hidden;text-overflow:ellipsis}
.g-in{width:100%;min-width:0;background:#0d1016;color:var(--fg);border:1px solid var(--line);
  border-radius:5px;padding:1px 6px;font:11.5px/1.5 ui-monospace,Consolas,monospace;
  font-variant-numeric:tabular-nums}
.g-in[readonly]{opacity:1;color:var(--fg)}
textarea.g-in{resize:vertical;min-height:32px;word-break:break-all}
.g-wrap{display:flex;align-items:center;gap:4px;min-width:0;flex-wrap:wrap}
.g-wrap .g-in{flex:1 1 auto}
.g-src{flex:0 0 auto;font-size:9.5px;padding:0 4px;border-radius:6px;background:#243040;
  color:#9fb0c6}
.g-age{flex:0 0 auto;font-size:9.5px;color:#6b7484;font-variant-numeric:tabular-nums}
.g-pill{display:inline-block;padding:0 8px;border-radius:9px;font-size:11px;
  background:#1f3b2c;color:#8fe0a8;border:1px solid #2c5540}
.g-pill.no{background:#33262a;color:#e091a0;border-color:#553540}
.g-pre{margin:0;font:11px/1.45 ui-monospace,Consolas,monospace;background:#0b0e13;
  border:1px solid var(--line);border-radius:6px;padding:6px;white-space:pre-wrap;
  word-break:break-all;max-height:240px;overflow:auto}
.g-preview{width:100%;border-radius:6px;background:#000;display:block}
.g-hint{color:var(--dim);font-size:11px;line-height:1.6}
.g-empty{color:#6b7484;font-size:11px;font-style:italic}
@media(max-width:1100px){
  #pane-graph{grid-template-columns:minmax(0,1fr);grid-template-rows:minmax(0,1fr)}
  #graph-canvas{grid-column:1;grid-row:1}
  /* 窄屏把详情做成浮层：不占画布高度，未选中时不出现 */
  #graph-drawer{position:absolute;grid-column:1;grid-row:1;right:12px;top:12px;bottom:12px;
    width:min(380px,90%);display:none;z-index:9;box-shadow:0 10px 30px #000a}
  #pane-graph.has-sel #graph-drawer{display:flex}
  #graph-split{display:none}
}
#graph-canvas>h2,#graph-tools,.trace-head{flex-wrap:wrap;gap:9px;padding:7px 12px;font-size:12px}
#graph-canvas>h2{background:#19212e;color:var(--fg);margin:0}
#graph-tools{border-bottom:1px solid var(--line)}
#graph-tools b{font-size:14px}
#graph-search{width:145px;padding:4px 8px}
#graph-scroll{background:radial-gradient(#263141 1px,transparent 1px) 0 0/18px 18px}
.gn{background:#1c2431;padding:6px 9px;line-height:1.35}
.gn .gt,.gn[data-kind="queue"] .gt{font-size:13px}
.gn .gs,.gn[data-kind="queue"] .gs,.g-status{font-size:11.5px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.gn .gs{color:#b2bfd0;margin:2px 0}
.g-status{color:var(--acc)}
.gn[data-health=error]{background:#32202b}
.gn[data-health=warn]{background:#31291f}
[data-health=warn] .g-status{color:var(--warn)}
[data-health=error] .g-status{color:#ff9297}
.gn.sel{box-shadow:0 0 0 2px var(--acc)}
#exec-live{flex:none;min-width:0;background:#121b28;border-top:1px solid #354257;font-size:12px}
#exec-live header{display:flex;align-items:center;gap:10px;flex-wrap:wrap;padding:7px 12px;background:#192536;height:auto}
#exec-live strong{font-size:13px}
#exec-live .goal{flex:1;min-width:90px;overflow:hidden;white-space:nowrap;text-overflow:ellipsis}
#exec-live .good{color:#69ddbf}
#exec-live .bad{color:#ffaf82}
#exec-live .live{color:#81c6ff}
#exec-live .rail{display:flex;overflow:auto;gap:6px;padding:6px 12px}
#exec-live .rail button{flex:none;text-align:left;background:#1c293b;border:1px solid #35475c;border-radius:5px;padding:5px 9px;font:12px/1.45 monospace}
#exec-live .rail button[aria-pressed=true]{border-color:#87c7ff;background:#243d55}
#exec-live .rail small{display:block;font:11px/1.5 system-ui}
#exec-live .inspect{padding:2px 12px 7px;color:#c6d5eb;overflow-wrap:anywhere;max-height:68px;overflow:auto}
#exec-live .inspect:empty{display:none}
#exec-live [hidden]{display:none}
#trace{flex:none;border-top:1px solid #354257;background:#141b25}
.trace-head,.trace-row,.trace-bars,.neighbors{display:flex;align-items:center;gap:6px}
.trace-head{color:#b5c1d2;font-size:11.5px}
.trace-head strong{color:var(--fg);font-size:13px}
.trace-list{max-height:min(23vh,240px);overflow:auto}
.trace-row{padding:2px 12px;border-top:1px solid #222e3e}
.trace-row.active,.trace-row:hover{background:#203347}
.trace-row button{width:18%;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;text-align:left;background:none;border:0;padding:2px}
.trace-row span{width:24%;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;font-size:11.5px}
.trace-bars{flex:1;gap:2px;height:17px;cursor:crosshair}
.trace-bars i{height:100%;flex:1;border-radius:2px;background:#344257}
.trace-bars i:hover,.trace-bars i.current{outline:1px solid white}
.trace-head input{min-width:70px;flex:1;accent-color:var(--acc)}
.neighbors{flex-wrap:wrap;color:var(--dim)}
#gd-body>*{flex-shrink:0}
#graph-drawer h2{flex-wrap:wrap}
@media(max-width:780px){
 #pane-graph.has-sel{grid-template-columns:100%;grid-template-rows:58% 42%}
 #graph-split{display:none}
 #graph-drawer{grid-column:1;grid-row:2}
 #graph-tools .gt-sep,#graph-tools .gt-item:has(.g-lg,.g-line){display:none}
 #graph-canvas{overflow:auto}
 #graph-scroll{min-height:140px}
}
</style>
<script>
(function () {
  'use strict';

  var LANE_LABEL = { main: '主线程', pool: '线程池', queues: '消息队列', orch: '中枢泵',
                     dialog: '对话线程', audio: '音频线程', mjpeg: '预览编码',
                     report: '上报线程' };
  var CARD_W = 168, CARD_H = 70, GAP_X = 46, LANE_W = 26, PAD = 10;
  var LANE_GAP = 22, CELL_GAP = 8, HEAD_H = 20;
  var K_FIT_MIN = 0.78, K_FIT_MAX = 1;

  /// 状态字段 → 中文标签（未登记的字段直接显示原键名）
  var FIELD_LABEL = {
    'person.present': '在场', 'person.face_visible': '人脸可见',
    'person.distance_band': '距离区间', 'person.identity': '身份',
    'face.gaze': '视线方向', 'face.head_pose': '头部姿态',
    'emotion.label': '表情', 'emotion.conf': '表情置信度',
    'emotion.valence': '情绪效价', 'emotion.arousal': '情绪唤醒',
    'emotion.held_ms': '表情持续', 'speech.last_text': '识别文本',
    'speech.partial_text': '中间识别结果', 'speech.language': '语种',
    'speech.last_conf': '识别置信度', 'speech.last_end_ms': '语音结束时刻',
    'speech.speaking': '正在说话', 'env.noise_db': '环境噪声',
    'physio.blink_rate': '眨眼频率', 'physio.fatigue': '疲劳度',
    'physio.heart_rate_est': '心率估计', 'scene.active_app': '前台应用',
    'scene.time_of_day': '时段', 'interaction.dialog_state': '对话状态',
    'interaction.attention_score': '注意力分数', 'interaction.since_last_ms': '距上次交互',
    'interaction.tts_active': '正在播报'
  };
  /// 指标 / I/O 键 → 中文标签
  var KEY_LABEL = {
    runs: '执行次数', errors: '错误次数', ms_last: '上次耗时', ms_avg: '平均耗时',
    last_ts_ms: '最近执行', queued: '排队', executed: '已执行', submitted: '已提交',
    rejected: '被拒', inflight: '在途', completed: '已完成', heartbeat_ms: '心跳',
    dispatched: '已派发', dropped: '已丢弃', no_handler: '无处理器', state: '状态',
    decision: '门控决策', score: '门控分数', utt_seq: '语音序号', parts: '分数分项',
    vad: '语音时长', name: '唤醒词', face: '人脸', emotion_jump: '情绪跳变',
    conversation: '会话惯性', self_tts: '自播报', face_visible: '人脸可见',
    gaze: '视线方向', emotion: '表情', speaking: '说话中',
    speaking_start_ms: '开始说话时刻', tts_active: '播报中', text: '文本', lang: '语种',
    last_end_ms: '结束时刻', current_speech: '当前播报', busy: '忙碌', act: '意图',
    reply: '回复', error: '错误', latency_ms: '耗时', turns: '回合数', ok: '成功',
    sample_rate: '采样率', channels: '声道', device_index: '设备索引', vad_model: 'VAD 模型',
    type: '类型', valid_fields: '有效字段数', missing_fields: '缺失字段数',
    missing: '缺失字段', missing_count: '缺失字段数', state_block: '人物状态表',
    user_text: '用户输入', detections: '检测结果', fps_capture: '采集帧率',
    fps_submit: '提交帧率', fps: '帧率', frames: '累计帧数', source: '输入源',
    preview: '预览', report: '上报', encoded: '已编码', failures: '失败次数',
    jpeg_bytes: 'JPEG 大小', subscribers: '订阅者', nodes: '节点', conf: '置信度',
    ts_ms: '时间戳', value: '值', present: '在场', distance: '距离'
  };

  var topo = null, positions = {}, sel = null, nodeEls = {}, drawerTimer = null;
  var pane = null, sizer = null, inner = null, svg = null, backBox = null, nodesBox = null;
  var drawer = null, scroller = null, zoom = 1, kFit = 1, ioFields = {}, kw = '';
  var tools = null, sumEls = {};

  /* ---------- 通用工具 ---------- */
  function el(tag, cls, txt) {
    var d = document.createElement(tag);
    if (cls) { d.className = cls; }
    if (txt !== undefined) { d.textContent = txt; }
    return d;
  }
  function api(url) {
    return fetch(url, {cache:'no-store', signal:AbortSignal.timeout(4500)}).then(function (r) {
      if (!r.ok) { throw Error(String(r.status)); }
      return r.json();
    });
  }
  function labelOf(key) {
    if (FIELD_LABEL[key]) { return FIELD_LABEL[key]; }
    if (KEY_LABEL[key]) { return KEY_LABEL[key]; }
    return key;
  }
  function fmtNum(v) {
    if (v == null) { return '—'; }
    if (typeof v !== 'number') { return String(v); }
    if (Math.abs(v) >= 1000) { return String(Math.round(v)); }
    return String(Math.round(v * 100) / 100);
  }
  function ageText(nowMs, tsMs) {
    if (!nowMs || !tsMs) { return ''; }
    var d = nowMs - tsMs;
    if (d < 0) { return ''; }
    if (d < 1000) { return d + 'ms 前'; }
    if (d < 60000) { return Math.round(d / 1000) + 's 前'; }
    return Math.round(d / 60000) + 'min 前';
  }

  /* ---------- 布局 ---------- */
  function nodeH(n) { return (n.kind === 'queue') ? 76 : CARD_H; }
  function cellHeight(arr) {
    var h = 0;
    arr.forEach(function (n, k) { h += nodeH(n) + (k ? CELL_GAP : 0); });
    return h;
  }

  function layout() {
    var lanes = topo.lanes, layers = topo.layers;
    var laneH = {}, byCell = {}, y = HEAD_H + PAD;
    var i;
    positions = {};
    backBox.innerHTML = '';

    for (i = 0; i < lanes.length; ++i) { byCell[lanes[i]] = {}; laneH[lanes[i]] = CARD_H; }
    topo.nodes.forEach(function (n) {
      var m = byCell[n.lane];
      if (!m) { m = byCell[n.lane] = {}; }
      if (!m[n.layer]) { m[n.layer] = []; }
      m[n.layer].push(n);
    });
    lanes.forEach(function (ln) {
      var h = CARD_H;
      layers.forEach(function (ly) {
        var arr = byCell[ln][ly.id] || [];
        if (arr.length) {
          var need = cellHeight(arr);
          if (need > h) { h = need; }
        }
      });
      laneH[ln] = h;
    });

    var totalW = PAD * 2 + LANE_W + layers.length * (CARD_W + GAP_X) - GAP_X;
    var totalH = HEAD_H + PAD * 2;
    lanes.forEach(function (ln) { totalH += laneH[ln] + LANE_GAP; });

    inner.style.width = totalW + 'px';
    inner.style.height = totalH + 'px';

    var laneTop = {};
    lanes.forEach(function (ln) {
      var band = el('div', 'g-lane-band');
      band.style.top = y + 'px';
      band.style.height = laneH[ln] + 'px';
      backBox.appendChild(band);
      var lab = el('div', 'g-lane', LANE_LABEL[ln] || ln);
      lab.style.left = '2px';
      lab.style.top = (y + 4) + 'px';
      lab.style.height = (laneH[ln] - 8) + 'px';
      backBox.appendChild(lab);
      laneTop[ln] = y;
      y += laneH[ln] + LANE_GAP;
    });

    layers.forEach(function (ly, li) {
      var lb = el('div', 'g-lyr', ly.id + ' ' + ly.title);
      lb.style.left = (PAD + LANE_W + li * (CARD_W + GAP_X)) + 'px';
      lb.style.top = '4px';
      backBox.appendChild(lb);
    });

    lanes.forEach(function (ln) {
      layers.forEach(function (ly, li) {
        var arr = byCell[ln][ly.id] || [];
        var cellH = cellHeight(arr);
        var cur = laneTop[ln] + Math.max(0, (laneH[ln] - cellH) / 2);
        arr.forEach(function (n) {
          var w = CARD_W;
          var h = nodeH(n);
          positions[n.id] = { x: PAD + LANE_W + li * (CARD_W + GAP_X), y: cur, w: w, h: h };
          cur += h + CELL_GAP;
        });
      });
    });

    applyTransform(totalW, totalH);
  }

  /* ---------- 缩放 / 平移 ---------- */
  function applyTransform(totalW, totalH) {
    var avail = 0;
    var k = 1;

    if (!sizer || !sizer.parentNode) { return; }
    avail = sizer.parentNode.clientWidth - 16;
    kFit = (avail > 200) ? Math.min(K_FIT_MAX, avail / totalW) : 1;
    if (kFit < K_FIT_MIN) { kFit = K_FIT_MIN; }
    k = kFit * zoom;
    inner.style.transformOrigin = 'top left';
    inner.style.transform = 'scale(' + k + ')';
    sizer.style.width = Math.round(totalW * k) + 'px';
    sizer.style.height = Math.round(totalH * k) + 'px';
  }

  function setZoom(next) {
    var before = zoom;

    zoom = Math.min(3, Math.max(0.25, next));
    if (before === zoom || !topo) { return; }
    layout();
    drawEdges();
  }

  function bindPan() {
    var dragging = false;
    var sx = 0, sy = 0, sl = 0, st = 0;

    scroller.addEventListener('pointerdown', function (ev) {
      if (ev.button !== 0) { return; }
      if (ev.target.closest && ev.target.closest('.gn')) { return; }
      dragging = true;
      sx = ev.clientX; sy = ev.clientY;
      sl = scroller.scrollLeft; st = scroller.scrollTop;
      scroller.classList.add('panning');
      scroller.setPointerCapture(ev.pointerId);
    });
    scroller.addEventListener('pointermove', function (ev) {
      if (!dragging) { return; }
      scroller.scrollLeft = sl - (ev.clientX - sx);
      scroller.scrollTop = st - (ev.clientY - sy);
    });
    var end = function () {
      dragging = false;
      scroller.classList.remove('panning');
    };
    scroller.addEventListener('pointerup', end);
    scroller.addEventListener('pointercancel', end);
    // Ctrl+滚轮缩放；普通滚轮保持滚动，不抢用户熟悉的滚动行为
    scroller.addEventListener('wheel', function (ev) {
      if (!ev.ctrlKey) { return; }
      ev.preventDefault();
      setZoom(zoom * (ev.deltaY < 0 ? 1.12 : 0.89));
    }, { passive: false });
  }

  /* ---------- 节点卡片 ---------- */
  function subText(n) {
    var m = n.metrics || {};
    if (n.kind === 'queue') {
      return '队列 ' + (m.queued || 0) + (m.cap ? ('/' + m.cap) : '');
    }
    if (m.heartbeat_ms !== undefined) { return m.state + ' · 心跳 ' + m.heartbeat_ms + ' ms'; }
    if (m.decision !== undefined && m.score !== undefined) {
      return m.decision + ' · ' + Number(m.score).toFixed(2);
    }
    if (m.runs !== undefined) { return m.runs + ' 次 · ' + (m.ms_avg || 0) + ' ms'; }
    if (m.fps_capture !== undefined) { return '采集 ' + (m.fps_capture || 0) + ' fps'; }
    if (m.fps_submit !== undefined) { return '提交 ' + (m.fps_submit || 0) + ' fps'; }
    if (typeof m.queued === 'number') {
      return '排队 ' + m.queued + ' · 执行 ' + (m.executed || 0);
    }
    if (m.inflight !== undefined) { return '在途 ' + m.inflight + ' · 完成 ' + (m.completed || 0); }
    if (m.valid_fields !== undefined) {
      return '有效 ' + m.valid_fields + ' · 缺失 ' + (m.missing_fields || 0);
    }
    if (m.turns !== undefined) { return '回合 ' + m.turns + (m.busy ? ' · 忙' : ' · 空闲'); }
    if (m.encoded !== undefined) { return '编码 ' + m.encoded; }
    if (m.tts_active !== undefined) {
      return (m.speaking ? '说话中' : '静默') + (m.tts_active ? ' · 播报' : '');
    }
    if (m.type !== undefined) { return m.type; }
    return '';
  }

  function renderNodes() {
    nodesBox.innerHTML = '';
    nodeEls = {};
    topo.nodes.forEach(function (n) {
      var p = positions[n.id];
      if (!p) { return; }
      var d = el('div', 'gn');
      d.style.left = p.x + 'px';
      d.style.top = p.y + 'px';
      d.style.width = p.w + 'px';
      d.style.height = p.h + 'px';
      d.setAttribute('data-id', n.id);
      d.setAttribute('data-kind', n.kind);
      d.setAttribute('data-health', n.health || 'ok');
      d.setAttribute('data-label', n.label);
      d.appendChild(el('div', 'gt', n.label));
      d.appendChild(el('div', 'gs', subText(n)));
      d.appendChild(el('div', 'g-status'));
      if (n.kind === 'queue') {
        var bar = el('div', 'gbar');
        bar.appendChild(el('i'));
        d.appendChild(bar);
      }
      d.onclick = function () { select(n.id); };
      nodesBox.appendChild(d);
      nodeEls[n.id] = d;
    });
  }

  function updateMetrics() {
    topo.nodes.forEach(function (n) {
      var d = nodeEls[n.id];
      if (!d) { return; }
      var s = d.querySelector('.gs');
      var fill = d.querySelector('.gbar > i');
      var q = 0;
      if (s) { s.textContent = subText(n); }
      d.setAttribute('data-health', n.health || 'ok');
      d.querySelector('.g-status').textContent = n.note;
      d.title = n.label + ' · ' + n.id + '\n' + subText(n) + '\n' + n.note;
      if (fill) {
        q = (n.metrics && n.metrics.queued) || 0;
        var cap = (n.metrics && n.metrics.cap) || 0;
        // 有容量时按占比画；没有时退回「按 25 深度满格」估算
        var pct = cap > 0 ? Math.min(100, (q * 100) / cap) : Math.min(100, q * 4);
        fill.style.width = pct + '%';
        fill.style.background = pct >= 75 ? 'var(--err)'
                                : (pct >= 50 ? 'var(--warn)' : 'var(--acc)');
      }
    });
  }

  /* ---------- 连线 ---------- */
  function drawEdges() {
    var frag = document.createDocumentFragment();
    var w = parseInt(inner.style.width, 10), h = parseInt(inner.style.height, 10);
    var defs = document.createElementNS('http://www.w3.org/2000/svg', 'defs');
    var mk = document.createElementNS('http://www.w3.org/2000/svg', 'marker');

    // 箭头：没有它只能靠 hover 提示判断流向
    mk.setAttribute('id', 'g-arrow');
    mk.setAttribute('viewBox', '0 0 8 8');
    mk.setAttribute('refX', '7');
    mk.setAttribute('refY', '4');
    mk.setAttribute('markerWidth', '6');
    mk.setAttribute('markerHeight', '6');
    mk.setAttribute('orient', 'auto-start-reverse');
    var tip = document.createElementNS('http://www.w3.org/2000/svg', 'path');
    tip.setAttribute('d', 'M0,0 L8,4 L0,8 z');
    tip.setAttribute('fill', '#39414f');
    tip.setAttribute('class', 'g-arrow-tip');
    mk.appendChild(tip);
    defs.appendChild(mk);
    svg.innerHTML = '';
    svg.appendChild(defs);

    svg.setAttribute('width', w);
    svg.setAttribute('height', h);
    topo.edges.forEach(function (e) {
      var a = positions[e.from], b = positions[e.to];
      var d = '';
      var x1 = 0, y1 = 0, x2 = 0, y2 = 0;
      if (!a || !b) { return; }
      x1 = a.x + a.w;
      y1 = a.y + a.h / 2;
      x2 = b.x - 5;              // 留出箭头宽度，避免压在卡片边框上
      y2 = b.y + b.h / 2;
      if (x2 > x1 + 12) {
        var mx = x1 + (x2 - x1) / 2;
        d = 'M' + x1 + ',' + y1 + ' H' + mx + ' V' + y2 + ' H' + x2;
      } else {
        var dx = Math.max(40, Math.abs(y2 - y1) * 0.4);
        d = 'M' + x1 + ',' + y1 + ' C' + (x1 + dx) + ',' + y1 + ' ' + (x2 - dx) + ',' + y2 +
            ' ' + x2 + ',' + y2;
      }
      var p = document.createElementNS('http://www.w3.org/2000/svg', 'path');
      p.setAttribute('d', d);
      p.setAttribute('class', 'g-edge' + (e.queue ? ' q' : ''));
      p.setAttribute('marker-end', 'url(#g-arrow)');
      p.setAttribute('data-from', e.from);
      p.setAttribute('data-to', e.to);
      var t = document.createElementNS('http://www.w3.org/2000/svg', 'title');
      t.textContent = e.from + ' → ' + e.to + (e.topic ? ' [' + e.topic + ']' : '');
      p.appendChild(t);
      frag.appendChild(p);
    });
    svg.appendChild(frag);
    highlight();
  }

  /// 与 sel 直接相连的节点集合（上下游），用于同时淡化节点与边
  function relatedIds() {
    var set = {};
    var i = 0;

    if (!sel || !topo) { return set; }
    set[sel] = true;
    for (i = 0; i < topo.edges.length; ++i) {
      if (topo.edges[i].from === sel) { set[topo.edges[i].to] = true; }
      if (topo.edges[i].to === sel) { set[topo.edges[i].from] = true; }
    }
    return set;
  }

  function highlight() {
    var paths = svg.querySelectorAll('.g-edge');
    var tips = svg.querySelectorAll('.g-arrow-tip');
    var rel = relatedIds();
    var i = 0;
    var on = false;

    for (i = 0; i < paths.length; ++i) {
      on = !sel || paths[i].getAttribute('data-from') === sel ||
           paths[i].getAttribute('data-to') === sel;
      paths[i].classList.toggle('hl', !!sel && on);
      paths[i].style.opacity = sel ? (on ? 1 : 0.12) : 1;
    }
    for (i = 0; i < tips.length; ++i) {
      tips[i].setAttribute('fill', sel ? '#4fc3f7' : '#39414f');
    }
    // 节点也要淡化：只淡化边时，无关节点的边框依然抢眼
    Object.keys(nodeEls).forEach(function (id) {
      var dim = false;
      if (sel) {
        dim = !rel[id];
      } else if (kw) {
        dim = nodeEls[id].getAttribute('data-label').toLowerCase().indexOf(kw) < 0 &&
              id.toLowerCase().indexOf(kw) < 0;
      }
      nodeEls[id].classList.toggle('dim', dim);
      nodeEls[id].classList.toggle('hit', !!kw && !dim && !sel);
    });
  }

  /* ---------- 详情面板：标签 + 只读输入框 ---------- */
  function isStateValue(v) {
    return v && typeof v === 'object' && !Array.isArray(v) &&
           ('value' in v) && ('source' in v);
  }

  function valueCtl(v, regKey) {
    var ctl = null;
    var reg = function (node) {
      if (regKey) { ioFields[regKey] = node; }
      return node;
    };

    if (typeof v === 'boolean') {
      return reg(el('span', 'g-pill' + (v ? '' : ' no'), v ? '是' : '否'));
    }
    if (typeof v === 'number') {
      ctl = reg(el('input', 'g-in'));
      ctl.readOnly = true;
      ctl.value = fmtNum(v);
      return ctl;
    }
    if (typeof v === 'string') {
      // 结构化字符串（JSON/长文本）一律给多行框，避免单行输入框把内容截断
      if (v.length > 40 || v.indexOf('\n') >= 0 || 0 === v.indexOf('{') || 0 === v.indexOf('[')) {
        ctl = reg(el('textarea', 'g-in'));
        ctl.readOnly = true;
        ctl.rows = (v.length > 120) ? 5 : 2;
        ctl.value = v;
      } else {
        ctl = reg(el('input', 'g-in'));
        ctl.readOnly = true;
        ctl.value = v;
      }
      return ctl;
    }
    if (v === null || v === undefined) {
      return el('span', 'g-empty', '（无）');
    }
    ctl = reg(el('textarea', 'g-in'));
    ctl.readOnly = true;
    if (Array.isArray(v)) {
      ctl.rows = Math.min(6, 1 + v.length);
      ctl.value = v.join('\n');
    } else {
      ctl.rows = 3;
      ctl.value = JSON.stringify(v, null, 1);
    }
    return ctl;
  }

  function appendRow(grid, key, v, nowMs, prefix) {
    var lb = el('label');
    var box = el('div', 'g-wrap');
    var ctl = null;
    var regKey = prefix ? (prefix + ':' + key) : '';
    var ageEl = null;

    lb.appendChild(el('span', '', labelOf(key)));
    lb.appendChild(el('i', '', key));
    grid.appendChild(lb);

    if (isStateValue(v)) {
      ctl = valueCtl(v.value, regKey);
      box.appendChild(ctl);
      box.appendChild(el('span', 'g-src', String(v.source || '?')));
      if (typeof v.conf === 'number') {
        box.appendChild(el('span', 'g-age', 'conf ' + fmtNum(v.conf)));
      }
      ageEl = el('span', 'g-age', ageText(nowMs, v.ts_ms));
      box.appendChild(ageEl);
      if (regKey) { ioFields[regKey + ':age'] = ageEl; }
    } else if ('state_block' === key && typeof v === 'string') {
      ctl = el('textarea', 'g-in');
      ctl.readOnly = true;
      ctl.rows = 9;
      ctl.value = v;
      box.appendChild(ctl);
      if (regKey) { ioFields[regKey] = ctl; }
    } else {
      ctl = valueCtl(v, regKey);
      box.appendChild(ctl);
    }
    grid.appendChild(box);
    return;
  }

  function renderSection(title, obj, nowMs, prefix) {
    var sec = el('div');
    var head = el('div', 'gd-sec');
    var keys = Object.keys(obj || {});
    var grid = el('div', 'g-kv');
    var pre = el('pre', 'g-pre', JSON.stringify(obj || {}, null, 2));
    var toggle = el('button', 'mini', '原始 JSON');
    var shown = false;

    head.appendChild(el('span', '', title));
    head.appendChild(el('span', 'gd-badge', keys.length + ' 项'));
    head.appendChild(el('span', 'spacer'));
    head.appendChild(toggle);
    sec.appendChild(head);

    pre.style.display = 'none';
    toggle.onclick = function () {
      shown = !shown;
      grid.style.display = shown ? 'none' : '';
      pre.style.display = shown ? '' : 'none';
      toggle.textContent = shown ? '标签视图' : '原始 JSON';
    };

    if (0 === keys.length) {
      grid.appendChild(el('span', 'g-empty', '（暂无数据）'));
    }
    keys.forEach(function (k) { appendRow(grid, k, obj[k], nowMs, prefix); });
    if (prefix) {
      ioFields[prefix] = keys.join(',');
    }
    sec.appendChild(grid);
    sec.appendChild(pre);
    return sec;
  }

  function previewNode(id) {
    return id === 'src.camera' || id === 'preview' || 0 === id.indexOf('stage:pv');
  }

  /// 把 sel / 关键词命中结果写到 DOM 上；不重建节点，供 select 与 render 共用
  function markSel() {
    Object.keys(nodeEls).forEach(function (k) {
      nodeEls[k].classList.toggle('sel', k === sel);
    });
    if (pane) { pane.classList.toggle('has-sel', !!sel); }
    highlight();
  }

  /// 面板显隐会改变画布可用宽度，需要重新适配缩放
  function relayout() {
    if (!topo) { return; }
    layout();
    renderNodes();
    updateMetrics();
    markSel();
    drawEdges();
  }

  function select(id) {
    var bShown = !!sel;
    var bWillShow = !!id;

    sel = id;
    markSel();
    if (bShown !== bWillShow) { relayout(); }
    openDrawer(id);
    paintTrace();
    list.scrollTop = 0;
    if (nodeEls[id]) { nodeEls[id].scrollIntoView({block:'nearest',inline:'nearest'}); }
  }

  function closeDrawer() {
    if (drawerTimer) { clearInterval(drawerTimer); }
    drawerTimer = null;
    drawer.querySelector('#gd-body').replaceChildren();
    sel = null;
    paintTrace();
    markSel();
    relayout();
  }

  function setKeyword(sText) {
    kw = String(sText || '').trim().toLowerCase();
    highlight();
  }

  function openDrawer(id) {
    var n = null;
    var body = null;

    topo.nodes.forEach(function (x) { if (x.id === id) { n = x; } });
    if (!n) { return; }
    drawer.querySelector('#gd-title').textContent = n.label;
    drawer.querySelector('#gd-sub').textContent =
      n.layer + ' · ' + (LANE_LABEL[n.lane] || n.lane) + ' · ' + n.kind;
    body = drawer.querySelector('#gd-body');
    body.innerHTML = '';
    clearInterval(drawerTimer);
    ioFields = {};
    ['from','to'].forEach(function (direction) {
      var row = el('div','neighbors',direction === 'from' ? '上游' : '下游');
      var ids = new Set(topo.edges.filter(e => e[direction === 'from' ? 'to' : 'from'] === id)
                                  .map(e => e[direction]));
      topo.nodes.filter(x => ids.has(x.id)).forEach(function (x) {
        var link = el('button','mini',x.label);
        link.onclick = () => select(x.id);
        row.appendChild(link);
      });
      if (ids.size) { body.appendChild(row); }
    });
    if (frozen) {
      body.appendChild(el('div','g-status',topo.time + ' · ' + n.note));
      body.appendChild(renderSection('采样指标',n.metrics || {},topo.now_ms,'m'));
      body.appendChild(el('div','kv','输入、输出和预览仅在实时模式提供'));
      return;
    }
    if (previewNode(id)) {
      var img = el('img', 'g-preview');
      img.src = '/stream?t=' + Date.now();
      body.appendChild(img);
    }
    var io = el('div');
    io.id = 'gd-io';
    var warning = el('div','', '详情刷新失败，数据可能已过期');
    warning.style.color = 'var(--warn)';
    warning.hidden = true;
    body.append(warning,io);
    var poll = async function () {
      if (io.pending) { return; }
      io.pending = true;
      try { await refreshIo(id, io); } finally { io.pending = false; }
    };
    poll();
    drawerTimer = setInterval(poll, 900);
  }

  function refreshIo(id, io) {
    return api('/api/graph/node?id=' + encodeURIComponent(id)).then(function (r) {
      var box = drawer.querySelector('#gd-io');
      var nowMs = 0;
      if (box !== io || sel !== id) { return; }
      io.previousElementSibling.hidden = true;
      nowMs = r.now_ms || Date.now();
      // 字段结构没变时就地更新数值：整体重建会打断文本选中、把滚动位置拉回顶部
      if (false === applyValues(box, r.metrics || {}, r['in'], r.out, nowMs)) {
        box.innerHTML = '';
        ioFields = {};
        box.appendChild(renderSection('节点指标', r.metrics || {}, nowMs, 'm'));
        box.appendChild(renderSection('输入', r['in'] || {}, nowMs, 'in'));
        box.appendChild(renderSection('输出', r.out || {}, nowMs, 'out'));
      }
    }).catch(function () {
      if (io.isConnected) { io.previousElementSibling.hidden = false; }
    });
  }

  /// 按字段名比对，结构一致则只改控件的值；返回 false 表示需要重建
  function applyValues(box, jMetrics, jIn, jOut, nowMs) {
    var groups = [['m', jMetrics || {}], ['in', jIn || {}], ['out', jOut || {}]];
    var i = 0;
    var k = 0;

    for (i = 0; i < groups.length; ++i) {
      if (ioFields[groups[i][0]] !== Object.keys(groups[i][1]).join(',')) { return false; }
    }
    for (i = 0; i < groups.length; ++i) {
      var prefix = groups[i][0];
      var obj = groups[i][1];
      var keys = Object.keys(obj);

      for (k = 0; k < keys.length; ++k) {
        var key = keys[k];
        var raw = obj[key];
        var val = isStateValue(raw) ? raw.value : raw;
        var ctl = ioFields[prefix + ':' + key];
        var age = ioFields[prefix + ':' + key + ':age'];

        if (ctl && 'SPAN' === ctl.tagName) {
          // 布尔药丸
          ctl.textContent = (true === val) ? '是' : '否';
          ctl.className = 'g-pill' + (true === val ? '' : ' no');
        } else if (ctl && (ctl.tagName === 'INPUT' || ctl.tagName === 'TEXTAREA')) {
          // 必须与 valueCtl 的初始格式化一致，否则数组会在第一次刷新时变成 JSON 文本
          var sVal = '';

          if (Array.isArray(val)) {
            sVal = val.join('\n');
          } else if ('object' === typeof val && null !== val) {
            sVal = JSON.stringify(val, null, 1);
          } else {
            sVal = String(val);
          }
          if (ctl.value !== sVal) { ctl.value = sVal; }
        }
        if (age && isStateValue(raw)) { age.textContent = ageText(nowMs, raw.ts_ms); }
      }
    }
    return true;
  }

  /* ---------- 装配 ---------- */
  /// 画布上方的「总览 + 图例 + 搜索」条
  function buildTools() {
    var mk = function (key, label, unit) {
      var it = el('div', 'gt-item');
      var b = el('b', '', '-');

      it.appendChild(el('span', '', label));
      it.appendChild(b);
      if (unit) { it.appendChild(el('span', '', unit)); }
      tools.appendChild(it);
      sumEls[key] = b;
    };
    var addLg = function (cls, txt) {
      var it = el('div', 'gt-item');

      it.appendChild(el('span', cls));
      it.appendChild(el('span', '', txt));
      tools.appendChild(it);
    };

    mk('fps_capture', '采集', 'fps');
    mk('e2e_ms', '端到端', 'ms');
    mk('inflight', '在途', '');
    mk('queue_depth', '队列', '');
    mk('alerts', '告警', '');
    tools.appendChild(el('div', 'gt-sep'));

    addLg('g-lg ok', '正常');
    addLg('g-lg warn', '注意');
    addLg('g-lg error', '错误');
    addLg('g-lg dash', '队列节点');
    addLg('g-line', '同线程');
    addLg('g-line dash', '经队列');

    tools.appendChild(el('span', 'spacer'));
    var sb = el('input', '');
    sb.id = 'graph-search';
    sb.type = 'search';
    sb.placeholder = '搜节点…';
    sb.oninput = function () { setKeyword(sb.value); };
    sb.onkeydown = function (ev) {
      var k = String(sb.value || '').trim().toLowerCase();
      var hit = null;

      if (!topo || 'Enter' !== ev.key || !k) { return; }
      topo.nodes.forEach(function (n) {
        if (hit) { return; }
        if (n.label.toLowerCase().indexOf(k) >= 0 || n.id.toLowerCase().indexOf(k) >= 0) {
          hit = n.id;
        }
      });
      if (hit) { select(hit); }
    };
    tools.appendChild(sb);
  }

  function refreshSummary(sum) {
    var alerts = 0;

    if (!sum) { return; }
    alerts = (sum.warn_nodes || 0) + (sum.error_nodes || 0);
    if (sumEls.fps_capture) { sumEls.fps_capture.textContent = fmtNum(sum.fps_capture); }
    if (sumEls.e2e_ms) { sumEls.e2e_ms.textContent = fmtNum(sum.e2e_ms); }
    if (sumEls.inflight) { sumEls.inflight.textContent = fmtNum(sum.inflight); }
    if (sumEls.queue_depth) { sumEls.queue_depth.textContent = fmtNum(sum.queue_depth); }
    if (sumEls.alerts) {
      sumEls.alerts.textContent = String(alerts);
      sumEls.alerts.style.color = 0 === alerts ? 'var(--ok)'
                                     : ((0 < (sum.error_nodes || 0)) ? 'var(--err)' : 'var(--warn)');
    }
  }

  function buildDom() {
    var nav = document.querySelector('nav');
    var tab = el('div', 'tab', '实时监控');

    tab.setAttribute('data-tab', 'graph');
    tab.onclick = function () {
      window.switchTab('graph');
      if (topo) { relayout(); }
    };
    // 架构图就是主监控页：插到 nav 最前并默认选中
    if (nav) { nav.insertBefore(tab, nav.firstChild); }

    pane = el('main');
    pane.id = 'pane-graph';

    var card = el('section', 'card');
    card.id = 'graph-canvas';
    var ch2 = el('h2', '', '节点拓扑');
    var btnOut = el('button', 'mini', '−');
    var btnIn = el('button', 'mini', '+');
    var btnOne = el('button', 'mini', '适应宽度');

    btnOut.onclick = function () { setZoom(zoom * 0.85); };
    btnIn.onclick = function () { setZoom(zoom / 0.85); };
    btnOne.onclick = function () { setZoom(1); };
    ch2.appendChild(el('span', 'spacer'));
    ch2.append(connection, pause);
    ch2.appendChild(btnOut);
    ch2.appendChild(btnIn);
    ch2.appendChild(btnOne);
    card.appendChild(ch2);

    // 总览 + 图例 + 搜索：一行放完，避免逐个点开节点找数字
    tools = el('div');
    tools.id = 'graph-tools';
    card.appendChild(tools);
    buildTools();

    scroller = el('div');
    scroller.id = 'graph-scroll';
    inner = el('div');
    inner.id = 'graph-inner';
    backBox = el('div');
    backBox.style.position = 'absolute';
    backBox.style.left = '0';
    backBox.style.top = '0';
    backBox.style.right = '0';
    backBox.style.bottom = '0';
    backBox.style.zIndex = '0';
    inner.appendChild(backBox);
    svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
    svg.id = 'graph-edges';
    svg.style.zIndex = '1';
    inner.appendChild(svg);
    nodesBox = el('div');
    nodesBox.style.position = 'absolute';
    nodesBox.style.left = '0';
    nodesBox.style.top = '0';
    nodesBox.style.zIndex = '2';
    inner.appendChild(nodesBox);
    sizer = el('div');
    sizer.style.position = 'relative';
    sizer.style.margin = '8px';
    sizer.appendChild(inner);
    scroller.appendChild(sizer);
    card.appendChild(scroller);
    const models=el('details'), modelTitle=el('summary','trace-head','唤醒与调度'), counts=el('div','trace-head');
    models.id='model-live';
    models.style.cssText='flex:none;background:#141b25;cursor:pointer';
    counts.style.cssText='flex-wrap:wrap;max-height:90px;overflow:auto';
    const speech=el('div'), replay=el('audio'), play=el('button','','回放最近录音');
    speech.style.cssText='white-space:pre-wrap;overflow:auto;max-height:115px;padding:6px 12px;color:#b9dbff;line-height:1.6;cursor:auto';
    play.hidden=true;
    replay.controls=true;
    replay.hidden=true;
    play.onclick=()=>{replay.hidden=false;replay.src='/api/runtime/sample.wav?t='+Date.now();replay.play().catch(()=>{});};
    const compare=el('button','','对比本机模型'), results=el('pre');
    compare.hidden=true;
    results.style.cssText='max-height:80px;overflow:auto;white-space:pre-wrap';
    compare.onclick=async()=>{
      compare.disabled=true;
      results.textContent='正在重跑最近一段录音…';
      try {
        const response=await fetch('/api/runtime/compare',{method:'POST'});
        if(!response.ok) throw Error(response.status);
        results.textContent=(await response.json()).map(r=>r.model+' · '+r.ms+' ms  '+r.text).join('\n');
      } catch(e) { results.textContent='复核失败 '+e.message; }
      finally { compare.disabled=false; }
    };
    models.append(modelTitle,counts,speech,play,compare,replay,results);
    card.append(models);
    let sample=null, polling=false;
    async function pollModels() {
      if(polling || document.hidden || !pane.classList.contains('active')) return;
      polling=true;
      try {
        const data=await api('/api/runtime/models');
        if(!data.calls) return;
        compare.hidden=play.hidden=!data.has_sample;
        const a=data.speech,v=a?.voice_event;
        speech.textContent=v?[
          v.event+' · '+(v.keyword||'未命中')+' · '+Math.round(a.samples/16)+' ms'+(a.last_token_ms>=0?' · 末音起点 '+a.last_token_ms+' ms':''),
          a.backend+' '+(v.lang||'—')+' · '+a.latency_ms+' ms  '+(v.transcript??'—'),
          a.alternate_ms>=0?'第二模型复核 · '+a.alternate_ms+' ms  '+(v.alternate||'空结果'):'未调用复核'
        ].join('\n'):'等待语音输入';
        const now=performance.now();
        const mode=data.audio_ready===false?"麦克风未运行":data.strict?(data.kws_ready?'严格唤醒':'唤醒未就绪'):'评分唤醒';
        modelTitle.textContent=(models.open?'▾ ':'▸ ')+'模型调度 · '+data.phase+' · '+mode+
          ' · 会话 '+Math.ceil(data.remaining_ms/1000)+'s · 命中 '+data.hits+
          ' · 回声处理 '+data.echo_blocks+' 块 · 声纹拒绝 '+data.speaker_rejected+
          (data.adaptive?' · 按需视觉':' · 常规视觉');
        counts.replaceChildren();
        for(const [key,value] of Object.entries(data.calls)){
          const speed=sample?Math.max(0,(value-sample.calls[key])*1000/(now-sample.time)):0;
          const label=el('span','',key+' '+value+' / '+speed.toFixed(1)+' Hz');
          const meta=data.details?.[key];
          if(meta) {
            label.title=meta.reason+(meta.last_us>=0?' · 最近 '+(meta.last_us/1000).toFixed(2)+' ms':'');
            label.textContent=(meta.active?'● ':'')+label.textContent;
          }
          label.style.color=speed||meta?.active?'#69ddbf':'#a4b4c8';
          counts.append(label);
        }
        sample={time:now,calls:data.calls};
      }catch(e){modelTitle.textContent='模型调度 · 暂无法读取';counts.replaceChildren();sample=null;}
      finally{polling=false;}
    }
    setTimeout(pollModels,0);
    setInterval(pollModels,1000);
    buildExecution(card);
    buildTrace(card);
    pane.appendChild(card);

    var split = el('div', 'split v');
    split.id = 'graph-split';
    pane.appendChild(split);

    drawer = el('aside', 'card');
    drawer.id = 'graph-drawer';
    var h2 = el('h2');
    var ttl = el('span', 'gd-badge');
    var sub = el('span', 'kv');

    h2.appendChild(el('span', '', '节点详情'));
    ttl.id = 'gd-title';
    ttl.textContent = '未选中';
    h2.appendChild(ttl);
    sub.id = 'gd-sub';
    h2.appendChild(sub);
    h2.appendChild(el('span', 'spacer'));
    var btnClose = el('button', 'mini', '×');
    btnClose.title = '关闭详情';
    btnClose.onclick = closeDrawer;
    h2.appendChild(btnClose);
    drawer.appendChild(h2);
    var body = el('div');
    body.id = 'gd-body';
    body.appendChild(el('div', 'g-hint',
      '点击左侧任一节点卡片查看输入/输出。' +
      '画布可按住拖动平移、Ctrl+滚轮缩放；右侧分隔条可拖拽调整面板宽度。'));
    drawer.appendChild(body);
    pane.appendChild(drawer);
    // 插到 pane-monitor 之前，保证页签顺序与 DOM 顺序一致
    var firstPane = document.querySelector('main#pane-monitor') ||
                    document.querySelector('main#pane-logs');
    if (firstPane && firstPane.parentNode) {
      firstPane.parentNode.insertBefore(pane, firstPane);
    } else {
      document.body.appendChild(pane);
    }

    // 默认停在实时监控（本页）；主页面 HTML 里已把 monitor 页的 active 去掉
    pane.classList.add('active');
    tab.classList.add('active');

    bindPan();
    if ('function' === typeof window.bindSplitterIn) {
      window.bindSplitterIn('pane-graph', 'graph-split', 'x', '--gdw', 'graph-canvas', -1,
                            240, 280);
    }
    // 本页是后注入的，主脚本初始化时它还不在，所以这里补一次已保存尺寸的回填
    if ('function' === typeof window.nawaApplyLayout) {
      window.nawaApplyLayout();
    }
  }

  function render() {
    layout();
    renderNodes();
    updateMetrics();
    markSel();
    drawEdges();
    if (sel) { openDrawer(sel); }
  }

  // 保存全图快照。冻结视图单独持有引用，后台采样不移动回看游标。
  var samples = [], frozen = null, loading = false;
  var connection = el('span','kv','连接中'), pause = el('button','mini','暂停查看');
  var list = el('div','trace-list'), slider = el('input'), stamp = el('span');
  var onlyAlerts = el('input'), compact = el('button','mini','收起');

  function annotate(n, old, now) {
    var m = n.metrics || {}, prev = old && old.metrics || {};
    var changes = [], faults = [];
    function delta(key, label, out) {
      var diff = m[key] - prev[key];
      if (diff > 0) { out.push(label + ' +' + diff); }
      if (diff < 0) { changes.push(label + '计数重置'); }
    }
    delta('errors','错误',faults);
    delta('failures','失败',faults);
    delta('rejected','拒绝',faults);
    // 各队列共享中枢的累计丢弃数，只在中枢记录。
    if (n.id === 'orch.pump') { delta('dropped','丢弃',faults); }
    delta('runs','执行',changes);
    delta('completed','完成',changes);
    delta('executed','执行',changes);
    delta('encoded','编码',changes);
    delta('turns','回合',changes);
    delta('dispatched','派发',changes);
    var changed = changes.length || m.busy || m.tts_active || m.speaking ||
      m.fps_capture > 0 || m.fps_submit > 0 ||
      ['decision','utt_seq','queued','valid_fields','busy','speaking','tts_active','state']
        .some(k => old && m[k] !== prev[k]);
    if (m.cap > 0) { changes.push('占用 ' + Math.round(100*m.queued/m.cap) + '%'); }
    if (m.queued > 0 && m.queued > prev.queued) { changes.push('积压 +' + (m.queued-prev.queued)); }
    if (m.state) { changes.push(m.state); }
    if (m.busy) { changes.push('忙碌'); }
    if (m.tts_active || m.speaking) { changes.push(m.tts_active ? '播报中' : '说话中'); }
    if (m.runs !== undefined) {
      if (m.runs && m.runs === prev.runs) {
        n.flat = (old.flat || 0) + 1;
        changes.push('连续 ' + n.flat + ' 次采样无新增');
      }
      changes.push(m.runs ? (ageText(now,m.last_ts_ms) || '上次') + ' · ' + m.ms_last + ' ms' : '尚未执行');
    }
    var error = n.health === 'error', warn = n.health === 'warn';
    var badges = [];
    if (!faults.length) {
      if (m.errors) { badges.push('累计错误 ' + m.errors); }
      if (m.rejected) { badges.push('累计拒绝 ' + m.rejected); }
      if (n.id === 'orch.pump' && m.dropped) { badges.push('累计丢弃 ' + m.dropped); }
    }
    n.alert = error || warn || faults.length > 0;
    n.color = faults.length || (error && !m.errors) ? 'var(--err)' :
      n.alert ? 'var(--warn)' : changed ? 'var(--acc)' : '';
    n.note = faults.concat(badges,changes).join(' · ') || (n.alert ? '告警' : '—');
  }

  function buildExecution(card) {
    const box = el('section'), head = el('header'), state = el('b'), goal = el('span','goal');
    const stats = el('span'), toggle = el('button','mini','展开'), body = el('div');
    const rail = el('div','rail'), detail = el('div','inspect'), follow = el('button','mini','跟随最新');
    box.id = 'exec-live';
    state.setAttribute('role','status');
    head.append(el('strong','','任务执行'),state,goal,stats,follow,toggle);
    body.append(rail,detail);
    box.append(head,body);
    card.append(box);
    let busy=false, previous='', taskId='', selected=-1, userClosed=false;
    const labels = {reported:'已提交答复',incomplete:'未完成',running:'未结案',cancelled:'已取消'};
    const effects = {unknown:'结果未知',dispatched:'已派发',value_verified:'已回读',part_verified:'文件已回读',rejected:'已拒绝'};
    function expand(open) {
      body.hidden=!open;
      toggle.textContent=open?'收起':'展开';
      toggle.setAttribute('aria-expanded',String(open));
      if(open && selected<0) rail.scrollLeft=rail.scrollWidth;
    }
    expand(false);
    follow.hidden=true;
    toggle.onclick=()=>{userClosed=!body.hidden;expand(!userClosed);};
    follow.onclick=()=>{selected=-1;pick();};
    function pick() {
      follow.hidden=selected<0;
      const index=selected<0?rail.children.length-1:selected;
      Array.from(rail.children).forEach((btn,i)=>btn.setAttribute('aria-pressed',String(i===index)));
      detail.textContent=rail.children[index]?.title || '';
      if(selected<0) rail.scrollLeft=rail.scrollWidth;
    }
    function clear(message) {
      state.textContent=message;
      state.className='bad';
      previous=taskId=stats.textContent=goal.textContent=goal.title=detail.textContent='';
      rail.replaceChildren();
      toggle.hidden=follow.hidden=true;
      expand(false);
    }
    function paint(data) {
      const t=data.current;
      if(!data.ok || !t) {
        clear(data.ok?'暂无任务':data.error==='workspace_disabled'?'执行模块未启用':'任务记录不可用');
        return;
      }
      const active=t.state==='running' && data.active_id===t.id;
      const pending=t.pending, steps=t.steps||[], last=steps[steps.length-1];
      const signature=JSON.stringify([t,active,data.max_steps]);
      if(signature===previous) return;
      previous=signature;
      if(taskId!==t.id) {
        taskId=t.id;selected=-1;userClosed=false;
        expand(active || t.state==='incomplete' || !!pending);
      }
      toggle.hidden=false;
      goal.textContent=t.goal;
      goal.title=t.goal+' · '+t.id+' · '+new Date(t.created_at*1000).toLocaleString();
      state.textContent=active?(pending?'工具执行中':'等待模型决策'):pending?'待核对':labels[t.state]||t.state;
      state.className=active?'live':t.state==='reported'?'good':'bad';
      const failed=steps.filter(s=>!s.ok).length;
      const ms=steps.reduce((sum,s)=>sum+(s.elapsed_ms||0),0);
      stats.textContent=steps.length+(active?'/'+data.max_steps:'')+' 步 · 工具 '+ms+' ms'+
        (failed?' · '+failed+' 次异常':'')+(last?.finish_reason==='length'?' · 输出截断':'');
      const oldScroll=rail.scrollLeft;
      rail.replaceChildren();
      const rows=steps.slice();
      if(pending && !(pending.effect==='unknown' && last?.effect==='unknown')) {
        rows.push({tool:pending.tool,waiting:true});
      }
      rows.forEach((s,i)=>{
        const status=s.waiting?(active?'执行中':'待核对'):effects[s.effect]||(s.ok?'已返回':'失败');
        const btn=el('button',s.waiting&&active?'live':s.ok?'good':'bad',(i+1)+'  '+s.tool);
        btn.append(el('small','',status+(s.elapsed_ms!=null?' · '+s.elapsed_ms+' ms':'')));
        const fields=[s.tool,status,s.decision,s.args?JSON.stringify(s.args):null,s.result?JSON.stringify(s.result):null,s.outcome,s.op,s.window!=null?'窗口 '+s.window:'',s.id!=null?'控件 '+s.id:'',
          s.offset!=null?'偏移 '+s.offset:'',s.requested_name,s.error,s.snapshot?'快照 '+s.snapshot.slice(0,10):'',
          s.part_sha256?'文件摘要 '+s.part_sha256.slice(0,12):'',s.task_warnings?.join(' / '),s.finish_reason];
        btn.title=fields.filter(Boolean).join('  ·  ');
        btn.onclick=()=>{selected=i;pick();};
        rail.append(btn);
      });
      if(selected>=rows.length) selected=-1;
      rail.scrollLeft=oldScroll;
      pick();
      if(!userClosed && active && body.hidden) expand(true);
    }
    async function pollExecution() {
      if(busy || document.hidden || !card.parentElement?.classList.contains('active')) return;
      busy=true;
      try { paint(await api('/api/workspace/tasks?live=1')); }
      catch(e){ clear(e.message==='403'?'仅限本机查看':'执行监控连接中断'); }
      finally{busy=false;}
    }
    setTimeout(pollExecution,0);
    setInterval(pollExecution,1000);
  }

  function buildTrace(card) {
    var panel = el('div'), head = el('div','trace-head');
    panel.id = 'trace';
    slider.type = 'range';
    slider.min = 0;
    slider.disabled = pause.disabled = true;
    slider.oninput = () => inspectSample(Number(slider.value));
    pause.onclick = function () {
      if (!frozen) { inspectSample(samples.length-1); return; }
      frozen = null;
      showSample(samples[samples.length-1],true);
    };
    onlyAlerts.type = 'checkbox';
    onlyAlerts.onchange = paintTrace;
    var label = el('label');
    label.append(onlyAlerts,' 当前告警');
    compact.onclick = function () {
      list.hidden = !list.hidden;
      compact.textContent = list.hidden ? '展开' : '收起';
      paintTrace();
    };
    head.append(el('strong','','节点轨迹'),stamp,slider,label,compact);
    [['活动 / 变化','acc'],['告警 / 累计','warn'],['异常 / 新增失败','err']].forEach(function (item) {
      var key = el('span','','■ ' + item[0]);
      key.style.color = 'var(--' + item[1] + ')';
      head.insertBefore(key,stamp);
    });
    panel.append(head,list);
    card.appendChild(panel);
  }

  function inspectSample(index) {
    if (!frozen) { frozen = samples.slice(); }
    showSample(frozen[index],true);
  }

  function paintTrace() {
    if (!topo) { return; }
    var frames = frozen || samples;
    var idx = frames.indexOf(topo);
    slider.max = frames.length-1;
    slider.value = idx;
    slider.disabled = frames.length < 2;
    pause.disabled = false;
    pause.textContent = frozen ? '返回实时' : '暂停查看';
    stamp.textContent = (frozen ? '回看 ' : '采样 ') + topo.time + ' · ' + (idx+1) + '/' + frames.length;
    if (list.hidden) { return; }
    var frag = document.createDocumentFragment();
    var rows = topo.nodes.filter(n => !onlyAlerts.checked || n.alert);
    rows.sort((a,b) => Number(b.id === sel)-Number(a.id === sel));
    rows.forEach(function (n) {
      var row = el('div','trace-row' + (sel === n.id ? ' active' : ''));
      var name = el('button','',n.label);
      name.title = n.id + ' · 定位节点';
      name.onclick = () => select(n.id);
      var bars = el('div','trace-bars');
      for (var i=frames.length; i<60; ++i) { bars.appendChild(el('i')).style.opacity = '.2'; }
      frames.forEach(function (frame,j) {
        var x = frame.byId.get(n.id), bar = el('i',frozen && j === idx ? 'current' : '');
        if (x) {
          bar.style.background = x.color;
          bar.title = frame.time + ' · ' + x.label + '\n' + subText(x) + '\n' + x.note + '\n点击回看';
          bar.onclick = function () { inspectSample(j); select(n.id); };
        }
        bars.appendChild(bar);
      });
      var info = el('span','',n.note === '—' ? subText(n) : n.note);
      info.title = info.textContent;
      info.style.color = n.color;
      row.append(name,bars,info);
      frag.appendChild(row);
    });
    if (!rows.length) { frag.appendChild(el('div','trace-head','当前采样无匹配节点')); }
    list.replaceChildren(frag);
  }

  function showSample(g,force) {
    var changed = force || !topo || topo.structure !== g.structure;
    topo = g;
    if (sel && !g.byId.has(sel)) { closeDrawer(); }
    refreshSummary(g.summary);
    if (changed) { render(); } else { updateMetrics(); }
    paintTrace();
  }

  async function load(force) {
    if (loading) { return; }
    loading = true;
    try {
      var g = await api('/api/graph');
      var last = samples[samples.length-1];
      if (last && g.summary.uptime_s < last.summary.uptime_s) {
        samples = [];
        last = null;
      }
      g.time = new Date().toTimeString().slice(0,8);
      g.structure = JSON.stringify([g.layers,g.lanes,g.edges,g.nodes.map(n => [n.id,n.layer,n.lane,n.kind,n.label])]);
      g.byId = new Map();
      g.nodes.forEach(function (n) {
        annotate(n,last && last.byId.get(n.id),g.now_ms);
        g.byId.set(n.id,n);
      });
      samples.push(g);
      if (samples.length > 60) { samples.shift(); }
      connection.textContent = '● 已采集 ' + g.time;
      connection.style.color = 'var(--ok)';
      if (!frozen) { showSample(g,force); }
    } catch (err) {
      connection.textContent = '采样失败 · 等待重试';
      connection.style.color = 'var(--err)';
      console.warn(err);
    } finally { loading = false; }
  }

  function init() {
    buildDom();
    new ResizeObserver(function () {
      if (topo && scroller.clientWidth) { layout(); drawEdges(); }
    }).observe(scroller);
    load(true);
    setInterval(function () { load(false); }, 1000);
  }

  if ('loading' === document.readyState) {
    document.addEventListener('DOMContentLoaded', init);
  } else {
    init();
  }
})();
</script>
)GRAPHHTML";

}  // namespace

/**
 * @fn getGraphScript
 * @brief 获取架构图前端脚本
 * @return HTML 片段字符串
 */
const char* getGraphScript() { return kGraphScript; }

}  // namespace nawa
// [AI-END]
