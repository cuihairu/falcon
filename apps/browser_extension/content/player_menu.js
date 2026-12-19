// SNIFF-004: 播放器悬浮下载菜单。
// 匹配到 video/audio/带 data-falcon-player-url 的元素时显示；没有可下载源时
// 不显示菜单，用户仍可使用扩展弹窗里的本页资源列表。
(function () {
  "use strict";

  const api = globalThis.browser || globalThis.chrome;
  const core = globalThis.FalconPlayerMenuCore;
  if (!api || !core) return;

  const menuTitle = api.i18n?.getMessage?.("playerMenuTitle") || "Choose a player";
  const hideSiteText = api.i18n?.getMessage?.("playerMenuHideSite") || "Hide on this site";
  const sendText = api.i18n?.getMessage?.("sendToFalcon") || "Send to Falcon";
  const noPlayersText = api.i18n?.getMessage?.("playerMenuNoPlayers") ||
    "No playable source found. Open the Falcon popup to see this page's resources.";

  const hostname = location.hostname || "";
  let root = null;
  let list = null;
  let status = null;
  let players = [];
  let refreshTimer = 0;

  function sendMessage(message) {
    return new Promise((resolve) => {
      try {
        api.runtime.sendMessage(message, (response) => resolve(response || { ok: false }));
      } catch (_) {
        resolve({ ok: false });
      }
    });
  }

  function filenameOf(url) {
    try {
      return decodeURIComponent(new URL(url).pathname.split("/").pop() || "media");
    } catch (_) {
      return "media";
    }
  }

  function ensureRoot() {
    if (root) return;
    root = document.createElement("div");
    root.className = "falcon-player-menu";
    root.setAttribute("role", "dialog");
    root.setAttribute("aria-label", menuTitle);
    root.style.display = "none";

    const button = document.createElement("button");
    button.type = "button";
    button.className = "falcon-player-menu__button";
    button.textContent = "Falcon";
    button.setAttribute("aria-label", menuTitle);
    button.setAttribute("aria-expanded", "false");
    button.addEventListener("click", () => {
      const open = root.classList.toggle("is-open");
      button.setAttribute("aria-expanded", open ? "true" : "false");
      if (open) renderList();
    });

    const panel = document.createElement("div");
    panel.className = "falcon-player-menu__panel";

    const title = document.createElement("div");
    title.className = "falcon-player-menu__title";
    title.textContent = menuTitle;
    panel.appendChild(title);

    list = document.createElement("div");
    list.className = "falcon-player-menu__list";
    panel.appendChild(list);

    status = document.createElement("div");
    status.className = "falcon-player-menu__status";
    status.setAttribute("role", "status");
    panel.appendChild(status);

    const hide = document.createElement("button");
    hide.type = "button";
    hide.className = "falcon-player-menu__hide";
    hide.textContent = hideSiteText;
    hide.addEventListener("click", async () => {
      await sendMessage({ type: "hidePlayerMenuForHost", host: hostname });
      root.style.display = "none";
    });
    panel.appendChild(hide);

    root.addEventListener("keydown", (event) => {
      if (event.key === "Escape") {
        root.classList.remove("is-open");
        button.setAttribute("aria-expanded", "false");
        event.stopPropagation();
      }
    });

    root.appendChild(button);
    root.appendChild(panel);
    attachToFullscreenHost();
  }

  function attachToFullscreenHost() {
    if (!root) return;
    const host = core.chooseOverlayHost(document);
    if (host && root.parentElement !== host) host.appendChild(root);
  }

  function setStatus(text) {
    if (status) status.textContent = text || "";
  }

  function renderList() {
    if (!list) return;
    list.replaceChildren();
    setStatus("");
    if (!players.length) {
      const empty = document.createElement("div");
      empty.className = "falcon-player-menu__empty";
      empty.textContent = noPlayersText;
      list.appendChild(empty);
      return;
    }
    for (const player of players) {
      const row = document.createElement("div");
      row.className = "falcon-player-menu__row";
      const label = document.createElement("span");
      label.className = "falcon-player-menu__label";
      label.textContent = player.label;
      const button = document.createElement("button");
      button.type = "button";
      button.textContent = sendText;
      button.addEventListener("click", async () => {
        setStatus("");
        const response = await sendMessage({
          type: "sendUrlToFalcon",
          url: player.url,
          kind: player.kind,
          mime: player.kind === "hls"
            ? "application/vnd.apple.mpegurl"
            : player.kind === "dash"
              ? "application/dash+xml"
              : "",
          referrer: location.href,
          filename: filenameOf(player.url),
          userAgent: navigator.userAgent || "",
        });
        setStatus(response && response.ok ? "OK" : (response?.error || "Falcon download failed"));
      });
      row.appendChild(label);
      row.appendChild(button);
      list.appendChild(row);
    }
  }

  function hideMenu() {
    if (root) {
      root.style.display = "none";
      root.classList.remove("is-open");
    }
  }

  async function refresh() {
    let settings;
    try {
      settings = await sendMessage({ type: "getPlayerMenuSettings" });
    } catch (_) {
      hideMenu();
      return;
    }
    if (!settings || !settings.ok || !settings.enabled || !settings.sniffMedia) {
      hideMenu();
      return;
    }
    if (core.isHostHidden(hostname, settings.hiddenHosts)) {
      hideMenu();
      return;
    }
    players = core.collectPlayers(document);
    if (!players.length) {
      hideMenu();
      return;
    }
    ensureRoot();
    renderList();
    attachToFullscreenHost();
    root.style.display = "flex";
  }

  function scheduleRefresh() {
    clearTimeout(refreshTimer);
    refreshTimer = setTimeout(refresh, 120);
  }

  document.addEventListener("fullscreenchange", attachToFullscreenHost);
  document.addEventListener("webkitfullscreenchange", attachToFullscreenHost);
  document.addEventListener("fullscreenchange", scheduleRefresh);
  window.addEventListener("falcon-media-discovered", scheduleRefresh);
  if (typeof MutationObserver !== "undefined") {
    new MutationObserver(scheduleRefresh).observe(document.documentElement || document.body, {
      childList: true,
      subtree: true,
    });
  }
  scheduleRefresh();
})();
