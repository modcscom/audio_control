/* =======================================================================
   机房音量控制台 - 前端逻辑
   ======================================================================= */
(function () {
  "use strict";

  const $ = (sel, root) => (root || document).querySelector(sel);
  const $$ = (sel, root) => Array.from((root || document).querySelectorAll(sel));

  const PAGE_QS = new URLSearchParams(location.search);

  const state = {
    view: "dashboard",
    clients: [],
    stats: { online: 0, muted: 0, locked: 0, normal: 0, avg_volume: 0 },
    policy: { volume: null, muted: null, locked: null, device_disabled: null, adjust_blocked: null },
    options: { auto_sync: true, block_keys: true },
    server: {},
    version: "",
    account: { user: "admin", default_password: true },
    logs: [],
    selected: new Set(),
    filter: "all",
    logLevel: "all",
    query: { dashboard: "", machines: "" },
    sort: { key: "name", dir: 1 },
    live: false,
    dragging: false,
    cards: new Map(),
    rows: new Map(),
    settings: { autoSync: true, blockKeys: true, confirm: true },
    settingsDirty: false,
  };

  const PAGE_META = {
    dashboard: { title: "监控台", sub: "实时查看并控制机房所有学生机音量" },
    machines: { title: "机器列表", sub: "批量选择机器并统一下发音量指令" },
    logs: { title: "运行日志", sub: "连接、指令与异常事件实时记录" },
    settings: { title: "系统设置", sub: "默认策略与部署信息" },
  };

  /* ------------------------------------------------------------------ */
  /* 工具                                                               */
  /* ------------------------------------------------------------------ */
  const esc = (v) =>
    String(v == null ? "" : v)
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;");

  const pct = (v) => Math.round(Math.max(0, Math.min(1, Number(v) || 0)) * 100);

  function fmtDuration(sec) {
    sec = Math.max(0, Math.floor(sec));
    const d = Math.floor(sec / 86400);
    const h = Math.floor((sec % 86400) / 3600);
    const m = Math.floor((sec % 3600) / 60);
    const s = sec % 60;
    if (d > 0) return `${d} 天 ${h} 小时`;
    if (h > 0) return `${h}:${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}`;
    return `${m}:${String(s).padStart(2, "0")}`;
  }

  function timeAgo(ts) {
    const diff = Math.floor(Date.now() / 1000 - ts);
    if (diff < 3) return "刚刚";
    if (diff < 60) return `${diff} 秒前`;
    if (diff < 3600) return `${Math.floor(diff / 60)} 分钟前`;
    return `${Math.floor(diff / 3600)} 小时前`;
  }

  let STATIC_MODE = false;

  function toast(message, kind) {
    const box = $("#toasts");
    const el = document.createElement("div");
    el.className = "toast " + (kind || "");
    el.innerHTML = `<span>${esc(message)}</span>`;
    box.appendChild(el);
    while (box.children.length > 4) box.firstElementChild.remove();
    setTimeout(() => {
      el.classList.add("out");
      setTimeout(() => el.remove(), 220);
    }, 2600);
  }

  let authRedirected = false;
  function gotoLogin() {
    if (authRedirected) return;
    authRedirected = true;
    const next = encodeURIComponent(location.pathname + location.search);
    location.replace("/login?next=" + next);
  }

  async function api(path, body, method) {
    const res = await fetch(path, {
      method: method || "POST",
      headers: { "Content-Type": "application/json" },
      credentials: "same-origin",
      body: body ? JSON.stringify(body) : undefined,
    });
    if (res.status === 401) {
      gotoLogin();
      throw new Error("登录状态已失效，正在跳转登录页");
    }
    let data = null;
    try {
      data = await res.json();
    } catch (e) {
      data = null;
    }
    if (!res.ok) throw new Error((data && data.message) || "HTTP " + res.status);
    return data || {};
  }

  /* ------------------------------------------------------------------ */
  /* 实时数据                                                           */
  /* ------------------------------------------------------------------ */
  function setLive(ok, text) {
    state.live = ok;
    const pill = $("#live-pill");
    pill.classList.toggle("offline", !ok);
    pill.classList.toggle("connecting", text === "正在连接…");
    $("#live-text").textContent = text || (ok ? "实时同步中" : "连接已断开");
  }

  function applyState(data) {
    if (!data) return;
    const before = new Set(state.clients.map((c) => c.id));

    state.clients = Array.isArray(data.clients) ? data.clients : [];
    state.stats = data.stats || state.stats;
    state.policy = data.policy || state.policy;
    state.options = data.options || state.options;
    state.server = data.server || state.server;
    state.account = data.account || state.account;
    state.version = data.version || state.version;

    const selectedIds = new Set(state.clients.map((c) => c.id));
    state.selected.forEach((id) => {
      if (!selectedIds.has(id)) state.selected.delete(id);
    });

    const newcomers = state.clients.filter((c) => !before.has(c.id));
    if (!STATIC_MODE && newcomers.length) {
      if (newcomers.length <= 2) {
        newcomers.forEach((c) => toast(`机器上线：${c.name || c.ip}`, "ok"));
      } else {
        toast(`${newcomers.length} 台机器已上线`, "ok");
      }
    }

    render();
  }

  let logsTimer = null;
  function scheduleLogsRender() {
    if (state.view !== "logs" || logsTimer) return;
    logsTimer = setTimeout(() => {
      logsTimer = null;
      if (state.view === "logs") renderLogs();
    }, 180);
  }

  function pushLog(item) {
    state.logs.push(item);
    if (state.logs.length > 600) state.logs.splice(0, state.logs.length - 600);
    if (state.view !== "logs") {
      $("#nav-log-dot").hidden = false;
      return; // 不在日志页时只记数据，等切过去再渲染，避免每条日志重刷 260 行 DOM
    }
    scheduleLogsRender();
  }

  function connect() {
    setLive(false, "正在连接…");
    const es = new EventSource("/api/events");
    es.onopen = () => setLive(true, "实时同步中");
    es.onmessage = (evt) => {
      let msg;
      try {
        msg = JSON.parse(evt.data);
      } catch (e) {
        return;
      }
      if (msg.type === "state") applyState(msg.data);
      else if (msg.type === "log") pushLog(msg.data);
    };
    es.onerror = async () => {
      setLive(false, "连接已断开");
      try {
        const res = await fetch("/api/me", { credentials: "same-origin" });
        if (res.status === 401) { gotoLogin(); return; }
      } catch (e) {}
      if (es.readyState === EventSource.CLOSED) {
        setTimeout(connect, 3000);
      }
    };
  }

  /* ------------------------------------------------------------------ */
  /* 渲染：统计                                                         */
  /* ------------------------------------------------------------------ */
  function renderStats() {
    const s = state.stats;
    $("#stat-online").textContent = s.online || 0;
    $("#stat-muted").textContent = s.muted || 0;
    $("#stat-locked").textContent = s.locked || 0;
    $("#stat-avg").textContent = pct(s.avg_volume);

    const normal = Math.max(0, (s.online || 0) - (s.muted || 0));
    $("#stat-online-sub").textContent = s.online ? `${normal} 台正常播放` : "等待学生机接入";
    $("#stat-muted-sub").textContent = s.muted ? `占在线 ${Math.round(((s.muted || 0) / s.online) * 100)}%` : "课堂状态良好";
    $("#stat-locked-sub").textContent = s.locked ? "学生无法自行调节" : "学生可自由调节";

    const normalPct = s.online ? Math.round((normal / s.online) * 100) : 0;
    $("#stat-online-pct").textContent = normalPct + "%";
    $(".stat-ring").style.background =
      `radial-gradient(closest-side, var(--surface) 74%, transparent 75% 100%),` +
      `conic-gradient(from -90deg, var(--brand) 0deg ${normalPct * 3.6}deg, var(--surface-3) ${normalPct * 3.6}deg 360deg)`;

    $("#stat-muted-bar").style.width = (s.online ? ((s.muted || 0) / s.online) * 100 : 0) + "%";
    $("#stat-locked-bar").style.width = (s.online ? ((s.locked || 0) / s.online) * 100 : 0) + "%";
    $("#stat-avg-bar").style.width = pct(s.avg_volume) + "%";

    $("#nav-online").textContent = s.online || 0;
    $("#machine-sub").textContent = `共 ${s.online || 0} 台`;
    $("#info-online").textContent = `${s.online || 0} 台`;
  }

  function renderServer() {
    const sv = state.server || {};
    const up = fmtDuration(sv.uptime || 0);
    $("#srv-client-port").textContent = sv.client_port || "—";
    $("#srv-web-port").textContent = sv.web_port || "—";
    $("#srv-uptime").textContent = up;
    const ver = state.version || "2.1.0";
    $("#info-version").textContent = "v" + ver;
    const sideVer = $(".version");
    if (sideVer) sideVer.textContent = "v" + ver + " · 局域网部署";
    $("#info-address").textContent = sv.address || "—";
    $("#info-client-port").textContent = sv.client_port || "—";
    $("#info-web-port").textContent = sv.web_port || "—";
    $("#info-uptime").textContent = up;

    const acc = state.account || {};
    const nameEl = $("#user-name");
    if (nameEl && acc.user) nameEl.textContent = acc.user;
    const warn = $("#pwd-warn");
    if (warn) warn.hidden = !acc.default_password;
    const badge = $("#pwd-badge");
    if (badge) badge.hidden = !acc.default_password;
  }

  /* ------------------------------------------------------------------ */
  /* 渲染：机器卡片                                                     */
  /* ------------------------------------------------------------------ */
  function visibleClients(view) {
    const q = (state.query[view] || "").trim().toLowerCase();
    let list = state.clients.slice();
    if (view === "machines") {
      list = list.filter((c) => {
        if (state.filter === "normal") return !c.muted;
        if (state.filter === "muted") return c.muted;
        if (state.filter === "locked") return c.locked;
        return true;
      });
    }
    if (q) {
      list = list.filter((c) =>
        [c.name, c.ip, c.os, c.user].filter(Boolean).some((v) => String(v).toLowerCase().includes(q))
      );
    }
    list.sort((a, b) => {
      const key = state.sort.key;
      let av = a[key];
      let bv = b[key];
      if (key === "ip") {
        av = String(av).split(".").map((n) => Number(n) || 0);
        bv = String(bv).split(".").map((n) => Number(n) || 0);
      }
      if (key === "name" || key === "volume" || key === "last_seen") {
        av = key === "name" ? String(av || "").toLowerCase() : Number(av) || 0;
        bv = key === "name" ? String(bv || "").toLowerCase() : Number(bv) || 0;
      }
      if (Array.isArray(av) && Array.isArray(bv)) {
        for (let i = 0; i < Math.max(av.length, bv.length); i++) {
          const d = (av[i] || 0) - (bv[i] || 0);
          if (d) return d * state.sort.dir;
        }
        return 0;
      }
      if (av < bv) return -1 * state.sort.dir;
      if (av > bv) return 1 * state.sort.dir;
      return 0;
    });
    return list;
  }

  function createCard(client) {
    const el = document.createElement("div");
    el.className = "mcard";
    el.dataset.id = client.id;
    el.innerHTML = `
      <div class="mcard-head">
        <div style="min-width:0">
          <div class="mcard-name"></div>
          <div class="mcard-ip"></div>
        </div>
        <div class="mcard-badges">
          <span class="mini-badge b-mute" title="已静音" hidden>
            <svg viewBox="0 0 24 24"><use href="#i-mute"/></svg></span>
          <span class="mini-badge b-lock" title="音量已锁定" hidden>
            <svg viewBox="0 0 24 24"><use href="#i-lock"/></svg></span>
          <span class="mini-badge b-device" title="声卡已禁用" hidden>
            <svg viewBox="0 0 24 24"><use href="#i-sound-off"/></svg></span>
          <span class="mini-badge b-adjust" title="已禁止调节音量" hidden>
            <svg viewBox="0 0 24 24"><use href="#i-sliders"/></svg></span>
        </div>
      </div>
      <div class="mcard-vol">
        <input type="range" class="range" min="0" max="100" step="1" value="0">
        <span class="mcard-pct">0%</span>
      </div>
      <div class="mcard-foot">
        <span class="status-chip">正常</span>
        <div class="card-actions">
          <button class="act-btn b-mute-btn"></button>
          <button class="act-btn lock b-lock-btn"></button>
          <button class="act-btn device b-device-btn"></button>
          <button class="act-btn adjust b-adjust-btn"></button>
        </div>
      </div>`;

    const range = $("input", el);
    const refs = {
      root: el,
      name: $(".mcard-name", el),
      ip: $(".mcard-ip", el),
      range,
      pctLabel: $(".mcard-pct", el),
      chip: $(".status-chip", el),
      muteBadge: $(".b-mute", el),
      lockBadge: $(".b-lock", el),
      deviceBadge: $(".b-device", el),
      adjustBadge: $(".b-adjust", el),
      muteBtn: $(".b-mute-btn", el),
      lockBtn: $(".b-lock-btn", el),
      deviceBtn: $(".b-device-btn", el),
      adjustBtn: $(".b-adjust-btn", el),
    };
    el._refs = refs;

    range.addEventListener("pointerdown", () => (state.dragging = true));
    range.addEventListener("pointerup", () => (state.dragging = false));
    range.addEventListener("input", () => {
      const v = Number(range.value);
      range.style.setProperty("--val", v + "%");
      refs.pctLabel.textContent = v + "%";
    });
    range.addEventListener("change", async () => {
      state.dragging = false;
      const v = Number(range.value) / 100;
      refs.root.classList.add("flash");
      setTimeout(() => refs.root.classList.remove("flash"), 700);
      await sendCommand("set_volume", [client.id], v);
    });

    refs.muteBtn.addEventListener("click", () => {
      const c = currentClient(client.id);
      if (!c) return;
      sendCommand(c.muted ? "unmute" : "mute", [c.id]);
    });
    refs.lockBtn.addEventListener("click", () => {
      const c = currentClient(client.id);
      if (!c) return;
      sendCommand(c.locked ? "unlock" : "lock", [c.id]);
    });
    refs.deviceBtn.addEventListener("click", () => {
      const c = currentClient(client.id);
      if (!c) return;
      sendCommand(c.device_disabled ? "enable_audio" : "disable_audio", [c.id]);
    });
    refs.adjustBtn.addEventListener("click", () => {
      const c = currentClient(client.id);
      if (!c) return;
      sendCommand(c.adjust_blocked ? "unblock_adjust" : "block_adjust", [c.id]);
    });

    return el;
  }

  function currentClient(id) {
    return state.clients.find((c) => c.id === id);
  }

  function syncCard(client) {
    let el = state.cards.get(client.id);
    if (!el) {
      el = createCard(client);
      state.cards.set(client.id, el);
      $("#card-grid").appendChild(el);
    }
    const r = el._refs;
    const vol = pct(client.volume);

    if (r.name.textContent !== (client.name || client.ip)) {
      r.name.textContent = client.name || client.ip;
      r.name.title = client.name || client.ip;
    }
    const ipText = client.ip + (client.os ? " · " + client.os : "");
    if (r.ip.textContent !== ipText) r.ip.textContent = ipText;

    if (!state.dragging && r.range.value !== String(vol)) {
      r.range.value = vol;
      r.range.style.setProperty("--val", vol + "%");
      r.pctLabel.textContent = vol + "%";
    }

    r.muteBadge.hidden = !client.muted;
    r.lockBadge.hidden = !client.locked;
    r.muteBadge.classList.toggle("on-mute", !!client.muted);
    r.lockBadge.classList.toggle("on-lock", !!client.locked);
    r.deviceBadge.hidden = !client.device_disabled;
    r.adjustBadge.hidden = !client.adjust_blocked;
    r.deviceBadge.classList.toggle("on-device", !!client.device_disabled);
    r.adjustBadge.classList.toggle("on-adjust", !!client.adjust_blocked);
    r.deviceBadge.title = client.device_disabled && client.device_error
      ? "已降级为强制静音：" + client.device_error
      : "声卡已禁用";

    // 声卡被禁用时没有可调的音量，滑杆置灰（教师仍可先设定解除后的目标值）
    r.range.disabled = !!client.device_disabled;

    // 目标值与设备真实值差太多，说明有人在改动音量（学生拖滑块、极域、厂商音效面板、
    // 残留的旧客户端等）。静音状态也要报——静音时音量被改到 93% 同样是失控。
    const devVol = client.device_volume || 0;
    const drift = Math.abs(devVol - (client.volume || 0));
    const conflict = drift > 0.05;

    if (client.device_disabled) {
      if (client.device_error) {
        r.chip.className = "status-chip warn";
        r.chip.textContent = "已静音·降级";
        r.chip.title = client.device_error;
      } else {
        r.chip.className = "status-chip blocked";
        r.chip.textContent = "声卡已禁用";
        r.chip.title = "本机播放设备已被禁用，学生无声音也无法调节音量";
      }
    } else if (client.device_error) {
      r.chip.className = "status-chip warn";
      r.chip.textContent = "声卡操作失败";
      r.chip.title = client.device_error;
    } else if (conflict) {
      r.chip.className = "status-chip warn";
      r.chip.textContent = "设备 " + pct(devVol) + "%";
      r.chip.title =
        "目标 " + vol + "%，设备实际 " + pct(devVol) +
        (client.muted ? "%（静音已生效，但音量被别人改动了）" : "%") +
        "。有别的程序在修改音量：学生动过滑块、极域电子教室、厂商音效面板、或残留的旧客户端";
    } else {
      const fights = client.locked ? client.fights || 0 : 0;
      r.chip.className = "status-chip" + (client.muted ? " muted" : client.locked ? " locked" : "");
      r.chip.textContent =
        (client.adjust_blocked ? "禁调中" : client.muted ? "静音中" : client.locked ? "锁定中" : "正常") +
        (fights > 0 ? ` · 干扰${fights}` : "");
      r.chip.title = client.adjust_blocked
        ? "已禁止学生调节音量：强制锁定、拦截音量键、关闭系统音量弹窗"
        : client.mute_fallback
        ? "该声卡读不到静音标志，客户端已改用音量归零实现静音"
        : "设备音量 " + pct(devVol) + "%" +
          (fights > 0 ? `；已拦下 ${fights} 次外部音量改动` : "");
    }

    r.muteBtn.classList.toggle("on", !!client.muted);
    r.muteBtn.textContent = client.muted ? "取消" : "静音";
    r.lockBtn.classList.toggle("on", !!client.locked);
    r.lockBtn.textContent = client.locked ? "解锁" : "锁定";
    r.deviceBtn.classList.toggle("on", !!client.device_disabled);
    r.deviceBtn.textContent = client.device_disabled ? "恢复声卡" : "禁声卡";
    r.deviceBtn.title = client.device_admin === false
      ? "客户端未以管理员权限运行，无法禁用声卡"
      : "禁用本机全部播放设备（完全无声）";
    r.adjustBtn.classList.toggle("on", !!client.adjust_blocked);
    r.adjustBtn.textContent = client.adjust_blocked ? "恢复调节" : "禁调";
    r.adjustBtn.title = "禁止调节：强制锁定音量、拦截音量键并关闭系统音量弹窗";
  }

  function renderCards() {
    const list = visibleClients("dashboard");
    const seen = new Set();

    list.forEach((c) => {
      seen.add(c.id);
      syncCard(c);
    });

    state.cards.forEach((el, id) => {
      if (!seen.has(id)) {
        el.remove();
        state.cards.delete(id);
      }
    });

    // 保持与排序一致（仅在顺序变化时移动节点，避免无谓重排）
    const grid = $("#card-grid");
    const currentOrder = Array.from(grid.children).map((n) => n.dataset.id);
    const targetOrder = list.map((c) => c.id);
    if (currentOrder.join("|") !== targetOrder.join("|")) {
      targetOrder.forEach((id) => {
        const el = state.cards.get(id);
        if (el) grid.appendChild(el);
      });
    }

    const empty = $("#empty-dash");
    empty.hidden = state.clients.length !== 0;
  }

  /* ------------------------------------------------------------------ */
  /* 渲染：表格                                                         */
  /* ------------------------------------------------------------------ */
  function createRow(client) {
    const tr = document.createElement("tr");
    tr.dataset.id = client.id;
    tr.innerHTML = `
      <td class="col-check"><label class="checkbox"><input type="checkbox"><i></i></label></td>
      <td><div class="cell-name"><span class="nm"></span></div></td>
      <td class="ip"></td>
      <td><div class="cell-vol">
        <input type="range" class="range" min="0" max="100" step="1" value="0">
        <span class="vp"></span>
      </div></td>
      <td class="st"></td>
      <td class="si"></td>
      <td class="hb"></td>
      <td class="col-actions"><div class="row-actions">
        <button class="act-btn b-mute-btn"></button>
        <button class="act-btn lock b-lock-btn"></button>
        <button class="act-btn device b-device-btn"></button>
        <button class="act-btn adjust b-adjust-btn"></button>
      </div></td>`;

    const check = $("input[type=checkbox]", tr);
    const range = $("input[type=range]", tr);
    const refs = {
      root: tr,
      check,
      name: $(".nm", tr),
      ip: $(".ip", tr),
      range,
      vp: $(".vp", tr),
      st: $(".st", tr),
      si: $(".si", tr),
      hb: $(".hb", tr),
      muteBtn: $(".b-mute-btn", tr),
      lockBtn: $(".b-lock-btn", tr),
      deviceBtn: $(".b-device-btn", tr),
      adjustBtn: $(".b-adjust-btn", tr),
    };
    tr._refs = refs;

    check.addEventListener("change", () => {
      if (check.checked) state.selected.add(client.id);
      else state.selected.delete(client.id);
      tr.classList.toggle("selected", check.checked);
      renderBatchBar();
    });

    range.addEventListener("pointerdown", () => (state.dragging = true));
    range.addEventListener("pointerup", () => (state.dragging = false));
    range.addEventListener("input", () => {
      const v = Number(range.value);
      range.style.setProperty("--val", v + "%");
      refs.vp.textContent = v + "%";
    });
    range.addEventListener("change", async () => {
      state.dragging = false;
      await sendCommand("set_volume", [client.id], Number(range.value) / 100);
    });

    refs.muteBtn.addEventListener("click", () => {
      const c = currentClient(client.id);
      if (c) sendCommand(c.muted ? "unmute" : "mute", [c.id]);
    });
    refs.lockBtn.addEventListener("click", () => {
      const c = currentClient(client.id);
      if (c) sendCommand(c.locked ? "unlock" : "lock", [c.id]);
    });
    refs.deviceBtn.addEventListener("click", () => {
      const c = currentClient(client.id);
      if (c) sendCommand(c.device_disabled ? "enable_audio" : "disable_audio", [c.id]);
    });
    refs.adjustBtn.addEventListener("click", () => {
      const c = currentClient(client.id);
      if (c) sendCommand(c.adjust_blocked ? "unblock_adjust" : "block_adjust", [c.id]);
    });

    return tr;
  }

  function syncRow(client) {
    let tr = state.rows.get(client.id);
    if (!tr) {
      tr = createRow(client);
      state.rows.set(client.id, tr);
      $("#table-body").appendChild(tr);
    }
    const r = tr._refs;
    const vol = pct(client.volume);

    const nameText = client.name || client.ip;
    if (r.name.textContent !== nameText) r.name.textContent = nameText;
    if (r.ip.textContent !== client.ip) r.ip.textContent = client.ip;
    if (!state.dragging && String(r.range.value) !== String(vol)) {
      r.range.value = vol;
      r.range.style.setProperty("--val", vol + "%");
      r.vp.textContent = vol + "%";
    }
    const devVolT = client.device_volume || 0;
    const driftT = Math.abs(devVolT - (client.volume || 0));
    r.range.disabled = !!client.device_disabled;
    let statusHtml;
    if (client.device_disabled) {
      statusHtml = client.device_error
        ? `<span class="status-chip warn" title="${esc(client.device_error)}">已静音·降级</span>`
        : `<span class="status-chip blocked" title="本机播放设备已被禁用，学生无声音也无法调节音量">声卡已禁用</span>`;
    } else if (client.device_error) {
      statusHtml = `<span class="status-chip warn" title="${esc(client.device_error)}">声卡操作失败</span>`;
    } else if (driftT > 0.05) {
      statusHtml = `<span class="status-chip warn" title="目标 ${vol}%，设备实际 ${pct(
        devVolT
      )}%：有别的程序在改音量">设备 ${pct(devVolT)}%</span>`;
    } else {
      const fightsT = client.locked ? client.fights || 0 : 0;
      statusHtml = `<span class="status-chip ${
        client.muted ? "muted" : client.locked ? "locked" : ""
      }" title="${
        client.adjust_blocked
          ? "已禁止学生调节音量：强制锁定、拦截音量键、关闭系统音量弹窗"
          : `设备音量 ${pct(devVolT)}%${fightsT > 0 ? `；已拦下 ${fightsT} 次外部音量改动` : ""}`
      }">${
        (client.adjust_blocked ? "禁止调节" : client.muted ? "静音中" : client.locked ? "锁定中" : "正常") +
        (fightsT > 0 ? ` · 干扰${fightsT}` : "")
      }</span>`;
    }
    if (r.st._html !== statusHtml) {
      r.st.innerHTML = statusHtml;
      r.st._html = statusHtml;
    }
    const siText = [client.os, client.user].filter(Boolean).join(" / ") || "—";
    if (r.si.textContent !== siText) r.si.textContent = siText;
    r.hb.textContent = timeAgo(client.last_seen || Date.now() / 1000);

    r.muteBtn.classList.toggle("on", !!client.muted);
    r.muteBtn.textContent = client.muted ? "取消" : "静音";
    r.lockBtn.classList.toggle("on", !!client.locked);
    r.lockBtn.textContent = client.locked ? "解锁" : "锁定";
    r.deviceBtn.classList.toggle("on", !!client.device_disabled);
    r.deviceBtn.textContent = client.device_disabled ? "恢复声卡" : "禁声卡";
    r.deviceBtn.title = client.device_admin === false
      ? "客户端未以管理员权限运行，无法禁用声卡"
      : "禁用本机全部播放设备（完全无声）";
    r.adjustBtn.classList.toggle("on", !!client.adjust_blocked);
    r.adjustBtn.textContent = client.adjust_blocked ? "恢复调节" : "禁调";
    r.adjustBtn.title = "禁止调节：强制锁定音量、拦截音量键并关闭系统音量弹窗";

    r.check.checked = state.selected.has(client.id);
    tr.classList.toggle("selected", r.check.checked);
  }

  function renderTable() {
    const list = visibleClients("machines");
    const seen = new Set();
    list.forEach((c) => {
      seen.add(c.id);
      syncRow(c);
    });
    state.rows.forEach((tr, id) => {
      if (!seen.has(id)) {
        tr.remove();
        state.rows.delete(id);
      }
    });
    const tbody = $("#table-body");
    const currentOrder = Array.from(tbody.children).map((n) => n.dataset.id);
    const targetOrder = list.map((c) => c.id);
    if (currentOrder.join("|") !== targetOrder.join("|")) {
      targetOrder.forEach((id) => {
        const tr = state.rows.get(id);
        if (tr) tbody.appendChild(tr);
      });
    }

    $("#empty-table").hidden = list.length !== 0;
    $("#check-all").checked = list.length > 0 && list.every((c) => state.selected.has(c.id));
    renderBatchBar();
  }

  function renderBatchBar() {
    const n = state.selected.size;
    $("#batch-bar").hidden = n === 0;
    $("#batch-count").textContent = n;
  }

  /* ------------------------------------------------------------------ */
  /* 渲染：日志                                                         */
  /* ------------------------------------------------------------------ */
  function renderLogs() {
    const box = $("#log-list");
    const list = state.logs.filter((l) => state.logLevel === "all" || l.level === state.logLevel);
    box.innerHTML = list
      .slice(-260)
      .map(
        (l) => `<div class="log-row">
          <span class="log-time">${esc(l.time)}</span>
          <span class="log-level ${esc(l.level)}">${esc((l.level || "info").toUpperCase())}</span>
          <span class="log-msg">${esc(l.message)}</span>
        </div>`
      )
      .join("");
    $("#empty-logs").hidden = list.length !== 0;
    if ($("#log-autoscroll").checked) box.scrollTop = box.scrollHeight;
  }

  /* ------------------------------------------------------------------ */
  /* 总渲染                                                             */
  /* ------------------------------------------------------------------ */
  // 50 台以上机器时心跳/日志推送很密，统一节流到约 6fps，且只渲染当前可见视图。
  let renderTimer = null;
  function render(immediate) {
    if (immediate) {
      if (renderTimer) { clearTimeout(renderTimer); renderTimer = null; }
      renderNow();
      return;
    }
    if (renderTimer) return;
    renderTimer = setTimeout(() => {
      renderTimer = null;
      renderNow();
    }, 160);
  }

  function renderNow() {
    renderStats();
    renderServer();
    if (state.view === "dashboard") renderCards();
    else if (state.view === "machines") renderTable();
    syncSettingsForm();
  }

  function syncSettingsForm() {
    const p = state.policy || {};
    const gv = $("#global-volume");
    if (gv && document.activeElement !== gv && p.volume != null) {
      const v = pct(p.volume);
      gv.value = v;
      gv.style.setProperty("--val", v + "%");
      $("#global-volume-label").textContent = v + "%";
    }
    // 用户正在编辑设置页但还没点保存时，不要用服务端推送把未保存的改动冲掉
    if (state.settingsDirty) return;
    if (p.volume != null) {
      const v = pct(p.volume);
      const el = $("#set-default-volume");
      if (document.activeElement !== el) {
        el.value = v;
        el.style.setProperty("--val", v + "%");
        $("#set-default-volume-label").textContent = v + "%";
      }
    }
    const opt = state.options || {};
    const auto = $("#set-auto-sync");
    if (document.activeElement !== auto && typeof opt.auto_sync === "boolean") {
      auto.checked = opt.auto_sync;
      state.settings.autoSync = opt.auto_sync;
    }
    const bk = $("#set-block-keys");
    if (document.activeElement !== bk && typeof opt.block_keys === "boolean") {
      bk.checked = opt.block_keys;
      state.settings.blockKeys = opt.block_keys;
    }
    const syncChk = (id, val) => {
      const el = $(id);
      if (el && document.activeElement !== el && typeof val === "boolean") el.checked = val;
    };
    syncChk("#set-default-muted", p.muted);
    syncChk("#set-default-device", p.device_disabled);
    syncChk("#set-default-adjust", p.adjust_blocked);
  }

  /* ------------------------------------------------------------------ */
  /* 指令下发                                                           */
  /* ------------------------------------------------------------------ */
  async function sendCommand(action, ids, volume) {
    try {
      const res = await api("/api/cmd", { action, ids: ids || [], volume });
      if (res.ok) {
        const label = {
          mute: "静音",
          unmute: "取消静音",
          set_volume: "设置音量",
          lock: "锁定音量",
          unlock: "解除锁定",
          sync: "同步策略",
          disable_audio: "禁用声卡",
          enable_audio: "恢复声卡",
          block_adjust: "禁止调节音量",
          unblock_adjust: "恢复调节音量",
        }[action] || action;
        toast(`${label} 已下发（${res.sent} 台）`, "ok");
      } else {
        toast(res.message || "指令下发失败", "warn");
      }
    } catch (err) {
      toast("无法连接控制台服务：" + err.message, "error");
    }
  }

  function confirmAction(title, text, okText) {
    if (!state.settings.confirm) return Promise.resolve(true);
    return new Promise((resolve) => {
      openModal({
        title,
        body: `<p>${text}</p>`,
        buttons: [
          { text: "取消", kind: "ghost", onClick: () => closeModal() },
          {
            text: okText || "确认",
            kind: "primary",
            onClick: () => {
              closeModal();
              resolve(true);
            },
          },
        ],
        onClose: () => resolve(false),
      });
    });
  }

  /* ------------------------------------------------------------------ */
  /* 弹窗                                                               */
  /* ------------------------------------------------------------------ */
  let modalOnClose = null;

  function openModal({ title, body, buttons, onClose }) {
    const root = $("#modal-root");
    $("#modal-title").textContent = title || "提示";
    $("#modal-body").innerHTML = body || "";
    const foot = $("#modal-foot");
    foot.innerHTML = "";
    (buttons || []).forEach((b) => {
      const btn = document.createElement("button");
      btn.className = "btn " + (b.kind || "ghost");
      btn.textContent = b.text;
      btn.addEventListener("click", () => b.onClick && b.onClick());
      foot.appendChild(btn);
    });
    modalOnClose = onClose || null;
    root.hidden = false;
  }

  function closeModal() {
    $("#modal-root").hidden = true;
    if (modalOnClose) {
      const fn = modalOnClose;
      modalOnClose = null;
      fn();
    }
  }

  function promptVolume(ids) {
    openModal({
      title: "设置音量",
      body: `
        <p>将选中机器音量设为 <strong id="modal-vol-label">50%</strong>，并锁定音量按键。</p>
        <input type="range" class="range" id="modal-vol" min="0" max="100" step="1" value="50" style="--val:50%">
      `,
      buttons: [
        { text: "取消", kind: "ghost", onClick: closeModal },
        {
          text: "下发",
          kind: "primary",
          onClick: () => {
            const v = Number($("#modal-vol").value) / 100;
            closeModal();
            sendCommand("set_volume", ids, v);
          },
        },
      ],
    });
    const range = $("#modal-vol");
    range.addEventListener("input", () => {
      range.style.setProperty("--val", range.value + "%");
      $("#modal-vol-label").textContent = range.value + "%";
    });
  }

  /* ------------------------------------------------------------------ */
  /* 视图切换                                                           */
  /* ------------------------------------------------------------------ */
  function switchView(name) {
    if (!PAGE_META[name]) return;
    state.view = name;
    $$(".nav-item").forEach((b) => b.classList.toggle("active", b.dataset.view === name));
    $$(".view").forEach((v) => v.classList.toggle("active", v.id === "view-" + name));
    $("#page-title").textContent = PAGE_META[name].title;
    $("#page-sub").textContent = PAGE_META[name].sub;
    if (name === "logs") $("#nav-log-dot").hidden = true;
    if (name === "logs") {
      if (logsTimer) { clearTimeout(logsTimer); logsTimer = null; }
      renderLogs();
    } else if (name === "dashboard") {
      renderCards();
    } else if (name === "machines") {
      renderTable();
    } else if (name === "settings") {
      syncSettingsForm();
    }
    window.scrollTo({ top: 0, behavior: "smooth" });
    localStorage.setItem("ac.view", name);
  }

  /* ------------------------------------------------------------------ */
  /* 事件绑定                                                           */
  /* ------------------------------------------------------------------ */
  function bind() {
    $$(".nav-item").forEach((btn) =>
      btn.addEventListener("click", () => switchView(btn.dataset.view))
    );
    $$("[data-goto]").forEach((btn) =>
      btn.addEventListener("click", () => switchView(btn.dataset.goto))
    );

    // 主题
    const applyTheme = (theme) => {
      document.documentElement.dataset.theme = theme;
      localStorage.setItem("ac.theme", theme);
      $("#btn-theme use").setAttribute("href", theme === "dark" ? "#i-sun" : "#i-moon");
    };
    applyTheme(PAGE_QS.get("theme") || localStorage.getItem("ac.theme") || "light");
    $("#btn-theme").addEventListener("click", () =>
      applyTheme(document.documentElement.dataset.theme === "dark" ? "light" : "dark")
    );

    // 刷新
    $("#btn-refresh").addEventListener("click", async () => {
      try {
        const data = await api("/api/state", null, "GET");
        applyState(data);
        toast("状态已刷新", "ok");
      } catch (e) {
        toast("刷新失败：" + e.message, "error");
      }
    });

    // 全部静音 / 恢复
    $("#btn-mute-all").addEventListener("click", async () => {
      if (!state.clients.length) return toast("当前没有在线机器", "warn");
      const ok = await confirmAction("全部静音", `将 <strong>${state.clients.length}</strong> 台在线机器全部静音，并锁定音量键。`, "全部静音");
      if (ok) sendCommand("mute", []);
    });

    $("#btn-unmute-all").addEventListener("click", () => {
      if (!state.clients.length) return toast("当前没有在线机器", "warn");
      sendCommand("unmute", []);
    });

    // 全局音量
    const gv = $("#global-volume");
    gv.addEventListener("input", () => {
      gv.style.setProperty("--val", gv.value + "%");
      $("#global-volume-label").textContent = gv.value + "%";
    });
    $("#btn-apply-all").addEventListener("click", () => {
      if (!state.clients.length) return toast("当前没有在线机器", "warn");
      sendCommand("set_volume", [], Number(gv.value) / 100);
    });
    $("#btn-lock-all").addEventListener("click", () => sendCommand("lock", []));
    $("#btn-unlock-all").addEventListener("click", () => sendCommand("unlock", []));
    $("#btn-device-off-all").addEventListener("click", async () => {
      if (!state.clients.length) return toast("当前没有在线机器", "warn");
      const ok = await confirmAction(
        "全部禁用声卡",
        `将禁用 <strong>${state.clients.length}</strong> 台在线机器的播放设备（完全无声，学生无法调节）。`,
        "全部禁用"
      );
      if (ok) sendCommand("disable_audio", []);
    });
    $("#btn-device-on-all").addEventListener("click", () => {
      if (!state.clients.length) return toast("当前没有在线机器", "warn");
      sendCommand("enable_audio", []);
    });
    $("#btn-adjust-off-all").addEventListener("click", () => {
      if (!state.clients.length) return toast("当前没有在线机器", "warn");
      sendCommand("block_adjust", []);
    });
    $("#btn-adjust-on-all").addEventListener("click", () => {
      if (!state.clients.length) return toast("当前没有在线机器", "warn");
      sendCommand("unblock_adjust", []);
    });

    // 搜索
    $("#search-dash").addEventListener("input", (e) => {
      state.query.dashboard = e.target.value;
      renderCards();
    });
    $("#search-machines").addEventListener("input", (e) => {
      state.query.machines = e.target.value;
      renderTable();
    });

    // 筛选
    $$("#filter-chips .chip").forEach((chip) =>
      chip.addEventListener("click", () => {
        $$("#filter-chips .chip").forEach((c) => c.classList.remove("active"));
        chip.classList.add("active");
        state.filter = chip.dataset.filter;
        renderTable();
      })
    );

    // 排序
    $$(".table th.sortable").forEach((th) =>
      th.addEventListener("click", () => {
        const key = th.dataset.sort;
        if (state.sort.key === key) state.sort.dir *= -1;
        else state.sort = { key, dir: 1 };
        $$(".table th").forEach((x) => x.classList.remove("sort-asc", "sort-desc"));
        th.classList.add(state.sort.dir > 0 ? "sort-asc" : "sort-desc");
        renderTable();
      })
    );

    // 全选
    $("#check-all").addEventListener("change", (e) => {
      const list = visibleClients("machines");
      if (e.target.checked) list.forEach((c) => state.selected.add(c.id));
      else list.forEach((c) => state.selected.delete(c.id));
      renderTable();
    });
    $("#btn-clear-selection").addEventListener("click", () => {
      state.selected.clear();
      renderTable();
    });

    // 批量操作
    $$("[data-batch]").forEach((btn) =>
      btn.addEventListener("click", async () => {
        const ids = Array.from(state.selected);
        if (!ids.length) return;
        const action = btn.dataset.batch;
        if (action === "volume") return promptVolume(ids);
        if (action === "mute") {
          const ok = await confirmAction("批量静音", `将选中的 <strong>${ids.length}</strong> 台机器静音。`, "静音");
          if (!ok) return;
        }
        if (action === "disable_audio") {
          const ok = await confirmAction(
            "批量禁用声卡",
            `将禁用选中的 <strong>${ids.length}</strong> 台机器的播放设备（完全无声，学生无法调节）。`,
            "禁用声卡"
          );
          if (!ok) return;
        }
        sendCommand(action, ids);
      })
    );

    // 导出
    $("#btn-export").addEventListener("click", () => {
      window.location.href = "/api/export.csv";
    });

    // 日志
    $$("#log-chips .chip").forEach((chip) =>
      chip.addEventListener("click", () => {
        $$("#log-chips .chip").forEach((c) => c.classList.remove("active"));
        chip.classList.add("active");
        state.logLevel = chip.dataset.level;
        renderLogs();
      })
    );
    $("#btn-clear-logs").addEventListener("click", () => {
      state.logs = [];
      renderLogs();
      toast("本地日志视图已清空", "ok");
    });

    // 设置
    const dv = $("#set-default-volume");
    dv.addEventListener("input", () => {
      state.settingsDirty = true;
      dv.style.setProperty("--val", dv.value + "%");
      $("#set-default-volume-label").textContent = dv.value + "%";
    });

    const loadPrefs = () => {
      $("#set-auto-sync").checked = state.settings.autoSync;
      $("#set-block-keys").checked = state.settings.blockKeys;
      $("#set-confirm").checked = state.settings.confirm;
      const savedVol = localStorage.getItem("ac.defaultVolume");
      if (savedVol != null) {
        dv.value = savedVol;
        dv.style.setProperty("--val", savedVol + "%");
        $("#set-default-volume-label").textContent = savedVol + "%";
      }
    };
    loadPrefs();

    $("#set-confirm").addEventListener("change", (e) => {
      state.settings.confirm = e.target.checked;
      localStorage.setItem("ac.confirm", e.target.checked ? "1" : "0");
    });
    $("#set-block-keys").addEventListener("change", (e) => {
      state.settings.blockKeys = e.target.checked;
      state.settingsDirty = true;
    });
    $("#set-auto-sync").addEventListener("change", (e) => {
      state.settings.autoSync = e.target.checked;
      state.settingsDirty = true;
    });
    ["#set-default-muted", "#set-default-device", "#set-default-adjust"].forEach((id) => {
      const el = $(id);
      if (el) el.addEventListener("change", () => { state.settingsDirty = true; });
    });

    $("#btn-save-settings").addEventListener("click", async () => {
      const v = Number(dv.value) / 100;
      localStorage.setItem("ac.defaultVolume", dv.value);
      try {
        await api("/api/settings", {
          volume: v,
          muted: $("#set-default-muted").checked,
          locked: true,
          device_disabled: $("#set-default-device").checked,
          adjust_blocked: $("#set-default-adjust").checked,
          auto_sync: state.settings.autoSync,
          block_keys: state.settings.blockKeys,
        });
        await api("/api/apply", {});
        state.settingsDirty = false;
        toast("默认策略已保存并下发", "ok");
      } catch (e) {
        toast("保存失败：" + e.message, "error");
      }
    });

    $("#btn-reset-settings").addEventListener("click", () => {
      dv.value = 50;
      dv.style.setProperty("--val", "50%");
      $("#set-default-volume-label").textContent = "50%";
      $("#set-default-muted").checked = false;
      $("#set-default-device").checked = false;
      $("#set-default-adjust").checked = false;
      $("#set-auto-sync").checked = true;
      $("#set-block-keys").checked = true;
      state.settings.autoSync = true;
      state.settings.blockKeys = true;
      state.settingsDirty = true;
      localStorage.removeItem("ac.defaultVolume");
      toast("已恢复默认值，点击保存后生效", "ok");
    });

    // 弹窗关闭
    $("#modal-close").addEventListener("click", closeModal);
    $(".modal-backdrop").addEventListener("click", closeModal);

    // 快捷键
    document.addEventListener("keydown", (e) => {
      if (e.key === "Escape") {
        if (!$("#modal-root").hidden) closeModal();
        return;
      }
      const tag = (document.activeElement && document.activeElement.tagName) || "";
      if (e.key === "/" && !/INPUT|TEXTAREA/.test(tag)) {
        e.preventDefault();
        const input = state.view === "machines" ? $("#search-machines") : $("#search-dash");
        if (input && input.offsetParent) input.focus();
      }
    });

    /* ---- 账户 ---- */
    async function doLogout() {
      try {
        await api("/api/logout", {});
      } catch (e) {}
      location.replace("/login");
    }
    if ($("#btn-logout")) $("#btn-logout").addEventListener("click", doLogout);
    if ($("#btn-logout-2")) $("#btn-logout-2").addEventListener("click", doLogout);

    // 顶栏「默认密码」徽标：点击跳到账户安全并聚焦原密码框
    const pwdBadge = $("#pwd-badge");
    if (pwdBadge) {
      pwdBadge.addEventListener("click", () => {
        switchView("settings");
        const panel = $("#pwd-old");
        if (panel) {
          panel.scrollIntoView({ block: "center", behavior: "smooth" });
          setTimeout(() => panel.focus(), 260);
        }
      });
    }

    const savePwd = $("#btn-save-password");
    if (savePwd) {
      savePwd.addEventListener("click", async () => {
        const oldPwd = $("#pwd-old").value;
        const p1 = $("#pwd-new").value;
        const p2 = $("#pwd-confirm").value;
        if (!oldPwd) { toast("请输入原密码", "warn"); return; }
        if (p1.length < 6) { toast("新密码至少 6 位", "warn"); return; }
        if (p1 !== p2) { toast("两次输入的新密码不一致", "warn"); return; }
        try {
          await api("/api/password", { old: oldPwd, new: p1 });
          state.account.default_password = false;
          $("#pwd-old").value = "";
          $("#pwd-new").value = "";
          $("#pwd-confirm").value = "";
          renderServer();
          toast("密码已修改，请牢记", "ok");
        } catch (e) {
          toast("修改失败：" + e.message, "error");
        }
      });
    }

    // 每秒刷新"最后心跳 / 运行时长"
    setInterval(() => {
      renderServer();
      if (state.view === "machines") {
        state.rows.forEach((tr, id) => {
          const c = currentClient(id);
          if (c) tr._refs.hb.textContent = timeAgo(c.last_seen || Date.now() / 1000);
        });
      }
    }, 1000);
  }

  /* ------------------------------------------------------------------ */
  /* 初始化                                                             */
  /* ------------------------------------------------------------------ */
  async function init() {
    // 读取本地偏好
    state.settings.confirm = localStorage.getItem("ac.confirm") !== "0";
    STATIC_MODE = PAGE_QS.has("static");

    bind();
    switchView(PAGE_QS.get("view") || localStorage.getItem("ac.view") || "dashboard");
    render(true);

    // ?static=1：只拉取一次状态，不建立 SSE（用于截图 / 静态预览）
    if (PAGE_QS.has("static")) {
      try {
        const data = await api("/api/state", null, "GET");
        applyState(data);
        const logs = await api("/api/logs", null, "GET");
        state.logs = Array.isArray(logs) ? logs : [];
        renderLogs();
        setLive(true, "预览模式");
      } catch (e) {
        setLive(false, "无法连接服务");
      }
    } else {
      connect();
    }
  }

  document.addEventListener("DOMContentLoaded", init);
})();
