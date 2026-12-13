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
</style>
<script>
(function () {
  'use strict';

  var LANE_LABEL = { main: '主线程', pool: '线程池', queues: '消息队列', orch: '中枢泵',
                     dialog: '对话线程', audio: '音频线程', mjpeg: '预览编码',
                     report: '上报线程' };
  var CARD_W = 150, CARD_H = 58, GAP_X = 62, LANE_W = 26, PAD = 10;
  var LANE_GAP = 22, CELL_GAP = 8, HEAD_H = 20;
  var K_FIT_MIN = 0.4, K_FIT_MAX = 1;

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
    return fetch(url).then(function (r) { return r.json(); });
  }
  function labelOf(key) {
    if (FIELD_LABEL[key]) { return FIELD_LABEL[key]; }
    if (KEY_LABEL[key]) { return KEY_LABEL[key]; }
    return key;
  }
  function fmtNum(v) {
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
  function nodeH(n) { return (n.kind === 'queue') ? 34 : CARD_H; }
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
          var w = (n.kind === 'queue') ? 96 : CARD_W;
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
      if (fill) {
        var q = (n.metrics && n.metrics.queued) || 0;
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
        dim = nodeEls[id].getAttribute('data-label').indexOf(kw) < 0 &&
              id.indexOf(kw) < 0;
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
  }

  function closeDrawer() {
    if (drawerTimer) { clearInterval(drawerTimer); }
    drawerTimer = null;
    sel = null;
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
    if (previewNode(id)) {
      var img = el('img', 'g-preview');
      img.src = '/stream?t=' + Date.now();
      body.appendChild(img);
    }
    // 指标区块也交给 refreshIo 统一渲染：这里先清空登记表，
    // 否则它会渲染两次（一次在此、一次在刷新里重建）
    ioFields = {};
    var io = el('div');
    io.id = 'gd-io';
    body.appendChild(io);
    if (drawerTimer) { clearInterval(drawerTimer); }

    refreshIo(id);
    drawerTimer = setInterval(function () { refreshIo(id); }, 900);
  }

  function refreshIo(id) {
    api('/api/graph/node?id=' + encodeURIComponent(id)).then(function (r) {
      var box = drawer.querySelector('#gd-io');
      var nowMs = 0;
      if (!box || sel !== id) { return; }
      nowMs = r.now_ms || Date.now();
      // 字段结构没变时就地更新数值：整体重建会打断文本选中、把滚动位置拉回顶部
      if (false === applyValues(box, r.metrics || {}, r['in'], r.out, nowMs)) {
        box.innerHTML = '';
        ioFields = {};
        box.appendChild(renderSection('节点指标', r.metrics || {}, nowMs, 'm'));
        box.appendChild(renderSection('输入', r['in'] || {}, nowMs, 'in'));
        box.appendChild(renderSection('输出', r.out || {}, nowMs, 'out'));
      }
    }).catch(function () { /* 忽略瞬时失败 */ });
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

      if ('Enter' !== ev.key || !k) { return; }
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
      if (topo) { render(); }
    };
    // 架构图就是主监控页：插到 nav 最前并默认选中
    if (nav) { nav.insertBefore(tab, nav.firstChild); }

    pane = el('main');
    pane.id = 'pane-graph';

    var card = el('section', 'card');
    card.id = 'graph-canvas';
    var ch2 = el('h2', '', '运行框架（列 = 层，行 = 线程；虚线 = 队列）');
    var btnOut = el('button', 'mini', '−');
    var btnIn = el('button', 'mini', '+');
    var btnOne = el('button', 'mini', '1:1');

    btnOut.onclick = function () { setZoom(zoom * 0.85); };
    btnIn.onclick = function () { setZoom(zoom / 0.85); };
    btnOne.onclick = function () { setZoom(1); };
    ch2.appendChild(el('span', 'spacer'));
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
    markSel();
    drawEdges();
    if (sel) { openDrawer(sel); }
  }

  function load(force) {
    api('/api/graph').then(function (g) {
      var changed = force || !topo ||
        JSON.stringify(g.edges) !== JSON.stringify(topo.edges) ||
        g.nodes.length !== topo.nodes.length;
      topo = g;
      refreshSummary(g.summary);
      if (changed) { render(); } else { updateMetrics(); }
    }).catch(function () { /* 忽略瞬时失败 */ });
  }

  function onResize() {
    if (topo) { render(); }
  }

  function init() {
    buildDom();
    load(true);
    setInterval(function () { load(false); }, 1000);
    window.addEventListener('resize', onResize);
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
