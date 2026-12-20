const DEFAULT_SETTINGS = Object.freeze({
  enabled: true,
  apiBaseUrl: "http://127.0.0.1:51337",
  launchFalconIfUnavailable: true,
  sniffMedia: true,
  sniffIncludeSegments: false,
  sniffMaxItemsPerTab: 80,
  disabledHosts: [],
  sendTarget: "desktop",
  daemonUrl: "http://127.0.0.1:6800",
});

function i18n(key) {
  return api.i18n.getMessage(key) || key;
}

const resourceCore = globalThis.FalconResourcePanelCore;

function storageGet(keys) {
  return new Promise((resolve) => api.storage.sync.get(keys, resolve));
}

function storageSet(values) {
  return new Promise((resolve) => api.storage.sync.set(values, resolve));
}

async function getActiveTab() {
  const [tab] = await api.tabs.query({ active: true, currentWindow: true });
  return tab;
}

function getHostname(url) {
  try {
    return new URL(url).hostname;
  } catch {
    return "";
  }
}

function normalizeHost(host) {
  return host.trim().toLowerCase();
}

function hostMatches(host, rule) {
  const h = normalizeHost(host);
  const r = normalizeHost(rule);
  if (!h || !r) return false;
  if (h === r) return true;
  return h.endsWith("." + r);
}

function isHostDisabled(host, disabledHosts) {
  return disabledHosts.some((rule) => hostMatches(host, rule));
}

async function loadSettings() {
  const stored = await storageGet(Object.keys(DEFAULT_SETTINGS));
  return {
    ...DEFAULT_SETTINGS,
    ...stored,
    disabledHosts: Array.isArray(stored.disabledHosts) ? stored.disabledHosts : DEFAULT_SETTINGS.disabledHosts,
  };
}

async function saveSettings(settings) {
  await storageSet(settings);
}

async function main() {
  document.getElementById("title").textContent = i18n("popupTitle");
  document.getElementById("enabledLabel").textContent = i18n("enabledLabel");
  document.getElementById("siteLabel").textContent = i18n("siteLabel");
  document.getElementById("skipOnce").textContent = i18n("skipOnce");
  document.getElementById("openOptions").textContent = i18n("openOptions");
  document.getElementById("snifferTitle").textContent = i18n("snifferTitle");
  document.getElementById("snifferClear").textContent = i18n("snifferClear");
  document.getElementById("tasksTitle").textContent = i18n("tasksTitle");
  document.getElementById("tasksRefresh").textContent = i18n("refresh");
  document.getElementById("collectLinks").textContent = i18n("collectLinks");

  const statusEl = document.getElementById("status");
  const enabledEl = document.getElementById("enabled");
  const compatNoticeEl = document.getElementById("compatNotice");
  const toggleSiteEl = document.getElementById("toggleSite");
  const snifferEmptyEl = document.getElementById("snifferEmpty");
  const mediaListEl = document.getElementById("mediaList");
  const mediaFilterEl = document.getElementById("mediaFilter");
  const mediaQueryEl = document.getElementById("mediaQuery");
  const sendSelectedEl = document.getElementById("sendSelected");
  const retryFailedEl = document.getElementById("retryFailed");
  const mediaSummaryEl = document.getElementById("mediaSummary");

  sendSelectedEl.textContent = i18n("sendSelected");
  retryFailedEl.textContent = i18n("retryFailed");
  mediaQueryEl.placeholder = i18n("resourceFilterPlaceholder");
  for (const [value, key] of [
    ["all", "resourceFilterAll"],
    ["video", "resourceFilterVideo"],
    ["audio", "resourceFilterAudio"],
    ["hls", "resourceFilterHls"],
    ["dash", "resourceFilterDash"],
    ["image", "resourceFilterImage"],
    ["subtitle", "resourceFilterSubtitle"],
    ["document", "resourceFilterDocument"],
  ]) {
    const option = document.createElement("option");
    option.value = value;
    option.textContent = i18n(key);
    mediaFilterEl.appendChild(option);
  }

  if (!api.downloads?.onCreated?.addListener) {
    compatNoticeEl.hidden = false;
    compatNoticeEl.textContent = i18n("downloadInterceptionUnavailable");
  }

  const tab = await getActiveTab();
  const host = getHostname(tab?.url || "");
  document.getElementById("siteHost").textContent = host || "-";

  const settings = await loadSettings();
  enabledEl.checked = !!settings.enabled;

  const disabled = host ? isHostDisabled(host, settings.disabledHosts) : false;
  toggleSiteEl.textContent = disabled ? i18n("enableSite") : i18n("disableSite");
  toggleSiteEl.disabled = !host;

  let mediaItems = [];
  let selected = new Set();
  let failed = new Set();
  let failedItems = new Map();
  let itemOptions = new Map();
  let mediaFilter = "all";
  let mediaQuery = "";

  function itemId(item) {
    return item.requestId || item.url || item.filename || "";
  }

  function updateSummary(visibleCount) {
    const shown = Math.min(visibleCount, 20);
    mediaSummaryEl.textContent = [
      `${shown}/${mediaItems.length}`,
      `${selected.size} ${i18n("resourceSelected")}`,
      `${failed.size} ${i18n("resourceFailed")}`,
    ].join(" · ");
    sendSelectedEl.disabled = selected.size === 0;
    retryFailedEl.disabled = failed.size === 0;
  }

  async function refreshMediaList() {
    mediaListEl.replaceChildren();
    snifferEmptyEl.textContent = "";
    if (typeof tab?.id !== "number") {
      snifferEmptyEl.textContent = i18n("snifferEmpty");
      updateSummary(0);
      return;
    }
    const res = await api.runtime.sendMessage({ type: "getMediaForTab", tabId: tab.id });
    mediaItems = Array.isArray(res?.items) ? res.items : [];
    selected = new Set();
    failed = new Set();
    failedItems = new Map();
    itemOptions = new Map();
    if (mediaItems.length === 0) {
      snifferEmptyEl.textContent = i18n("snifferEmpty");
      updateSummary(0);
      return;
    }
    renderMediaList();
  }

  function renderMediaList() {
    mediaListEl.replaceChildren();
    const visible = resourceCore.filterItems(mediaItems, mediaFilter, mediaQuery);
    snifferEmptyEl.textContent = visible.length ? "" : i18n("resourceNoMatch");
    for (const item of visible.slice(0, 20)) {
      const key = itemId(item);
      const options = itemOptions.get(key) || {};
      const container = document.createElement("div");
      container.className = failed.has(key) ? "mediaItem is-failed" : "mediaItem";

      const selectRow = document.createElement("label");
      selectRow.className = "resourceSelect";
      const check = document.createElement("input");
      check.type = "checkbox";
      check.checked = selected.has(key);
      check.addEventListener("change", () => {
        selected = resourceCore.toggleSelection(selected, key, check.checked);
        updateSummary(visible.length);
      });
      const selectLabel = document.createElement("span");
      selectLabel.textContent = i18n("resourceSelect");
      selectRow.append(check, selectLabel);
      container.appendChild(selectRow);

      const title = document.createElement("div");
      title.className = "mediaTitle";
      const name = item.filename || item.label || "";
      title.textContent = `${item.label || "Media"}${name ? ` — ${name}` : ""}`;

      const meta = document.createElement("div");
      meta.className = "mediaMeta";
      const uHost = getHostname(item.url || "");
      const size = typeof item.size === "number" ? `${Math.round(item.size / 1024)} KB` : "";
      meta.textContent = [uHost, item.mime || item.kind, size].filter(Boolean).join(" · ");

      const url = document.createElement("div");
      url.className = "mediaUrl";
      url.title = item.url || "";
      url.textContent = item.url || "";

      if (item.kind === "image") {
        const image = document.createElement("img");
        image.className = "mediaPreview";
        image.src = item.url || "";
        image.alt = name || "preview";
        image.loading = "lazy";
        container.appendChild(image);
      } else if (item.kind === "subtitle") {
        const snippet = document.createElement("pre");
        snippet.className = "mediaSnippet";
        snippet.textContent = i18n("previewLoading");
        container.appendChild(snippet);
        if (typeof fetch === "function") {
          fetch(item.url)
            .then((response) => (response.ok ? response.text() : Promise.reject()))
            .then((text) => { snippet.textContent = String(text).slice(0, 2000); })
            .catch(() => { snippet.textContent = i18n("previewUnavailable"); });
        } else {
          snippet.textContent = i18n("previewUnavailable");
        }
      }

      // SNIFF-002 / SNIFF-003: 画质与选轨只传选择，由 daemon 按能力解析。
      if (item.kind === "hls") {
        const qualityRow = document.createElement("label");
        qualityRow.className = "mediaMeta";
        qualityRow.textContent = i18n("hlsQualityLabel");
        const quality = document.createElement("select");
        for (const [value, labelKey] of [
          ["auto", "hlsQualityAuto"],
          ["best", "hlsQualityBest"],
          ["worst", "hlsQualityWorst"],
        ]) {
          const option = document.createElement("option");
          option.value = value;
          option.textContent = i18n(labelKey);
          quality.appendChild(option);
        }
        quality.value = options.hlsQuality || "auto";
        quality.addEventListener("change", () => {
          options.hlsQuality = quality.value;
          itemOptions.set(key, options);
        });
        qualityRow.appendChild(quality);
        container.appendChild(qualityRow);

        // SNIFF-006: 显式录制开关。未开启时停止直播会话仍不落盘，避免误改既有语义。
        const liveRow = document.createElement("label");
        liveRow.className = "mediaMeta";
        liveRow.textContent = i18n("liveRecordingLabel");
        const liveBox = document.createElement("input");
        liveBox.type = "checkbox";
        liveBox.checked = options.liveRecording === true;
        liveBox.addEventListener("change", () => {
          options.liveRecording = liveBox.checked;
          itemOptions.set(key, options);
        });
        liveRow.appendChild(liveBox);
        container.appendChild(liveRow);
      }

      if (item.kind === "dash") {
        for (const [field, labelKey] of [
          ["dashVideo", "dashVideoQualityLabel"],
          ["dashAudio", "dashAudioQualityLabel"],
        ]) {
          const row = document.createElement("label");
          row.className = "mediaMeta";
          row.textContent = i18n(labelKey);
          const select = document.createElement("select");
          for (const [value, optionKey] of [
            ["auto", "hlsQualityAuto"],
            ["best", "hlsQualityBest"],
            ["worst", "hlsQualityWorst"],
          ]) {
            const option = document.createElement("option");
            option.value = value;
            option.textContent = i18n(optionKey);
            select.appendChild(option);
          }
          select.value = options[field] || "auto";
          select.addEventListener("change", () => {
            options[field] = select.value;
            itemOptions.set(key, options);
          });
          row.appendChild(select);
          container.appendChild(row);
        }
      }

      const actions = document.createElement("div");
      actions.className = "mediaActions";

      const btnSend = document.createElement("button");
      btnSend.textContent = i18n("sendToFalcon");
      btnSend.addEventListener("click", () => sendResources([item]));

      const btnDownload = document.createElement("button");
      btnDownload.textContent = i18n("downloadInBrowser");
      btnDownload.addEventListener("click", async () => {
        statusEl.textContent = "";
        btnDownload.disabled = true;
        const ok = await api.runtime.sendMessage({ type: "downloadInBrowser", url: item.url });
        statusEl.textContent = ok?.ok ? i18n("done") : i18n("failed");
        btnDownload.disabled = false;
      });

      const btnCopy = document.createElement("button");
      btnCopy.textContent = i18n("copyUrl");
      btnCopy.addEventListener("click", async () => {
        try {
          await navigator.clipboard.writeText(item.url || "");
          statusEl.textContent = i18n("done");
        } catch {
          statusEl.textContent = i18n("failed");
        }
      });

      actions.append(btnSend, btnDownload, btnCopy);
      if (item.kind === "document") {
        const btnPreview = document.createElement("button");
        btnPreview.textContent = i18n("resourcePreview");
        btnPreview.addEventListener("click", () => api.tabs.create({ url: item.url }));
        actions.appendChild(btnPreview);
      }
      container.append(title, meta, url, actions);
      mediaListEl.appendChild(container);
    }
    updateSummary(visible.length);
  }

  async function sendResource(item) {
    const key = itemId(item);
    const options = itemOptions.get(key) || {};
    try {
      const response = await api.runtime.sendMessage({
        type: "sendUrlToFalcon",
        url: item.url,
        kind: item.kind || "",
        mime: item.mime || "",
        hlsQuality: options.hlsQuality || "auto",
        liveRecording: options.liveRecording === true,
        dashVideo: options.dashVideo || "auto",
        dashAudio: options.dashAudio || "auto",
        referrer: item.requestReferrer || tab.url || "",
        filename: item.filename || "",
        userAgent: item.requestUserAgent || navigator.userAgent || "",
      });
      return { id: key, item, ok: !!response?.ok, error: response?.error || "" };
    } catch (error) {
      return { id: key, item, ok: false, error: String((error && error.message) || error) };
    }
  }

  async function sendResources(items) {
    statusEl.textContent = "";
    const results = [];
    for (const item of items) results.push(await sendResource(item));
    const applied = resourceCore.applySendResults(selected, failed, results);
    selected = applied.selection;
    failed = applied.failed;
    for (const result of results) {
      if (result.ok) failedItems.delete(result.id);
      else failedItems.set(result.id, result.item);
    }
    const firstError = results.find((result) => !result.ok)?.error;
    statusEl.textContent = applied.summary.failed.length
      ? `${applied.summary.failed.length} ${i18n("resourceFailed")}${firstError ? `: ${firstError}` : ""}`
      : i18n("done");
    renderMediaList();
  }

  enabledEl.addEventListener("change", async () => {
    const next = { ...settings, enabled: enabledEl.checked };
    await saveSettings(next);
    statusEl.textContent = i18n("saved");
  });

  toggleSiteEl.addEventListener("click", async () => {
    if (!host) return;
    const list = Array.isArray(settings.disabledHosts) ? [...settings.disabledHosts] : [];
    const idx = list.findIndex((h) => normalizeHost(h) === normalizeHost(host));
    if (idx >= 0) {
      list.splice(idx, 1);
    } else {
      list.push(host);
    }
    const next = { ...settings, disabledHosts: list };
    await saveSettings(next);
    window.close();
  });

  document.getElementById("skipOnce").addEventListener("click", async () => {
    if (typeof tab?.id !== "number") return;
    await api.runtime.sendMessage({ type: "skipOnce", tabId: tab.id });
    statusEl.textContent = i18n("saved");
  });

  document.getElementById("snifferClear").addEventListener("click", async () => {
    if (typeof tab?.id !== "number") return;
    await api.runtime.sendMessage({ type: "clearMediaForTab", tabId: tab.id });
    await refreshMediaList();
  });

  mediaFilterEl.addEventListener("change", () => {
    mediaFilter = mediaFilterEl.value;
    renderMediaList();
  });
  mediaQueryEl.addEventListener("input", () => {
    mediaQuery = mediaQueryEl.value;
    renderMediaList();
  });
  sendSelectedEl.addEventListener("click", () => {
    const items = mediaItems.filter((item) => selected.has(itemId(item)));
    if (items.length) sendResources(items);
  });
  retryFailedEl.addEventListener("click", () => {
    const items = [...failedItems.values()];
    if (items.length) sendResources(items);
  });

  document.getElementById("openOptions").addEventListener("click", async () => {
    if (typeof api.runtime.openOptionsPage === "function") {
      await api.runtime.openOptionsPage();
    } else {
      await api.tabs.create({ url: api.runtime.getURL("options/options.html") });
    }
  });

  //--------------------------------------------------------------------------
  // 任务面板（desktop → /v1/tasks 快照；daemon → Falcon task 聚合）
  //--------------------------------------------------------------------------

  const taskListEl = document.getElementById("taskList");
  const tasksStatusEl = document.getElementById("tasksStatus");

  const STATUS_KEY = {
    active: "stActive",
    waiting: "stWaiting",
    paused: "stPaused",
    complete: "stComplete",
    error: "stError",
    removed: "stRemoved",
  };

  function formatBytes(n) {
    const v = Number(n) || 0;
    if (v >= 1024 * 1024 * 1024) return `${(v / 1024 / 1024 / 1024).toFixed(1)} GB`;
    if (v >= 1024 * 1024) return `${(v / 1024 / 1024).toFixed(1)} MB`;
    if (v >= 1024) return `${(v / 1024).toFixed(0)} KB`;
    return `${v} B`;
  }

  function taskName(task) {
    const fromPath = String(task.path || "").split(/[\\/]/).filter(Boolean).pop() || "";
    const fromUrl = getHostname(task.url || "");
    return fromPath || fromUrl || task.id || "-";
  }

  async function refreshTasks() {
    taskListEl.replaceChildren();
    tasksStatusEl.textContent = i18n("tasksLoading");

    const res = await api.runtime.sendMessage({ type: "getTasks" });
    if (!res || !res.ok) {
      tasksStatusEl.textContent = `${i18n("failed")}${res && res.error ? `: ${res.error}` : ""}`;
      return;
    }

    const tasks = Array.isArray(res.tasks) ? res.tasks : [];
    if (tasks.length === 0) {
      tasksStatusEl.textContent = i18n("tasksEmpty");
      return;
    }
    tasksStatusEl.textContent = "";

    const isDaemon = res.target === "daemon";

    for (const task of tasks.slice(0, 12)) {
      const row = document.createElement("div");
      row.className = "taskItem";

      const head = document.createElement("div");
      head.className = "taskHead";

      const name = document.createElement("span");
      name.className = "taskName";
      name.title = task.url || task.path || "";
      name.textContent = taskName(task);

      const status = document.createElement("span");
      status.className = `taskStatus st_${task.status || "unknown"}`;
      status.textContent = i18n(STATUS_KEY[task.status] || "stUnknown");

      head.append(name, status);

      const bar = document.createElement("div");
      bar.className = "taskBar";
      const fill = document.createElement("div");
      fill.className = "taskBarFill";
      const pct = Math.max(0, Math.min(100, (Number(task.progress) || 0) * 100));
      fill.style.width = `${pct.toFixed(1)}%`;
      bar.append(fill);

      const meta = document.createElement("div");
      meta.className = "taskMeta";
      const speed = Number(task.speed) || 0;
      meta.textContent = [
        `${pct.toFixed(0)}%`,
        `${formatBytes(task.downloadedBytes)} / ${formatBytes(task.totalBytes)}`,
        speed > 0 ? `${formatBytes(speed)}/s` : "",
      ]
        .filter(Boolean)
        .join(" · ");

      row.append(head, bar, meta);

      if (isDaemon && (task.status === "active" || task.status === "waiting" || task.status === "paused")) {
        const actions = document.createElement("div");
        actions.className = "mediaActions";

        const canPause = task.status === "active" || task.status === "waiting";
        const canResume = task.status === "paused";

        if (canPause) {
          const btn = document.createElement("button");
          btn.textContent = i18n("pauseTask");
          btn.addEventListener("click", async () => {
            btn.disabled = true;
            await api.runtime.sendMessage({ type: "taskAction", action: "pause", id: task.id });
            await refreshTasks();
          });
          actions.append(btn);
        }
        if (canResume) {
          const btn = document.createElement("button");
          btn.textContent = i18n("resumeTask");
          btn.addEventListener("click", async () => {
            btn.disabled = true;
            await api.runtime.sendMessage({ type: "taskAction", action: "resume", id: task.id });
            await refreshTasks();
          });
          actions.append(btn);
        }
        row.append(actions);
      }

      taskListEl.appendChild(row);
    }
  }

  document.getElementById("tasksRefresh").addEventListener("click", refreshTasks);

  document.getElementById("collectLinks").addEventListener("click", async () => {
    if (typeof tab?.id !== "number") return;
    await api.tabs.create({
      url: api.runtime.getURL(`batch/batch.html?tabId=${tab.id}`),
    });
    window.close();
  });

  await refreshTasks();
  await refreshMediaList();
}

main();
