// SNIFF-004: 播放器悬浮菜单的纯逻辑与后台设置消息验收。
// 测试放在扩展目录外，不进入发布包；不访问真实网络或真实 DOM。
"use strict";

const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const { test } = require("node:test");
const assert = require("node:assert/strict");

const EXT_DIR = path.resolve(__dirname, "..", "browser_extension");
const CORE_JS = fs.readFileSync(path.join(EXT_DIR, "content", "player_menu_core.js"), "utf8");
const API_JS = fs.readFileSync(path.join(EXT_DIR, "api.js"), "utf8");
const SW_JS = fs.readFileSync(path.join(EXT_DIR, "service_worker.js"), "utf8");

function loadCore() {
  const sandbox = { URL };
  const ctx = vm.createContext(sandbox);
  vm.runInContext(CORE_JS, ctx, { filename: "player_menu_core.js" });
  return ctx.FalconPlayerMenuCore;
}

function makeElement(tag, attrs = {}, sources = []) {
  return {
    tagName: tag.toUpperCase(),
    nodeName: tag.toUpperCase(),
    className: attrs.className || "",
    currentSrc: attrs.currentSrc || "",
    src: attrs.src || "",
    type: attrs.type || "",
    getAttribute(name) {
      if (name === "src") return attrs.src || "";
      if (name === "type") return attrs.type || "";
      if (name === "data-falcon-url") return attrs["data-falcon-url"] || "";
      if (name === "data-falcon-player-url") return attrs["data-falcon-player-url"] || "";
      return "";
    },
    querySelectorAll(selector) {
      return selector === "source" ? sources : [];
    },
  };
}

function makeDoc(nodes, extra = {}) {
  return {
    querySelectorAll(selector) {
      assert.equal(selector, "video, audio, [data-falcon-player-url]");
      return nodes;
    },
    ...extra,
  };
}

function makeDomElement(tag) {
  const element = {
    tagName: String(tag).toUpperCase(),
    className: "",
    textContent: "",
    style: {},
    attrs: {},
    children: [],
    parentElement: null,
    classList: {
      set: new Set(),
      add(value) { this.set.add(value); },
      remove(value) { this.set.delete(value); },
      contains(value) { return this.set.has(value); },
      toggle(value) {
        if (this.set.has(value)) {
          this.set.delete(value);
          return false;
        }
        this.set.add(value);
        return true;
      },
    },
    listeners: {},
    setAttribute(name, value) { this.attrs[name] = value; },
    getAttribute(name) { return this.attrs[name] || ""; },
    appendChild(child) {
      this.children.push(child);
      child.parentElement = this;
      return child;
    },
    replaceChildren(...nodes) {
      this.children.length = 0;
      for (const node of nodes) this.appendChild(node);
    },
    addEventListener(type, fn) {
      (this.listeners[type] ||= []).push(fn);
    },
    fire(type, event = {}) {
      for (const fn of this.listeners[type] || []) fn(event);
    },
  };
  return element;
}

function findElement(root, predicate) {
  if (!root) return null;
  if (predicate(root)) return root;
  for (const child of root.children || []) {
    const found = findElement(child, predicate);
    if (found) return found;
  }
  return null;
}

test("SNIFF-004 推断 HLS / DASH / 直链媒体，忽略普通页面资源", () => {
  const core = loadCore();
  assert.equal(core.inferKind("https://cdn/x/master.m3u8?token=1"), "hls");
  assert.equal(core.inferKind("https://cdn/x/manifest", "application/vnd.apple.mpegurl"), "hls");
  assert.equal(core.inferKind("https://cdn/x/manifest.mpd?n=2"), "dash");
  assert.equal(core.inferKind("https://cdn/x/video.mp4"), "media");
  assert.equal(core.inferKind("https://cdn/x/app.js"), "");
});

test("SNIFF-004 多播放器只取每个元素一个可下载源并去重", () => {
  const core = loadCore();
  const video = makeElement("video", {
    className: "jw-player main",
    currentSrc: "https://cdn/x/video.mp4",
    src: "https://cdn/x/duplicate.mp4",
  }, [
    makeElement("source", { src: "https://cdn/x/video.mp4" }),
    makeElement("source", { src: "https://cdn/x/next.mp4" }),
  ]);
  const audio = makeElement("audio", { src: "https://cdn/x/audio.mp3" });
  const dash = makeElement("div", { "data-falcon-player-url": "https://cdn/x/manifest.mpd" });
  const empty = makeElement("video", { src: "https://cdn/x/poster.png" });
  const players = core.collectPlayers(makeDoc([video, audio, dash, empty]));

  assert.equal(players.length, 3);
  assert.equal(players[0].kind, "media");
  assert.equal(players[1].kind, "media");
  assert.equal(players[2].kind, "dash");
  assert.equal(players[0].url, "https://cdn/x/video.mp4");
  assert.match(players[0].label, /jw-player/);
  assert.equal(players[2].url, "https://cdn/x/manifest.mpd");
});

test("SNIFF-004 匹配不到播放器时返回空列表，回落到本页资源列表", () => {
  const core = loadCore();
  const players = core.collectPlayers(makeDoc([makeElement("video", { src: "about:blank" })]));
  assert.equal(players.length, 0);
});

test("SNIFF-004 按站点隐藏支持子域名匹配", () => {
  const core = loadCore();
  assert.equal(core.isHostHidden("www.example.com", ["example.com"]), true);
  assert.equal(core.isHostHidden("example.com", ["example.com"]), true);
  assert.equal(core.isHostHidden("notexample.com", ["example.com"]), false);
  assert.equal(core.isHostHidden("cdn.other.test", []), false);
});

test("SNIFF-004 悬浮层在全屏时挂到 fullscreenElement", () => {
  const core = loadCore();
  const html = { id: "html" };
  const body = { id: "body" };
  const fullscreen = { id: "fullscreen" };
  assert.equal(core.chooseOverlayHost(makeDoc([], { documentElement: html, body })), html);
  assert.equal(core.chooseOverlayHost(makeDoc([], {
    documentElement: html,
    body,
    fullscreenElement: fullscreen,
  })), fullscreen);
});

function createWorkerHarness(stored = {}) {
  const state = { ...stored };
  const listeners = {};
  const event = (name) => ({
    addListener(fn) {
      (listeners[name] ||= []).push(fn);
    },
  });
  const noop = (cb) => { if (cb) cb(); };
  const api = {
    storage: {
      sync: {
        get(keys, cb) { cb({ ...state }); },
        set(values, cb) { Object.assign(state, values); if (cb) cb(); },
      },
      local: { get(keys, cb) { cb({}); }, set(values, cb) { if (cb) cb(); }, remove(keys, cb) { if (cb) cb(); } },
      session: { get(keys, cb) { cb({}); }, set(values, cb) { if (cb) cb(); }, remove(keys, cb) { if (cb) cb(); } },
    },
    runtime: { onInstalled: event("onInstalled"), onMessage: event("onMessage"), getURL: (p) => p },
    i18n: { getMessage: () => "" },
    contextMenus: { removeAll: noop, create() {}, onClicked: event("onClicked") },
    tabs: {
      onRemoved: event("onRemoved"),
      onUpdated: event("onUpdated"),
      create(opts, cb) { if (cb) cb({ id: 1 }); },
      remove(id, cb) { if (cb) cb(); },
    },
    downloads: { onCreated: event("onCreated"), cancel: noop, erase: noop, download(opts, cb) { if (cb) cb(1); } },
    webRequest: { onHeadersReceived: event("onHeadersReceived"), onBeforeSendHeaders: event("onBeforeSendHeaders") },
    notifications: { create(opts, cb) { if (cb) cb(); } },
    cookies: { getAll(details, cb) { cb([]); } },
  };
  const sandbox = {
    browser: api,
    fetch: async () => ({ ok: true, json: async () => ({}) }),
    console,
    AbortController,
    URL,
    Date,
    JSON,
    Promise,
    Map,
    setTimeout() { return 0; },
    clearTimeout() {},
  };
  const ctx = vm.createContext(sandbox);
  vm.runInContext(API_JS, ctx, { filename: "api.js" });
  vm.runInContext(SW_JS, ctx, { filename: "service_worker.js" });
  return { state, listeners };
}

async function invokeMessage(h, msg) {
  const handler = h.listeners.onMessage[0];
  assert.ok(handler, "onMessage 监听器已注册");
  let response;
  handler(msg, {}, (value) => { response = value; });
  await new Promise((resolve) => setImmediate(resolve));
  return response;
}

test("SNIFF-004 内容脚本显示多播放器、全屏重挂并按站点隐藏", async () => {
  const PLAYER_JS = fs.readFileSync(path.join(EXT_DIR, "content", "player_menu.js"), "utf8");
  const html = makeDomElement("html");
  const fullscreenHost = makeDomElement("div");
  const docListeners = {};
  docListeners.addEventListener = undefined;
  const doc = {
    documentElement: html,
    body: html,
    fullscreenElement: null,
    createElement: makeDomElement,
    addEventListener(type, fn) {
      (docListeners[type] ||= []).push(fn);
    },
    querySelectorAll(selector) {
      assert.equal(selector, "video, audio, [data-falcon-player-url]");
      return [
        makeElement("video", { className: "player one", currentSrc: "https://cdn/x/video.mp4" }),
        makeElement("video", { className: "player two", currentSrc: "https://cdn/x/master.m3u8" }),
      ];
    },
  };
  const messages = [];
  const api = {
    i18n: { getMessage: () => "" },
    runtime: {
      sendMessage(message, cb) {
        messages.push(message);
        const response = message.type === "getPlayerMenuSettings"
          ? { ok: true, enabled: true, sniffMedia: true, hiddenHosts: [] }
          : { ok: true };
        if (cb) cb(response);
      },
    },
  };
  let timer = null;
  const sandbox = {
    globalThis: null,
    browser: api,
    console,
    URL,
    Map,
    Set,
    location: { href: "https://video.example/watch", hostname: "video.example" },
    navigator: { userAgent: "test-agent" },
    window: { addEventListener() {} },
    document: doc,
    MutationObserver: class { observe() {} },
    setTimeout(fn) { timer = fn; return 1; },
    clearTimeout() { timer = null; },
  };
  sandbox.globalThis = sandbox;
  const ctx = vm.createContext(sandbox);
  vm.runInContext(CORE_JS, ctx, { filename: "player_menu_core.js" });
  vm.runInContext(PLAYER_JS, ctx, { filename: "player_menu.js" });

  assert.ok(timer, "初始化时安排了刷新");
  const runRefresh = timer;
  timer = null;
  runRefresh();
  await new Promise((resolve) => setImmediate(resolve));

  const root = findElement(html, (el) => el.className === "falcon-player-menu");
  assert.ok(root, "匹配到播放器后创建悬浮菜单");
  assert.equal(root.style.display, "flex");
  assert.equal(messages.filter((m) => m.type === "getPlayerMenuSettings").length, 1);

  const sendButton = findElement(root, (el) => el.textContent === "Send to Falcon");
  assert.ok(sendButton, "每个播放器都有发送按钮");
  sendButton.fire("click");
  await new Promise((resolve) => setImmediate(resolve));
  const sent = messages.find((m) => m.type === "sendUrlToFalcon");
  assert.ok(sent, "发送走既有 RPC/IPC 通道");
  assert.equal(sent.url, "https://cdn/x/video.mp4");
  assert.equal(sent.kind, "media");
  assert.equal(sent.referrer, "https://video.example/watch");

  doc.fullscreenElement = fullscreenHost;
  for (const fn of docListeners.fullscreenchange || []) fn({});
  assert.equal(root.parentElement, fullscreenHost, "全屏后菜单挂到 fullscreenElement");

  root.fire("keydown", { key: "Escape", stopPropagation() {} });
  assert.equal(root.classList.contains("is-open"), false);

  const hideButton = findElement(root, (el) => el.textContent === "Hide on this site");
  assert.ok(hideButton);
  hideButton.fire("click");
  await new Promise((resolve) => setImmediate(resolve));
  const hide = messages.find((m) => m.type === "hidePlayerMenuForHost");
  assert.ok(hide, "按站点隐藏写回后台");
  assert.equal(hide.host, "video.example");
  assert.equal(root.style.display, "none");
});

test("SNIFF-004 后台返回悬浮菜单开关与按站点隐藏名单", async () => {
  const h = createWorkerHarness({
    enabled: true,
    sniffMedia: true,
    playerFloatingMenu: false,
    playerMenuHiddenHosts: ["video.example"],
  });
  const resp = await invokeMessage(h, { type: "getPlayerMenuSettings" });
  assert.equal(resp.ok, true);
  assert.equal(resp.enabled, false);
  assert.deepEqual(resp.hiddenHosts, ["video.example"]);
});

test("SNIFF-004 隐藏本站只写入悬浮菜单名单，不影响全局禁用站点", async () => {
  const h = createWorkerHarness({ disabledHosts: ["ads.example"] });
  const resp = await invokeMessage(h, { type: "hidePlayerMenuForHost", host: " WWW.Video.Example " });
  assert.equal(resp.ok, true);
  assert.equal(h.state.playerMenuHiddenHosts.length, 1);
  assert.equal(h.state.playerMenuHiddenHosts[0], "www.video.example");
  assert.equal(h.state.disabledHosts.length, 1);
  assert.equal(h.state.disabledHosts[0], "ads.example");
});
