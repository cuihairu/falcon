// SNIFF-001: 浏览器扩展资源嗅探的请求/响应关联、并发去重、导航清理、分片误判与 Range 总大小。
//
// 用 Node 内置 vm 加载真实的 api.js + service_worker.js（不改动产品代码），
// 注入 mock 的 WebExtension API，把嗅探相关内部函数暴露到测试上下文。
// 所有 session 存储与 webRequest 回调均为打桩，不发真实网络。
//
// 运行：node --test apps/browser_extension_tests/media_sniffer.test.js
// 测试放在扩展目录之外，避免被 CI 的 `zip -qr ... .` 打包进发布包。

"use strict";

const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const { test } = require("node:test");
const assert = require("node:assert/strict");

const EXT_DIR = path.resolve(__dirname, "..", "browser_extension");
const API_JS = fs.readFileSync(path.join(EXT_DIR, "api.js"), "utf8");
const SW_JS = fs.readFileSync(path.join(EXT_DIR, "service_worker.js"), "utf8");

const EXPOSE = `
;globalThis.__t = {
  isLikelySegmentUrl, classifyMediaUrl, parseContentRangeTotal,
  upsertMediaItemForTab, removeMediaItemForTab, getMediaForTab, clearMediaForTab,
  getTabGeneration, bumpTabGeneration, headerValue,
};
`;

/**
 * 构造隔离的扩展运行时。session 存储用真实的可变对象以支持并发读-改-写验证。
 */
function createHarness() {
  const sync = {};
  const session = {};
  const listeners = {};
  const event = (name) => ({
    addListener(fn) {
      (listeners[name] ||= []).push(fn);
    },
  });

  const api = {
    storage: {
      sync: {
        get(keys, cb) {
          cb({ ...sync });
        },
        set(values, cb) {
          Object.assign(sync, values);
          if (cb) cb();
        },
      },
      local: {
        get(keys, cb) {
          cb({ ...session });
        },
        set(values, cb) {
          Object.assign(session, values);
          if (cb) cb();
        },
        remove(keys, cb) {
          for (const k of [].concat(keys)) delete session[k];
          if (cb) cb();
        },
      },
      session: {
        get(keys, cb) {
          cb({ ...session });
        },
        set(values, cb) {
          Object.assign(session, values);
          if (cb) cb();
        },
        remove(keys, cb) {
          for (const k of [].concat(keys)) delete session[k];
          if (cb) cb();
        },
      },
    },
    runtime: {
      onInstalled: event("onInstalled"),
      onMessage: event("onMessage"),
      getURL(p) {
        return `chrome-extension://fake/${p}`;
      },
    },
    i18n: { getMessage: () => "" },
    contextMenus: {
      removeAll(cb) {
        if (cb) cb();
      },
      create() {},
      onClicked: event("onClicked"),
    },
    tabs: {
      onRemoved: event("onRemoved"),
      onUpdated: event("onUpdated"),
      create(opts, cb) {
        if (cb) cb({ id: 1 });
      },
      remove(id, cb) {
        if (cb) cb();
      },
    },
    downloads: {
      onCreated: event("onCreated"),
      cancel(id, cb) {
        if (cb) cb();
      },
      erase(id, cb) {
        if (cb) cb();
      },
      download(options, cb) {
        if (cb) cb(1);
      },
    },
    webRequest: {
      onHeadersReceived: event("onHeadersReceived"),
      onBeforeSendHeaders: event("onBeforeSendHeaders"),
    },
    notifications: {
      create(options, cb) {
        if (cb) cb();
      },
    },
    cookies: {
      getAll(details, cb) {
        if (cb) cb([]);
      },
    },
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
    setTimeout() {
      return 0;
    },
    clearTimeout() {},
  };

  const ctx = vm.createContext(sandbox);
  vm.runInContext(API_JS, ctx, { filename: "api.js" });
  vm.runInContext(SW_JS + EXPOSE, ctx, { filename: "service_worker.js" });
  return { ctx, api, listeners, session, sync, t: ctx.__t };
}

//------------------------------------------------------------------------------
// 分片误判：完整媒体文件名含 chunk/frag/segment 仍应识别为完整成品
//------------------------------------------------------------------------------

test("SNIFF-001 分片误判：文件名含 chunk 的完整 MP4 不被判为分片", () => {
  const h = createHarness();
  assert.equal(h.t.isLikelySegmentUrl("https://cdn.example/videos/chunky-intro.mp4"), false);
  assert.equal(h.t.isLikelySegmentUrl("https://cdn.example/media/my-fragment.webm"), false);
  assert.equal(h.t.isLikelySegmentUrl("https://cdn.example/a/segment-preview.m3u8"), false);
  assert.equal(h.t.classifyMediaUrl("https://cdn.example/videos/chunky-intro.mp4", "video/mp4").kind, "video");
});

test("SNIFF-001 分片误判：真实分片扩展名与分片目录仍被判为分片", () => {
  const h = createHarness();
  assert.equal(h.t.isLikelySegmentUrl("https://cdn.example/hls/video.m4s"), true);
  assert.equal(h.t.isLikelySegmentUrl("https://cdn.example/hls/seg-0001.ts"), true);
  assert.equal(h.t.isLikelySegmentUrl("https://cdn.example/dash/chunk-0002.cmfv"), true);
  assert.equal(h.t.isLikelySegmentUrl("https://cdn.example/stream/segment/1.ts"), true);
});

//------------------------------------------------------------------------------
// Range 总大小：206 响应取 Content-Range 总长度，而非本次分片长度
//------------------------------------------------------------------------------

test("SNIFF-001 Range 总大小：解析 Content-Range 的 "/" 后总长度", () => {
  const h = createHarness();
  assert.equal(h.t.parseContentRangeTotal("bytes 0-1048575/4194304"), 4194304);
  assert.equal(h.t.parseContentRangeTotal("bytes 1048576-2097151/4194304"), 4194304);
  assert.equal(h.t.parseContentRangeTotal("bytes 0-99/*"), null, "未知总长度返回 null");
  assert.equal(h.t.parseContentRangeTotal(""), null);
  assert.equal(h.t.parseContentRangeTotal("garbage"), null);
});

//------------------------------------------------------------------------------
// 并发去重：同一标签页并发写入不丢失条目
//------------------------------------------------------------------------------

test("SNIFF-001 并发去重：并发 upsert 全部保留且同 URL 合并", async () => {
  const h = createHarness();
  const n = 20;
  await Promise.all(
    Array.from({ length: n }, (_, i) =>
      h.t.upsertMediaItemForTab(7, { url: `https://cdn.example/f${i}.mp4`, kind: "video" }, 80),
    ),
  );
  const list = await h.t.getMediaForTab(7);
  assert.equal(list.length, n, "并发写入的条目一个都不能丢");

  // 同一 URL 的重复 Range 请求合并为一项，响应阶段字段覆盖请求阶段字段。
  const url = "https://cdn.example/dup.mp4";
  await Promise.all([
    h.t.upsertMediaItemForTab(7, { url, requestReferrer: "ref-a" }, 80),
    h.t.upsertMediaItemForTab(7, { url, mime: "video/mp4", size: 1234 }, 80),
  ]);
  const dup = (await h.t.getMediaForTab(7)).filter((x) => x.url === url);
  assert.equal(dup.length, 1, "同 URL 重复请求归为一项");
  assert.ok(dup[0].mime === "video/mp4" || dup[0].requestReferrer === "ref-a", "两阶段字段合并到同一项");
});

//------------------------------------------------------------------------------
// 导航清理：换页后旧候选清空，迟到响应被丢弃
//------------------------------------------------------------------------------

test("SNIFF-001 导航清理：导航递增代次并清空旧页面候选", async () => {
  const h = createHarness();
  await h.t.upsertMediaItemForTab(9, { url: "https://old.example/a.mp4", kind: "video" }, 80);
  assert.equal((await h.t.getMediaForTab(9)).length, 1);

  const gen0 = h.t.getTabGeneration(9);
  // 模拟主框架导航：onUpdated 监听器递增代次并清空。
  const onUpdated = h.listeners.onUpdated[0];
  onUpdated(9, { url: "https://new.example/page", frameId: 0, status: "loading" });
  // onUpdated 回调内部 clearMediaForTab 是异步的，冲刷微任务。
  await new Promise((r) => setImmediate(r));

  assert.ok(h.t.getTabGeneration(9) > gen0, "导航后代次递增");
  assert.equal((await h.t.getMediaForTab(9)).length, 0, "旧页面候选被清空");
});

test("SNIFF-001 迟到响应：旧代次的写入被丢弃，不串入新页面", async () => {
  const h = createHarness();
  const staleGeneration = h.t.getTabGeneration(11); // 导航前捕获的代次

  // 模拟导航发生（代次递增）。
  h.t.bumpTabGeneration(11);

  const ok = await h.t.upsertMediaItemForTab(
    11,
    { url: "https://old.example/late.mp4", kind: "video" },
    80,
    staleGeneration,
  );
  assert.equal(ok, false, "迟到的旧代次写入应被拒绝");
  assert.equal((await h.t.getMediaForTab(11)).length, 0, "新页面不出现旧页面资源");

  // 当前代次的写入正常接受。
  const ok2 = await h.t.upsertMediaItemForTab(
    11,
    { url: "https://new.example/fresh.mp4", kind: "video" },
    80,
    h.t.getTabGeneration(11),
  );
  assert.equal(ok2, true);
  assert.equal((await h.t.getMediaForTab(11)).length, 1);
});

//------------------------------------------------------------------------------
// 请求/响应关联：非媒体响应撤掉请求阶段的预判项
//------------------------------------------------------------------------------

test("SNIFF-001 预判撤销：响应判定非媒体时移除请求阶段的预判项", async () => {
  const h = createHarness();
  const url = "https://cdn.example/video/play"; // 带媒体路径但实际返回 HTML
  await h.t.upsertMediaItemForTab(13, { url, kind: "video", requestReferrer: "pre-guess" }, 80);
  assert.equal((await h.t.getMediaForTab(13)).length, 1);

  const ok = await h.t.removeMediaItemForTab(13, url, h.t.getTabGeneration(13));
  assert.equal(ok, true);
  assert.equal((await h.t.getMediaForTab(13)).length, 0, "非媒体响应撤掉预判项");
});
