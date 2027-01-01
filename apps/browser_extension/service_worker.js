// Chromium loads this file as a classic MV3 service worker (see manifest
// background). Firefox loads it as the second entry of background.scripts,
// where importScripts does not exist — api.js is preloaded by the manifest
// there, so the hook below is Chromium-only and must stay guarded.
if (typeof importScripts === "function") {
  importScripts("api.js");
}

const DEFAULT_SETTINGS = Object.freeze({
  enabled: true,
  apiBaseUrl: "http://127.0.0.1:51337",
  launchFalconIfUnavailable: true,
  sniffMedia: true,
  sniffIncludeSegments: false,
  sniffMaxItemsPerTab: 80,
  includeCookiesOnSend: false,
  disabledHosts: [],
  // SNIFF-004: 播放器悬浮菜单。按站点隐藏只影响悬浮菜单，不影响扩展弹窗资源列表。
  playerFloatingMenu: true,
  playerMenuHiddenHosts: [],
  // "desktop" = Falcon 桌面 IPC（/v1/add），"daemon" = Falcon JSON-RPC
  sendTarget: "desktop",
  daemonUrl: "http://127.0.0.1:6800",
  daemonSecret: "",
  // 接管浏览器下载的文件类型（小写扩展名数组）。默认安全白名单：只接管
  // 典型的大文件下载类型，避免误伤普通网页资源（0.1.0 的空数组 = 全部接管）。
  // 清单里写 "*" = 全部接管；清空并保存 = 不接管任何下载。
  interceptExtensions: [
    "zip", "rar", "7z", "tar", "gz", "tgz", "bz2", "xz", "zst",
    "exe", "msi", "dmg", "pkg", "deb", "rpm", "apk", "appimage", "iso",
    "mp4", "mkv", "mp3", "flac",
    "pdf", "epub",
  ],
  // 下载大小下限（字节）：小于该值的下载不接管；0 = 不限制
  interceptMinBytes: 1048576,
  // 用户是否编辑过接管清单（升级迁移标记：未编辑过的旧空清单按新默认白名单处理）
  interceptTouched: false,
});

function storageGet(keys) {
  return new Promise((resolve) => api.storage.sync.get(keys, resolve));
}

function storageSet(values) {
  return new Promise((resolve) => api.storage.sync.set(values, resolve));
}

const sessionStorage = api.storage.session || api.storage.local;

function sessionGet(keys) {
  return new Promise((resolve) => sessionStorage.get(keys, resolve));
}

function sessionSet(values) {
  return new Promise((resolve) => sessionStorage.set(values, resolve));
}

function sessionRemove(keys) {
  return new Promise((resolve) => sessionStorage.remove(keys, resolve));
}

function downloadsCancel(id) {
  if (typeof api.downloads?.cancel !== "function") return Promise.resolve(false);
  return new Promise((resolve) => api.downloads.cancel(id, () => resolve()));
}

function downloadsErase(id) {
  if (typeof api.downloads?.erase !== "function") return Promise.resolve(false);
  return new Promise((resolve) => api.downloads.erase({ id }, () => resolve()));
}

function downloadsDownload(options) {
  if (typeof api.downloads?.download !== "function") return Promise.resolve(null);
  return new Promise((resolve) => api.downloads.download(options, resolve));
}

function notificationsCreate(options) {
  if (typeof api.notifications?.create !== "function") return Promise.resolve("");
  return new Promise((resolve) => api.notifications.create(options, resolve));
}

function tabsCreate(createProperties) {
  return new Promise((resolve) => api.tabs.create(createProperties, resolve));
}

function tabsRemove(tabId) {
  return new Promise((resolve) => api.tabs.remove(tabId, () => resolve()));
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

async function getSettings() {
  const stored = await storageGet(Object.keys(DEFAULT_SETTINGS));
  const merged = {
    ...DEFAULT_SETTINGS,
    ...stored,
    disabledHosts: Array.isArray(stored.disabledHosts) ? stored.disabledHosts : DEFAULT_SETTINGS.disabledHosts,
    playerMenuHiddenHosts: Array.isArray(stored.playerMenuHiddenHosts)
      ? stored.playerMenuHiddenHosts
      : DEFAULT_SETTINGS.playerMenuHiddenHosts,
  };
  // 升级迁移：接管清单为空且用户从未编辑过（interceptTouched）= 旧版默认（空 = 全部接管），
  // 按新的安全白名单处理；用户编辑过则尊重其清单（含有意清空 = 不接管任何下载）。
  if (!Array.isArray(merged.interceptExtensions)) {
    merged.interceptExtensions = [...DEFAULT_SETTINGS.interceptExtensions];
  } else if (merged.interceptExtensions.length === 0 && merged.interceptTouched !== true) {
    merged.interceptExtensions = [...DEFAULT_SETTINGS.interceptExtensions];
  }
  const minBytes = Number(merged.interceptMinBytes);
  merged.interceptMinBytes =
    Number.isFinite(minBytes) && minBytes >= 0 ? minBytes : DEFAULT_SETTINGS.interceptMinBytes;
  return merged;
}

async function setSkipOnceForTab(tabId) {
  const key = `skipOnce.tab.${tabId}`;
  await storageSet({ [key]: Date.now() });
}

async function consumeSkipOnceForTab(tabId) {
  const key = `skipOnce.tab.${tabId}`;
  const stored = await storageGet([key]);
  if (!stored[key]) return false;
  await storageSet({ [key]: null });
  return true;
}

async function sendToFalcon(apiBaseUrl, payload) {
  const controller = new AbortController();
  const timeout = setTimeout(() => controller.abort(), 1500);
  try {
    const res = await fetch(`${apiBaseUrl.replace(/\/+$/, "")}/v1/add`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(payload),
      signal: controller.signal,
    });
    return res.ok;
  } catch {
    return false;
  } finally {
    clearTimeout(timeout);
  }
}

async function notify(title, message) {
  await notificationsCreate({
    type: "basic",
    iconUrl: "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMB/6X4pJkAAAAASUVORK5CYII=",
    title,
    message,
  });
}

function rpcTimeoutSignal(ms) {
  const controller = new AbortController();
  setTimeout(() => controller.abort(), ms);
  return controller.signal;
}

/** Falcon JSON-RPC 调用（token 前缀认证，daemon /jsonrpc 端点） */
async function daemonRpc(daemonUrl, secret, method, params = []) {
  const res = await fetch(`${daemonUrl.replace(/\/+$/, "")}/jsonrpc`, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({
      jsonrpc: "2.0",
      id: Date.now(),
      method,
      params: secret ? [`token:${secret}`, ...params] : params,
    }),
    signal: rpcTimeoutSignal(3000),
  });
  const data = await res.json();
  if (data && data.error) {
    const error = new Error(data.error.message || String(data.error.code));
    error.rpcRejected = true;
    throw error;
  }
  return data ? data.result : null;
}

/** 发送到 Falcon daemon（falcon.task.create），返回是否成功 */
async function sendToDaemon(settings, payload) {
  const gid = await createDaemonTask(settings, payload);
  return typeof gid === "string" && gid.length > 0;
}

async function createDaemonTask(settings, payload) {
  const options = {};
  if (payload.filename) options.out = payload.filename;
  if (payload.referrer) options.referer = payload.referrer;
  if (payload.user_agent) options["user-agent"] = payload.user_agent;
  if (payload.cookies) options.header = `Cookie: ${payload.cookies}`;
  // SNIFF-002: 无后缀清单不会从 URL 推断出协议，显式把嗅探结果交给 daemon。
  if (payload.protocolHint) options["protocol-hint"] = payload.protocolHint;
  if (payload.hlsQuality) options["hls-quality"] = payload.hlsQuality;
  // SNIFF-006: live recording is opt-in; HLS consumes it and other protocols ignore it.
  if (payload.liveRecording === true) options["live-recording"] = true;
  if (payload.dashVideo) options["dash-video"] = payload.dashVideo;
  if (payload.dashAudio) options["dash-audio"] = payload.dashAudio;
  const gid = await daemonRpc(settings.daemonUrl, settings.daemonSecret, "falcon.task.create", [
    [payload.url],
    options,
  ]);
  return gid;
}

// DLX-002: keep the input order. A 202 only opens the desktop preview.
// Missing replies are intentionally not eligible for automatic resubmission.
async function sendBatch(settings, urls, referrer) {
  const results = [];
  const first = new Map();
  const desktop = [];
  let sent = 0;
  let firstError = "";
  for (const [index, url] of urls.entries()) {
    const row = { index, status: "invalid" };
    results.push(row);
    let parsed;
    try {
      if (typeof url !== "string" || /[\r\n]/.test(url)) continue;
      parsed = new URL(url);
      if (!["http:", "https:"].includes(parsed.protocol) || parsed.username || parsed.password) continue;
    } catch {
      continue;
    }
    if (first.has(url)) {
      Object.assign(row, { status: "duplicate", duplicateOf: first.get(url) });
      continue;
    }
    first.set(url, index);
    // Do not pass a source page's query parameters or credentials to a different origin.
    let source = "";
    try {
      const from = new URL(referrer);
      if (from.origin === parsed.origin && !from.username && !from.password)
        source = from.origin + from.pathname;
    } catch { /* no referrer */ }
    let submitted = false;
    try {
      const prepared = await prepareStreamSubmission(settings, { url, referrer: source });
      if (!prepared.ok) {
        row.status = "unsupported";
        firstError ||= prepared.error;
        continue;
      }
      if (settings.sendTarget !== "daemon") {
        desktop.push({ row, url });
        continue;
      }
      submitted = true;
      const id = await createDaemonTask(settings, prepared.payload);
      if (typeof id !== "string" || !id) {
        row.status = "unknown";
        continue;
      }
      Object.assign(row, { status: "created", id });
      sent++;
    } catch (e) {
      row.status = !submitted || e?.rpcRejected ? "failed" : "unknown";
      firstError ||= String(e?.message || e);
    }
  }
  if (desktop.length) {
    let status = "unknown";
    try {
      const res = await fetch(settings.apiBaseUrl.replace(/\/+$/, "") + "/v1/add-batch", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ urls: desktop.map((entry) => entry.url) }),
        signal: rpcTimeoutSignal(3000),
      });
      if (res.status === 202 && (await res.json()).pending === true) {
        status = "pending";
        sent += desktop.length;
      } else if (res.status === 409) status = "busy";
      else if (res.status === 404) status = "upgrade";
      else if (res.status === 413) status = "large";
      else if (res.status === 400 || res.status === 503) status = "failed";
    } catch { /* Could have reached the desktop before the connection was lost. */ }
    for (const { row } of desktop) row.status = status;
  }
  return { ok: sent > 0, sent, error: firstError, results };
}

/** 查询目标 daemon 实际编译进来的媒体能力（不依赖 URL 约定） */
async function queryDaemonCapabilities(settings) {
  const result = await daemonRpc(
    settings.daemonUrl,
    settings.daemonSecret,
    "falcon.daemon.version",
  );
  const features = Array.isArray(result?.enabledFeatures) ? result.enabledFeatures : [];
  const media = result && typeof result === "object" ? result.mediaCapabilities : null;
  const has = (name) => features.includes(name);
  return {
    available: true,
    hls: media?.hlsMasterPlaylist === true || has("hls") || has("hls-master-playlist"),
    extensionlessHls:
      media?.extensionlessHlsPlaylist === true || has("extensionless-playlist"),
    dash: media?.dashTrackSelection === true ||
      has("dash") || has("dash-track-selection"),
    extensionlessDash: media?.extensionlessDashPlaylist === true ||
      has("extensionless-playlist"),
  };
}

function isHlsManifestUrl(url) {
  return /\.m3u8(?:$|[?#])/i.test(String(url || ""));
}

function isDashManifestUrl(url) {
  return /\.mpd(?:$|[?#])/i.test(String(url || ""));
}

/**
 * 发送前按目标能力收口 HLS/DASH 请求：无插件/无分派能力时返回明确错误，
 * 不把注定失败的任务静默提交给 daemon。
 */
async function prepareStreamSubmission(settings, payload) {
  const kind = payload.kind || classifyMediaUrl(payload.url, payload.mime)?.kind || "";
  if (kind !== "hls" && kind !== "dash") return { ok: true, payload };
  const next = { ...payload };
  if (settings.sendTarget === "daemon") {
    let caps;
    try {
      caps = await queryDaemonCapabilities(settings);
    } catch (e) {
      return {
        ok: false,
        error: `无法查询 Falcon daemon 能力：${String((e && e.message) || e)}`,
      };
    }
    if (kind === "hls") {
      if (!caps.hls) {
        return {
          ok: false,
          error: "Falcon daemon 未启用 HLS 插件，无法下载 HLS 清单。请在构建时启用 FALCON_ENABLE_HLS。",
        };
      }
      if (!isHlsManifestUrl(next.url) && !caps.extensionlessHls) {
        return {
          ok: false,
          error: "Falcon daemon 不支持无后缀 HLS 清单分派，请升级到支持 protocol-hint 的版本。",
        };
      }
      if (!isHlsManifestUrl(next.url)) next.protocolHint = "hls";
      next.hlsQuality = next.hlsQuality || "auto";
    } else {
      if (!caps.dash) {
        return {
          ok: false,
          error: "Falcon daemon 未启用 DASH 选轨/封装插件，无法下载 MPD。请在构建时启用 FALCON_ENABLE_HLS。",
        };
      }
      if (!isDashManifestUrl(next.url) && !caps.extensionlessDash) {
        return {
          ok: false,
          error: "Falcon daemon 不支持无后缀 DASH 清单分派，请升级到支持 protocol-hint 的版本。",
        };
      }
      if (!isDashManifestUrl(next.url)) next.protocolHint = "dash";
      next.dashVideo = next.dashVideo || "auto";
      next.dashAudio = next.dashAudio || "auto";
    }
  }
  return { ok: true, payload: next };
}

/** 按发送目标设置分发（桌面 IPC 或 daemon RPC） */
async function sendDownload(settings, payload) {
  if (settings.sendTarget === "daemon") {
    return sendToDaemon(settings, payload);
  }
  return sendToFalcon(settings.apiBaseUrl, payload);
}

/** 归一化 daemon 任务（tellActive/tellWaiting/tellStopped 条目）为统一形状 */
function normalizeDaemonTask(g) {
  const file = Array.isArray(g && g.files) ? g.files[0] : null;
  const total = Number((g && g.totalLength) || 0);
  const done = Number((g && g.completedLength) || 0);
  return {
    id: (g && g.gid) || "",
    url: (file && file.uris && file.uris[0] && file.uris[0].uri) || "",
    path: (file && file.path) || "",
    status: (g && g.status) || "",
    progress: total > 0 ? done / total : 0,
    totalBytes: total,
    downloadedBytes: done,
    speed: Number((g && g.downloadSpeed) || 0),
    error: (g && g.errorMessage) || "",
  };
}

/** 任务列表：desktop 走 /v1/tasks，daemon 走 tellActive+tellWaiting+tellStopped */
async function getTaskList(settings) {
  if (settings.sendTarget === "daemon") {
    const [active, waiting, stopped] = await Promise.all([
      daemonRpc(settings.daemonUrl, settings.daemonSecret, "falcon.task.active"),
      daemonRpc(settings.daemonUrl, settings.daemonSecret, "falcon.task.waiting", [0, 100]),
      daemonRpc(settings.daemonUrl, settings.daemonSecret, "falcon.task.stopped", [0, 100]),
    ]);
    return [
      ...(Array.isArray(active) ? active : []),
      ...(Array.isArray(waiting) ? waiting : []),
      ...(Array.isArray(stopped) ? stopped : []),
    ].map(normalizeDaemonTask);
  }
  const res = await fetch(`${settings.apiBaseUrl.replace(/\/+$/, "")}/v1/tasks`, {
    signal: rpcTimeoutSignal(2000),
  });
  if (!res.ok) throw new Error(`HTTP ${res.status}`);
  const data = await res.json();
  return Array.isArray(data && data.tasks) ? data.tasks : [];
}


function headerValue(headers, name) {
  if (!Array.isArray(headers)) return "";
  const needle = name.toLowerCase();
  const h = headers.find((x) => String(x?.name || "").toLowerCase() === needle);
  return String(h?.value || "");
}

function getCookieHeaderForUrl(url) {
  return new Promise((resolve) => {
    try {
      api.cookies.getAll({ url }, (cookies) => {
        if (!Array.isArray(cookies) || cookies.length === 0) {
          resolve("");
          return;
        }
        const pairs = cookies
          .filter((c) => c && typeof c.name === "string" && typeof c.value === "string")
          .map((c) => `${c.name}=${c.value}`);
        resolve(pairs.join("; "));
      });
    } catch {
      resolve("");
    }
  });
}

function isLikelySegmentUrl(url) {
  let pathname;
  try {
    pathname = new URL(url).pathname;
  } catch {
    pathname = String(url).split(/[?#]/)[0];
  }
  const u = pathname.toLowerCase();
  const file = u.split("/").filter(Boolean).pop() || "";

  // 完整媒体文件的扩展名优先：文件名里含 chunk/frag/segment 也仍是完整成品，
  // 不能被关键词误判为分片（SNIFF-001 分片误判）。
  const COMPLETE_MEDIA_EXT = /\.(mp4|webm|mkv|mov|m4v|mp3|m4a|aac|flac|wav|ogg|mpd|m3u8)$/;
  if (COMPLETE_MEDIA_EXT.test(file)) return false;

  // 明确的分片扩展名。
  if (/\.(m4s|cmfv|cmfa|ts)$/.test(file)) return true;

  // 仅对没有完整媒体后缀的路径用分片目录/编号特征判断。
  return (
    u.includes("segment") ||
    u.includes("/seg-") ||
    u.includes("/chunk") ||
    u.includes("/frag")
  );
}

function classifyMediaUrl(url, contentType) {
  const u = url.toLowerCase();
  const ct = (contentType || "").toLowerCase();

  // SNIFF-002: 清单 URL 可以没有 .m3u8/.mpd 后缀（/manifest?id=42），
  // 此时以 Content-Type 为准；onBeforeSendHeaders 阶段没有 Content-Type，
  // 仍只能按 URL 预判，响应阶段会补充成 HLS/DASH。
  const isHls =
    u.includes(".m3u8") ||
    ct.includes("application/vnd.apple.mpegurl") ||
    ct.includes("application/x-mpegurl") ||
    ct.includes("vnd.apple.mpegurl");
  if (isHls) return { kind: "hls", label: "HLS" };

  const isDash = u.includes(".mpd") || ct.includes("application/dash+xml");
  if (isDash) return { kind: "dash", label: "DASH" };

  if (ct.startsWith("video/")) return { kind: "video", label: "Video" };
  if (ct.startsWith("audio/")) return { kind: "audio", label: "Audio" };
  if (ct.startsWith("image/")) return { kind: "image", label: "Image" };

  const extMatch = u.match(/\.([a-z0-9]{2,5})(?:$|[?#])/);
  const ext = extMatch ? extMatch[1] : "";
  // SNIFF-005: 图片按扩展名也识别，避免无 Content-Type 的请求阶段漏掉资源。
  if (["png", "jpg", "jpeg", "gif", "webp", "svg", "bmp", "avif"].includes(ext)) {
    return { kind: "image", label: "Image" };
  }
  // SNIFF-005: 字幕与文档先于 text/* 兜底判定，避免 .vtt/.txt 被当成普通文本丢弃。
  if (["vtt", "srt", "ass", "ssa"].includes(ext) ||
      ct.includes("vtt") || ct.includes("subrip") || ct.includes("x-subtitle")) {
    return { kind: "subtitle", label: "Subtitle" };
  }
  if (["pdf", "doc", "docx", "xls", "xlsx", "ppt", "pptx", "epub", "txt"].includes(ext) ||
      ct.includes("application/pdf") || ct.includes("msword") ||
      ct.includes("officedocument") || ct.includes("application/epub")) {
    return { kind: "document", label: "Document" };
  }
  // Content-Type 存在且明显是文本/HTML/JSON 时以 Content-Type 为准：URL 带媒体后缀的
  // 接口路由（如 /video/play 返回 text/html、/media.json 返回 application/json）不算媒体。
  if (ct && (ct.startsWith("text/") || ct.includes("application/json"))) return null;
  if (["mp4", "webm", "mkv", "mov", "m4v"].includes(ext)) return { kind: "video", label: "Video" };
  if (["mp3", "m4a", "aac", "flac", "wav", "ogg"].includes(ext)) return { kind: "audio", label: "Audio" };
  return null;
}

function getFilenameFromUrl(url) {
  try {
    const u = new URL(url);
    const base = u.pathname.split("/").filter(Boolean).pop() || "";
    return base;
  } catch {
    return "";
  }
}

function getHostnameSafe(url) {
  try {
    return new URL(url).hostname;
  } catch {
    return "";
  }
}

// SNIFF-001: 同一标签页的 webRequest 事件是并发的，读-改-写 session 存储必须串行化，
// 否则两个请求同时读到旧列表会互相覆盖，丢失条目。每个标签页一条 Promise 链。
const mediaWriteChains = new Map();
// 导航代次：导航开始后递增，迟到的响应携带旧代次，写入前被丢弃，避免切页串内容。
const tabGenerations = new Map();

function getTabGeneration(tabId) {
  return tabGenerations.get(tabId) || 0;
}

function bumpTabGeneration(tabId) {
  const next = getTabGeneration(tabId) + 1;
  tabGenerations.set(tabId, next);
  return next;
}

function enqueueMediaWrite(tabId, task) {
  const prev = mediaWriteChains.get(tabId) || Promise.resolve();
  const next = prev.catch(() => {}).then(task);
  mediaWriteChains.set(tabId, next);
  next.finally(() => {
    if (mediaWriteChains.get(tabId) === next) mediaWriteChains.delete(tabId);
  });
  return next;
}

async function upsertMediaItemForTab(tabId, item, maxItems, expectedGeneration) {
  return enqueueMediaWrite(tabId, async () => {
    // 迟到的响应：导航已经换页，本次写入作废。
    if (typeof expectedGeneration === "number" && expectedGeneration !== getTabGeneration(tabId)) {
      return false;
    }
    const key = `media.tab.${tabId}`;
    const stored = await sessionGet([key]);
    const list = Array.isArray(stored[key]) ? stored[key] : [];
    // 同一 URL 的重复 Range 请求归为一项；请求阶段与响应阶段按同一 URL 合并。
    const idx = list.findIndex((x) => x?.url === item.url);
    if (idx >= 0) {
      list[idx] = { ...list[idx], ...item };
    } else {
      list.unshift(item);
    }
    if (list.length > maxItems) {
      list.length = maxItems;
    }
    await sessionSet({ [key]: list });
    return true;
  });
}

async function removeMediaItemForTab(tabId, url, expectedGeneration) {
  return enqueueMediaWrite(tabId, async () => {
    if (typeof expectedGeneration === "number" && expectedGeneration !== getTabGeneration(tabId)) {
      return false;
    }
    const key = `media.tab.${tabId}`;
    const stored = await sessionGet([key]);
    const list = Array.isArray(stored[key]) ? stored[key] : [];
    await sessionSet({ [key]: list.filter((x) => x?.url !== url) });
    return true;
  });
}

// 206 响应的 Content-Length 只是本次分片长度；总长度在 Content-Range 的 "/" 之后。
function parseContentRangeTotal(value) {
  if (!value) return null;
  const m = /^bytes\s+\d+-\d+\/(\d+|\*)$/i.exec(String(value).trim());
  if (!m || m[1] === "*") return null;
  const total = Number(m[1]);
  return Number.isFinite(total) && total > 0 ? total : null;
}

async function getMediaForTab(tabId) {
  const key = `media.tab.${tabId}`;
  const stored = await sessionGet([key]);
  return Array.isArray(stored[key]) ? stored[key] : [];
}

async function clearMediaForTab(tabId) {
  await sessionRemove([`media.tab.${tabId}`]);
}

async function tryLaunchFalcon(url) {
  const deeplink = `falcon://add?url=${encodeURIComponent(url)}`;
  try {
    const tab = await tabsCreate({ url: deeplink, active: false });
    if (tab?.id) {
      setTimeout(() => tabsRemove(tab.id), 1200);
    }
  } catch {
    // Ignore
  }
}

/** 从 URL 或下载文件名提取扩展名（小写，无点） */
function getExtensionForDownload(url, filename) {
  const source = String(filename || "") || getFilenameFromUrl(url);
  const m = source.match(/\.([a-z0-9]{1,10})(?:$|[?#])/i);
  return m ? m[1].toLowerCase() : "";
}

/** 拦截过滤器：清单为空 = 不接管任何下载；清单含 "*" = 全部接管（0.1.0 旧行为） */
function shouldIntercept(item, settings) {
  const list = Array.isArray(settings.interceptExtensions) ? settings.interceptExtensions : [];
  if (list.length === 0) return false;
  const normalized = list.map((x) => String(x).trim().toLowerCase().replace(/^\./, ""));
  if (normalized.includes("*")) return true;
  const ext = getExtensionForDownload(item.url, item.filename);
  return ext !== "" && normalized.includes(ext);
}

/** 大小下限：已知尺寸小于阈值的下载不接管；0 = 不限制；尺寸未知（-1/NaN）视为满足 */
function meetsSizeFloor(sizeBytes, minBytes) {
  const floor = Number(minBytes);
  if (!Number.isFinite(floor) || floor <= 0) return true;
  const size = Number(sizeBytes);
  return !Number.isFinite(size) || size < 0 || size >= floor;
}

const MENU_LINK = "falcon-link";
const MENU_PAGE = "falcon-page-links";

api.runtime.onInstalled.addListener(async () => {
  const current = await getSettings();
  await storageSet(current);

  api.contextMenus.removeAll(() => {
    api.contextMenus.create({
      id: MENU_LINK,
      title: api.i18n.getMessage("ctxDownloadLink") || "Download with Falcon",
      contexts: ["link", "video", "audio"],
    });
    api.contextMenus.create({
      id: MENU_PAGE,
      title: api.i18n.getMessage("ctxCollectPageLinks") || "Collect page links with Falcon",
      contexts: ["page"],
    });
  });
});

api.tabs.onRemoved.addListener(async (tabId) => {
  bumpTabGeneration(tabId);
  await clearMediaForTab(tabId);
});

// SNIFF-001 导航清理：主框架导航到新地址时递增代次并清空旧页面的候选，
// 使导航前已发出、导航后才返回的响应（迟到响应）不会串进新页面。
if (api.tabs?.onUpdated?.addListener) {
  api.tabs.onUpdated.addListener((tabId, changeInfo) => {
    if (!changeInfo || typeof changeInfo.url !== "string" || !changeInfo.url) return;
    // frameId 缺省为主框架；只处理主框架导航，忽略子框架刷新。
    if (typeof changeInfo.frameId === "number" && changeInfo.frameId !== 0) return;
    bumpTabGeneration(tabId);
    clearMediaForTab(tabId);
  });
}

if (api.downloads?.onCreated?.addListener) api.downloads.onCreated.addListener(async (item) => {
  if (!item || !item.url || typeof item.id !== "number") return;
  if (item.state === "complete") return;

  const settings = await getSettings();
  if (!settings.enabled) return;

  const host = getHostname(item.url);
  if (host && isHostDisabled(host, settings.disabledHosts)) return;

  if (!shouldIntercept(item, settings)) return;

  // 大小下限防误伤：页面小图/脚本/字体之类的小资源即使扩展名命中也不接管
  if (!meetsSizeFloor(item.fileSize, settings.interceptMinBytes)) return;

  if (typeof item.tabId === "number" && item.tabId >= 0) {
    const skip = await consumeSkipOnceForTab(item.tabId);
    if (skip) return;
  }

  let ok = false;
  try {
    ok = await sendDownload(settings, {
      url: item.url,
      referrer: item.referrer || "",
      filename: item.filename || "",
    });
  } catch {
    // daemon 不可达 / RPC 错误——按发送失败收口，浏览器下载照常
  }

  if (!ok) {
    if (settings.launchFalconIfUnavailable && settings.sendTarget !== "daemon") {
      await tryLaunchFalcon(item.url);
    }
    await notify("Falcon", "Falcon API not reachable; using browser download.");
    return;
  }

  await downloadsCancel(item.id);
  await downloadsErase(item.id);
  await notify("Falcon", "Sent download to Falcon.");
});

api.webRequest.onHeadersReceived.addListener(
  async (details) => {
    try {
      if (!details || typeof details.tabId !== "number" || details.tabId < 0) return;
      if (!details.url || details.url.startsWith("blob:")) return;

      // 捕获导航代次：await 期间若发生导航，写入前会被丢弃。
      const generation = getTabGeneration(details.tabId);
      const settings = await getSettings();
      if (!settings.sniffMedia) return;

      const host = getHostnameSafe(details.url);
      if (host && isHostDisabled(host, settings.disabledHosts)) return;

      const contentType = headerValue(details.responseHeaders, "content-type");
      const contentLengthRaw = headerValue(details.responseHeaders, "content-length");
      const contentRangeRaw = headerValue(details.responseHeaders, "content-range");
      const contentDisposition = headerValue(details.responseHeaders, "content-disposition");

      const classification = classifyMediaUrl(details.url, contentType);
      if (!classification) {
        // 请求阶段可能已按 URL 预判写入；响应判定为非媒体（如 text/html）时撤掉预判项。
        await removeMediaItemForTab(details.tabId, details.url, generation);
        return;
      }

      if (!settings.sniffIncludeSegments && isLikelySegmentUrl(details.url)) {
        await removeMediaItemForTab(details.tabId, details.url, generation);
        return;
      }

      // Range 总大小：优先用 Content-Range 的总长度，退回 Content-Length。
      const rangeTotal = parseContentRangeTotal(contentRangeRaw);
      const contentLength = Number.parseInt(contentLengthRaw || "", 10);
      const size = rangeTotal !== null ? rangeTotal : Number.isFinite(contentLength) ? contentLength : null;
      const filename = getFilenameFromUrl(details.url);

      await upsertMediaItemForTab(
        details.tabId,
        {
          url: details.url,
          kind: classification.kind,
          label: classification.label,
          mime: contentType,
          size,
          filename,
          disposition: contentDisposition,
          seenAt: Date.now(),
          initiator: details.initiator || "",
          // 请求 ID 关联请求/响应：同一次请求的两阶段写入合为一项。
          requestId: details.requestId || "",
        },
        Math.max(10, Math.min(400, settings.sniffMaxItemsPerTab || DEFAULT_SETTINGS.sniffMaxItemsPerTab)),
        generation,
      );
    } catch {
      // Ignore sniffer errors.
    }
  },
  { urls: ["<all_urls>"] },
  // `extraHeaders` is Chromium-only (Firefox rejects the value and exposes
  // those headers regardless), so gate it per engine. Both listeners here
  // are observational — no `blocking` in the spec on either engine.
  typeof browser !== "undefined"
    ? ["responseHeaders"]
    : ["responseHeaders", "extraHeaders"],
);

api.webRequest.onBeforeSendHeaders.addListener(
  async (details) => {
    try {
      if (!details || typeof details.tabId !== "number" || details.tabId < 0) return;
      if (!details.url || details.url.startsWith("blob:")) return;

      const generation = getTabGeneration(details.tabId);
      const settings = await getSettings();
      if (!settings.sniffMedia) return;

      const host = getHostnameSafe(details.url);
      if (host && isHostDisabled(host, settings.disabledHosts)) return;

      const classification = classifyMediaUrl(details.url, "");
      if (!classification) return;

      if (!settings.sniffIncludeSegments && isLikelySegmentUrl(details.url)) {
        return;
      }

      const referrer = headerValue(details.requestHeaders, "referer");
      const userAgent = headerValue(details.requestHeaders, "user-agent");
      await upsertMediaItemForTab(
        details.tabId,
        {
          url: details.url,
          kind: classification.kind,
          label: classification.label,
          requestReferrer: referrer,
          requestUserAgent: userAgent,
          seenAt: Date.now(),
          requestId: details.requestId || "",
        },
        Math.max(10, Math.min(400, settings.sniffMaxItemsPerTab || DEFAULT_SETTINGS.sniffMaxItemsPerTab)),
        generation,
      );
    } catch {
      // Ignore sniffer errors.
    }
  },
  { urls: ["<all_urls>"] },
  // Same engine gate as the onHeadersReceived listener above.
  typeof browser !== "undefined"
    ? ["requestHeaders"]
    : ["requestHeaders", "extraHeaders"],
);

api.runtime.onMessage.addListener((msg, sender, sendResponse) => {
  (async () => {
    if (msg?.type === "getMediaForTab" && typeof msg.tabId === "number") {
      const list = await getMediaForTab(msg.tabId);
      sendResponse({ ok: true, items: list });
      return;
    }
    if (msg?.type === "clearMediaForTab" && typeof msg.tabId === "number") {
      await clearMediaForTab(msg.tabId);
      sendResponse({ ok: true });
      return;
    }
    if (msg?.type === "getPlayerMenuSettings") {
      const settings = await getSettings();
      sendResponse({
        ok: true,
        enabled: settings.enabled !== false &&
          settings.sniffMedia !== false &&
          settings.playerFloatingMenu !== false,
        hiddenHosts: settings.playerMenuHiddenHosts || [],
      });
      return;
    }
    if (msg?.type === "hidePlayerMenuForHost" && typeof msg.host === "string") {
      const settings = await getSettings();
      const host = normalizeHost(msg.host);
      const hidden = new Set(settings.playerMenuHiddenHosts || []);
      if (host) hidden.add(host);
      await storageSet({ playerMenuHiddenHosts: [...hidden] });
      sendResponse({ ok: true });
      return;
    }
    if (msg?.type === "sendUrlToFalcon" && typeof msg.url === "string") {
      const settings = await getSettings();
      const cookies = settings.includeCookiesOnSend ? await getCookieHeaderForUrl(msg.url) : "";
      const cookiesSafe = cookies.length > 8192 ? cookies.slice(0, 8192) : cookies;
      let ok = false;
      let error = "";
      try {
        const prepared = await prepareStreamSubmission(settings, {
          url: msg.url,
          kind: msg.kind || "",
          mime: msg.mime || "",
          hlsQuality: msg.hlsQuality || "",
          liveRecording: msg.liveRecording === true,
          dashVideo: msg.dashVideo || "",
          dashAudio: msg.dashAudio || "",
          referrer: msg.referrer || "",
          filename: msg.filename || "",
          user_agent: msg.userAgent || "",
          cookies: cookiesSafe,
        });
        if (!prepared.ok) {
          error = prepared.error;
        } else {
          ok = await sendDownload(settings, prepared.payload);
        }
      } catch (e) {
        error = String((e && e.message) || e);
      }
      if (!ok && settings.launchFalconIfUnavailable && settings.sendTarget !== "daemon") {
        await tryLaunchFalcon(msg.url);
      }
      sendResponse({ ok, error });
      return;
    }
    if (msg?.type === "sendUrlsToFalcon" && Array.isArray(msg.urls)) {
      const settings = await getSettings();
      if (msg.urls.length > 500) {
        sendResponse({ ok: false, sent: 0, results: msg.urls.map((_, index) => ({ index, status: "large" })) });
      } else {
        sendResponse(await sendBatch(settings, msg.urls, msg.referrer));
      }
      return;
    }
    if (msg?.type === "getDaemonCapabilities") {
      const settings = await getSettings();
      if (settings.sendTarget !== "daemon") {
        sendResponse({ ok: false, error: "Capabilities are only available for the daemon target." });
        return;
      }
      try {
        const capabilities = await queryDaemonCapabilities(settings);
        sendResponse({ ok: true, capabilities });
      } catch (e) {
        sendResponse({ ok: false, error: String((e && e.message) || e) });
      }
      return;
    }
    if (msg?.type === "getTasks") {
      const settings = await getSettings();
      try {
        const tasks = await getTaskList(settings);
        sendResponse({ ok: true, tasks, target: settings.sendTarget });
      } catch (e) {
        sendResponse({ ok: false, error: String((e && e.message) || e) });
      }
      return;
    }
    if (msg?.type === "taskAction" && typeof msg.id === "string") {
      const settings = await getSettings();
      if (settings.sendTarget !== "daemon") {
        sendResponse({ ok: false, error: "Desktop mode has no remote control; use the Falcon app." });
        return;
      }
      const method =
        msg.action === "pause"
          ? "falcon.task.pause"
          : msg.action === "resume"
            ? "falcon.task.resume"
            : msg.action === "remove"
              ? "falcon.task.cancel"
              : "";
      if (!method) {
        sendResponse({ ok: false, error: "Unknown action" });
        return;
      }
      try {
        await daemonRpc(settings.daemonUrl, settings.daemonSecret, method, [msg.id]);
        sendResponse({ ok: true });
      } catch (e) {
        sendResponse({ ok: false, error: String((e && e.message) || e) });
      }
      return;
    }
    if (msg?.type === "downloadInBrowser" && typeof msg.url === "string") {
      const id = await downloadsDownload({ url: msg.url, conflictAction: "uniquify" });
      if (typeof id === "number") {
        sendResponse({ ok: true });
      } else {
        await tabsCreate({ url: msg.url });
        sendResponse({ ok: true, fallback: true });
      }
      return;
    }
    if (msg?.type === "skipOnce" && typeof msg.tabId === "number") {
      await setSkipOnceForTab(msg.tabId);
      sendResponse({ ok: true });
      return;
    }
    sendResponse({ ok: false });
  })();
  return true;
});

api.contextMenus.onClicked.addListener(async (info, tab) => {
  if (!info || typeof info.menuItemId !== "string") return;
  if (info.menuItemId !== MENU_LINK && info.menuItemId !== MENU_PAGE) return;

  const settings = await getSettings();
  if (!settings.enabled) return;

  if (info.menuItemId === MENU_LINK) {
    const url = info.linkUrl || info.srcUrl || "";
    if (!url) return;
    try {
      await sendDownload(settings, {
        url,
        referrer: info.pageUrl || (tab && tab.url) || "",
      });
      await notify("Falcon", "Sent download to Falcon.");
    } catch (e) {
      await notify("Falcon", `Send failed: ${String((e && e.message) || e)}`);
    }
    return;
  }

  // MENU_PAGE：打开批量链接选择页
  const tabId = tab && typeof tab.id === "number" ? tab.id : "";
  await tabsCreate({ url: api.runtime.getURL(`batch/batch.html?tabId=${tabId}`) });
});
