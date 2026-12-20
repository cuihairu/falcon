// SNIFF-005: 资源分类、筛选/多选/重试纯逻辑与弹窗渲染验收。
"use strict";

const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const { test } = require("node:test");
const assert = require("node:assert/strict");

const EXT_DIR = path.resolve(__dirname, "..", "browser_extension");
const CORE_JS = fs.readFileSync(path.join(EXT_DIR, "popup", "resource_panel_core.js"), "utf8");
const API_JS = fs.readFileSync(path.join(EXT_DIR, "api.js"), "utf8");
const SW_JS = fs.readFileSync(path.join(EXT_DIR, "service_worker.js"), "utf8");
const POPUP_JS = fs.readFileSync(path.join(EXT_DIR, "popup", "popup.js"), "utf8");

function loadCore() {
  const sandbox = { Set };
  const ctx = vm.createContext(sandbox);
  vm.runInContext(CORE_JS, ctx, { filename: "resource_panel_core.js" });
  return ctx.FalconResourcePanelCore;
}

test("SNIFF-005 分类筛选与搜索按类型和名称收口", () => {
  const core = loadCore();
  const items = [
    { url: "https://cdn/a.mp4", kind: "video", filename: "a.mp4", mime: "video/mp4" },
    { url: "https://cdn/b.vtt", kind: "subtitle", filename: "b.vtt", mime: "text/vtt" },
    { url: "https://cdn/c.pdf", kind: "document", filename: "manual.pdf", mime: "application/pdf" },
    { url: "https://cdn/d.png", kind: "image", filename: "poster.png", mime: "image/png" },
  ];
  assert.equal(core.filterItems(items, "subtitle", "").length, 1);
  assert.equal(core.filterItems(items, "document", "manual").length, 1);
  assert.equal(core.filterItems(items, "all", "cdn/d.png").length, 1);
  assert.equal(core.filterItems(items, "image", "a.mp4").length, 0);
});

test("SNIFF-005 多选与失败项重试只清除成功项", () => {
  const core = loadCore();
  let selection = new Set(["a", "b", "c"]);
  selection = core.toggleSelection(selection, "c", false);
  assert.equal(selection.has("c"), false);

  const applied = core.applySendResults(selection, new Set(), [
    { id: "a", ok: true },
    { id: "b", ok: false },
  ]);
  assert.equal(applied.selection.has("a"), false);
  assert.equal(applied.selection.has("b"), true);
  assert.equal(applied.failed.has("b"), true);
  assert.equal(applied.failed.has("a"), false);
  assert.equal(applied.summary.failed.length, 1);
  assert.equal(applied.summary.failed[0], "b");
});

function workerHarness() {
  const listeners = {};
  const event = (name) => ({ addListener(fn) { (listeners[name] ||= []).push(fn); } });
  const noop = (cb) => { if (cb) cb(); };
  const api = {
    storage: {
      sync: { get(keys, cb) { cb({}); }, set(values, cb) { if (cb) cb(); } },
      local: { get(keys, cb) { cb({}); }, set(values, cb) { if (cb) cb(); }, remove(keys, cb) { if (cb) cb(); } },
      session: { get(keys, cb) { cb({}); }, set(values, cb) { if (cb) cb(); }, remove(keys, cb) { if (cb) cb(); } },
    },
    runtime: { onInstalled: event("onInstalled"), onMessage: event("onMessage"), getURL: (p) => p },
    i18n: { getMessage: () => "" },
    contextMenus: { removeAll: noop, create() {}, onClicked: event("onClicked") },
    tabs: { onRemoved: event("onRemoved"), onUpdated: event("onUpdated"), create(opts, cb) { if (cb) cb({ id: 1 }); }, remove(id, cb) { if (cb) cb(); } },
    downloads: { onCreated: event("onCreated"), cancel: noop, erase: noop, download(opts, cb) { if (cb) cb(1); } },
    webRequest: { onHeadersReceived: event("onHeadersReceived"), onBeforeSendHeaders: event("onBeforeSendHeaders") },
    notifications: { create(opts, cb) { if (cb) cb(); } },
    cookies: { getAll(details, cb) { cb([]); } },
  };
  const sandbox = {
    browser: api,
    fetch: async () => ({ ok: true, json: async () => ({}) }),
    console, AbortController, URL, Date, JSON, Promise, Map, Set,
    setTimeout() { return 0; }, clearTimeout() {},
  };
  const ctx = vm.createContext(sandbox);
  vm.runInContext(API_JS, ctx, { filename: "api.js" });
  vm.runInContext(SW_JS + ";globalThis.__t = { classifyMediaUrl };", ctx, { filename: "service_worker.js" });
  return ctx.__t;
}

test("SNIFF-005 后台识别图片、字幕与文档资源", () => {
  const t = workerHarness();
  assert.equal(t.classifyMediaUrl("https://cdn/a.png").kind, "image");
  assert.equal(t.classifyMediaUrl("https://cdn/a.jpg", "image/jpeg").kind, "image");
  assert.equal(t.classifyMediaUrl("https://cdn/sub.vtt").kind, "subtitle");
  assert.equal(t.classifyMediaUrl("https://cdn/sub", "text/vtt").kind, "subtitle");
  assert.equal(t.classifyMediaUrl("https://cdn/manual.pdf").kind, "document");
  assert.equal(t.classifyMediaUrl("https://cdn/note.txt", "text/plain").kind, "document");
  assert.equal(t.classifyMediaUrl("https://cdn/song.mp3").kind, "audio");
});

function makeDomElement(tag) {
  const element = {
    tagName: String(tag).toUpperCase(),
    className: "",
    textContent: "",
    value: "",
    checked: false,
    disabled: false,
    hidden: false,
    src: "",
    alt: "",
    title: "",
    loading: "",
    placeholder: "",
    style: {},
    children: [],
    listeners: {},
    append(...nodes) {
      for (const node of nodes) {
        if (typeof node === "string") this.appendChild({ tagName: "#text", textContent: node, children: [], appendChild() {}, addEventListener() {} });
        else this.appendChild(node);
      }
    },
    appendChild(child) {
      this.children.push(child);
      child.parentElement = this;
      return child;
    },
    replaceChildren(...nodes) {
      this.children.length = 0;
      for (const node of nodes) this.appendChild(node);
    },
    addEventListener(type, fn) { (this.listeners[type] ||= []).push(fn); },
    fire(type, event = {}) { for (const fn of this.listeners[type] || []) fn(event); },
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

test("SNIFF-005 弹窗提供图片预览、筛选、多选与失败重试", async () => {
  const ids = [
    "title", "enabledLabel", "siteLabel", "skipOnce", "openOptions", "snifferTitle",
    "snifferClear", "tasksTitle", "tasksRefresh", "collectLinks", "status", "enabled",
    "compatNotice", "toggleSite", "snifferEmpty", "mediaList", "mediaFilter", "mediaQuery",
    "sendSelected", "retryFailed", "mediaSummary", "tasksStatus", "taskList", "siteHost",
  ];
  const byId = {};
  for (const id of ids) byId[id] = makeDomElement("div");
  byId.mediaFilter.tagName = "SELECT";
  byId.mediaQuery.tagName = "INPUT";
  byId.sendSelected.tagName = "BUTTON";
  byId.retryFailed.tagName = "BUTTON";

  const document = {
    getElementById: (id) => byId[id],
    createElement: makeDomElement,
  };
  const messages = [];
  let failVideo = true;
  const items = [
    { url: "https://cdn/poster.png", kind: "image", label: "Image", filename: "poster.png", mime: "image/png" },
    { url: "https://cdn/video.mp4", kind: "video", label: "Video", filename: "video.mp4", mime: "video/mp4", size: 2048 },
    { url: "https://cdn/caption.vtt", kind: "subtitle", label: "Subtitle", filename: "caption.vtt", mime: "text/vtt" },
    { url: "https://cdn/manual.pdf", kind: "document", label: "Document", filename: "manual.pdf", mime: "application/pdf" },
  ];
  const api = {
    storage: {
      sync: { get(keys, cb) { cb({}); }, set(values, cb) { if (cb) cb(); } },
    },
    runtime: {
      getURL(p) { return p; },
      openOptionsPage() {},
      sendMessage(message, cb) {
        messages.push(message);
        let result = { ok: true };
        if (message.type === "getMediaForTab") result = { ok: true, items };
        else if (message.type === "getTasks") result = { ok: true, tasks: [], target: "desktop" };
        else if (message.type === "sendUrlToFalcon" && failVideo && message.url.includes("video.mp4")) {
          result = { ok: false, error: "boom" };
        }
        if (cb) cb(result);
        return Promise.resolve(result);
      },
    },
    tabs: {
      query(query, cb) {
        const result = [{ id: 7, url: "https://video.example/watch" }];
        if (typeof cb === "function") cb(result);
        return Promise.resolve(result);
      },
      create(opts, cb) { if (cb) cb({ id: 8 }); return Promise.resolve({ id: 8 }); },
    },
    downloads: { onCreated: { addListener() {} } },
    i18n: { getMessage: (key) => key },
  };
  const sandbox = {
    browser: api,
    console, URL, Set, Map, Math, JSON, Object, Array, String, Number, Promise, Date,
    document,
    navigator: { userAgent: "test-agent", clipboard: { writeText: async () => {} } },
    fetch: async () => ({ ok: true, text: async () => "WEBVTT\n00:00:00.000 --> 00:00:02.000\nhello" }),
    setTimeout, clearTimeout,
    window: { close() {} },
  };
  sandbox.globalThis = sandbox;
  const ctx = vm.createContext(sandbox);
  vm.runInContext(API_JS, ctx, { filename: "api.js" });
  vm.runInContext(CORE_JS, ctx, { filename: "resource_panel_core.js" });
  vm.runInContext(POPUP_JS, ctx, { filename: "popup.js" });
  const flush = () => new Promise((resolve) => setImmediate(resolve));
  await flush();
  await flush();

  assert.equal(byId.mediaList.children.length, 4);
  assert.ok(findElement(byId.mediaList, (el) => el.tagName === "IMG" && el.src.includes("poster.png")), "图片有缩略图预览");
  assert.ok(findElement(byId.mediaList, (el) => el.className === "mediaSnippet"), "字幕有文本预览");

  byId.mediaFilter.value = "image";
  byId.mediaFilter.fire("change");
  assert.equal(byId.mediaList.children.length, 1, "筛选只显示图片");
  byId.mediaFilter.value = "all";
  byId.mediaFilter.fire("change");

  const checkboxes = [];
  for (const row of byId.mediaList.children) {
    const check = findElement(row, (el) => el.tagName === "INPUT" && el.type === "checkbox");
    checkboxes.push(check);
  }
  checkboxes[0].checked = true;
  checkboxes[0].fire("change");
  checkboxes[1].checked = true;
  checkboxes[1].fire("change");
  assert.equal(byId.sendSelected.disabled, false);
  byId.sendSelected.fire("click");
  await flush();
  await flush();

  const sends = messages.filter((m) => m.type === "sendUrlToFalcon");
  assert.equal(sends.length, 2, "批量发送覆盖所有选中项");
  assert.equal(byId.retryFailed.disabled, false, "失败项保留重试入口");
  assert.ok(findElement(byId.mediaList, (el) => el.className === "mediaItem is-failed"), "失败项被标记");

  failVideo = false;
  byId.retryFailed.fire("click");
  await flush();
  await flush();
  assert.equal(messages.filter((m) => m.type === "sendUrlToFalcon").length, 3, "只重试失败项");
  assert.equal(findElement(byId.mediaList, (el) => el.className === "mediaItem is-failed"), null);
  assert.equal(byId.retryFailed.disabled, true);
});

test("SNIFF-006 HLS 项提供直播录制开关并在发送时带上", async () => {
  const ids = [
    "title", "enabledLabel", "siteLabel", "skipOnce", "openOptions", "snifferTitle",
    "snifferClear", "tasksTitle", "tasksRefresh", "collectLinks", "status", "enabled",
    "compatNotice", "toggleSite", "snifferEmpty", "mediaList", "mediaFilter", "mediaQuery",
    "sendSelected", "retryFailed", "mediaSummary", "tasksStatus", "taskList", "siteHost",
  ];
  const byId = {};
  for (const id of ids) byId[id] = makeDomElement("div");
  byId.mediaFilter.tagName = "SELECT";
  byId.mediaQuery.tagName = "INPUT";

  const messages = [];
  const items = [
    { url: "https://cdn/live.m3u8", kind: "hls", label: "HLS",
      filename: "live.m3u8", mime: "application/vnd.apple.mpegurl" },
  ];
  const api = {
    storage: {
      sync: { get(keys, cb) { cb({}); }, set(values, cb) { if (cb) cb(); } },
    },
    runtime: {
      getURL(p) { return p; },
      openOptionsPage() {},
      sendMessage(message, cb) {
        messages.push(message);
        let result = { ok: true };
        if (message.type === "getMediaForTab") result = { ok: true, items };
        else if (message.type === "getTasks") result = { ok: true, tasks: [], target: "desktop" };
        if (cb) cb(result);
        return Promise.resolve(result);
      },
    },
    tabs: {
      query(query, cb) {
        const result = [{ id: 7, url: "https://video.example/watch" }];
        if (typeof cb === "function") cb(result);
        return Promise.resolve(result);
      },
      create(opts, cb) { if (cb) cb({ id: 8 }); return Promise.resolve({ id: 8 }); },
    },
    downloads: { onCreated: { addListener() {} } },
    i18n: { getMessage: (key) => key },
  };
  const sandbox = {
    browser: api,
    console, URL, Set, Map, Math, JSON, Object, Array, String, Number, Promise, Date,
    document: { getElementById: (id) => byId[id], createElement: makeDomElement },
    navigator: { userAgent: "test-agent", clipboard: { writeText: async () => {} } },
    fetch: async () => ({ ok: true, text: async () => "" }),
    setTimeout, clearTimeout,
    window: { close() {} },
  };
  sandbox.globalThis = sandbox;
  const ctx = vm.createContext(sandbox);
  vm.runInContext(API_JS, ctx, { filename: "api.js" });
  vm.runInContext(CORE_JS, ctx, { filename: "resource_panel_core.js" });
  vm.runInContext(POPUP_JS, ctx, { filename: "popup.js" });
  const flush = () => new Promise((resolve) => setImmediate(resolve));
  await flush();
  await flush();

  const liveLabel = findElement(byId.mediaList, (el) => el.textContent === "liveRecordingLabel");
  assert.ok(liveLabel, "HLS 项显示直播录制开关");
  const liveBox = findElement(liveLabel, (el) => el.tagName === "INPUT" && el.type === "checkbox");
  assert.ok(liveBox, "录制开关是原生复选框");
  liveBox.checked = true;
  liveBox.fire("change");

  const sendBtn = findElement(
    byId.mediaList,
    (el) => el.tagName === "BUTTON" && el.textContent === "sendToFalcon"
  );
  assert.ok(sendBtn, "HLS 项保留发送按钮");
  sendBtn.fire("click");
  await flush();
  await flush();

  const sent = messages.find((message) => message.type === "sendUrlToFalcon");
  assert.ok(sent, "点击发送产生 sendUrlToFalcon 消息");
  assert.equal(sent.liveRecording, true);
});
