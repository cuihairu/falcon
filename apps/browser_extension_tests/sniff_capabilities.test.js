// SNIFF-002: daemon 媒体能力查询、无后缀 HLS 清单分派、HLS 画质选择传递。
//
// 用 Node 内置 vm 加载真实 api.js + service_worker.js，注入 mock 的
// WebExtension API 与 fetch。不发真实网络，扩展发布包不受影响。
//
// 运行：node --test apps/browser_extension_tests/sniff_capabilities.test.js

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
  classifyMediaUrl, queryDaemonCapabilities, prepareStreamSubmission,
  isHlsManifestUrl, sendToDaemon,
};
`;

function createHarness(opts = {}) {
  const stored = { ...(opts.stored || {}) };
  const calls = [];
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
          cb({ ...stored });
        },
        set(values, cb) {
          Object.assign(stored, values);
          if (cb) cb();
        },
      },
      local: {
        get(keys, cb) {
          cb({});
        },
        set(values, cb) {
          if (cb) cb();
        },
        remove(keys, cb) {
          if (cb) cb();
        },
      },
      session: {
        get(keys, cb) {
          cb({});
        },
        set(values, cb) {
          if (cb) cb();
        },
        remove(keys, cb) {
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

  const fetchMock = async (url, init) => {
    let body;
    try {
      body = init && init.body ? JSON.parse(init.body) : undefined;
    } catch {
      body = undefined;
    }
    calls.push({ url, init, body });
    return opts.fetchImpl
      ? opts.fetchImpl(url, init, body)
      : { ok: true, json: async () => ({ result: "gid-ok" }) };
  };

  const sandbox = {
    browser: api,
    fetch: fetchMock,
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
  return { ctx, api, calls, listeners, stored, t: ctx.__t };
}

const DAEMON_SETTINGS = {
  sendTarget: "daemon",
  daemonUrl: "http://127.0.0.1:6800/",
  daemonSecret: "s3cr3t",
};

const flush = () => new Promise((r) => setImmediate(r));

function rpcResult(result) {
  return { ok: true, json: async () => ({ jsonrpc: "2.0", id: 1, result }) };
}

function versionResult(mediaCapabilities, enabledFeatures = ["jsonrpc"]) {
  return rpcResult({
    version: "0.1.0",
    enabledFeatures,
    mediaCapabilities,
  });
}

async function sendUrl(h, msg) {
  const handler = h.listeners.onMessage[0];
  assert.ok(handler, "onMessage 监听器已注册");
  let response;
  const returned = handler({ type: "sendUrlToFalcon", ...msg }, {}, (r) => {
    response = r;
  });
  assert.equal(returned, true, "异步 sendResponse 模式");
  await flush();
  return response;
}

//------------------------------------------------------------------------------

test("SNIFF-002 无后缀清单按 Content-Type 分派为 HLS / DASH", () => {
  const h = createHarness();
  assert.equal(
    h.t.classifyMediaUrl("https://cdn.example/manifest?id=42", "application/vnd.apple.mpegurl")
      .kind,
    "hls",
  );
  assert.equal(
    h.t.classifyMediaUrl("https://cdn.example/manifest?id=42", "application/x-mpegurl").kind,
    "hls",
  );
  assert.equal(
    h.t.classifyMediaUrl("https://cdn.example/manifest?id=42", "application/dash+xml").kind,
    "dash",
  );
  assert.equal(h.t.isHlsManifestUrl("https://cdn.example/video.m3u8?token=1"), true);
  assert.equal(h.t.isHlsManifestUrl("https://cdn.example/manifest?id=42"), false);
});

test("SNIFF-002 查询 daemon 实际媒体能力，而不是按 URL 假定", async () => {
  const h = createHarness({
    fetchImpl: async (url, init, body) => {
      if (body.method === "falcon.daemon.version") {
        return versionResult({
          hlsMasterPlaylist: true,
          extensionlessHlsPlaylist: true,
          dashTrackSelection: false,
        });
      }
      return rpcResult("gid-ok");
    },
  });

  const caps = await h.t.queryDaemonCapabilities(DAEMON_SETTINGS);
  // vm realm 的原型与测试 realm 不同，逐字段断言而不是 deepStrictEqual。
  assert.equal(caps.available, true);
  assert.equal(caps.hls, true);
  assert.equal(caps.extensionlessHls, true);
  assert.equal(caps.dash, false);
  assert.equal(h.calls[0].body.method, "falcon.daemon.version");
  assert.equal(h.calls[0].body.params[0], "token:s3cr3t");
});

test("SNIFF-002 未启用 HLS 插件时明确失败，且不创建任务", async () => {
  const h = createHarness({
    stored: DAEMON_SETTINGS,
    fetchImpl: async (url, init, body) => {
      if (body.method === "falcon.daemon.version") {
        return versionResult({
          hlsMasterPlaylist: false,
          extensionlessHlsPlaylist: false,
          dashTrackSelection: false,
        });
      }
      throw new Error("falcon.task.create must not be called");
    },
  });

  const resp = await sendUrl(h, {
    url: "https://cdn.example/video.m3u8",
    kind: "hls",
    hlsQuality: "best",
  });
  assert.equal(resp.ok, false);
  assert.match(resp.error, /未启用 HLS 插件/);
  assert.equal(
    h.calls.filter((c) => c.body.method === "falcon.task.create").length,
    0,
  );
});

test("SNIFF-002 无后缀 HLS 清单带 protocol-hint 与画质发送给 daemon", async () => {
  const h = createHarness({
    stored: DAEMON_SETTINGS,
    fetchImpl: async (url, init, body) => {
      if (body.method === "falcon.daemon.version") {
        return versionResult({
          hlsMasterPlaylist: true,
          extensionlessHlsPlaylist: true,
          dashTrackSelection: false,
        });
      }
      return rpcResult("gid-123");
    },
  });

  const resp = await sendUrl(h, {
    url: "https://cdn.example/manifest?id=42",
    kind: "hls",
    mime: "application/vnd.apple.mpegurl",
    hlsQuality: "worst",
  });
  assert.equal(resp.ok, true, JSON.stringify(resp));
  const create = h.calls.find((c) => c.body.method === "falcon.task.create");
  assert.ok(create, "创建了任务");
  assert.equal(create.body.params[1][0], "https://cdn.example/manifest?id=42");
  assert.equal(create.body.params[2]["protocol-hint"], "hls");
  assert.equal(create.body.params[2]["hls-quality"], "worst");
});

test("SNIFF-003 查询 DASH 选轨能力并传递视频/音频轨选择", async () => {
  const h = createHarness({
    stored: DAEMON_SETTINGS,
    fetchImpl: async (url, init, body) => {
      if (body.method === "falcon.daemon.version") {
        return versionResult({
          hlsMasterPlaylist: true,
          extensionlessHlsPlaylist: true,
          dashTrackSelection: true,
          extensionlessDashPlaylist: true,
        });
      }
      return rpcResult("gid-dash");
    },
  });

  const caps = await h.t.queryDaemonCapabilities(DAEMON_SETTINGS);
  assert.equal(caps.dash, true);
  assert.equal(caps.extensionlessDash, true);

  const resp = await sendUrl(h, {
    url: "https://cdn.example/manifest?id=9",
    kind: "dash",
    mime: "application/dash+xml",
    dashVideo: "worst",
    dashAudio: "best",
  });
  assert.equal(resp.ok, true, JSON.stringify(resp));
  const create = h.calls.find((c) => c.body.method === "falcon.task.create");
  assert.equal(create.body.params[2]["protocol-hint"], "dash");
  assert.equal(create.body.params[2]["dash-video"], "worst");
  assert.equal(create.body.params[2]["dash-audio"], "best");
});

test("SNIFF-003 未启用 DASH 插件时明确失败，且不创建任务", async () => {
  const h = createHarness({
    stored: DAEMON_SETTINGS,
    fetchImpl: async (url, init, body) => {
      if (body.method === "falcon.daemon.version") {
        return versionResult({
          hlsMasterPlaylist: true,
          extensionlessHlsPlaylist: true,
          dashTrackSelection: false,
          extensionlessDashPlaylist: false,
        });
      }
      throw new Error("falcon.task.create must not be called");
    },
  });

  const resp = await sendUrl(h, {
    url: "https://cdn.example/video.mpd",
    kind: "dash",
    mime: "application/dash+xml",
  });
  assert.equal(resp.ok, false);
  assert.match(resp.error, /未启用 DASH 选轨\/封装插件/);
  assert.equal(
    h.calls.filter((c) => c.body.method === "falcon.task.create").length,
    0,
  );
});

test("SNIFF-002 daemon 不支持无后缀清单时给出升级提示，不提交任务", async () => {
  const h = createHarness({
    stored: DAEMON_SETTINGS,
    fetchImpl: async (url, init, body) => {
      if (body.method === "falcon.daemon.version") {
        return versionResult({
          hlsMasterPlaylist: true,
          extensionlessHlsPlaylist: false,
          dashTrackSelection: false,
        });
      }
      throw new Error("falcon.task.create must not be called");
    },
  });

  const resp = await sendUrl(h, {
    url: "https://cdn.example/manifest?id=42",
    kind: "hls",
    mime: "application/vnd.apple.mpegurl",
  });
  assert.equal(resp.ok, false);
  assert.match(resp.error, /不支持无后缀 HLS 清单分派/);
  assert.equal(
    h.calls.filter((c) => c.body.method === "falcon.task.create").length,
    0,
  );
});
