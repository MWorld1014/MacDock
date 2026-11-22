(() => {
  const frame = document.getElementById("desktopFrame");
  const filterOverlay = document.getElementById("screenFilterOverlay");
  const popover = document.getElementById("stagePopover");
  const launchpad = document.getElementById("launchpadOverlay");
  const lpGrid = document.getElementById("lpGrid");
  const lpSearch = document.getElementById("lpSearchInput");
  const lpToast = document.getElementById("lpToast");
  const switcherModal = document.getElementById("stageSwitcherModal");
  const widgetsLayer = document.getElementById("widgetsLayer");
  const stage3dStrip = document.getElementById("stage3dStrip");
  const demoIsland = document.getElementById("demoIsland");
  const diText = document.getElementById("diText");
  const dock = document.getElementById("interactiveDock");
  const dockPinnedGroup = document.getElementById("dockPinnedGroup");
  const dockMusicSlot = document.getElementById("dockMusicSlot");
  const musicHoverCard = document.getElementById("musicHoverCard");
  const notifUnreadDot = document.getElementById("notifUnreadDot");

  const state = {
    activePanel: null,
    widgetsOn: true,
    stage3dOn: true,
    islandNotch: false,
    wifiOn: true,
    wifiSsid: "CMCC-GtKR-5G",
    btOn: true,
    darkMode: true,
    nightShift: false,
    trueTone: false,
    brightness: 100,
    refreshHz: 120,
    volume: 72,
    playing: true,
    trackIndex: 0,
    lyricIndex: 0,
    pinnedIds: ["finder", "terminal", "notes", "music", "settings"],
    notifications: [
      { id: 1, app: "MacDock 3.1", time: "刚刚", title: "灵动岛与液态玻璃已就绪", body: "开启灵动岛独占通知后，通知仅从灵动岛弹出，右上角绝不重复弹窗。" },
      { id: 2, app: "微信", time: "2 分钟前", title: "爱运动的Cc", body: "晚上 8 点一起夜跑 5 公里，配速 530 走起！" }
    ]
  };

  const allApps = [
    { id: "finder", name: "访达 (资源管理器)", py: "fd", short: "😊", grad: "linear-gradient(135deg,#38bdf8,#2563eb)" },
    { id: "terminal", name: "终端 (Terminal)", py: "zd", short: ">_", grad: "linear-gradient(135deg,#1e293b,#09090b)" },
    { id: "notes", name: "备忘录 (记事本)", py: "bwl", short: "📝", grad: "linear-gradient(135deg,#fde047,#eab308)" },
    { id: "music", name: "网易云音乐", py: "wyyyy", short: "♪", grad: "linear-gradient(135deg,#fb7185,#e11d48)" },
    { id: "settings", name: "系统设置", py: "xtsz", short: "⚙️", grad: "linear-gradient(135deg,#94a3b8,#475569)" },
    { id: "paint", name: "画图 (ArtStudio)", py: "ht", short: "🎨", grad: "linear-gradient(135deg,#38bdf8,#6366f1)" },
    { id: "calc", name: "计算器", py: "jsq", short: "±", grad: "linear-gradient(135deg,#fb923c,#ea580c)" },
    { id: "wechat", name: "微信", py: "wx", short: "微", grad: "linear-gradient(135deg,#4ade80,#16a34a)" },
    { id: "vscode", name: "VS Code", py: "vsc", short: "VS", grad: "linear-gradient(135deg,#3b82f6,#1d4ed8)" },
    { id: "photos", name: "照片", py: "zp", short: "✿", grad: "linear-gradient(135deg,#c084fc,#ec4899)" }
  ];

  const tracks = [
    {
      title: "Gasolina Slow", artist: "RANGE / NENX · 网易云音乐", color: "linear-gradient(135deg,#e11d48,#881337)",
      lyrics: ["♪ 网易云双引擎实时 LRC 时间轴歌词同步", "♪ 点击 Dock 音乐胶囊直接调起网易云音乐", "♪ 灵动岛与桌面黑胶唱片同步滚动歌词"]
    },
    {
      title: "晴天", artist: "周杰伦 · 网易云音乐", color: "linear-gradient(135deg,#ff375f,#ff6b81)",
      lyrics: ["故事的小黄花 从出生那年就飘着", "刮风这天 我试过握着你手", "但偏偏 雨渐渐 大到我看你不见"]
    },
    {
      title: "夜曲", artist: "周杰伦 · QQ 音乐", color: "linear-gradient(135deg,#5e5ce6,#bf5af2)",
      lyrics: ["一群嗜血的蚂蚁 被腐肉所吸引", "为你弹奏肖邦的夜曲 纪念我死去的爱情", "跟夜风一样的声音 心碎的很好听"]
    }
  ];

  function updateClock() {
    const now = new Date();
    const hh = String(now.getHours()).padStart(2, "0");
    const mm = String(now.getMinutes()).padStart(2, "0");
    const days = ["周日", "周一", "周二", "周三", "周四", "周五", "周六"];
    const dateStr = `${now.getMonth() + 1}月${now.getDate()}日 ${days[now.getDay()]}`;
    const mbClock = document.getElementById("liveClockText");
    const wTime = document.getElementById("widgetTime");
    const wDate = document.getElementById("widgetDate");
    if (mbClock) mbClock.textContent = `${dateStr} ${hh}:${mm}`;
    if (wTime) wTime.textContent = `${hh}:${mm}`;
    if (wDate) wDate.textContent = dateStr;

    const hrDeg = ((now.getHours() % 12) + now.getMinutes() / 60) * 30;
    const minDeg = (now.getMinutes() + now.getSeconds() / 60) * 6;
    const secDeg = now.getSeconds() * 6;
    const hEl = document.getElementById("clockHour");
    const mEl = document.getElementById("clockMin");
    const sEl = document.getElementById("clockSec");
    if (hEl) hEl.style.transform = `rotate(${hrDeg}deg)`;
    if (mEl) mEl.style.transform = `rotate(${minDeg}deg)`;
    if (sEl) sEl.style.transform = `rotate(${secDeg}deg)`;
  }

  function applyDisplayVisuals() {
    frame.classList.toggle("is-light", !state.darkMode);
    const dimAlpha = ((100 - state.brightness) / 100) * 0.62;
    if (state.nightShift) {
      filterOverlay.style.background = `rgba(255, 166, 68, ${0.18 + dimAlpha * 0.15})`;
      filterOverlay.style.boxShadow = `inset 0 0 0 9999px rgba(0, 0, 0, ${dimAlpha})`;
    } else if (state.trueTone) {
      filterOverlay.style.background = `rgba(255, 220, 175, 0.08)`;
      filterOverlay.style.boxShadow = `inset 0 0 0 9999px rgba(0, 0, 0, ${dimAlpha})`;
    } else {
      filterOverlay.style.background = "transparent";
      filterOverlay.style.boxShadow = `inset 0 0 0 9999px rgba(0, 0, 0, ${dimAlpha})`;
    }
  }

  function renderDockPinned() {
    dockPinnedGroup.innerHTML = "";
    state.pinnedIds.forEach((id) => {
      const app = allApps.find((a) => a.id === id);
      if (!app) return;
      const btn = document.createElement("button");
      btn.className = "dock-icon";
      btn.dataset.label = app.name;
      btn.innerHTML = `<span class="di-box" style="background:${app.grad}">${app.short}</span>`;
      dockPinnedGroup.appendChild(btn);
    });
  }

  function renderLaunchpad() {
    const q = (lpSearch.value || "").trim().toLowerCase();
    lpGrid.innerHTML = "";
    allApps
      .filter((a) => !q || a.name.toLowerCase().includes(q) || a.py.includes(q))
      .forEach((app) => {
        const isPinned = state.pinnedIds.includes(app.id);
        const tile = document.createElement("div");
        tile.className = "lp-tile";
        tile.dataset.launchId = app.id;
        tile.title = "单击启动演示 · 右键打开菜单（打开 / 所在位置 / 卸载）";
        tile.innerHTML = `
          <div class="lp-app-ic" style="background:${app.grad}">${app.short}${isPinned ? '<span class="lp-pinned-dot" title="已固定到 Dock"></span>' : ""}</div>
          <div class="lp-app-name">${app.name}</div>
          <button class="lp-pin-btn ${isPinned ? "pinned" : ""}" data-pin-id="${app.id}">
            ${isPinned ? "已固定" : "+ 固定"}
          </button>
        `;
        lpGrid.appendChild(tile);
      });
  }

  function renderMusic() {
    const t = tracks[state.trackIndex];
    const curL = t.lyrics[state.lyricIndex % t.lyrics.length];
    const nextL = t.lyrics[(state.lyricIndex + 1) % t.lyrics.length];
    document.getElementById("dmTitle").textContent = `${t.title}`;
    document.getElementById("dmLyric").textContent = curL;
    document.getElementById("dmArt").style.background = t.color;
    document.getElementById("dmDot").style.opacity = state.playing ? "1" : "0.25";
    document.getElementById("mhArt").style.background = t.color;
    document.getElementById("mhTitle").textContent = t.title;
    document.getElementById("mhArtist").textContent = t.artist;
    document.getElementById("mhLyricCur").textContent = curL;
    document.getElementById("mhLyricNext").textContent = nextL;
    document.getElementById("mhProgFill").style.width = `${26 + ((state.lyricIndex % t.lyrics.length) * 28)}%`;
    if (!demoIsland.classList.contains("is-expanded")) {
      diText.textContent = `${t.title} · ${curL.replace(/^♪\s*/, "")}`;
    }
  }

  function pushIslandDemoNotification() {
    demoIsland.classList.add("is-expanded");
    diText.textContent = "🔔 灵动岛独占通知：微信 · 今晚 8 点夜跑 5 公里！（右上角不再重复弹窗）";
    setTimeout(() => {
      demoIsland.classList.remove("is-expanded");
      renderMusic();
    }, 3400);
  }

  function closeAllOverlays() {
    state.activePanel = null;
    popover.hidden = true;
    launchpad.hidden = true;
    switcherModal.hidden = true;
  }

  function openPanel(kind) {
    if (state.activePanel === kind && !popover.hidden) {
      closeAllOverlays();
      return;
    }
    closeAllOverlays();
    state.activePanel = kind;
    popover.hidden = false;
    renderPopover();
  }

  function renderPopover() {
    const k = state.activePanel;
    if (!k) return;

    if (k === "battery") {
      popover.innerHTML = `
        <div class="pop-head">
          <span class="pop-title">电池与充电详情</span>
          <span style="font-weight:800;color:#30d158;font-size:15px">86%</span>
        </div>
        <div class="pop-card">
          <div style="font-weight:700;margin-bottom:4px">电源状态：正在使用交流电源快充</div>
          <div style="font-size:12px;color:#7cc4ff;margin-bottom:8px">⚡ 预计充满还需 24 分钟 · 实时功率 42.6 W</div>
          <div class="w-bar"><div class="w-bar-fill green" style="width:86%"></div></div>
          <div style="font-size:11px;opacity:.68;margin-top:8px">当前容量 61,800 / 71,800 mWh · 电池图标内已开启数字电量显示</div>
        </div>
      `;
      return;
    }

    if (k === "cc") {
      popover.innerHTML = `
        <div class="pop-head"><span class="pop-title">液态玻璃控制中心 (v3.1)</span><span style="font-size:11px;opacity:.65">Liquid Glass</span></div>
        <div class="pop-card">
          <div class="pop-row" data-action="open-wifi">
            <div class="pop-row-left"><span class="circle-ic ${state.wifiOn ? "on" : ""}">W</span><div><div style="font-weight:600">Wi-Fi</div><div style="font-size:11px;opacity:.68">${state.wifiOn ? state.wifiSsid : "已关闭"}</div></div></div><span>›</span>
          </div>
          <div class="pop-row" data-action="open-bt">
            <div class="pop-row-left"><span class="circle-ic ${state.btOn ? "on" : ""}">ᛒ</span><div><div style="font-weight:600">蓝牙</div><div style="font-size:11px;opacity:.68">${state.btOn ? "AirPods Pro" : "已关闭"}</div></div></div><span>›</span>
          </div>
        </div>
        <div class="mode-3grid">
          <button class="mode-btn" data-pop="toggle-dark">
            <span class="circle-ic ${state.darkMode ? "on" : ""}">◐</span>
            <span>深色外观</span>
          </button>
          <button class="mode-btn" data-pop="toggle-night">
            <span class="circle-ic ${state.nightShift ? "amber" : ""}">☀</span>
            <span>夜览护眼</span>
          </button>
          <button class="mode-btn" data-action="open-battery">
            <span class="circle-ic cyan">86%</span>
            <span>充满时间</span>
          </button>
        </div>
        <div class="pop-card">
          <div style="display:flex;justify-content:space-between;font-weight:600"><span>显示器亮度</span><span>${state.brightness}%</span></div>
          <div class="mac-slider-wrap"><input type="range" min="25" max="100" value="${state.brightness}" class="mac-range" id="demoBriRange"/></div>
        </div>
        <div class="pop-card">
          <div style="display:flex;justify-content:space-between;font-weight:600"><span>声音</span><span>${state.volume}%</span></div>
          <div class="mac-slider-wrap"><input type="range" min="0" max="100" value="${state.volume}" class="mac-range" id="demoVolRange"/></div>
        </div>
      `;
      const bri = document.getElementById("demoBriRange");
      if (bri) bri.addEventListener("input", (e) => { state.brightness = Number(e.target.value); applyDisplayVisuals(); renderPopover(); });
      const vr = document.getElementById("demoVolRange");
      if (vr) vr.addEventListener("input", (e) => { state.volume = Number(e.target.value); renderPopover(); });
      return;
    }

    if (k === "wifi") {
      const nets = ["CMCC-GtKR-5G", "Studio-WiFi6E", "Home-5G"];
      popover.innerHTML = `
        <div class="pop-head">
          <span class="pop-title">Wi-Fi</span>
          <button class="mac-switch ${state.wifiOn ? "on" : ""}" data-pop="toggle-wifi" aria-label="开关 Wi-Fi"></button>
        </div>
        ${state.wifiOn ? nets.map((n) => `
          <div class="pop-row" data-wifi-ssid="${n}">
            <div class="pop-row-left"><span class="circle-ic ${n === state.wifiSsid ? "on" : ""}">W</span><span>${n}</span></div>
            <span style="font-size:11px;opacity:.7">${n === state.wifiSsid ? "已连接" : "点击连接"}</span>
          </div>
        `).join("") : `<div class="pop-card" style="text-align:center;padding:20px;opacity:.7">Wi-Fi 已关闭</div>`}
      `;
      return;
    }

    if (k === "notif") {
      notifUnreadDot.style.display = state.notifications.length ? "block" : "none";
      popover.innerHTML = `
        <div class="pop-head">
          <span class="pop-title">右上角通知中心 (${state.notifications.length})</span>
          <button class="small-btn danger" data-pop="clear-notifs">全部清除</button>
        </div>
        ${state.notifications.length ? state.notifications.map((n) => `
          <div class="notif-card">
            <div class="notif-app">${n.app} · ${n.time}</div>
            <div class="notif-title">${n.title}</div>
            <div class="notif-body">${n.body}</div>
            <button class="notif-x" data-dismiss-notif="${n.id}">×</button>
          </div>
        `).join("") : `<div class="pop-card" style="text-align:center;padding:24px;opacity:.72">已清空全部系统通知</div>`}
      `;
      return;
    }

    if (k === "tray") {
      popover.innerHTML = `
        <div class="pop-head"><span class="pop-title">后台运行应用（纯白图标风格）</span></div>
        <div class="pop-card">
          <div class="pop-row"><div class="pop-row-left"><span class="circle-ic">W</span><span>WorkBuddy · 点击唤起主窗口</span></div></div>
          <div class="pop-row"><div class="pop-row-left"><span class="circle-ic">K</span><span>KeyBuddy · 点击唤起主窗口</span></div></div>
          <div class="pop-row"><div class="pop-row-left"><span class="circle-ic">微</span><span>微信 · 后台常驻运行中</span></div></div>
          <div class="pop-row"><div class="pop-row-left"><span class="circle-ic">⚡</span><span>Clash Verge · 系统代理中</span></div></div>
        </div>
      `;
      return;
    }

    if (k === "power") {
      popover.innerHTML = `
        <div class="pop-head"><span class="pop-title">电源中心 · 爱运动的Cc</span></div>
        <div class="pop-card">
          <div class="pop-row" data-pop="power-msg"><span>🔒 锁定屏幕</span><span style="opacity:.6">Win+L</span></div>
          <div class="pop-row" data-pop="power-msg"><span>🌙 睡眠</span><span style="opacity:.6">低功耗</span></div>
          <div class="pop-row" data-pop="power-msg" style="color:#ff8580"><span>↻ 重新启动…</span><span style="opacity:.7">二次确认</span></div>
          <div class="pop-row" data-pop="power-msg" style="color:#ff6961"><span>⏻ 关机…</span><span style="opacity:.7">二次确认</span></div>
        </div>
      `;
    }
  }

  dock.addEventListener("mousemove", (e) => {
    dock.querySelectorAll(".dock-icon").forEach((ic) => {
      const r = ic.getBoundingClientRect();
      const cx = r.left + r.width / 2;
      const dist = Math.abs(e.clientX - cx);
      const scale = 1 + 0.56 * Math.exp(-(dist * dist) / (2 * 64 * 64));
      ic.style.transform = `scale(${scale.toFixed(3)}) translateY(${-((scale - 1) * 14).toFixed(1)}px)`;
    });
  });
  dock.addEventListener("mouseleave", () => {
    dock.querySelectorAll(".dock-icon").forEach((ic) => { ic.style.transform = ""; });
  });

  demoIsland.addEventListener("click", pushIslandDemoNotification);

  let hideMusicTimer = null;
  function showMusicCard() { clearTimeout(hideMusicTimer); musicHoverCard.hidden = false; }
  function scheduleHideMusic() { clearTimeout(hideMusicTimer); hideMusicTimer = setTimeout(() => { musicHoverCard.hidden = true; }, 220); }
  dockMusicSlot.addEventListener("mouseenter", showMusicCard);
  dockMusicSlot.addEventListener("mouseleave", scheduleHideMusic);
  musicHoverCard.addEventListener("mouseenter", showMusicCard);
  musicHoverCard.addEventListener("mouseleave", scheduleHideMusic);

  document.getElementById("mhPrevBtn").addEventListener("click", () => {
    state.trackIndex = (state.trackIndex + tracks.length - 1) % tracks.length;
    state.lyricIndex = 0;
    renderMusic();
  });
  document.getElementById("mhNextBtn").addEventListener("click", () => {
    state.trackIndex = (state.trackIndex + 1) % tracks.length;
    state.lyricIndex = 0;
    renderMusic();
  });
  document.getElementById("mhPlayBtn").addEventListener("click", () => {
    state.playing = !state.playing;
    renderMusic();
  });

  document.addEventListener("click", (e) => {
    const actEl = e.target.closest("[data-action]");
    if (actEl) {
      const act = actEl.dataset.action;
      if (act === "open-wifi") openPanel("wifi");
      else if (act === "open-cc") openPanel("cc");
      else if (act === "open-battery") openPanel("battery");
      else if (act === "open-notif") openPanel("notif");
      else if (act === "open-tray") openPanel("tray");
      else if (act === "open-power") openPanel("power");
      else if (act === "toggle-island-style") {
        state.islandNotch = !state.islandNotch;
        demoIsland.classList.toggle("is-notch", state.islandNotch);
        actEl.textContent = state.islandNotch ? "灵动岛：刘海屏模式" : "灵动岛：胶囊模式";
      } else if (act === "push-island-notif") {
        pushIslandDemoNotification();
      } else if (act === "toggle-stage3d") {
        state.stage3dOn = !state.stage3dOn;
        stage3dStrip.classList.toggle("is-hidden", !state.stage3dOn);
        actEl.classList.toggle("is-active", state.stage3dOn);
        actEl.textContent = state.stage3dOn ? "3D 台前调度：开" : "3D 台前调度：关";
      } else if (act === "open-launchpad") {
        const wasHidden = launchpad.hidden;
        closeAllOverlays();
        if (wasHidden) {
          launchpad.hidden = false;
          lpToast.textContent = "";
          renderLaunchpad();
          lpSearch.focus();
        }
      } else if (act === "toggle-widgets") {
        state.widgetsOn = !state.widgetsOn;
        widgetsLayer.classList.toggle("is-hidden", !state.widgetsOn);
        actEl.classList.toggle("is-active", state.widgetsOn);
      } else if (act === "close-all") {
        closeAllOverlays();
      }
      return;
    }

    const pinBtn = e.target.closest("[data-pin-id]");
    if (pinBtn) {
      const id = pinBtn.dataset.pinId;
      const app = allApps.find((a) => a.id === id);
      const idx = state.pinnedIds.indexOf(id);
      if (idx >= 0) {
        state.pinnedIds.splice(idx, 1);
        lpToast.textContent = `已从 Dock 取消固定「${app.name}」`;
      } else {
        state.pinnedIds.push(id);
        lpToast.textContent = `已固定「${app.name}」到 Dock`;
      }
      renderDockPinned();
      renderLaunchpad();
      return;
    }

    const launchTile = e.target.closest("[data-launch-id]");
    if (launchTile) {
      const app = allApps.find((a) => a.id === launchTile.dataset.launchId);
      if (app) {
        lpToast.textContent = `🚀 网页交互演示：桌面版 MacDock 中单击将立即启动「${app.name}」，右键可打开文件位置或卸载`;
      }
      return;
    }

    const popBtn = e.target.closest("[data-pop]");
    if (popBtn) {
      const p = popBtn.dataset.pop;
      if (p === "toggle-wifi") state.wifiOn = !state.wifiOn;
      else if (p === "toggle-dark") { state.darkMode = !state.darkMode; applyDisplayVisuals(); }
      else if (p === "toggle-night") { state.nightShift = !state.nightShift; applyDisplayVisuals(); }
      else if (p === "clear-notifs") { state.notifications = []; notifUnreadDot.style.display = "none"; }
      else if (p === "power-msg") { closeAllOverlays(); return; }
      renderPopover();
      return;
    }

    const wifiRow = e.target.closest("[data-wifi-ssid]");
    if (wifiRow) {
      state.wifiSsid = wifiRow.dataset.wifiSsid;
      renderPopover();
      return;
    }

    const disBtn = e.target.closest("[data-dismiss-notif]");
    if (disBtn) {
      const id = Number(disBtn.dataset.dismissNotif);
      state.notifications = state.notifications.filter((n) => n.id !== id);
      renderPopover();
      return;
    }

    const copyBtn = e.target.closest("[data-copy]");
    if (copyBtn) {
      const target = document.getElementById(copyBtn.dataset.copy);
      if (target && navigator.clipboard) {
        navigator.clipboard.writeText(target.textContent.trim()).then(() => {
          copyBtn.textContent = "已复制";
          setTimeout(() => { copyBtn.textContent = "复制"; }, 1600);
        });
      }
    }
  });

  lpSearch.addEventListener("input", renderLaunchpad);

  setInterval(() => {
    if (state.playing) {
      state.lyricIndex = (state.lyricIndex + 1) % tracks[state.trackIndex].lyrics.length;
      renderMusic();
    }
  }, 3200);

  updateClock();
  setInterval(updateClock, 1000);
  renderDockPinned();
  renderMusic();
  applyDisplayVisuals();
})();
