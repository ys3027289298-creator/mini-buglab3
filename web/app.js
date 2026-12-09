/* 权限面板：轮询 /api/files，按接口渲染每个文件的权限。 */
(() => {
  "use strict";

  const $ = (id) => document.getElementById(id);
  const rowsEl = $("rows");
  const toastEl = $("toast");
  let toastTimer = 0;

  function toast(msg, kind) {
    toastEl.textContent = msg;
    toastEl.className = "toast show " + (kind || "");
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => { toastEl.className = "toast"; }, 2600);
  }

  async function api(method, path, body) {
    const init = { method, cache: "no-store" };
    if (body !== undefined) {
      init.headers = { "Content-Type": "application/json" };
      init.body = JSON.stringify(body);
    }
    const r = await fetch(path, init);
    let data = null;
    try { data = await r.json(); } catch (_) { data = {}; }
    return { status: r.status, data };
  }

  function bitsOptions(selected) {
    const opts = [
      [0, "0 · ---"], [1, "1 · --x"], [2, "2 · -w-"], [3, "3 · -wx"],
      [4, "4 · r--"], [5, "5 · r-x"], [6, "6 · rw-"], [7, "7 · rwx"]
    ];
    return opts.map(([v, label]) =>
      `<option value="${v}"${v === selected ? " selected" : ""}>${label}</option>`
    ).join("");
  }

  function renderRow(f) {
    const writable = !!f.writable;
    const badge = writable
      ? '<span class="badge ok">可写</span>'
      : '<span class="badge ro">只读</span>';
    const live = f.live
      ? '<span class="badge ok">live</span>'
      : '<span class="badge bad">db-only</span>';
    return `
      <tr data-id="${f.id}">
        <td class="mono">${f.id}</td>
        <td class="mono">${escapeHtml(f.name)}</td>
        <td class="mono" title="${escapeHtml(f.path)}">${escapeHtml(f.path)}</td>
        <td class="mono">${f.bits}</td>
        <td class="rwx">${escapeHtml(f.rwx)}</td>
        <td class="mono">${escapeHtml(f.mode)}</td>
        <td>${badge} ${live}</td>
        <td class="mono">${f.writes_accepted} / ${f.writes_rejected}</td>
        <td>
          <select data-role="bits">${bitsOptions(f.bits)}</select>
        </td>
        <td>
          <input data-role="data" placeholder="写入内容" style="width:110px">
        </td>
        <td>
          <div class="row-actions">
            <button data-act="apply">改权限</button>
            <button data-act="write">写入</button>
            <button data-act="delete" class="danger">删</button>
          </div>
        </td>
      </tr>`;
  }

  function escapeHtml(s) {
    return String(s).replace(/[&<>"']/g, (c) => ({
      "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;"
    })[c]);
  }

  async function refresh() {
    try {
      const { status, data } = await api("GET", "/api/files");
      if (status !== 200 || !data.ok) throw new Error("bad response");
      const files = data.files || [];
      rowsEl.innerHTML = files.map(renderRow).join("");
      $("stat-count").textContent = files.length;
      const writable = files.filter((f) => f.writable).length;
      $("stat-writable").textContent = writable;
      $("stat-readonly").textContent = files.length - writable;
      $("stat-accepted").textContent =
        files.reduce((a, f) => a + f.writes_accepted, 0);
      $("stat-rejected").textContent =
        files.reduce((a, f) => a + f.writes_rejected, 0);
      $("table-sub").textContent = files.length ? `共 ${files.length} 个文件` : "";
      $("status").textContent = "已连接";
      $("status").parentElement.querySelector(".dot").classList.remove("bad");
    } catch (e) {
      $("status").textContent = "连接失败";
      $("status").parentElement.querySelector(".dot").classList.add("bad");
    }
  }

  rowsEl.addEventListener("click", async (ev) => {
    const btn = ev.target.closest("button[data-act]");
    if (!btn) return;
    const tr = btn.closest("tr");
    const id = tr.dataset.id;
    const bits = Number(tr.querySelector('[data-role="bits"]').value);
    const data = tr.querySelector('[data-role="data"]').value || "x";

    if (btn.dataset.act === "apply") {
      const r = await api("POST", `/api/files/${id}/bits`, { bits });
      if (r.status === 200) toast(`#${id} 权限改为 ${bits}（${r.data.rwx}），立刻生效`, "ok");
      else toast("改权限失败：" + (r.data.error || r.status), "err");
    } else if (btn.dataset.act === "write") {
      const r = await api("POST", `/api/files/${id}/write`, { data });
      if (r.status === 200) toast(`#${id} 写入成功 ${r.data.written} 字节`, "ok");
      else toast(`#${id} 写入被拒绝（${r.data.rwx || ""}）`, "err");
    } else if (btn.dataset.act === "delete") {
      const r = await api("DELETE", `/api/files/${id}`);
      toast(r.status === 200 ? `#${id} 已从权限表移除` : "删除失败", r.status === 200 ? "ok" : "err");
    }
    refresh();
  });

  $("create").addEventListener("click", async () => {
    const name = $("new-name").value.trim();
    const bits = Number($("new-bits").value);
    if (!name) { toast("请填文件名", "err"); return; }
    const r = await api("POST", "/api/files", { name, bits });
    if (r.status === 200 || r.status === 201) {
      toast(`已创建 ${name}（bits=${bits}）`, "ok");
      $("new-name").value = "";
    } else {
      toast("创建失败：" + (r.data.error || r.status), "err");
    }
    refresh();
  });

  refresh();
  setInterval(refresh, 1000);
})();
