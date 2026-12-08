#include "runtime/workspace_view.hpp"

namespace dbi::workspace {
// The browser side of `dbictl workspace view`. Served with a CSP that allows only
// this inline script (nonce = the per-run token) and blob: images, so no other
// origin can script the page. Token and id are substituted verbatim: both are
// validated hex / canonical GUID before they reach here.
std::string view_page(const std::string& token, const std::string& id) {
    std::string html = R"HTML(<!doctype html>
<html lang="ko"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>DBI workspace viewer</title>
<style>
:root{--bg:#f6f7f9;--fg:#15171a;--muted:#5d6470;--line:#d7dbe0;--accent:#1f6feb}
@media (prefers-color-scheme:dark){:root{--bg:#111316;--fg:#e8eaed;--muted:#9aa1ab;--line:#2b2f36;--accent:#4c8dff}}
body{margin:0;font:14px/1.4 system-ui,sans-serif;background:var(--bg);color:var(--fg)}
header{display:flex;flex-wrap:wrap;gap:8px;align-items:center;padding:10px 16px;border-bottom:1px solid var(--line)}
header b{font-size:15px}.muted{color:var(--muted)}main{padding:12px 16px}
select,input,button{font:inherit;padding:5px 8px;border:1px solid var(--line);border-radius:6px;background:transparent;color:inherit}
button{cursor:pointer}button.primary{border-color:var(--accent);color:var(--accent)}
#screen{display:block;max-width:100%;outline:1px solid var(--line);cursor:crosshair}
.row{display:flex;flex-wrap:wrap;gap:6px;align-items:center;margin:10px 0}
#status{font-variant-numeric:tabular-nums}
</style></head><body>
<header><b>DBI workspace viewer</b><span class="muted">%ID%</span>
<select id="win" aria-label="window"></select><button id="reload">창 목록</button>
<span id="status" class="muted">connecting…</span></header>
<main>
<img id="screen" alt="workspace window capture">
<div class="row"><input id="text" placeholder="입력할 글자 (한글 가능)" size="32"><button id="send" class="primary">보내기</button>
<button data-vk="13">Enter</button><button data-vk="8">Backspace</button><button data-vk="9">Tab</button><button data-vk="27">Esc</button>
<button data-vk="37">←</button><button data-vk="38">↑</button><button data-vk="39">→</button><button data-vk="40">↓</button></div>
<p class="muted">클릭은 창 좌표로, 입력은 창 메시지로 전달됩니다. 이 페이지를 닫아도 워크스페이스는 그대로입니다.</p>
</main>
<script nonce="%TOKEN%">
(() => {
  const T = "%TOKEN%";
  const $ = (s) => document.querySelector(s);
  const status = (m) => { $("#status").textContent = m; };
  let target = null, timer = null, busy = false, natural = {w: 0, h: 0};
  const api = (path, opts) => fetch(path + (path.includes("?") ? "&" : "?") + "t=" + T, opts);
  async function json(r) {
    const type = r.headers.get("content-type") || "";
    if (!type.startsWith("application/json")) { status("refused: " + r.status); return null; }
    try { return await r.json(); } catch (e) { status("bad reply"); return null; }
  }
  async function windows() {
    const r = await api("/windows"); const j = await json(r); if (!j) return;
    if (!r.ok) { status((j.error || "error") + (j.message ? ": " + j.message : "")); return; }
    const sel = $("#win"); const prev = sel.value; sel.innerHTML = "";
    for (const w of (j.windows || [])) {
      const o = document.createElement("option");
      o.value = w.hwnd + ":" + w.pid; o.textContent = w.title || w["class"]; sel.appendChild(o);
    }
    if (prev && [...sel.options].some(o => o.value === prev)) sel.value = prev;
    pick();
  }
  function pick() {
    const v = $("#win").value; target = v ? {hwnd: Number(v.split(":")[0]), pid: Number(v.split(":")[1])} : null;
  }
  async function frame() {
    if (!target || busy) return; busy = true;
    try {
      const r = await api("/frame?hwnd=" + target.hwnd + "&pid=" + target.pid);
      if (!r.ok) { const j = await json(r); status("capture " + r.status + (j && j.error ? ": " + j.error : "")); return; }
      const blob = await r.blob(); const url = URL.createObjectURL(blob);
      const img = $("#screen"); const old = img.src; img.src = url;
      img.onload = () => { natural = {w: img.naturalWidth, h: img.naturalHeight}; if (old) URL.revokeObjectURL(old); };
      img.onerror = () => { status("frame is not an image"); URL.revokeObjectURL(url); if (old) URL.revokeObjectURL(old); };
      status(new Date().toLocaleTimeString());
    } catch (e) { status("offline"); } finally { busy = false; }
  }
  async function input(body) {
    if (!target) return;
    const r = await api("/input", {method: "POST", headers: {"content-type": "application/json"},
      body: JSON.stringify(Object.assign({hwnd: target.hwnd, pid: target.pid}, body))});
    const j = await json(r); if (!j) return;
    if (!r.ok || !j.acknowledged) status("input refused: " + JSON.stringify(j.reply || j));
    setTimeout(frame, 150);
  }
  $("#screen").addEventListener("click", (e) => {
    const img = e.currentTarget;
    if (!natural.w || !img.clientWidth) return;
    // offsetX/Y are relative to the padding edge, i.e. the rendered image itself (no border is drawn)
    const x = Math.round(e.offsetX * natural.w / img.clientWidth);
    const y = Math.round(e.offsetY * natural.h / img.clientHeight);
    if (x < 0 || y < 0 || x >= natural.w || y >= natural.h) return;
    input({cmd: "click", x, y});
  });
  $("#send").addEventListener("click", () => { const t = $("#text").value; if (t) { input({cmd: "type", text: t}); $("#text").value = ""; } });
  $("#text").addEventListener("keydown", (e) => { if (e.key === "Enter") { e.preventDefault(); $("#send").click(); } });
  for (const b of document.querySelectorAll("button[data-vk]")) b.addEventListener("click", async () => {
    const vk = Number(b.dataset.vk); await input({cmd: "key", vk, down: true}); await input({cmd: "key", vk, down: false});
  });
  $("#win").addEventListener("change", () => { pick(); frame(); });
  $("#reload").addEventListener("click", windows);
  windows().then(() => { frame(); timer = setInterval(frame, 1000); });
  document.addEventListener("visibilitychange", () => {
    if (document.hidden) { clearInterval(timer); timer = null; } else if (!timer) { frame(); timer = setInterval(frame, 1000); }
  });
})();
</script></body></html>
)HTML";
    const auto replace_all = [&html](const std::string& from, const std::string& to) {
        for (size_t at = html.find(from); at != std::string::npos; at = html.find(from, at + to.size()))
            html.replace(at, from.size(), to);
    };
    replace_all("%TOKEN%", token);
    replace_all("%ID%", id);
    return html;
}
}
