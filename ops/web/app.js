/* 常驻描述符曲线前端。
 *
 * 单序列折线（随时间变化）：2px 线、发丝网格、端点直接标注、十字准线 + tooltip。
 * 数据来自 GET /api/fd_series?hours=N。所有文本用 textContent，不拼 innerHTML。
 */
(function () {
  "use strict";

  const NS = "http://www.w3.org/2000/svg";
  const MARGIN = { top: 18, right: 64, bottom: 34, left: 48 };
  const state = { hours: 48, points: [], capacity: null, loading: false };

  const svg = document.getElementById("plot");
  const wrap = svg.parentElement;
  const tooltip = document.getElementById("tooltip");
  const empty = document.getElementById("empty");
  const card = document.getElementById("chart-card");

  function el(name, attrs) {
    const node = document.createElementNS(NS, name);
    if (attrs) for (const k in attrs) node.setAttribute(k, String(attrs[k]));
    return node;
  }

  function fmtHour(iso) {
    // 'YYYY-MM-DDTHH:00Z' -> 本地时区的 'MM-DD HH:00'
    const d = new Date(iso);
    if (isNaN(d.getTime())) return iso;
    const p = (n) => String(n).padStart(2, "0");
    return `${p(d.getMonth() + 1)}-${p(d.getDate())} ${p(d.getHours())}:00`;
  }

  function niceCeil(v) {
    if (v <= 0) return 10;
    const mag = Math.pow(10, Math.floor(Math.log10(v)));
    for (const m of [1, 2, 2.5, 5, 10]) if (m * mag >= v) return m * mag;
    return 10 * mag;
  }

  function render() {
    while (svg.firstChild) svg.removeChild(svg.firstChild);
    const pts = state.points;
    if (pts.length === 0) {
      empty.hidden = false;
      document.getElementById("legend-row").hidden = true;
      return;
    }
    empty.hidden = true;
    document.getElementById("legend-row").hidden = false;

    const W = svg.clientWidth || 720;
    const H = svg.clientHeight || 320;
    svg.setAttribute("viewBox", `0 0 ${W} ${H}`);
    const iw = W - MARGIN.left - MARGIN.right;
    const ih = H - MARGIN.top - MARGIN.bottom;

    const vals = pts.map((p) => p.live_fds);
    const peak = Math.max(...vals, 1);
    const top = Math.max(niceCeil(peak), 10);
    const yMax = Math.max(top, state.capacity || 0, peak);

    const x = (i) => MARGIN.left + (pts.length === 1 ? iw / 2 : (i / (pts.length - 1)) * iw);
    const y = (v) => MARGIN.top + ih - (Math.max(0, v) / yMax) * ih;

    // 网格 + y 轴刻度（发丝、实线、低对比）
    const ticks = 4;
    for (let t = 0; t <= ticks; t++) {
      const v = (yMax / ticks) * t;
      const gy = y(v);
      svg.appendChild(el("line", {
        x1: MARGIN.left, x2: W - MARGIN.right, y1: gy, y2: gy,
        stroke: "var(--grid)", "stroke-width": 1,
      }));
      const label = el("text", {
        x: MARGIN.left - 8, y: gy + 4, "text-anchor": "end",
        fill: "var(--text-muted)", "font-size": 12,
      });
      label.textContent = String(Math.round(v));
      svg.appendChild(label);
    }

    // x 轴刻度：最多 6 个，均匀取样
    const xCount = Math.min(pts.length, 6);
    for (let t = 0; t < xCount; t++) {
      const i = xCount === 1 ? 0 : Math.round((t / (xCount - 1)) * (pts.length - 1));
      const tx = el("text", {
        x: x(i), y: H - 10, "text-anchor": "middle",
        fill: "var(--text-muted)", "font-size": 12,
      });
      tx.textContent = fmtHour(pts[i].ts_hour);
      svg.appendChild(tx);
    }

    // 硬上限参考线：阈值语义，虚线区别于网格
    if (state.capacity && yMax === state.capacity) {
      const cy = y(state.capacity);
      svg.appendChild(el("line", {
        x1: MARGIN.left, x2: W - MARGIN.right, y1: cy, y2: cy,
        stroke: "var(--text-muted)", "stroke-width": 1, "stroke-dasharray": "4 4",
        opacity: 0.7,
      }));
    }

    // 折线：2px；单序列用面积淡洗
    let d = "";
    pts.forEach((p, i) => { d += `${i === 0 ? "M" : "L"}${x(i)},${y(p.live_fds)} `; });
    if (pts.length > 1) {
      const area = `M${x(0)},${MARGIN.top + ih} ${d}L${x(pts.length - 1)},${MARGIN.top + ih} Z`;
      svg.appendChild(el("path", { d: area, fill: "var(--series-1-wash)", stroke: "none" }));
    }
    svg.appendChild(el("path", {
      d: d.trim(), fill: "none", stroke: "var(--series-1)",
      "stroke-width": 2, "stroke-linejoin": "round", "stroke-linecap": "round",
    }));

    // 端点：>=8px 圆点 + 2px 表面色环，旁边直接标注当前值
    const last = pts[pts.length - 1];
    const lx = x(pts.length - 1), ly = y(last.live_fds);
    svg.appendChild(el("circle", {
      cx: lx, cy: ly, r: 4.5, fill: "var(--series-1)",
      stroke: "var(--surface-1)", "stroke-width": 2,
    }));
    const endLabel = el("text", {
      x: lx + 10, y: ly + 4, "text-anchor": "start",
      fill: "var(--text-primary)", "font-size": 13, "font-weight": 600,
    });
    endLabel.textContent = String(last.live_fds);
    svg.appendChild(endLabel);

    // 十字准线与整点吸附层
    const cross = el("line", {
      y1: MARGIN.top, y2: MARGIN.top + ih, stroke: "var(--axis)",
      "stroke-width": 1, opacity: 0, "pointer-events": "none",
    });
    const dot = el("circle", {
      r: 4.5, fill: "var(--series-1)", stroke: "var(--surface-1)",
      "stroke-width": 2, opacity: 0, "pointer-events": "none",
    });
    svg.appendChild(cross);
    svg.appendChild(dot);

    // 命中层：整个绘图区，取最近点
    const hit = el("rect", {
      x: MARGIN.left, y: MARGIN.top, width: iw, height: ih,
      fill: "transparent", "pointer-events": "all",
    });
    svg.appendChild(hit);

    function nearest(evt) {
      const box = svg.getBoundingClientRect();
      const px = evt.clientX - box.left;
      const rel = (px - MARGIN.left) / (iw || 1);
      const i = Math.max(0, Math.min(pts.length - 1, Math.round(rel * (pts.length - 1))));
      return i;
    }

    function show(i) {
      const p = pts[i];
      const px = x(i), py = y(p.live_fds);
      cross.setAttribute("x1", px); cross.setAttribute("x2", px);
      cross.setAttribute("opacity", 1);
      dot.setAttribute("cx", px); dot.setAttribute("cy", py);
      dot.setAttribute("opacity", 1);

      const box = svg.getBoundingClientRect();
      const wrapBox = wrap.getBoundingClientRect();
      tooltip.hidden = false;
      tooltip.textContent = "";
      const time = document.createElement("time");
      time.textContent = fmtHour(p.ts_hour) + "（" + p.ts.slice(0, 16).replace("T", " ") + "）";
      const value = document.createElement("div");
      value.className = "tt-value";
      value.textContent = String(p.live_fds);
      const label = document.createElement("div");
      label.className = "tt-label";
      label.textContent = "存活描述符";
      tooltip.appendChild(time);
      tooltip.appendChild(value);
      tooltip.appendChild(label);

      const scale = box.width / (W || box.width);
      const left = (box.left - wrapBox.left) + px * scale;
      const topY = (box.top - wrapBox.top) + py * scale;
      tooltip.style.left = left + "px";
      tooltip.style.top = topY + "px";
    }

    function hide() {
      cross.setAttribute("opacity", 0);
      dot.setAttribute("opacity", 0);
      tooltip.hidden = true;
    }

    hit.addEventListener("pointermove", (e) => show(nearest(e)));
    hit.addEventListener("pointerleave", hide);
    svg.addEventListener("pointerleave", hide);
    svg.tabIndex = 0;
    svg.addEventListener("focus", () => show(pts.length - 1));
    svg.addEventListener("blur", hide);
    svg.addEventListener("keydown", (e) => {
      if (e.key === "ArrowLeft" || e.key === "ArrowRight") {
        const cur = Number(svg.dataset.idx || pts.length - 1);
        const next = Math.max(0, Math.min(pts.length - 1, cur + (e.key === "ArrowLeft" ? -1 : 1)));
        svg.dataset.idx = String(next);
        show(next);
        e.preventDefault();
      }
    });
  }

  function renderStats() {
    const pts = state.points;
    const liveEl = document.getElementById("stat-live");
    const peakEl = document.getElementById("stat-peak");
    const capEl = document.getElementById("stat-cap");
    const deltaEl = document.getElementById("stat-delta");
    if (!pts.length) {
      liveEl.textContent = "—"; peakEl.textContent = "—";
      capEl.textContent = state.capacity != null ? String(state.capacity) : "—";
      deltaEl.textContent = "";
      return;
    }
    const last = pts[pts.length - 1];
    const first = pts[0];
    liveEl.textContent = String(last.live_fds);
    peakEl.textContent = String(Math.max(...pts.map((p) => p.live_fds)));
    capEl.textContent = state.capacity != null ? String(state.capacity) : "—";
    const diff = last.live_fds - first.live_fds;
    if (pts.length > 1 && diff !== 0) {
      deltaEl.textContent = `${diff > 0 ? "+" : ""}${diff} 相对窗口起点`;
      deltaEl.style.color = diff > 0 ? "var(--text-secondary)" : "var(--good)";
    } else if (pts.length > 1) {
      deltaEl.textContent = "与窗口起点持平";
      deltaEl.style.color = "var(--text-muted)";
    } else {
      deltaEl.textContent = "";
    }
  }

  function renderTable() {
    const tbody = document.querySelector("#data-table tbody");
    tbody.textContent = "";
    for (const p of state.points.slice().reverse()) {
      const tr = document.createElement("tr");
      const cells = [fmtHour(p.ts_hour), String(p.live_fds),
                     p.open_failures != null ? String(p.open_failures) : "—",
                     p.source === "api" ? "在线接口" : p.source === "snapshot" ? "快照" : "本进程"];
      cells.forEach((text, idx) => {
        const td = document.createElement("td");
        if (idx === 1 || idx === 2) td.className = "num";
        td.textContent = text;
        tr.appendChild(td);
      });
      tbody.appendChild(tr);
    }
  }

  async function load(hours) {
    state.loading = true;
    card.classList.add("is-loading");   // 保留旧画面、降低不透明度，不跳版
    try {
      const res = await fetch(`/api/fd_series?hours=${hours}`, { cache: "no-store" });
      if (!res.ok) throw new Error(`HTTP ${res.status}`);
      const data = await res.json();
      state.points = Array.isArray(data.points) ? data.points : [];
      state.capacity = typeof data.capacity === "number" ? data.capacity : null;
      document.getElementById("cap-inline").textContent = state.capacity != null ? state.capacity : "—";
      renderStats();
      render();
      renderTable();
    } catch (err) {
      empty.hidden = false;
      empty.textContent = "接口不可达：" + err.message;
      document.getElementById("legend-row").hidden = true;
    } finally {
      state.loading = false;
      card.classList.remove("is-loading");
    }
  }

  document.querySelectorAll(".range-btn").forEach((btn) => {
    btn.addEventListener("click", () => {
      document.querySelectorAll(".range-btn").forEach((b) => b.classList.remove("is-selected"));
      btn.classList.add("is-selected");
      state.hours = Number(btn.dataset.hours);
      load(state.hours);
    });
  });

  const toggle = document.getElementById("table-toggle");
  const tableWrap = document.getElementById("table-wrap");
  toggle.addEventListener("click", () => {
    const open = tableWrap.hidden;
    tableWrap.hidden = !open;
    toggle.setAttribute("aria-expanded", String(open));
    toggle.textContent = open ? "收起数据表" : "展开数据表";
  });

  let resizeTimer = null;
  window.addEventListener("resize", () => {
    clearTimeout(resizeTimer);
    resizeTimer = setTimeout(render, 120);
  });

  load(state.hours);
})();
