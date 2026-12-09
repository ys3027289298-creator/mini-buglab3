/* 描述符状态仪表盘：轮询 /api/state 渲染每个文件的打开状态，
 * 所有操作走 /api 接口；重复关闭的 409/EBADF 会以错误徽章展示。 */
"use strict";

const $ = (id) => document.getElementById(id);
const toast = $("toast");
let toastTimer = null;

function showToast(msg, ok = true) {
  toast.textContent = msg;
  toast.className = "toast " + (ok ? "toast-ok" : "toast-err");
  toast.hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { toast.hidden = true; }, 4200);
}

function fmtTime(ts) {
  if (!ts) return "–";
  const d = new Date(ts * 1000);
  const p = (n) => String(n).padStart(2, "0");
  return `${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}`;
}

function esc(s) {
  return String(s == null ? "" : s).replace(/[&<>"']/g, (ch) => ({
    "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;",
  }[ch]));
}

async function api(path, body) {
  const opt = body === undefined
    ? { method: "GET" }
    : { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) };
  const resp = await fetch(path, opt);
  let payload = {};
  try { payload = await resp.json(); } catch (_) { /* 非 JSON */ }
  return { status: resp.status, payload };
}

async function refresh() {
  let state;
  try {
    ({ payload: state } = await api("/api/state"));
    $("conn-dot").className = "dot dot-ok";
    $("conn-text").textContent = "已连接";
  } catch (e) {
    $("conn-dot").className = "dot dot-bad";
    $("conn-text").textContent = "服务不可达";
    return;
  }

  $("st-cap").textContent = state.capacity;
  $("st-live").textContent = state.live;
  $("st-opens").textContent = state.opens;
  $("st-closes").textContent = state.closes;
  $("st-rejected").textContent = state.rejected_closes;

  // 描述符表：打开中的行来自 state.open_files；再拉最近记录补已关闭历史。
  const { payload: rec } = await api("/api/records?limit=80");
  const rows = (rec.records || []);
  const tbody = $("rows");
  if (!rows.length) {
    tbody.innerHTML = '<tr><td colspan="9" class="empty">还没有打开记录</td></tr>';
  } else {
    tbody.innerHTML = rows.map((r) => {
      const open = r.status === "open";
      const badge = open
        ? '<span class="badge badge-open">打开中</span>'
        : '<span class="badge badge-closed">已关闭</span>';
      const actions = open
        ? `<div class="row-actions">
             <input class="input mini write-input" placeholder="写入内容" data-handle="${r.handle}">
             <button class="btn btn-mini" data-act="read" data-handle="${r.handle}">读</button>
             <button class="btn btn-mini" data-act="write" data-handle="${r.handle}">写</button>
             <button class="btn btn-mini btn-danger" data-act="close" data-handle="${r.handle}">关闭</button>
           </div>`
        : `<span class="muted">close_rc=${r.close_rc ?? "–"}${r.close_errno ? ` errno=${r.close_errno}` : ""}</span>`;
      return `<tr class="${open ? "row-open" : "row-closed"}">
        <td>${r.id}</td>
        <td class="path-cell" title="${esc(r.path)}">${esc(r.path)}</td>
        <td>${esc(r.owner || "–")}</td>
        <td class="mono">0x${Number(r.handle).toString(16).padStart(16, "0")}</td>
        <td class="mono">${r.slot} / ${r.generation}</td>
        <td>${badge}</td>
        <td class="mono">${fmtTime(r.opened_at)}</td>
        <td class="mono">${fmtTime(r.closed_at)}</td>
        <td>${actions}</td>
      </tr>`;
    }).join("");
  }

  const { payload: log } = await api("/api/close_log?limit=60");
  const lbody = $("log-rows");
  const logs = log.close_log || [];
  lbody.innerHTML = logs.length ? logs.map((l) => {
    const ok = l.accepted === 1;
    const badge = ok
      ? '<span class="badge badge-ok">OK 关闭</span>'
      : '<span class="badge badge-reject">拒绝 EBADF</span>';
    return `<tr>
      <td class="mono">${fmtTime(l.ts)}</td>
      <td class="mono">0x${Number(l.handle).toString(16).padStart(16, "0")}<br><span class="muted">slot=${l.slot} gen=${l.generation}</span></td>
      <td>${badge}</td>
      <td class="mono">${l.errno ?? "–"}</td>
      <td class="log-detail">${esc(l.detail || "")}</td>
    </tr>`;
  }).join("") : '<tr><td colspan="5" class="empty">暂无关闭记录</td></tr>';
}

async function openFile() {
  const path = $("open-path").value.trim();
  const owner = $("open-owner").value.trim();
  if (!path) { showToast("请填写文件路径", false); return; }
  $("open-btn").disabled = true;
  try {
    const { status, payload } = await api("/api/open", { path, owner: owner || null });
    if (status === 200 && payload.ok) {
      showToast(`已登记 ${path}（槽 ${payload.slot}，代 ${payload.generation}）`);
      $("open-path").value = "";
    } else {
      showToast(`打开失败：${payload.error || status}`, false);
    }
  } catch (e) {
    showToast(`请求失败：${e}`, false);
  } finally {
    $("open-btn").disabled = false;
    refresh();
  }
}

async function closeHandle(handle) {
  const { status, payload } = await api("/api/close", { handle: Number(handle) });
  if (payload.ok) {
    showToast(`句柄 0x${Number(handle).toString(16)} 关闭成功`);
  } else {
    showToast(`第二次/非法关闭被拒绝：errno=${payload.errno} ${payload.error || ""}（别人的描述符不受影响）`, false);
  }
  refresh();
}

async function readHandle(handle) {
  const { status, payload } = await api("/api/read", { handle: Number(handle), n: 256, offset: 0 });
  const out = $("read-out");
  out.hidden = false;
  if (payload.ok) {
    out.textContent = `read handle=0x${Number(handle).toString(16)} bytes=${payload.bytes}\n${payload.text}`;
  } else {
    out.textContent = `读失败：errno=${payload.errno} ${payload.error || ""}`;
  }
}

async function writeHandle(handle, inputEl) {
  const text = inputEl ? inputEl.value : "";
  const { payload } = await api("/api/write", { handle: Number(handle), text, offset: 0 });
  if (payload.ok) {
    showToast(`写入 ${payload.written} 字节`);
    if (inputEl) inputEl.value = "";
  } else {
    showToast(`写入失败：${payload.error}`, false);
  }
  refresh();
}

async function runDemo() {
  const report = $("demo-report");
  report.innerHTML = '<p class="muted">正在执行事故序列…</p>';
  try {
    const { payload } = await api("/api/demo/aba", {});
    const steps = (payload.steps || []).map((s) =>
      `<li class="${s.ok ? "step-ok" : "step-bad"}">${s.ok ? "✓" : "✗"} ${esc(s.step)}</li>`).join("");
    report.innerHTML =
      `<div class="demo-verdict ${payload.integrity_ok ? "verdict-ok" : "verdict-bad"}">` +
      `${payload.integrity_ok ? "全部步骤通过：多余的第二次关闭被拒，A 未受影响，写入留在 B" : "存在失败步骤"}</div>` +
      `<ul class="steps">${steps}</ul>`;
  } catch (e) {
    report.innerHTML = `<p class="step-bad">演示请求失败：${esc(String(e))}</p>`;
  }
  refresh();
}

document.addEventListener("click", (ev) => {
  const btn = ev.target.closest("button[data-act]");
  if (!btn) return;
  const handle = btn.getAttribute("data-handle");
  if (btn.dataset.act === "close") closeHandle(handle);
  else if (btn.dataset.act === "read") readHandle(handle);
  else if (btn.dataset.act === "write") {
    const input = btn.closest(".row-actions").querySelector(".write-input");
    writeHandle(handle, input);
  }
});

$("open-btn").addEventListener("click", openFile);
$("demo-btn").addEventListener("click", runDemo);
$("refresh-btn").addEventListener("click", refresh);
$("open-path").addEventListener("keydown", (e) => { if (e.key === "Enter") openFile(); });

setInterval(() => { if ($("auto-refresh").checked) refresh(); }, 3000);
refresh();
