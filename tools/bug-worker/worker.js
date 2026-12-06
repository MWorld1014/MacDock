// MacDock Bug 反馈实时云端看板 Cloudflare Worker (v4.0.0)
// • 端点：
//   - GET  /admin                管理员实时网页看板（支持筛选反馈人、一键「✅ BUG已修复」回复、自定义回复、页内 Lightbox 截图预览）
//   - GET  /api/bugs/verify      验证管理员密钥（仅 X-Admin-Key）
//   - GET  /api/bugs             管理员拉取全量反馈列表（需 X-Admin-Key）
//   - POST /api/bugs             任意客户端提交问题反馈（携带 reporterId + reporterTag + 可选最多 3 张 Base64 截图，IP 限流 + 4MB 大小上限 + 魔数校验）
//   - GET  /api/bugs/mine        当前反馈人仅查询自己提交的工单及开发者「BUG已修复」回复（仅 Header X-Reporter-Id / X-MacDock-Reporter，严格隔离他人数据）
//   - POST /api/bugs/action      管理员执行 reply_fixed / resolve / reopen / delete / clear_resolved（需 X-Admin-Key）
//   - GET  /api/bugs/image/:id   管理员下载查看截图（需 X-Admin-Key，MIME 白名单 + nosniff + sandbox CSP）

const KV_INDEX_KEY = "bugs:index";
const KV_REPORTER_PREFIX = "reporter_replies:";
const KV_IMG_PREFIX = "img:";
const KV_IMG_ALT_PREFIX = "bug_img:";
const KV_RATELIMIT_PREFIX = "rl:";

const DEFAULT_FALLBACK_VERSION = "4.0.0";
const MAX_REQUEST_BODY_BYTES = 4 * 1024 * 1024; // 4 MB
const ALLOWED_IMAGE_MIMES = new Set(["image/jpeg", "image/png", "image/webp"]);

// 单实例进程内快速限流表，配合 KV 固定窗口提供双层防护
const memRateLimitMap = new Map();

function getDefaultVersion(env) {
  const raw = sanitizeStr(env && env.LATEST_VERSION, 32);
  if (raw && /^[0-9A-Za-z._-]+$/.test(raw)) return raw;
  return DEFAULT_FALLBACK_VERSION;
}

function jsonResp(data, status = 200, extraHeaders = {}) {
  return new Response(JSON.stringify(data), {
    status,
    headers: {
      "Content-Type": "application/json; charset=utf-8",
      "Cache-Control": "no-store",
      "X-Content-Type-Options": "nosniff",
      "Access-Control-Allow-Origin": "*",
      "Access-Control-Allow-Headers": "Content-Type, X-Admin-Key, X-Reporter-Id, X-MacDock-Reporter",
      "Access-Control-Allow-Methods": "GET, POST, OPTIONS",
      ...extraHeaders,
    },
  });
}

function sanitizeStr(v, maxLen = 2000) {
  if (typeof v !== "string") return "";
  return v.trim().slice(0, maxLen);
}

function makeReporterTag(reporterId, explicitTag) {
  const clean = sanitizeStr(explicitTag, 24);
  if (clean && /^U-[A-Za-z0-9]{4,8}$/.test(clean)) return clean.toUpperCase();
  if (reporterId && reporterId.length >= 4) {
    return "U-" + reporterId.slice(-4).toUpperCase();
  }
  return "U-0000";
}

function getClientIp(request) {
  const cfIp = (request.headers.get("CF-Connecting-IP") || "").trim();
  if (cfIp) return cfIp.slice(0, 64);
  const xff = (request.headers.get("X-Forwarded-For") || "").split(",")[0].trim();
  if (xff) return xff.slice(0, 64);
  return "unknown";
}

function pruneMemRateLimit(nowSec) {
  if (memRateLimitMap.size < 1024) return;
  for (const [k, v] of memRateLimitMap) {
    if (!v || v.resetAt <= nowSec) memRateLimitMap.delete(k);
  }
}

async function readRateLimitCount(env, bucket, ip, windowSec) {
  const nowSec = Math.floor(Date.now() / 1000);
  const slot = Math.floor(nowSec / windowSec);
  const key = `${bucket}:${ip}:${slot}`;
  const mem = memRateLimitMap.get(key);
  let count = mem && mem.resetAt > nowSec ? mem.count : 0;
  try {
    const kvVal = await env.BUGS_KV.get(KV_RATELIMIT_PREFIX + key);
    if (kvVal) {
      const n = Number.parseInt(kvVal, 10);
      if (Number.isFinite(n) && n > count) count = n;
    }
  } catch {
    // 忽略 KV 临时抖动，保留内存计数
  }
  const retryAfter = Math.max(1, (slot + 1) * windowSec - nowSec);
  return { key, count, retryAfter, resetAt: (slot + 1) * windowSec };
}

async function hitRateLimit(env, bucket, ip, limit, windowSec) {
  const nowSec = Math.floor(Date.now() / 1000);
  pruneMemRateLimit(nowSec);
  const cur = await readRateLimitCount(env, bucket, ip, windowSec);
  if (cur.count >= limit) {
    return { allowed: false, retryAfter: cur.retryAfter };
  }
  const nextCount = cur.count + 1;
  memRateLimitMap.set(cur.key, { count: nextCount, resetAt: cur.resetAt });
  try {
    await env.BUGS_KV.put(KV_RATELIMIT_PREFIX + cur.key, String(nextCount), {
      expirationTtl: Math.max(60, windowSec + 30),
    });
  } catch {
    // 忽略 KV 写入异常
  }
  return { allowed: true, retryAfter: cur.retryAfter };
}

async function checkAdminAuthWithRateLimit(request, env) {
  const ip = getClientIp(request);
  const cur = await readRateLimitCount(env, "admin_fail", ip, 600);
  if (cur.count >= 20) {
    return {
      ok: false,
      response: jsonResp(
        { ok: false, error: "too many authentication attempts" },
        429,
        { "Retry-After": String(cur.retryAfter) }
      ),
    };
  }
  if (!verifyAdmin(request, env)) {
    await hitRateLimit(env, "admin_fail", ip, 20, 600);
    return { ok: false, response: jsonResp({ ok: false, error: "unauthorized" }, 401) };
  }
  return { ok: true };
}

async function readJsonBodyWithLimit(request, maxBytes = MAX_REQUEST_BODY_BYTES) {
  const clHeader = request.headers.get("Content-Length");
  if (clHeader !== null) {
    const cl = Number.parseInt(clHeader, 10);
    if (Number.isFinite(cl) && cl > maxBytes) {
      return { ok: false, status: 413, error: "payload too large" };
    }
  }
  let rawText = "";
  try {
    rawText = await request.text();
  } catch {
    return { ok: false, status: 400, error: "invalid body" };
  }
  const byteLen = new TextEncoder().encode(rawText).byteLength;
  if (byteLen > maxBytes) {
    return { ok: false, status: 413, error: "payload too large" };
  }
  let body = null;
  try {
    body = JSON.parse(rawText);
  } catch {
    return { ok: false, status: 400, error: "invalid json" };
  }
  if (!body || typeof body !== "object" || Array.isArray(body)) {
    return { ok: false, status: 400, error: "invalid json object" };
  }
  return { ok: true, body };
}

function verifyAdmin(request, env) {
  const secret = (env.ADMIN_SECRET_TOKEN || "").trim();
  if (!secret) return false;
  // 严格仅接受 Header X-Admin-Key，禁用 URL ?key= 防止密钥泄露到日志/Referer
  const provided = (request.headers.get("X-Admin-Key") || "").trim();
  if (!provided || provided.length !== secret.length) return false;
  let diff = 0;
  for (let i = 0; i < secret.length; i++) {
    diff |= secret.charCodeAt(i) ^ provided.charCodeAt(i);
  }
  return diff === 0;
}

function detectImageMimeFromMagic(bytes) {
  if (!(bytes instanceof Uint8Array) || bytes.byteLength < 12) return null;
  // JPEG: FF D8 FF
  if (bytes[0] === 0xff && bytes[1] === 0xd8 && bytes[2] === 0xff) {
    return "image/jpeg";
  }
  // PNG: 89 50 4E 47 0D 0A 1A 0A
  if (
    bytes[0] === 0x89 &&
    bytes[1] === 0x50 &&
    bytes[2] === 0x4e &&
    bytes[3] === 0x47 &&
    bytes[4] === 0x0d &&
    bytes[5] === 0x0a &&
    bytes[6] === 0x1a &&
    bytes[7] === 0x0a
  ) {
    return "image/png";
  }
  // WebP: "RIFF" .... "WEBP"
  if (
    bytes[0] === 0x52 &&
    bytes[1] === 0x49 &&
    bytes[2] === 0x46 &&
    bytes[3] === 0x46 &&
    bytes[8] === 0x57 &&
    bytes[9] === 0x45 &&
    bytes[10] === 0x50 &&
    bytes[11] === 0x42
  ) {
    return "image/webp";
  }
  return null;
}

async function loadBugStore(env) {
  const raw = await env.BUGS_KV.get(KV_INDEX_KEY);
  if (!raw) return { latestSeq: 0, items: [] };
  try {
    const parsed = JSON.parse(raw);
    if (Array.isArray(parsed)) {
      let maxSeq = 0;
      for (const it of parsed) {
        if (it && Number(it.seq) > maxSeq) maxSeq = Number(it.seq);
      }
      return { latestSeq: maxSeq, items: parsed };
    }
    const items = Array.isArray(parsed?.items) ? parsed.items : [];
    let latestSeq = Number(parsed?.latestSeq || 0);
    for (const it of items) {
      if (it && Number(it.seq) > latestSeq) latestSeq = Number(it.seq);
    }
    return { latestSeq, items };
  } catch {
    return { latestSeq: 0, items: [] };
  }
}

async function saveBugStore(env, store) {
  const payload = {
    latestSeq: Number(store.latestSeq || 0),
    items: Array.isArray(store.items) ? store.items : [],
  };
  await env.BUGS_KV.put(KV_INDEX_KEY, JSON.stringify(payload));
}

async function loadReporterLedger(env, reporterId) {
  if (!reporterId) return [];
  const raw = await env.BUGS_KV.get(KV_REPORTER_PREFIX + reporterId);
  if (!raw) return [];
  try {
    const arr = JSON.parse(raw);
    return Array.isArray(arr) ? arr : [];
  } catch {
    return [];
  }
}

async function upsertReporterLedgerItem(env, reporterId, item) {
  if (!reporterId || !item || !item.id) return;
  const list = await loadReporterLedger(env, reporterId);
  const summary = {
    id: item.id,
    seq: item.seq || 0,
    reporterTag: item.reporterTag || makeReporterTag(reporterId, ""),
    category: item.category || "综合反馈",
    title: item.title || "",
    description: item.description || "",
    contact: item.contact || "",
    version: item.version || "",
    osInfo: item.osInfo || "",
    status: item.status || "open",
    adminReply: item.adminReply || "",
    repliedAt: item.repliedAt || "",
    fixedVersion: item.fixedVersion || "",
    createdAt: item.createdAt || "",
    images: Array.isArray(item.images) ? item.images : [],
  };
  const idx = list.findIndex((x) => x && x.id === item.id);
  if (idx >= 0) {
    list[idx] = summary;
  } else {
    list.unshift(summary);
  }
  if (list.length > 80) list.length = 80;
  await env.BUGS_KV.put(KV_REPORTER_PREFIX + reporterId, JSON.stringify(list), {
    expirationTtl: 180 * 24 * 3600,
  });
}

async function removeReporterLedgerItem(env, reporterId, bugId) {
  if (!reporterId || !bugId) return;
  const list = await loadReporterLedger(env, reporterId);
  const next = list.filter((x) => x && x.id !== bugId);
  if (next.length === list.length) return;
  await env.BUGS_KV.put(KV_REPORTER_PREFIX + reporterId, JSON.stringify(next), {
    expirationTtl: 180 * 24 * 3600,
  });
}

function summarizeBugsForAdmin(store) {
  const items = Array.isArray(store.items) ? store.items : [];
  let openCount = 0;
  for (const it of items) {
    if (it && it.status !== "resolved") openCount++;
  }
  return {
    ok: true,
    latestSeq: Number(store.latestSeq || 0),
    openCount,
    totalCount: items.length,
    items,
  };
}

function decodeBase64ToBytes(b64) {
  const clean = b64.replace(/^data:[^;]+;base64,/, "").replace(/\s+/g, "");
  const bin = atob(clean);
  const out = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
  return out;
}

function renderAdminHtml(defaultVersion) {
  const safeVer = sanitizeStr(defaultVersion, 32) || DEFAULT_FALLBACK_VERSION;
  return `<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8" />
<meta name="viewport" content="width=device-width,initial-scale=1" />
<title>MacDock 用户 Bug 反馈实时管理台</title>
<style>
  :root {
    --bg: #0b0e14; --card: #131823; --card-border: rgba(255,255,255,0.09);
    --text: #f2f5fa; --sub: #94a3b8; --blue: #0a84ff; --green: #22c55e;
    --red: #ef4444; --amber: #f59e0b;
  }
  * { box-sizing: border-box; }
  body {
    margin: 0; padding: 24px 16px 48px; background: var(--bg); color: var(--text);
    font-family: -apple-system, BlinkMacSystemFont, "SF Pro Text", "Segoe UI", "PingFang SC", "Microsoft YaHei UI", sans-serif;
  }
  .wrap { max-width: 1020px; margin: 0 auto; }
  .panel {
    background: var(--card); border: 1px solid var(--card-border);
    border-radius: 16px; padding: 20px 22px; margin-bottom: 18px;
  }
  h1 { margin: 0 0 6px; font-size: 22px; font-weight: 700; letter-spacing: -0.01em; }
  .subtitle { color: var(--sub); font-size: 13px; margin-bottom: 16px; }
  .row { display: flex; flex-wrap: wrap; gap: 10px; align-items: center; }
  input[type="password"], input[type="text"] {
    background: rgba(255,255,255,0.05); border: 1px solid rgba(255,255,255,0.14);
    color: var(--text); border-radius: 10px; padding: 10px 13px; font-size: 14px; outline: none;
  }
  input:focus { border-color: var(--blue); box-shadow: 0 0 0 3px rgba(10,132,255,0.2); }
  .key-input { flex: 1; min-width: 240px; }
  .status-line { margin-top: 10px; font-size: 13px; color: var(--sub); min-height: 18px; }
  .status-line.is-err { color: #fca5a5; }
  .status-line.is-ok { color: #86efac; }
  button {
    border: 0; border-radius: 10px; padding: 9px 15px; font-size: 13px; font-weight: 600;
    cursor: pointer; transition: transform .08s, opacity .15s, background .15s;
  }
  button:active { transform: scale(0.98); }
  .btn-primary { background: var(--blue); color: #fff; }
  .btn-success { background: var(--green); color: #052e16; }
  .btn-ghost { background: rgba(255,255,255,0.09); color: var(--text); }
  .btn-ghost.is-active { background: rgba(10,132,255,0.28); color: #bfdbfe; }
  .btn-danger { background: rgba(239,68,68,0.18); color: #fca5a5; }
  .toolbar { display: flex; flex-wrap: wrap; gap: 10px; align-items: center; justify-content: space-between; margin-bottom: 14px; }
  .stats { display: flex; gap: 12px; font-size: 13px; color: var(--sub); flex-wrap: wrap; }
  .pill { display: inline-flex; align-items: center; gap: 5px; padding: 3px 9px; border-radius: 999px; font-size: 12px; font-weight: 600; }
  .pill-open { background: rgba(245,158,11,0.18); color: #fcd34d; }
  .pill-resolved { background: rgba(34,197,94,0.18); color: #86efac; }
  .pill-reporter { background: rgba(10,132,255,0.18); color: #93c5fd; }
  .pill-cat { background: rgba(255,255,255,0.08); color: #e2e8f0; }
  .bug-card {
    background: var(--card); border: 1px solid var(--card-border);
    border-radius: 14px; padding: 16px 18px; margin-bottom: 12px;
  }
  .bug-card.is-resolved { border-color: rgba(34,197,94,0.28); }
  .bug-head { display: flex; flex-wrap: wrap; gap: 8px; align-items: center; margin-bottom: 8px; }
  .bug-title { font-size: 16px; font-weight: 700; margin: 4px 0 8px; }
  .bug-desc { white-space: pre-wrap; color: #dbe4f0; font-size: 13.5px; line-height: 1.55; margin: 0 0 10px; background: rgba(255,255,255,0.03); padding: 10px 12px; border-radius: 10px; }
  .bug-meta { font-size: 12px; color: var(--sub); display: flex; flex-wrap: wrap; gap: 10px; margin-bottom: 10px; }
  .reply-badge {
    background: rgba(34,197,94,0.14); border: 1px solid rgba(34,197,94,0.35);
    color: #bbf7d0; border-radius: 10px; padding: 8px 12px; font-size: 13px; margin-bottom: 10px;
  }
  .reply-bar { display: flex; flex-wrap: wrap; gap: 8px; align-items: center; margin-top: 8px; padding-top: 10px; border-top: 1px solid rgba(255,255,255,0.07); }
  .reply-input { flex: 1; min-width: 190px; padding: 8px 11px !important; font-size: 13px !important; }
  .ver-input { width: 92px; padding: 8px 10px !important; font-size: 13px !important; }
  .thumbs { display: flex; gap: 10px; flex-wrap: wrap; margin: 8px 0 10px; }
  .thumbs img { max-height: 130px; max-width: 240px; border-radius: 8px; border: 1px solid rgba(255,255,255,0.14); cursor: zoom-in; }
  .toast { position: fixed; right: 20px; bottom: 20px; background: #1e293b; color: #fff; border: 1px solid rgba(255,255,255,0.18); padding: 10px 16px; border-radius: 12px; font-size: 13px; display: none; z-index: 99; box-shadow: 0 12px 32px rgba(0,0,0,0.45); }
  .lightbox {
    position: fixed; inset: 0; background: rgba(7,10,16,0.86); backdrop-filter: blur(8px);
    display: none; align-items: center; justify-content: center; padding: 24px; z-index: 200;
  }
  .lightbox.is-open { display: flex; }
  .lightbox-inner { position: relative; max-width: 94vw; max-height: 92vh; display: flex; align-items: center; justify-content: center; }
  .lightbox-inner img { max-width: 92vw; max-height: 88vh; border-radius: 12px; border: 1px solid rgba(255,255,255,0.18); box-shadow: 0 24px 64px rgba(0,0,0,0.65); background: #0f141e; }
  .lightbox-close {
    position: fixed; top: 18px; right: 22px; width: 38px; height: 38px; border-radius: 999px;
    background: rgba(255,255,255,0.14); color: #fff; font-size: 18px; line-height: 1;
    display: flex; align-items: center; justify-content: center; padding: 0;
  }
</style>
</head>
<body>
<div class="wrap">
  <div class="panel">
    <h1>MacDock 用户 Bug 反馈实时管理台（支持截图预览 &amp; 一对一修复回复）</h1>
    <div class="subtitle">仅管理员（爱运动的Cc）持专属密钥可查看与处理 · 回复「BUG已修复」后，对应反馈人客户端将自动一对一收到通知</div>
    <div class="row">
      <input id="adminKey" class="key-input" type="password" placeholder="输入管理员密钥…" autocomplete="off" />
      <button id="btnVerify" class="btn-primary" type="button">验证并刷新</button>
      <button id="btnClearRes" class="btn-ghost" type="button">清理已解决</button>
    </div>
    <div id="statusLine" class="status-line"></div>
  </div>

  <div id="toolbar" class="toolbar" style="display:none;">
    <div class="stats" id="statsText"></div>
    <div class="row">
      <input id="filterInput" type="text" placeholder="按反馈人 U-XXXX / 联系方式 / 关键词筛选…" style="width:280px;padding:7px 11px;font-size:13px;" />
      <button class="btn-ghost is-active" type="button" data-filter="all" id="fltAll">全部</button>
      <button class="btn-ghost" type="button" data-filter="open" id="fltOpen">待处理</button>
      <button class="btn-ghost" type="button" data-filter="resolved" id="fltRes">已解决</button>
    </div>
  </div>

  <div id="list"></div>
</div>
<div class="toast" id="toast"></div>
<div class="lightbox" id="lightbox" role="dialog" aria-modal="true" aria-label="截图大图预览">
  <button class="lightbox-close" id="lightboxClose" type="button" aria-label="关闭预览">✕</button>
  <div class="lightbox-inner">
    <img id="lightboxImg" alt="截图大图预览" />
  </div>
</div>

<script>
const DEFAULT_VERSION = ${JSON.stringify(safeVer)};
let allItems = [];
let statusFilter = "all";
const thumbUrlCache = new Map();

function openLightbox(url) {
  const lb = document.getElementById("lightbox");
  const img = document.getElementById("lightboxImg");
  if (!lb || !img || !url) return;
  img.src = url;
  lb.classList.add("is-open");
}

function closeLightbox() {
  const lb = document.getElementById("lightbox");
  const img = document.getElementById("lightboxImg");
  if (lb) lb.classList.remove("is-open");
  if (img) img.removeAttribute("src");
}

function revokeAllThumbUrls() {
  closeLightbox();
  for (const url of thumbUrlCache.values()) {
    try { URL.revokeObjectURL(url); } catch {}
  }
  thumbUrlCache.clear();
}

function pruneUnusedThumbUrls() {
  const activeIds = new Set();
  for (const it of allItems) {
    if (it && Array.isArray(it.images)) {
      for (const id of it.images) activeIds.add(id);
    }
  }
  for (const [id, url] of thumbUrlCache.entries()) {
    if (!activeIds.has(id)) {
      try { URL.revokeObjectURL(url); } catch {}
      thumbUrlCache.delete(id);
    }
  }
}

function showToast(msg) {
  const el = document.getElementById("toast");
  el.textContent = msg;
  el.style.display = "block";
  clearTimeout(window.__t);
  window.__t = setTimeout(() => { el.style.display = "none"; }, 3000);
}

function setStatus(msg, cls) {
  const el = document.getElementById("statusLine");
  if (!el) return;
  el.textContent = msg || "";
  el.className = "status-line" + (cls ? " " + cls : "");
}

function getKey() {
  return (document.getElementById("adminKey").value || "").trim();
}

function esc(s) {
  return String(s || "").replace(/[&<>"']/g, (m) => ({
    "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;"
  }[m]));
}

function fmtTime(iso) {
  if (!iso) return "";
  try {
    const d = new Date(iso);
    if (!isNaN(d.getTime())) return d.toLocaleString("zh-CN", { hour12: false });
  } catch {}
  return iso;
}

function updateFilterButtons() {
  const map = { all: "fltAll", open: "fltOpen", resolved: "fltRes" };
  Object.keys(map).forEach((k) => {
    const btn = document.getElementById(map[k]);
    if (btn) btn.classList.toggle("is-active", statusFilter === k);
  });
}

async function loadBugs() {
  const key = getKey();
  if (!key) {
    setStatus("请先输入管理员密钥", "is-err");
    showToast("请先输入管理员密钥");
    return;
  }
  setStatus("正在验证密钥并加载反馈列表…", "");
  sessionStorage.setItem("macdock_admin_key", key);
  sessionStorage.setItem("macdock_bug_admin_key", key);
  try {
    const res = await fetch("/api/bugs", { headers: { "X-Admin-Key": key } });
    if (!res.ok) {
      const errMsg = res.status === 401
        ? "管理员密钥错误（HTTP 401），请核对后重试"
        : (res.status === 429 ? "验证尝试过于频繁（HTTP 429），请稍后再试" : ("密钥验证失败（HTTP " + res.status + "）"));
      setStatus(errMsg, "is-err");
      showToast(errMsg);
      return;
    }
    const data = await res.json();
    revokeAllThumbUrls();
    allItems = Array.isArray(data.items) ? data.items : [];
    document.getElementById("toolbar").style.display = "flex";
    document.getElementById("statsText").innerHTML =
      "共 <strong>" + (data.totalCount || 0) + "</strong> 条反馈 · 待处理 <strong>" + (data.openCount || 0) + "</strong> 条";
    setStatus("验证通过，已同步 " + allItems.length + " 条反馈（最新编号 #" + (data.latestSeq || 0) + "）", "is-ok");
    renderList();
    showToast("已同步 " + allItems.length + " 条反馈");
  } catch (e) {
    const msg = "网络请求失败：" + (e && e.message ? e.message : String(e));
    setStatus(msg, "is-err");
    showToast(msg);
  }
}

async function doAction(action, id, replyText, fixedVersion) {
  const key = getKey();
  if (!key) {
    showToast("请先输入管理员密钥");
    return;
  }
  try {
    const res = await fetch("/api/bugs/action", {
      method: "POST",
      headers: { "Content-Type": "application/json", "X-Admin-Key": key },
      body: JSON.stringify({ action, id, reply: replyText || "", fixedVersion: fixedVersion || "" })
    });
    if (!res.ok) {
      showToast("操作失败（HTTP " + res.status + "）");
      return;
    }
    const data = await res.json();
    allItems = Array.isArray(data.items) ? data.items : [];
    pruneUnusedThumbUrls();
    document.getElementById("statsText").innerHTML =
      "共 <strong>" + (data.totalCount || 0) + "</strong> 条反馈 · 待处理 <strong>" + (data.openCount || 0) + "</strong> 条";
    renderList();
    if (action === "reply_fixed") showToast("✅ 已向反馈人发送「" + (replyText || "BUG已修复") + "」");
    else if (action === "delete") showToast("已删除反馈记录");
    else showToast("已更新工单状态");
  } catch (e) {
    showToast("操作异常：" + (e && e.message ? e.message : String(e)));
  }
}

async function loadThumb(imgEl, imgId) {
  if (!imgId) return;
  const cached = thumbUrlCache.get(imgId);
  if (cached) {
    imgEl.src = cached;
    imgEl.onclick = () => openLightbox(cached);
    return;
  }
  const key = getKey();
  try {
    const r = await fetch("/api/bugs/image/" + encodeURIComponent(imgId), { headers: { "X-Admin-Key": key } });
    if (!r.ok) return;
    const ct = (r.headers.get("Content-Type") || "").split(";")[0].trim().toLowerCase();
    if (ct !== "image/jpeg" && ct !== "image/png" && ct !== "image/webp") return;
    const blob = await r.blob();
    const safeBlob = new Blob([blob], { type: ct });
    const prev = thumbUrlCache.get(imgId);
    if (prev) {
      imgEl.src = prev;
      imgEl.onclick = () => openLightbox(prev);
      return;
    }
    const url = URL.createObjectURL(safeBlob);
    thumbUrlCache.set(imgId, url);
    imgEl.src = url;
    imgEl.onclick = () => openLightbox(url);
  } catch {}
}

function renderList() {
  const kw = (document.getElementById("filterInput").value || "").trim().toLowerCase();
  const filtered = allItems.filter((it) => {
    if (!it) return false;
    if (statusFilter === "open" && it.status === "resolved") return false;
    if (statusFilter === "resolved" && it.status !== "resolved") return false;
    if (!kw) return true;
    const hay = [it.seq, it.reporterTag, it.reporterId, it.contact, it.category, it.title, it.description, it.adminReply].join(" ").toLowerCase();
    return hay.includes(kw);
  });

  const box = document.getElementById("list");
  if (!filtered.length) {
    box.innerHTML = '<div class="panel" style="color:var(--sub);text-align:center;">暂无符合条件的反馈记录</div>';
    return;
  }

  box.innerHTML = filtered.map((b, idx) => {
    const resolved = b.status === "resolved";
    const repTag = b.reporterTag || "U-0000";
    const hasReply = Boolean(b.adminReply && b.adminReply.trim());
    const imgsHtml = (b.images && b.images.length)
      ? '<div class="thumbs">' + b.images.map((id) => '<img data-img-id="' + esc(id) + '" alt="截图" />').join("") + "</div>"
      : "";
    const replyBadge = hasReply
      ? '<div class="reply-badge">💬 已对应回复反馈人 <strong>' + esc(repTag) + "</strong>：" + esc(b.adminReply) +
        (b.fixedVersion ? "（修复版本 v" + esc(b.fixedVersion) + "）" : "") +
        (b.repliedAt ? " · " + esc(fmtTime(b.repliedAt)) : "") + "</div>"
      : "";
    return '<div class="bug-card ' + (resolved ? "is-resolved" : "") + '">' +
      '<div class="bug-head">' +
        '<span class="pill ' + (resolved ? "pill-resolved" : "pill-open") + '">' + (resolved ? "✓ 已解决" : "● 待处理") + "</span>" +
        '<span class="pill pill-cat">#' + esc(b.seq) + " · " + esc(b.category) + "</span>" +
        '<span class="pill pill-reporter">👤 反馈人 ' + esc(repTag) + (b.contact ? " (" + esc(b.contact) + ")" : "") + "</span>" +
      "</div>" +
      '<div class="bug-title">' + esc(b.title) + "</div>" +
      (b.description ? '<div class="bug-desc">' + esc(b.description) + "</div>" : "") +
      imgsHtml +
      '<div class="bug-meta">' +
        "<span>客户端 v" + esc(b.version) + "</span>" +
        "<span>" + esc(b.osInfo) + "</span>" +
        "<span>提交于 " + esc(fmtTime(b.createdAt)) + "</span>" +
      "</div>" +
      replyBadge +
      '<div class="reply-bar">' +
        '<button class="btn-success" type="button" data-act="reply_fixed" data-id="' + esc(b.id) + '" data-idx="' + idx + '">✅ BUG已修复</button>' +
        '<input id="rep_' + idx + '" class="reply-input" type="text" value="' + esc(b.adminReply || "BUG已修复") + '" placeholder="回复内容（默认：BUG已修复）" />' +
        '<input id="ver_' + idx + '" class="ver-input" type="text" value="' + esc(b.fixedVersion || DEFAULT_VERSION) + '" placeholder="修复版本" />' +
        '<button class="btn-ghost" type="button" data-act="' + (resolved ? "reopen" : "resolve") + '" data-id="' + esc(b.id) + '">' + (resolved ? "↺ 重开" : "✓ 仅标记已解决") + "</button>" +
        '<button class="btn-danger" type="button" data-act="delete" data-id="' + esc(b.id) + '" data-seq="' + esc(b.seq) + '">🗑 删除</button>' +
      "</div>" +
    "</div>";
  }).join("");

  box.querySelectorAll("img[data-img-id]").forEach((img) => {
    loadThumb(img, img.getAttribute("data-img-id"));
  });
}

document.getElementById("btnVerify").addEventListener("click", loadBugs);
document.getElementById("adminKey").addEventListener("keydown", (e) => {
  if (e.key === "Enter") loadBugs();
});
document.getElementById("btnClearRes").addEventListener("click", () => {
  if (!confirm("确定清理所有已解决工单吗？（反馈人已收到的「BUG已修复」记录仍会持久保留供其查看）")) return;
  doAction("clear_resolved", "", "", "");
});
document.getElementById("filterInput").addEventListener("input", renderList);
document.querySelectorAll("[data-filter]").forEach((btn) => {
  btn.addEventListener("click", () => {
    statusFilter = btn.getAttribute("data-filter") || "all";
    updateFilterButtons();
    renderList();
  });
});
document.getElementById("list").addEventListener("click", (e) => {
  const btn = e.target.closest("button[data-act]");
  if (!btn) return;
  const act = btn.getAttribute("data-act");
  const id = btn.getAttribute("data-id") || "";
  if (act === "reply_fixed") {
    const idx = btn.getAttribute("data-idx");
    const replyEl = document.getElementById("rep_" + idx);
    const verEl = document.getElementById("ver_" + idx);
    const replyTxt = (replyEl && replyEl.value.trim()) || "BUG已修复";
    const verTxt = (verEl && verEl.value.trim()) || DEFAULT_VERSION;
    doAction("reply_fixed", id, replyTxt, verTxt);
  } else if (act === "resolve" || act === "reopen") {
    doAction(act, id, "", "");
  } else if (act === "delete") {
    const seq = btn.getAttribute("data-seq") || "";
    if (!confirm("确定永久删除 #" + seq + " 吗？")) return;
    doAction("delete", id, "", "");
  }
});

document.getElementById("lightboxClose").addEventListener("click", closeLightbox);
document.getElementById("lightbox").addEventListener("click", (e) => {
  if (e.target === e.currentTarget) closeLightbox();
});
window.addEventListener("keydown", (e) => {
  if (e.key === "Escape") closeLightbox();
});
window.addEventListener("beforeunload", revokeAllThumbUrls);

(function init() {
  try {
    localStorage.removeItem("macdock_admin_key");
    localStorage.removeItem("macdock_bug_admin_key");
  } catch {}
  const saved = sessionStorage.getItem("macdock_admin_key") || sessionStorage.getItem("macdock_bug_admin_key") || "";
  if (saved) {
    document.getElementById("adminKey").value = saved;
    loadBugs();
  }
})();
</script>
</body>
</html>`;
}

export default {
  async fetch(request, env) {
    if (request.method === "OPTIONS") {
      return jsonResp({ ok: true }, 200);
    }

    const url = new URL(request.url);
    const path = url.pathname;
    const defaultVer = getDefaultVersion(env);

    // 1. 网页端管理员控制台
    if ((path === "/" || path === "/admin") && request.method === "GET") {
      return new Response(renderAdminHtml(defaultVer), {
        status: 200,
        headers: {
          "Content-Type": "text/html; charset=utf-8",
          "Cache-Control": "no-store",
          "X-Content-Type-Options": "nosniff",
          "Referrer-Policy": "no-referrer",
          "Content-Security-Policy":
            "default-src 'self'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; img-src 'self' blob: data:; connect-src 'self'; object-src 'none'; base-uri 'none'; frame-ancestors 'none'; form-action 'self'",
        },
      });
    }

    // 2. 管理员密钥验证（含失败限流）
    if (path === "/api/bugs/verify" && request.method === "GET") {
      const auth = await checkAdminAuthWithRateLimit(request, env);
      if (!auth.ok) return auth.response;
      const store = await loadBugStore(env);
      return jsonResp({ ok: true, latestSeq: store.latestSeq });
    }

    // 3. 反馈人查询自己提交的工单及「BUG已修复」回复（仅接受 Header，禁用 URL ?reporterId=）
    if (path === "/api/bugs/mine" && request.method === "GET") {
      const reporterId = sanitizeStr(
        request.headers.get("X-Reporter-Id") || request.headers.get("X-MacDock-Reporter") || "",
        64
      );
      if (!reporterId || reporterId.length < 12) {
        return jsonResp({ ok: false, error: "missing reporterId header" }, 400);
      }
      const [store, archivedMine] = await Promise.all([
        loadBugStore(env),
        loadReporterLedger(env, reporterId),
      ]);
      const byId = new Map();
      for (const it of archivedMine) {
        if (it && it.id) byId.set(it.id, it);
      }
      for (const it of store.items) {
        if (it && it.id && it.reporterId === reporterId) {
          byId.set(it.id, {
            id: it.id,
            seq: it.seq || 0,
            reporterTag: it.reporterTag || makeReporterTag(reporterId, ""),
            category: it.category || "综合反馈",
            title: it.title || "",
            description: it.description || "",
            contact: it.contact || "",
            version: it.version || "",
            osInfo: it.osInfo || "",
            status: it.status || "open",
            adminReply: it.adminReply || "",
            repliedAt: it.repliedAt || "",
            fixedVersion: it.fixedVersion || "",
            createdAt: it.createdAt || "",
            images: Array.isArray(it.images) ? it.images : [],
          });
        }
      }
      const mine = Array.from(byId.values()).sort((a, b) => (b.seq || 0) - (a.seq || 0));
      return jsonResp({
        ok: true,
        reporterTag: makeReporterTag(reporterId, ""),
        items: mine,
      });
    }

    // 4. 管理员获取全量反馈列表
    if (path === "/api/bugs" && request.method === "GET") {
      const auth = await checkAdminAuthWithRateLimit(request, env);
      if (!auth.ok) return auth.response;
      const store = await loadBugStore(env);
      return jsonResp(summarizeBugsForAdmin(store));
    }

    // 5. 普通用户提交新反馈（先限流防畸形 JSON 绕过，再做请求体 4MB 上限解析 + 图片 MIME/魔数强校验）
    if (path === "/api/bugs" && request.method === "POST") {
      const ip = getClientIp(request);
      const rl = await hitRateLimit(env, "submit", ip, 12, 600);
      if (!rl.allowed) {
        return jsonResp(
          { ok: false, error: "提交过于频繁，请稍后再试" },
          429,
          { "Retry-After": String(rl.retryAfter) }
        );
      }
      const parsed = await readJsonBodyWithLimit(request, MAX_REQUEST_BODY_BYTES);
      if (!parsed.ok) {
        return jsonResp({ ok: false, error: parsed.error }, parsed.status);
      }
      const body = parsed.body;
      const title = sanitizeStr(body.title, 180);
      const description = sanitizeStr(body.description, 4000);
      const category = sanitizeStr(body.category, 40) || "功能异常";
      const contact = sanitizeStr(body.contact, 120);
      const version = sanitizeStr(body.version, 32) || defaultVer;
      const osInfo = sanitizeStr(body.osInfo, 180);
      const reporterId = sanitizeStr(
        request.headers.get("X-Reporter-Id") ||
          request.headers.get("X-MacDock-Reporter") ||
          body.reporterId ||
          "",
        64
      );
      const reporterTag = makeReporterTag(reporterId, body.reporterTag);

      const rawImages = Array.isArray(body.images) ? body.images.slice(0, 3) : [];
      if (!title && !description && rawImages.length === 0) {
        return jsonResp({ ok: false, error: "请填写问题描述或添加截图" }, 400);
      }

      const store = await loadBugStore(env);
      const nextSeq = Number(store.latestSeq || 0) + 1;
      const bugId = "bug_" + nextSeq + "_" + crypto.randomUUID().replace(/-/g, "").slice(0, 10);

      const savedImages = [];
      for (let i = 0; i < rawImages.length; i++) {
        const img = rawImages[i];
        if (!img || typeof img !== "object" || typeof img.dataBase64 !== "string") continue;
        if (img.dataBase64.length < 32 || img.dataBase64.length > 960 * 1024) continue;
        const declaredMime = sanitizeStr(img.mime, 40).toLowerCase();
        if (declaredMime && !ALLOWED_IMAGE_MIMES.has(declaredMime)) continue;
        const imgId = bugId + "_img" + i;
        try {
          const bytes = decodeBase64ToBytes(img.dataBase64);
          if (bytes.byteLength < 12 || bytes.byteLength > 720 * 1024) continue;
          const detectedMime = detectImageMimeFromMagic(bytes);
          if (!detectedMime || !ALLOWED_IMAGE_MIMES.has(detectedMime)) continue;
          await env.BUGS_KV.put(KV_IMG_PREFIX + imgId, bytes, {
            expirationTtl: 180 * 24 * 3600,
            metadata: { mime: detectedMime },
          });
          savedImages.push(imgId);
        } catch {
          // 跳过异常或非法格式图片
        }
      }

      if (!title && !description && savedImages.length === 0) {
        return jsonResp({ ok: false, error: "请填写问题描述或上传有效的 JPG/PNG/WebP 截图" }, 400);
      }

      const entry = {
        id: bugId,
        seq: nextSeq,
        reporterId,
        reporterTag,
        category,
        title: title || (description ? description.slice(0, 36) : "截图问题反馈"),
        description: description || title,
        contact,
        version,
        osInfo,
        status: "open",
        adminReply: "",
        repliedAt: "",
        fixedVersion: "",
        createdAt: new Date().toISOString(),
        images: savedImages,
      };

      store.latestSeq = nextSeq;
      store.items.unshift(entry);
      if (store.items.length > 300) store.items.length = 300;
      await Promise.all([
        saveBugStore(env, store),
        reporterId ? upsertReporterLedgerItem(env, reporterId, entry) : Promise.resolve(),
      ]);

      return jsonResp({
        ok: true,
        id: bugId,
        seq: nextSeq,
        reporterTag,
        imageCount: savedImages.length,
      });
    }

    // 6. 管理员处理操作（含一键「BUG已修复」回复并同步写入反馈人专属账本；delete 级联删除图片与账本项）
    if (path === "/api/bugs/action" && request.method === "POST") {
      const auth = await checkAdminAuthWithRateLimit(request, env);
      if (!auth.ok) return auth.response;
      const parsed = await readJsonBodyWithLimit(request, MAX_REQUEST_BODY_BYTES);
      if (!parsed.ok) {
        return jsonResp({ ok: false, error: parsed.error }, parsed.status);
      }
      const body = parsed.body;
      const action = sanitizeStr(body.action, 32);
      const id = sanitizeStr(body.id, 80);
      const store = await loadBugStore(env);

      if (action === "reply_fixed") {
        const replyText = sanitizeStr(body.reply, 400) || "BUG已修复";
        const fixedVersion = sanitizeStr(body.fixedVersion, 32) || defaultVer;
        const nowIso = new Date().toISOString();
        for (const it of store.items) {
          if (it && it.id === id) {
            it.status = "resolved";
            it.adminReply = replyText;
            it.fixedVersion = fixedVersion;
            it.repliedAt = nowIso;
            if (it.reporterId) {
              await upsertReporterLedgerItem(env, it.reporterId, it);
            }
            break;
          }
        }
      } else if (action === "resolve") {
        for (const it of store.items) {
          if (it && it.id === id) {
            it.status = "resolved";
            if (it.reporterId) await upsertReporterLedgerItem(env, it.reporterId, it);
            break;
          }
        }
      } else if (action === "reopen") {
        for (const it of store.items) {
          if (it && it.id === id) {
            it.status = "open";
            if (it.reporterId) await upsertReporterLedgerItem(env, it.reporterId, it);
            break;
          }
        }
      } else if (action === "delete") {
        const target = store.items.find((it) => it && it.id === id);
        store.items = store.items.filter((it) => it && it.id !== id);
        if (target) {
          const cleanupTasks = [];
          if (Array.isArray(target.images)) {
            for (const imgId of target.images) {
              if (typeof imgId === "string" && imgId) {
                cleanupTasks.push(env.BUGS_KV.delete(KV_IMG_PREFIX + imgId));
                cleanupTasks.push(env.BUGS_KV.delete(KV_IMG_ALT_PREFIX + imgId));
              }
            }
          }
          if (target.reporterId) {
            cleanupTasks.push(removeReporterLedgerItem(env, target.reporterId, id));
          }
          if (cleanupTasks.length > 0) {
            await Promise.allSettled(cleanupTasks);
          }
        }
      } else if (action === "clear_resolved") {
        for (const it of store.items) {
          if (it && it.status === "resolved" && it.reporterId) {
            await upsertReporterLedgerItem(env, it.reporterId, it);
          }
        }
        store.items = store.items.filter((it) => it && it.status !== "resolved");
      } else {
        return jsonResp({ ok: false, error: "unknown action" }, 400);
      }

      await saveBugStore(env, store);
      return jsonResp(summarizeBugsForAdmin(store));
    }

    // 7. 管理员查看反馈截图（同时兼容旧前缀 img: 与新前缀 bug_img:，强 MIME 白名单 + nosniff + sandbox CSP）
    if (path.startsWith("/api/bugs/image/") && request.method === "GET") {
      const auth = await checkAdminAuthWithRateLimit(request, env);
      if (!auth.ok) return auth.response;

      let decoded = "";
      try {
        decoded = decodeURIComponent(path.slice("/api/bugs/image/".length));
      } catch {
        return jsonResp({ ok: false, error: "invalid image id encoding" }, 400);
      }
      const imgId = sanitizeStr(decoded, 120);
      if (!imgId || !/^[0-9A-Za-z._-]+$/.test(imgId) || imgId.includes("..")) {
        return jsonResp({ ok: false, error: "invalid image id" }, 400);
      }

      let res = await env.BUGS_KV.getWithMetadata(KV_IMG_PREFIX + imgId, { type: "arrayBuffer" });
      if (!res || !res.value) {
        res = await env.BUGS_KV.getWithMetadata(KV_IMG_ALT_PREFIX + imgId, { type: "arrayBuffer" });
      }
      if (!res || !res.value) return jsonResp({ ok: false, error: "not found" }, 404);

      const bytes = new Uint8Array(res.value);
      const detectedMime = detectImageMimeFromMagic(bytes);
      const metaMime = sanitizeStr(res.metadata && res.metadata.mime, 40).toLowerCase();
      const safeMime =
        detectedMime && ALLOWED_IMAGE_MIMES.has(detectedMime)
          ? detectedMime
          : (ALLOWED_IMAGE_MIMES.has(metaMime) && detectedMime ? metaMime : null);
      if (!safeMime) {
        return jsonResp({ ok: false, error: "unsupported media type" }, 415);
      }

      return new Response(res.value, {
        status: 200,
        headers: {
          "Content-Type": safeMime,
          "Cache-Control": "private, max-age=3600",
          "X-Content-Type-Options": "nosniff",
          "Content-Security-Policy": "default-src 'none'; sandbox",
        },
      });
    }

    return jsonResp({ ok: false, error: "not found" }, 404);
  },
};
