// SNIFF-004: 纯逻辑部分，供内容脚本与 Node 测试共用。
// 不触碰真实 DOM API 以外的能力，便于在 vm 中直接测试。
(function (global) {
  "use strict";

  function normalizeHost(host) {
    return String(host || "").trim().toLowerCase();
  }

  function hostMatches(host, rule) {
    const h = normalizeHost(host);
    const r = normalizeHost(rule);
    if (!h || !r) return false;
    return h === r || h.endsWith("." + r);
  }

  function isHostHidden(hostname, hiddenHosts) {
    const rules = Array.isArray(hiddenHosts) ? hiddenHosts : [];
    return rules.some((rule) => hostMatches(hostname, rule));
  }

  function inferKind(url, mime) {
    const clean = String(url || "").split(/[?#]/, 1)[0].toLowerCase();
    const type = String(mime || "").toLowerCase();
    if (clean.endsWith(".m3u8") || type.includes("mpegurl")) return "hls";
    if (clean.endsWith(".mpd") || type.includes("dash+xml")) return "dash";
    if (/\.(mp4|webm|mkv|mov|m4v|mp3|m4a|aac|flac|wav|ogg|ogv|opus)$/.test(type === "" ? clean : clean + " " + type) ||
        type.startsWith("video/") || type.startsWith("audio/")) {
      return "media";
    }
    return "";
  }

  function pushUrl(list, value) {
    if (typeof value === "string" && value && !list.includes(value)) list.push(value);
  }

  function sourceUrls(element) {
    const result = [];
    if (!element) return result;
    pushUrl(result, element.currentSrc);
    pushUrl(result, element.src);
    if (typeof element.getAttribute === "function") {
      pushUrl(result, element.getAttribute("src"));
      pushUrl(result, element.getAttribute("data-falcon-url"));
      pushUrl(result, element.getAttribute("data-falcon-player-url"));
    }
    const tag = String(element.tagName || element.nodeName || "").toLowerCase();
    if (tag === "video" && typeof element.querySelectorAll === "function") {
      const sources = element.querySelectorAll("source");
      for (const source of sources) {
        pushUrl(result, source.src);
        if (typeof source.getAttribute === "function") pushUrl(result, source.getAttribute("src"));
      }
    }
    return result;
  }

  function labelFor(element, index, url) {
    const tag = String(element && (element.tagName || element.nodeName) || "media").toLowerCase();
    const className = element && typeof element.className === "string" ? element.className.trim() : "";
    const firstClass = className ? className.split(/\s+/)[0] : "";
    let label = tag + " " + (index + 1);
    if (firstClass) label += " · " + firstClass;
    else if (url) {
      try {
        const file = new URL(url).pathname.split("/").pop();
        if (file) label += " · " + decodeURIComponent(file);
      } catch (_) {
        // Keep the generic label for malformed sources.
      }
    }
    return label;
  }

  function collectPlayers(doc) {
    const players = [];
    const seen = new Set();
    if (!doc || typeof doc.querySelectorAll !== "function") return players;
    const nodes = doc.querySelectorAll("video, audio, [data-falcon-player-url]");
    for (const element of nodes) {
      for (const url of sourceUrls(element)) {
        const mime = typeof element.type === "string"
          ? element.type
          : typeof element.getAttribute === "function"
            ? element.getAttribute("type") || ""
            : "";
        const kind = inferKind(url, mime);
        if (!kind || seen.has(url)) continue;
        seen.add(url);
        players.push({
          id: "player-" + (players.length + 1),
          url,
          kind,
          label: labelFor(element, players.length, url),
          element,
        });
        break;
      }
    }
    return players;
  }

  function chooseOverlayHost(doc) {
    if (!doc) return null;
    return doc.fullscreenElement || doc.webkitFullscreenElement ||
           doc.documentElement || doc.body || null;
  }

  global.FalconPlayerMenuCore = {
    normalizeHost,
    hostMatches,
    isHostHidden,
    inferKind,
    collectPlayers,
    chooseOverlayHost,
  };
})(typeof globalThis !== "undefined" ? globalThis : this);
