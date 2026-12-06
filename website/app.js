(() => {
  /* ---------------- 1. 极简 ~2.8 秒开场揭幕控制 ---------------- */
  const introEl = document.getElementById("cinematicIntro");
  const introSkipBtn = document.getElementById("introSkipBtn");

  function dismissIntro() {
    if (!introEl || introEl.classList.contains("is-leaving")) return;
    introEl.classList.add("is-leaving");
    setTimeout(() => {
      if (introEl && introEl.parentNode) introEl.hidden = true;
    }, 660);
  }

  if (introEl) {
    const prefersReduced =
      window.matchMedia && window.matchMedia("(prefers-reduced-motion: reduce)").matches;
    if (prefersReduced) {
      introEl.hidden = true;
    } else {
      setTimeout(dismissIntro, 1450);
    }
  }
  if (introSkipBtn) introSkipBtn.addEventListener("click", dismissIntro);

  /* ---------------- 2. 新版 4.0.0 影院宣传片槽位（预留就绪 + 一键启用原声配乐） ---------------- */
  const promoCinemaFrame = document.getElementById("promoCinemaFrame");
  const promoVideoEl = document.getElementById("promoVideoEl");
  const promoPlaceholderOverlay = document.getElementById("promoPlaceholderOverlay");
  const unmutePromoBtn = document.getElementById("unmutePromoBtn");
  const pvsToggleSoundBtn = document.getElementById("pvsToggleSoundBtn");
  if (promoVideoEl) {
    const hasVideoSource =
      promoCinemaFrame &&
      promoCinemaFrame.dataset.videoReady === "true" &&
      promoVideoEl.querySelector("source[src]");
    if (hasVideoSource) {
      if (promoPlaceholderOverlay) promoPlaceholderOverlay.hidden = true;
      promoCinemaFrame.classList.remove("cinema-frame-reserved");
      promoVideoEl.autoplay = true;
      promoVideoEl.muted = true;
      promoVideoEl.loop = true;
      promoVideoEl.play().catch(() => {});
      const syncPromoSoundLabel = () => {
        const isMuted = promoVideoEl.muted || promoVideoEl.volume === 0;
        if (unmutePromoBtn) {
          unmutePromoBtn.hidden = false;
          unmutePromoBtn.textContent = isMuted
            ? "🔇 已静音（点击开启配乐）"
            : "🔊 原声配乐播放中";
        }
        if (pvsToggleSoundBtn) {
          pvsToggleSoundBtn.textContent = isMuted
            ? "🔊 开启原声配乐"
            : "🔇 静音播放";
        }
      };
      const togglePromoSound = () => {
        const isMuted = promoVideoEl.muted || promoVideoEl.volume === 0;
        if (isMuted) {
          promoVideoEl.muted = false;
          if (promoVideoEl.volume === 0 || promoVideoEl.volume === 1) {
            promoVideoEl.volume = 0.88;
          }
          promoVideoEl.play().catch(() => {});
        } else {
          promoVideoEl.muted = true;
        }
        syncPromoSoundLabel();
      };
      if (unmutePromoBtn) unmutePromoBtn.addEventListener("click", togglePromoSound);
      if (pvsToggleSoundBtn) pvsToggleSoundBtn.addEventListener("click", togglePromoSound);
      promoVideoEl.addEventListener("volumechange", syncPromoSoundLabel);
      syncPromoSoundLabel();
    } else {
      promoVideoEl.controls = false;
      if (unmutePromoBtn) unmutePromoBtn.hidden = true;
      if (promoPlaceholderOverlay) promoPlaceholderOverlay.hidden = false;
    }
  }

  /* ---------------- 3. 手机端导航抽屉 ---------------- */
  const mobileMenuBtn = document.getElementById("mobileMenuBtn");
  const mobileDrawer = document.getElementById("mobileDrawer");
  function setDrawerOpen(open) {
    if (!mobileDrawer || !mobileMenuBtn) return;
    mobileDrawer.hidden = !open;
    mobileMenuBtn.setAttribute("aria-expanded", open ? "true" : "false");
  }
  if (mobileMenuBtn) {
    mobileMenuBtn.addEventListener("click", () => {
      setDrawerOpen(mobileDrawer ? mobileDrawer.hidden : false);
    });
  }

  /* ---------------- 4. 桌面实时交互沙盒引擎 ---------------- */
  const frame = document.getElementById("desktopFrame");
  const filterOverlay = document.getElementById("screenFilterOverlay");
  const simMenuBar = document.getElementById("simMenuBar");
  const simFinderPosTxt = document.getElementById("simFinderPosTxt");
  const simImeBtn = document.getElementById("simImeBtn");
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
  const islandAppDroplet = document.getElementById("islandAppDroplet");
  const dropletGlyph = document.getElementById("dropletGlyph");
  const dock = document.getElementById("interactiveDock");
  const dockPinnedGroup = document.getElementById("dockPinnedGroup");
  const musicHoverCard = document.getElementById("musicHoverCard");
  const notifUnreadDot = document.getElementById("notifUnreadDot");

  /* 1% 线性光学毛玻璃实时滑杆（直接控制沙盒内 Finder 栏与 Dock！） */
  const heroOpacitySlider = document.getElementById("heroOpacitySlider");
  const heroOpacityVal = document.getElementById("heroOpacityVal");
  function syncLiveGlass() {
    const pct = heroOpacitySlider ? (Number(heroOpacitySlider.value) || 0) : 0;
    if (heroOpacityVal) heroOpacityVal.textContent = `${pct}%`;
    if (simMenuBar) {
      const isSidePos =
        simMenuBar.classList.contains("pos-left") || simMenuBar.classList.contains("pos-right");
      if (isSidePos && pct === 0) {
        // 侧边模式 0% 滑杆时清除内联覆盖，交由 CSS 侧边毛玻璃生效
        simMenuBar.style.removeProperty("background");
        simMenuBar.style.removeProperty("backdrop-filter");
        simMenuBar.classList.toggle("is-dark-ink-off", false);
      } else {
        const a = (pct / 100).toFixed(3);
        simMenuBar.style.background = pct === 0 ? "rgba(255,255,255,0)" : `rgba(14, 18, 28, ${a})`;
        simMenuBar.style.backdropFilter = pct === 0 ? "none" : `blur(${Math.round(8 + pct * 0.28)}px)`;
        simMenuBar.classList.toggle("is-dark-ink-off", pct > 36);
      }
    }
    if (dock) {
      const dockAlpha = (0.22 + (pct / 100) * 0.55).toFixed(3);
      dock.style.background = `rgba(236, 242, 250, ${dockAlpha})`;
    }
  }
  if (heroOpacitySlider && heroOpacityVal) {
    heroOpacitySlider.addEventListener("input", syncLiveGlass);
    syncLiveGlass();
  }

  /* 4K 壁纸画廊筛选 + 点击即刻换装上方沙盒桌面 */
  const wpTabs = document.querySelectorAll("[data-wp-filter]");
  const wpCards = document.querySelectorAll(".wp-card[data-cat]");
  wpTabs.forEach((tab) => {
    tab.addEventListener("click", () => {
      const cat = tab.dataset.wpFilter || "all";
      wpTabs.forEach((t) => t.classList.toggle("is-active", t === tab));
      wpCards.forEach((card) => {
        card.hidden = cat !== "all" && card.dataset.cat !== cat;
      });
    });
  });

  wpCards.forEach((card) => {
    card.addEventListener("click", () => {
      const fullUrl = card.dataset.wpFull;
      if (!fullUrl || !frame) return;
      wpCards.forEach((c) => c.classList.toggle("is-selected", c === card));
      frame.style.backgroundImage = `url("${fullUrl}")`;
      frame.scrollIntoView({ behavior: "smooth", block: "center" });
      showQuarkToast("✨ 已切换交互沙盒 4K 壁纸预览");
    });
  });

  const state = {
    activePanel: null,
    widgetsOn: true,
    finderPosIndex: 0,
    imeZh: true,
    wifiOn: true,
    wifiSsid: "Studio-WiFi7-5G",
    darkMode: true,
    nightShift: false,
    brightness: 100,
    playing: true,
    trackIndex: 0,
    lyricIndex: 0,
    wechatUnread: 1,
    dropletTimer: null,
    pinnedIds: ["finder", "chrome", "douyin", "wechat", "applemusic", "gemini", "qq"],
    notifications: [
      { id: 1, app: "微信", time: "刚刚", title: "设计工作室群", body: "刚截了张桌面，完全分不出是 Win 还是 Mac！" }
    ]
  };

  const allApps = [
    { id: "finder", name: "访达", py: "fd", short: "😊", grad: "linear-gradient(135deg,#38bdf8,#0284c7)" },
    { id: "chrome", name: "Chrome", py: "ch", short: "🌐", grad: "linear-gradient(135deg,#facc15,#ef4444)" },
    { id: "douyin", name: "抖音", py: "dy", short: "♪", grad: "linear-gradient(135deg,#18181b,#09090b)" },
    { id: "wechat", name: "微信", py: "wx", short: "微", grad: "linear-gradient(135deg,#22c55e,#16a34a)" },
    { id: "applemusic", name: "Apple Music", py: "am", short: "♫", grad: "linear-gradient(135deg,#fa2d48,#fb7185)" },
    { id: "gemini", name: "Gemini", py: "gm", short: "✦", grad: "linear-gradient(135deg,#3b82f6,#8b5cf6)" },
    { id: "qq", name: "QQ", py: "qq", short: "Q", grad: "linear-gradient(135deg,#0ea5e9,#2563eb)" },
    { id: "qianniu", name: "千牛工作台", py: "qn", short: "牛", grad: "linear-gradient(135deg,#f97316,#ea580c)" }
  ];

  const tracks = [
    {
      title: "MONTAGEM CORAL", artist: "Apple Music · 60ms 实时追词", color: "linear-gradient(135deg,#fa2d48,#ff6b81)",
      lyrics: ["MONTAGEM CORAL...", "Golden coastal light across the tide", "Every wave in crystal motion"]
    },
    {
      title: "晴天", artist: "周杰伦 · Apple Music 无损", color: "linear-gradient(135deg,#6366f1,#a855f7)",
      lyrics: ["故事的小黄花 从出生那年就飘着", "童年的荡秋千 随记忆一直晃到现在", "刮风这天 我试过握着你手"]
    }
  ];

  function copyTextSafe(text) {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      return navigator.clipboard.writeText(text).catch(() => fallbackCopy(text));
    }
    return Promise.resolve(fallbackCopy(text));
  }

  function fallbackCopy(text) {
    const ta = document.createElement("textarea");
    ta.value = text;
    ta.style.position = "fixed";
    ta.style.opacity = "0";
    document.body.appendChild(ta);
    ta.select();
    try { document.execCommand("copy"); } catch (_) {}
    document.body.removeChild(ta);
  }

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
    if (!filterOverlay) return;
    const dimAlpha = ((100 - state.brightness) / 100) * 0.55;
    filterOverlay.style.background = state.nightShift
      ? `rgba(255, 166, 68, ${0.15 + dimAlpha * 0.12})`
      : "transparent";
    filterOverlay.style.boxShadow = `inset 0 0 0 9999px rgba(0, 0, 0, ${dimAlpha})`;
  }

  function renderDockPinned(bounceId = "") {
    if (!dockPinnedGroup) return;
    dockPinnedGroup.innerHTML = "";
    state.pinnedIds.forEach((id) => {
      const app = allApps.find((a) => a.id === id);
      if (!app) return;
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "dock-icon" + (bounceId === id ? " is-bouncing" : "");
      btn.dataset.dockApp = id;
      btn.title = app.name;
      let badgeCount = 0;
      if (id === "douyin") badgeCount = 1;
      if (id === "wechat") badgeCount = state.wechatUnread;
      const badgeHtml = badgeCount > 0 ? `<span class="dock-badge">${badgeCount}</span>` : "";
      btn.innerHTML = `<span class="di-box" style="background:${app.grad}">${app.short}</span>${badgeHtml}`;
      dockPinnedGroup.appendChild(btn);
    });
  }

  function showIslandDroplet(glyph, bgGrad, bannerText) {
    if (!islandAppDroplet || !dropletGlyph) return;
    dropletGlyph.textContent = glyph;
    dropletGlyph.style.background = bgGrad;
    islandAppDroplet.hidden = false;
    if (diText) diText.textContent = bannerText;
    clearTimeout(state.dropletTimer);
    state.dropletTimer = setTimeout(() => {
      if (islandAppDroplet) islandAppDroplet.hidden = true;
      renderMusic();
    }, 5000);
  }

  function clearWeChatAttention() {
    state.wechatUnread = 0;
    if (islandAppDroplet) islandAppDroplet.hidden = true;
    clearTimeout(state.dropletTimer);
    renderDockPinned();
    renderMusic();
  }

  function renderLaunchpad() {
    if (!lpGrid) return;
    const q = ((lpSearch && lpSearch.value) || "").trim().toLowerCase();
    lpGrid.innerHTML = "";
    allApps
      .filter((a) => !q || a.name.toLowerCase().includes(q) || a.py.includes(q))
      .forEach((app) => {
        const isPinned = state.pinnedIds.includes(app.id);
        const tile = document.createElement("div");
        tile.className = "lp-tile";
        tile.dataset.launchId = app.id;
        tile.innerHTML = `
          <div class="lp-app-ic" style="background:${app.grad}">${app.short}</div>
          <div class="lp-app-name">${app.name}</div>
          <button type="button" class="lp-pin-btn" data-pin-id="${app.id}">${isPinned ? "已固定" : "+ 固定"}</button>
        `;
        lpGrid.appendChild(tile);
      });
  }

  function renderMusic() {
    const t = tracks[state.trackIndex];
    const curL = t.lyrics[state.lyricIndex % t.lyrics.length];
    const nextL = t.lyrics[(state.lyricIndex + 1) % t.lyrics.length];
    const setTxt = (id, val) => { const el = document.getElementById(id); if (el) el.textContent = val; };
    setTxt("mhTitle", t.title);
    setTxt("mhArtist", t.artist);
    setTxt("mhLyricCur", curL);
    setTxt("mhLyricNext", nextL);
    if (diText && (!islandAppDroplet || islandAppDroplet.hidden)) {
      diText.textContent = curL;
    }
  }

  function closeAllOverlays() {
    state.activePanel = null;
    if (popover) popover.hidden = true;
    if (launchpad) launchpad.hidden = true;
    if (switcherModal) switcherModal.hidden = true;
    if (musicHoverCard) musicHoverCard.hidden = true;
  }

  function openPanel(kind) {
    if (!popover) return;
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
    if (!popover || !state.activePanel) return;
    const k = state.activePanel;
    if (k === "battery") {
      popover.innerHTML = `<div class="pop-head"><span>电池状态</span><span style="color:#34d399">84%</span></div><div class="pop-card">静止态 0% CPU · 续航零损耗</div>`;
      return;
    }
    if (k === "wifi") {
      const nets = ["Studio-WiFi7-5G", "Home-5G", "iPhone-Hotspot"];
      popover.innerHTML = `
        <div class="pop-head"><span>Wi-Fi</span><button type="button" class="small-btn" data-pop="toggle-wifi">${state.wifiOn ? "开启" : "关闭"}</button></div>
        ${state.wifiOn ? nets.map((n) => `<div class="pop-row" data-wifi-ssid="${n}"><div class="pop-row-left"><span class="circle-ic ${n === state.wifiSsid ? "on" : ""}">W</span><span>${n}</span></div></div>`).join("") : ""}`;
      return;
    }
    if (k === "cc") {
      popover.innerHTML = `
        <div class="pop-head"><span>控制中心</span></div>
        <div class="mode-3grid">
          <button type="button" class="mode-btn" data-pop="toggle-night"><span class="circle-ic ${state.nightShift ? "amber" : ""}">☀</span><span>夜览</span></button>
          <button type="button" class="mode-btn" data-action="open-launchpad"><span class="circle-ic on">🚀</span><span>启动台</span></button>
          <button type="button" class="mode-btn" data-action="open-battery"><span class="circle-ic cyan">84%</span><span>电池</span></button>
        </div>
        <div class="pop-card">
          <div style="display:flex;justify-content:space-between;margin-bottom:4px"><span>亮度</span><span id="demoBriVal">${state.brightness}%</span></div>
          <input type="range" min="35" max="100" value="${state.brightness}" style="width:100%" id="demoBriRange" />
        </div>`;
      const bri = document.getElementById("demoBriRange");
      const briVal = document.getElementById("demoBriVal");
      if (bri) {
        bri.addEventListener("input", (e) => {
          state.brightness = Number(e.target.value);
          if (briVal) briVal.textContent = `${state.brightness}%`;
          applyDisplayVisuals();
        });
      }
      return;
    }
    if (k === "notif") {
      if (notifUnreadDot) notifUnreadDot.style.display = state.notifications.length ? "inline-block" : "none";
      popover.innerHTML = `
        <div class="pop-head"><span>通知中心</span><button type="button" class="small-btn" data-pop="clear-notifs">清空</button></div>
        ${state.notifications.length ? state.notifications.map((n) => `
          <div class="notif-card">
            <div class="notif-app">${n.app} · ${n.time}</div>
            <div class="notif-title">${n.title}</div>
            <div class="notif-body">${n.body}</div>
            <button type="button" class="notif-x" data-dismiss-notif="${n.id}">×</button>
          </div>`).join("") : `<div class="pop-card">无未读通知</div>`}`;
      return;
    }
    if (k === "tray") {
      popover.innerHTML = `
        <div class="pop-head"><span>全量系统托盘同步</span></div>
        <div class="pop-card">
          <div class="pop-row"><div class="pop-row-left"><span class="circle-ic on">牛</span><span>千牛 · 账号 1 (独立切回)</span></div></div>
          <div class="pop-row"><div class="pop-row-left"><span class="circle-ic amber">牛</span><span>千牛 · 账号 2 (独立切回)</span></div></div>
          <div class="pop-row"><div class="pop-row-left"><span class="circle-ic cyan">Q</span><span>QQ · 直唤已登录主窗</span></div></div>
        </div>`;
      return;
    }
    if (k === "power") {
      popover.innerHTML = `<div class="pop-head"><span>废纸篓</span></div><div class="pop-card">当前为空 · 支持拖拽文件移入</div>`;
    }
  }

  if (dock && window.matchMedia && window.matchMedia("(hover: hover) and (pointer: fine)").matches) {
    dock.addEventListener("mousemove", (e) => {
      dock.querySelectorAll(".dock-icon").forEach((ic) => {
        const r = ic.getBoundingClientRect();
        const cx = r.left + r.width / 2;
        const dist = Math.abs(e.clientX - cx);
        const scale = 1 + 0.45 * Math.exp(-(dist * dist) / (2 * 56 * 56));
        ic.style.transform = `scale(${scale.toFixed(3)}) translateY(${-((scale - 1) * 12).toFixed(1)}px)`;
      });
    });
    dock.addEventListener("mouseleave", () => {
      dock.querySelectorAll(".dock-icon").forEach((ic) => { ic.style.transform = ""; });
    });
  }

  if (simImeBtn) {
    simImeBtn.addEventListener("click", () => {
      state.imeZh = !state.imeZh;
      simImeBtn.textContent = state.imeZh ? "中" : "A";
    });
  }

  if (demoIsland) {
    demoIsland.addEventListener("click", () => {
      if (musicHoverCard) musicHoverCard.hidden = !musicHoverCard.hidden;
    });
  }
  if (islandAppDroplet) {
    islandAppDroplet.addEventListener("click", () => {
      clearWeChatAttention();
      showQuarkToast("✅ 已唤醒消息窗口，圆形图标与角标立即消除");
    });
  }

  const prevBtn = document.getElementById("mhPrevBtn");
  const nextBtn = document.getElementById("mhNextBtn");
  const playBtn = document.getElementById("mhPlayBtn");
  if (prevBtn) prevBtn.addEventListener("click", () => { state.trackIndex = (state.trackIndex + tracks.length - 1) % tracks.length; state.lyricIndex = 0; renderMusic(); });
  if (nextBtn) nextBtn.addEventListener("click", () => { state.trackIndex = (state.trackIndex + 1) % tracks.length; state.lyricIndex = 0; renderMusic(); });
  if (playBtn) playBtn.addEventListener("click", () => { state.playing = !state.playing; renderMusic(); });

  document.addEventListener("keydown", (e) => {
    if (e.key === "Escape") {
      dismissIntro();
      setDrawerOpen(false);
      closeAllOverlays();
    }
  });

  document.addEventListener("click", (e) => {
    if (e.target.closest("[data-close-drawer]")) {
      setDrawerOpen(false);
      return;
    }

    const dockAppBtn = e.target.closest("[data-dock-app]");
    if (dockAppBtn) {
      const appId = dockAppBtn.dataset.dockApp;
      if (appId === "wechat") {
        clearWeChatAttention();
        showQuarkToast("💬 已唤醒微信主窗口并清除未读角标");
      } else if (appId === "applemusic") {
        if (musicHoverCard) musicHoverCard.hidden = !musicHoverCard.hidden;
      } else if (appId === "qq") {
        showQuarkToast("🐧 已唤醒后台已登录 QQ 主窗口");
      } else {
        const app = allApps.find((a) => a.id === appId);
        if (app) showQuarkToast(`✨ 单击切换「${app.name}」`);
      }
      return;
    }

    const actEl = e.target.closest("[data-action]");
    if (actEl) {
      const act = actEl.dataset.action;
      if (act === "open-wifi") openPanel("wifi");
      else if (act === "open-cc") openPanel("cc");
      else if (act === "open-battery") openPanel("battery");
      else if (act === "open-notif") openPanel("notif");
      else if (act === "open-tray") openPanel("tray");
      else if (act === "open-power") openPanel("power");
      else if (act === "sim-wechat") {
        state.wechatUnread += 1;
        renderDockPinned("wechat");
        showIslandDroplet("微", "linear-gradient(135deg,#22c55e,#16a34a)", `💬 微信 (${state.wechatUnread}) · 新消息`);
      } else if (act === "sim-mail") {
        showIslandDroplet("✉", "linear-gradient(135deg,#38bdf8,#2563eb)", "✉️ 邮箱 · 1 封新邮件");
      } else if (act === "cycle-finder-pos" && simMenuBar) {
        const modes = [
          { cls: "pos-top", label: "顶部" },
          { cls: "pos-left", label: "左侧" },
          { cls: "pos-right", label: "右侧" }
        ];
        state.finderPosIndex = (state.finderPosIndex + 1) % modes.length;
        const nextMode = modes[state.finderPosIndex];
        simMenuBar.classList.remove("pos-top", "pos-left", "pos-right");
        simMenuBar.classList.add(nextMode.cls);
        if (simFinderPosTxt) simFinderPosTxt.textContent = nextMode.label;
        syncLiveGlass();
      } else if (act === "open-launchpad" && launchpad) {
        const wasHidden = launchpad.hidden;
        closeAllOverlays();
        if (wasHidden) {
          launchpad.hidden = false;
          renderLaunchpad();
        }
      } else if (act === "toggle-widgets" && widgetsLayer) {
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
      const idx = state.pinnedIds.indexOf(id);
      if (idx >= 0) state.pinnedIds.splice(idx, 1);
      else state.pinnedIds.push(id);
      renderDockPinned();
      renderLaunchpad();
      return;
    }

    const launchTile = e.target.closest("[data-launch-id]");
    if (launchTile) {
      const id = launchTile.dataset.launchId;
      const app = allApps.find((a) => a.id === id);
      if (app) {
        if (lpToast) lpToast.textContent = `🚀 已启动「${app.name}」 · 240Hz 液态玻璃丝滑响应`;
        if (id === "wechat") clearWeChatAttention();
        closeAllOverlays();
        if (id === "applemusic") {
          if (musicHoverCard) musicHoverCard.hidden = false;
        } else {
          renderDockPinned(id);
        }
        showQuarkToast(`🚀 启动台已打开「${app.name}」`);
      }
      return;
    }

    const popBtn = e.target.closest("[data-pop]");
    if (popBtn) {
      const p = popBtn.dataset.pop;
      if (p === "toggle-wifi") state.wifiOn = !state.wifiOn;
      else if (p === "toggle-night") { state.nightShift = !state.nightShift; applyDisplayVisuals(); }
      else if (p === "clear-notifs") { state.notifications = []; if (notifUnreadDot) notifUnreadDot.style.display = "none"; }
      renderPopover();
      return;
    }

    const wifiRow = e.target.closest("[data-wifi-ssid]");
    if (wifiRow) { state.wifiSsid = wifiRow.dataset.wifiSsid; renderPopover(); return; }

    const disBtn = e.target.closest("[data-dismiss-notif]");
    if (disBtn) {
      const id = Number(disBtn.dataset.dismissNotif);
      state.notifications = state.notifications.filter((n) => n.id !== id);
      renderPopover();
      return;
    }

    const quarkBtn = e.target.closest("[data-quark-dl]");
    if (quarkBtn) {
      const code = (quarkBtn.dataset.quarkDl || currentQuarkCode || "").trim();
      if (code) {
        copyTextSafe(code);
        showQuarkToast(`✅ 已复制提取码：${code}，正在跳转夸克…`);
      } else {
        showQuarkToast("🚀 正在打开夸克高速通道…");
      }
      return;
    }

    const baiduBtn = e.target.closest("[data-baidu-dl]");
    if (baiduBtn) {
      const code = (baiduBtn.dataset.baiduDl || currentBaiduCode || "").trim();
      if (code) {
        copyTextSafe(code);
        showQuarkToast(`✅ 已复制百度网盘提取码：${code}，正在跳转百度网盘…`);
      } else {
        showQuarkToast("🚀 正在打开百度网盘通道…");
      }
      return;
    }

    const shareBtn = e.target.closest("[data-copy-share]");
    if (shareBtn) {
      const tokenLine = currentQuarkToken ? `\n${currentQuarkToken}` : "";
      const codeLine = currentQuarkCode ? `\n提取码：${currentQuarkCode}` : "";
      const shareText = `我用夸克网盘给你分享了「${currentSetupPkgName}」，点击链接或复制整段内容，打开「夸克APP」即可获取。${tokenLine}\n链接：${currentQuarkUrl}${codeLine}`;
      copyTextSafe(shareText).then(() => {
        showQuarkToast("✅ 已复制夸克分享口令");
      });
      return;
    }

    const baiduShareBtn = e.target.closest("[data-copy-baidu]");
    if (baiduShareBtn) {
      const codePart = currentBaiduCode ? ` 提取码：${currentBaiduCode}` : "";
      const shareText = `通过百度网盘分享的「${currentSetupPkgName}」\n链接：${currentBaiduUrl}${codePart}`;
      copyTextSafe(shareText).then(() => {
        showQuarkToast("✅ 已复制百度网盘分享链接与提取码");
      });
      return;
    }

    const copyBtn = e.target.closest("[data-copy]");
    if (copyBtn) {
      const target = document.getElementById(copyBtn.dataset.copy);
      if (target) {
        const oldTxt = copyBtn.textContent;
        copyTextSafe(target.textContent.trim()).then(() => {
          copyBtn.textContent = "已复制";
          setTimeout(() => { copyBtn.textContent = oldTxt; }, 1500);
        });
      }
    }
  });

  if (lpSearch) lpSearch.addEventListener("input", renderLaunchpad);

  setInterval(() => {
    if (state.playing) {
      state.lyricIndex = (state.lyricIndex + 1) % tracks[state.trackIndex].lyrics.length;
      renderMusic();
    }
  }, 3000);

  updateClock();
  setInterval(updateClock, 1000);
  renderDockPinned();
  renderMusic();
  applyDisplayVisuals();

  /* ---------------- 5. 唯一版本清单 /version.json 动态强一致同步 ---------------- */
  let currentQuarkUrl = "https://pan.quark.cn/s/5cda6f6ae11d";
  let currentQuarkCode = "";
  let currentQuarkToken = "";
  let currentBaiduUrl = "https://pan.baidu.com/s/17rabgHIWMRt87PayMdm5WA?pwd=985q";
  let currentBaiduCode = "985q";
  let currentSetupPkgName = "MacDock-Setup-4.0.2-x64.exe";

  function showQuarkToast(msg) {
    let el = document.getElementById("quarkGlobalToast");
    if (!el) {
      el = document.createElement("div");
      el.id = "quarkGlobalToast";
      el.className = "quark-toast";
      document.body.appendChild(el);
    }
    el.textContent = msg;
    el.classList.add("is-visible");
    clearTimeout(el._hideTimer);
    el._hideTimer = setTimeout(() => { el.classList.remove("is-visible"); }, 2800);
  }

  fetch(`/version.json?t=${Date.now()}`, { cache: "no-store" })
    .then((r) => (r.ok ? r.json() : null))
    .then((info) => {
      if (!info || !info.version) return;
      const v = String(info.version).replace(/^v/i, "");
      currentSetupPkgName = `MacDock-Setup-${v}-x64.exe`;
      if (info.quark_url) currentQuarkUrl = info.quark_url;
      if (typeof info.quark_code === "string") currentQuarkCode = info.quark_code.trim();
      if (typeof info.quark_token === "string") currentQuarkToken = info.quark_token.trim();
      if (info.baidu_url) currentBaiduUrl = info.baidu_url;
      if (typeof info.baidu_code === "string") currentBaiduCode = info.baidu_code.trim();

      const fmtSize = (bytes, suffix = "") => {
        if (!bytes || bytes <= 0) return "";
        const mb = (bytes / (1024 * 1024)).toFixed(2);
        return `大小：<strong>${mb} MB</strong> (${Number(bytes).toLocaleString()} 字节)${suffix}`;
      };

      const shaSetup = document.getElementById("shaSetup");
      const shaZip = document.getElementById("shaZip");
      const dlSetupSize = document.getElementById("dlSetupSize");
      const dlZipSize = document.getElementById("dlZipSize");
      const setupShaVal = info.sha256_setup || info.setupSha256;
      const zipShaVal = info.sha256_zip || info.portableSha256;
      const setupSizeVal = info.setupSizeBytes || (info.assets && info.assets[0] && info.assets[0].size);
      const zipSizeVal = info.portableSizeBytes;
      if (shaSetup && setupShaVal) shaSetup.textContent = setupShaVal;
      if (shaZip && zipShaVal) shaZip.textContent = zipShaVal;
      if (dlSetupSize && setupSizeVal) dlSetupSize.innerHTML = fmtSize(setupSizeVal, " · 旗舰图形向导 · 自动保留历史 Dock 固定栏");
      if (dlZipSize && zipSizeVal) dlZipSize.innerHTML = fmtSize(zipSizeVal, " · 完整安装归档");

      ["navSetupBtn", "heroSetupBtn", "dlSetupBtn", "dlZipBtn"].forEach((id) => {
        const btn = document.getElementById(id);
        if (btn) {
          btn.href = currentQuarkUrl;
          btn.dataset.quarkDl = currentQuarkCode;
          btn.removeAttribute("download");
          btn.target = "_blank";
          btn.rel = "noopener";
        }
      });
      ["heroBaiduBtn", "dlSetupBaiduBtn", "dlBaiduBtn"].forEach((id) => {
        const btn = document.getElementById(id);
        if (btn) {
          btn.href = currentBaiduUrl;
          btn.dataset.baiduDl = currentBaiduCode;
          btn.removeAttribute("download");
          btn.target = "_blank";
          btn.rel = "noopener";
        }
      });

      const heroQuarkCode = document.getElementById("heroQuarkCode");
      const quarkCodeSetup = document.getElementById("quarkCodeSetup");
      const quarkShareFull = document.getElementById("quarkShareFull");
      if (heroQuarkCode) heroQuarkCode.textContent = currentQuarkCode || currentQuarkToken || "免提取码直达";
      if (quarkCodeSetup) quarkCodeSetup.textContent = currentQuarkCode || currentQuarkUrl;
      if (quarkShareFull) {
        quarkShareFull.textContent = currentQuarkCode
          ? `夸克链接：${currentQuarkUrl}（提取码：${currentQuarkCode}）`
          : `夸克链接：${currentQuarkToken ? currentQuarkToken + " " : ""}${currentQuarkUrl}`;
      }
      const heroBaiduCode = document.getElementById("heroBaiduCode");
      const baiduCodeSetup = document.getElementById("baiduCodeSetup");
      const baiduShareFull = document.getElementById("baiduShareFull");
      if (heroBaiduCode) heroBaiduCode.textContent = currentBaiduCode ? `提取码 ${currentBaiduCode}` : "免提取码直达";
      if (baiduCodeSetup) baiduCodeSetup.textContent = currentBaiduCode || currentBaiduUrl;
      if (baiduShareFull) {
        baiduShareFull.textContent = currentBaiduCode
          ? `百度链接：${currentBaiduUrl}（提取码：${currentBaiduCode}）`
          : `百度链接：${currentBaiduUrl}`;
      }

      const setTxt = (id, val) => { const el = document.getElementById(id); if (el) el.textContent = val; };
      setTxt("heroSetupMeta", currentQuarkCode ? `v${v} 最终正式版 · 提取码：${currentQuarkCode}` : `v${v} 最终正式版 · 免提取码直达`);
      setTxt("heroBaiduMeta", currentBaiduCode ? `v${v} 最终正式版 · 提取码 ${currentBaiduCode}` : `v${v} 最终正式版 · 免提取码直达`);
      setTxt("heroZipMeta", `v${v} · 旗舰图形向导 · 无损升级`);
      setTxt("dlSectionTitle", `立即获取 MacDock v${v} 官方安装包`);
      setTxt("dlSetupTitle", `MacDock v${v} 旗舰图形安装包`);
      setTxt("dlZipTitle", `MacDock v${v} 镜像直链与完整套件说明`);
      setTxt("dlSetupFile", `MacDock-Setup-${v}-x64.exe`);
      setTxt("dlSetupBtnText", `前往夸克网盘下载 v${v} 官方安装包`);
      setTxt("dlSetupBaiduBtnText", currentBaiduCode ? `前往百度网盘下载 v${v} 官方安装包（提取码 ${currentBaiduCode}）` : `前往百度网盘下载 v${v} 官方安装包`);
      setTxt("dlZipBtnText", currentQuarkCode ? `跳转夸克网盘获取 v${v}（提取码 ${currentQuarkCode}）` : `跳转夸克网盘获取 v${v}（免提取码直达）`);
      setTxt("dlBaiduBtnText", currentBaiduCode ? `跳转百度网盘获取 v${v}（提取码 ${currentBaiduCode}）` : `跳转百度网盘获取 v${v}（免提取码直达）`);
      setTxt("navSetupBtnText", `立即下载 ${v}`);
      setTxt("navVerChip", `v${v}`);
      setTxt("heroVerText", `MacDock v${v}`);
      setTxt("whatsNewKicker", `WHAT'S NEW IN ${v}`);
      setTxt("suiteKicker", `COMPLETE SUITE · V${v}`);
      setTxt("archKicker", `NATIVE C++20 ENGINE · V${v}`);
      setTxt("dlChangelogFile", `CHANGELOG-v${v}.md`);
      setTxt("footerVersionText", `MacDock v${v}`);
    })
    .catch(() => {});
})();

/* v4.0.2-quark-sync */
