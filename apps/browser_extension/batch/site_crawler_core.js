// SNIFF-007: deterministic, bounded site crawling core.
// The module performs no network access on its own: the caller injects fetch,
// which keeps the policy testable and lets the extension page own cancellation.
(function (global) {
  "use strict";

  const DEFAULT_TYPES = [
    "mp4", "webm", "mkv", "mov", "m4v", "mp3", "m4a", "aac", "flac", "wav", "ogg",
    "m3u8", "mpd", "ts", "m4s",
    "png", "jpg", "jpeg", "gif", "webp", "svg", "bmp", "avif",
    "vtt", "srt", "ass", "ssa",
    "pdf", "epub", "txt", "doc", "docx", "xls", "xlsx", "ppt", "pptx",
    "zip", "rar", "7z", "tar", "gz",
  ];
  const HTML_TYPES = ["html", "htm", "shtml", "php", "aspx", "jsp"];
  const BINARY_TYPES = new Set(DEFAULT_TYPES.filter((ext) => !HTML_TYPES.includes(ext)));
  const DEFAULT_MAX_DEPTH = 2;
  const DEFAULT_MAX_COUNT = 100;
  const DEFAULT_MAX_QUEUE = 2000;
  const DEFAULT_MAX_HTML_BYTES = 2 * 1024 * 1024;

  function clampInt(value, min, max, fallback) {
    const n = Number(value);
    if (!Number.isFinite(n)) return fallback;
    return Math.min(max, Math.max(min, Math.trunc(n)));
  }

  function normalizeTypes(input) {
    const raw = Array.isArray(input)
      ? input
      : typeof input === "string"
        ? input.split(/[\s,]+/)
        : [];
    const types = raw
      .map((item) => String(item).trim().toLowerCase().replace(/^\./, ""))
      .filter(Boolean);
    return types.length ? types : DEFAULT_TYPES.slice();
  }

  function canonicalUrl(raw, base) {
    try {
      const url = new URL(String(raw), base);
      if (url.protocol !== "http:" && url.protocol !== "https:") return null;
      url.hash = "";
      return url.href;
    } catch {
      return null;
    }
  }

  function extensionOf(url) {
    try {
      const pathname = new URL(url).pathname;
      const name = pathname.split("/").filter(Boolean).pop() || "";
      const dot = name.lastIndexOf(".");
      return dot >= 0 ? name.slice(dot + 1).toLowerCase() : "";
    } catch {
      return "";
    }
  }

  function matchesType(url, types) {
    if (types.includes("*")) return true;
    const ext = extensionOf(url);
    return ext ? types.includes(ext) : false;
  }

  function isFollowable(url) {
    const ext = extensionOf(url);
    if (!ext || HTML_TYPES.includes(ext)) return true;
    return !BINARY_TYPES.has(ext);
  }

  function normalizeOptions(startUrl, input) {
    const canonicalStart = canonicalUrl(startUrl, startUrl);
    if (!canonicalStart) throw new Error("Crawl start must be an absolute http(s) URL");
    const parsed = new URL(canonicalStart);
    const pathPrefix = parsed.pathname.endsWith("/")
      ? parsed.pathname
      : parsed.pathname.replace(/\/[^/]*$/, "/");
    return {
      startUrl: canonicalStart,
      host: parsed.hostname,
      protocol: parsed.protocol,
      pathPrefix,
      includeSubdomains: input.includeSubdomains !== false,
      maxDepth: clampInt(input.maxDepth, 0, 8, DEFAULT_MAX_DEPTH),
      maxCount: clampInt(input.maxCount, 1, 1000, DEFAULT_MAX_COUNT),
      maxQueue: clampInt(input.maxQueue, 1, 10000, DEFAULT_MAX_QUEUE),
      maxHtmlBytes: clampInt(input.maxHtmlBytes, 1024, 16 * 1024 * 1024, DEFAULT_MAX_HTML_BYTES),
      types: normalizeTypes(input.types),
    };
  }

  function inScope(url, cfg) {
    let parsed;
    try {
      parsed = new URL(url);
    } catch {
      return false;
    }
    if (parsed.protocol !== cfg.protocol) return false;
    if (!parsed.pathname.startsWith(cfg.pathPrefix)) return false;
    if (parsed.hostname === cfg.host) return true;
    return cfg.includeSubdomains && parsed.hostname.endsWith("." + cfg.host);
  }

  function extractLinks(html, baseUrl) {
    const links = [];
    const seen = new Set();
    const anchor = /<a\b[^>]*\bhref\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s>]+))/gi;
    let match;
    while ((match = anchor.exec(html)) !== null) {
      const raw = (match[1] || match[2] || match[3] || "")
        .replace(/&amp;/gi, "&")
        .trim();
      if (!raw) continue;
      const url = canonicalUrl(raw, baseUrl);
      if (!url || seen.has(url)) continue;
      seen.add(url);
      const tail = html.slice(anchor.lastIndex, anchor.lastIndex + 4096);
      const label = />([\s\S]*?)<\/a>/i.exec(tail);
      const text = label
        ? label[1].replace(/<[^>]+>/g, " ").replace(/\s+/g, " ").trim().slice(0, 100)
        : "";
      links.push({ url, text });
    }
    return links;
  }

  function abortReason(signal) {
    if (!signal || !signal.aborted) return "";
    if (signal.reason && typeof signal.reason === "object") {
      if (signal.reason.message) return String(signal.reason.message);
      if (signal.reason.name) return String(signal.reason.name);
    }
    if (signal.reason) return String(signal.reason);
    return "aborted";
  }

  async function crawlSite(startUrl, options, deps) {
    const cfg = normalizeOptions(startUrl, options || {});
    const signal = (options && options.signal) || null;
    const fetchImpl = deps && typeof deps.fetch === "function"
      ? deps.fetch
      : (typeof fetch === "function" ? fetch : null);
    if (!fetchImpl) throw new Error("A fetch implementation is required for site crawling");

    const results = [];
    const visited = [];
    const visitedSet = new Set();
    const queued = new Set();
    const queue = [{ url: cfg.startUrl, depth: 0, text: "" }];
    queued.add(cfg.startUrl);
    let cancelled = false;
    let reason = "";

    function checkAbort() {
      if (abortReason(signal)) {
        cancelled = true;
        reason = abortReason(signal);
        return true;
      }
      return false;
    }

    while (queue.length && results.length < cfg.maxCount) {
      if (checkAbort()) break;
      const item = queue.shift();
      if (!item.url || visitedSet.has(item.url)) continue;
      if (!inScope(item.url, cfg)) continue;

      visitedSet.add(item.url);
      visited.push(item.url);

      if (matchesType(item.url, cfg.types)) {
        results.push({ url: item.url, text: item.text || "", depth: item.depth });
        continue;
      }
      if (item.depth >= cfg.maxDepth || !isFollowable(item.url)) continue;

      let response;
      try {
        response = await fetchImpl(item.url, {
          signal: signal || undefined,
          redirect: "follow",
        });
      } catch {
        if (checkAbort()) break;
        continue;
      }
      if (checkAbort()) break;
      if (!response || !response.ok) continue;

      const headers = response.headers && typeof response.headers.get === "function"
        ? response.headers
        : { get: () => "" };
      const contentType = String(headers.get("content-type") || "");
      if (contentType && !/text\/html|application\/xhtml\+xml/i.test(contentType)) continue;

      let html;
      try {
        html = await response.text();
      } catch {
        if (checkAbort()) break;
        continue;
      }
      if (checkAbort()) break;
      if (!html || html.length > cfg.maxHtmlBytes) continue;

      for (const link of extractLinks(html, item.url)) {
        if (queue.length >= cfg.maxQueue) break;
        if (visitedSet.has(link.url) || queued.has(link.url)) continue;
        if (!inScope(link.url, cfg)) continue;
        if (!isFollowable(link.url) && !matchesType(link.url, cfg.types)) continue;
        queued.add(link.url);
        queue.push({ url: link.url, depth: item.depth + 1, text: link.text });
      }
    }

    if (abortReason(signal)) {
      cancelled = true;
      reason = reason || abortReason(signal);
    }
    return {
      startUrl: cfg.startUrl,
      results,
      visited,
      cancelled,
      reason,
      truncated: results.length >= cfg.maxCount,
    };
  }

  global.FalconSiteCrawlerCore = {
    DEFAULT_TYPES,
    canonicalUrl,
    extensionOf,
    extractLinks,
    inScope,
    isFollowable,
    matchesType,
    normalizeOptions,
    crawlSite,
  };
})(globalThis);
