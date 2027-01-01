// DLC-005: 浏览器扩展 daemon 调用测试
//
// 用 Node 内置 vm 加载真实的 api.js + service_worker.js（不改动产品代码），
// 注入 mock 的 WebExtension API 与 fetch，把内部函数暴露到测试上下文。
// 断言：创建、查询、取消都走 Falcon 原生 falcon.task.* 方法，正确传递 token 认证，
// 且 RPC 失败时不报告接管成功。所有请求均为打桩，不发真实网络。
//
// 运行：node --test apps/browser_extension_tests/daemon_rpc.test.js
// 测试放在扩展目录之外，避免被 CI 的 `zip -qr ... .` 打包进发布包。
// 该目录用 Node 内置 test runner，零第三方依赖。

"use strict";

const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const { test } = require("node:test");
const assert = require("node:assert/strict");

const EXT_DIR = path.resolve(__dirname, "..", "browser_extension");
const API_JS = fs.readFileSync(path.join(EXT_DIR, "api.js"), "utf8");
const SW_JS = fs.readFileSync(path.join(EXT_DIR, "service_worker.js"), "utf8");

// 把 service_worker.js 顶层函数暴露出来供断言；不修改磁盘上的产品文件。
const EXPOSE = `
;globalThis.__t = {
  daemonRpc, sendToDaemon, sendToFalcon, sendDownload,
  getTaskList, normalizeDaemonTask, getSettings, rpcTimeoutSignal,
};
`;

/**
 * 构造一个隔离的扩展运行时。
 * @param {object} opts
 * @param {object} opts.stored 预置的 storage.sync 数据（用于驱动 getSettings）
 * @param {(url:string, init:object)=>Promise<object>} opts.fetchImpl fetch 打桩
 */
function createHarness(opts = {}) {
  const stored = { ...(opts.stored || {}) };
  const calls = [];
  const listeners = {};

  const event = (name) => ({
    addListener(fn) {
      listeners[name] = fn;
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
      },
      session: {
        get(keys, cb) {
          cb({});
        },
        set(values, cb) {
          if (cb) cb();
        },
        remove(key, cb) {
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
    contextMenus: {
      removeAll(cb) {
        if (cb) cb();
      },
      create() {},
      onClicked: event("onClicked"),
    },
    tabs: {
      onRemoved: event("onRemoved"),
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
      onHeadersReceived: { addListener() {} },
      onBeforeSendHeaders: { addListener() {} },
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

  const defaultFetch = async () => ({
    ok: true,
    status: 200,
    json: async () => ({ jsonrpc: "2.0", id: 1, result: "gid-ok" }),
  });
  const fetchMock = async (url, init) => {
    let body;
    try {
      body = init && init.body ? JSON.parse(init.body) : undefined;
    } catch {
      body = undefined;
    }
    calls.push({ url, init, body });
    return opts.fetchImpl ? opts.fetchImpl(url, init, body) : defaultFetch();
  };

  const sandbox = {
    browser: api, // api.js 选择 browser 分支
    fetch: fetchMock,
    console,
    AbortController,
    URL,
    Date,
    JSON,
    Promise,
    // 打桩定时器，避免 rpcTimeoutSignal 留下悬挂 timer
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

// 微任务冲刷：onMessage 处理器内部是 async IIFE，通过 setImmediate 等待其完成
const flush = () => new Promise((r) => setImmediate(r));

//------------------------------------------------------------------------------
// 创建
//------------------------------------------------------------------------------

test("DLC-005 创建走 falcon.task.create，映射选项并携带 token 认证", async () => {
  const h = createHarness({
    fetchImpl: async () => ({ ok: true, json: async () => ({ result: "gid-123" }) }),
  });

  const ok = await h.t.sendToDaemon(DAEMON_SETTINGS, {
    url: "https://example.com/a.zip",
    filename: "a.zip",
    referrer: "https://ref/",
    user_agent: "FalconTest/1.0",
    cookies: "k=v",
  });

  assert.equal(ok, true, "有效的 gid 字符串应报告创建成功");
  assert.equal(h.calls.length, 1, "精确一次 JSON-RPC 请求");
  const c = h.calls[0];
  assert.equal(c.url, "http://127.0.0.1:6800/jsonrpc", "URL 尾部斜杠被规范化");
  assert.equal(c.init.method, "POST");
  assert.equal(c.body.jsonrpc, "2.0");
  assert.equal(c.body.method, "falcon.task.create", "必须使用原生方法，不是 aria2.addUri");
  assert.equal(c.body.params[0], "token:s3cr3t", "secret 以 token: 前缀置于首个参数");
  assert.deepEqual(c.body.params[1], ["https://example.com/a.zip"], "URL 作为 uris 数组");
  assert.equal(c.body.params[2].out, "a.zip");
  assert.equal(c.body.params[2].referer, "https://ref/");
  assert.equal(c.body.params[2]["user-agent"], "FalconTest/1.0");
  assert.equal(c.body.params[2].header, "Cookie: k=v");
});

test("SNIFF-006 sendToDaemon 传递直播录制开关", async () => {
  const h = createHarness({
    fetchImpl: async () => ({ ok: true, json: async () => ({ result: "gid-live" }) }),
  });

  const ok = await h.t.sendToDaemon(DAEMON_SETTINGS, {
    url: "https://example.com/live.m3u8",
    protocolHint: "hls",
    hlsQuality: "worst",
    liveRecording: true,
  });

  assert.equal(ok, true);
  assert.equal(h.calls.length, 1);
  const options = h.calls[0].body.params[2];
  assert.equal(options["protocol-hint"], "hls");
  assert.equal(options["hls-quality"], "worst");
  assert.equal(options["live-recording"], true);

  const h2 = createHarness({
    fetchImpl: async () => ({ ok: true, json: async () => ({ result: "gid-plain" }) }),
  });
  await h2.t.sendToDaemon(DAEMON_SETTINGS, {
    url: "https://example.com/live.m3u8",
    liveRecording: false,
  });
  assert.equal(h2.calls[0].body.params[2]["live-recording"], undefined);
});

test("DLC-005 daemonSecret 为空时不注入 token 参数", async () => {
  const h = createHarness();
  await h.t.daemonRpc("http://x", "", "falcon.ping", [1, 2]);
  assert.deepEqual(h.calls[0].body.params, [1, 2]);
});

//------------------------------------------------------------------------------
// 查询
//------------------------------------------------------------------------------

test("DLC-005 查询走 falcon.task.active/waiting/stopped，均携带 token", async () => {
  const activeTask = {
    gid: "g1",
    files: [{ uris: [{ uri: "http://src/a.bin" }], path: "/dl/a.bin" }],
    totalLength: "200",
    completedLength: "50",
    status: "active",
    downloadSpeed: "10",
  };
  const h = createHarness({
    fetchImpl: async (url, init) => {
      const m = JSON.parse(init.body).method;
      const result = m === "falcon.task.active" ? [activeTask] : [];
      return { ok: true, json: async () => ({ result }) };
    },
  });

  const tasks = await h.t.getTaskList(DAEMON_SETTINGS);

  assert.equal(h.calls.length, 3, "查询由三次原生方法调用组成");
  assert.deepEqual(
    h.calls.map((c) => c.body.method),
    ["falcon.task.active", "falcon.task.waiting", "falcon.task.stopped"],
  );
  for (const c of h.calls) {
    assert.equal(c.body.params[0], "token:s3cr3t", "每次查询都传递 token");
  }
  assert.deepEqual(h.calls[1].body.params.slice(1), [0, 100]);
  assert.deepEqual(h.calls[2].body.params.slice(1), [0, 100]);
  assert.equal(tasks.length, 1);
  assert.equal(tasks[0].id, "g1");
  assert.equal(tasks[0].url, "http://src/a.bin");
  assert.equal(tasks[0].path, "/dl/a.bin");
  assert.equal(tasks[0].progress, 0.25);
});

//------------------------------------------------------------------------------
// 取消 / 暂停 / 恢复
//------------------------------------------------------------------------------

test("DLC-005 taskAction 映射 pause/resume/remove 到原生方法并携带 token", async () => {
  const h = createHarness({
    stored: { sendTarget: "daemon", daemonUrl: "http://x", daemonSecret: "sec" },
  });
  const handler = h.listeners.onMessage;
  assert.ok(handler, "onMessage 监听器已注册");

  const cases = [
    ["pause", "falcon.task.pause"],
    ["resume", "falcon.task.resume"],
    ["remove", "falcon.task.cancel"],
  ];
  for (const [action, method] of cases) {
    h.calls.length = 0;
    let resp;
    const ret = handler({ type: "taskAction", action, id: "gid-1" }, {}, (r) => (resp = r));
    assert.equal(ret, true, "异步 sendResponse 模式");
    await flush();
    assert.equal(resp.ok, true, `${action} 应报告成功`);
    assert.equal(h.calls.length, 1);
    assert.equal(h.calls[0].body.method, method, `${action} 走 ${method}`);
    assert.deepEqual(h.calls[0].body.params, ["token:sec", "gid-1"]);
  }
});

test("DLC-005 桌面模式的 taskAction 被拒绝且不发 RPC", async () => {
  const h = createHarness({ stored: { sendTarget: "desktop" } });
  const handler = h.listeners.onMessage;
  let resp;
  handler({ type: "taskAction", action: "pause", id: "g" }, {}, (r) => (resp = r));
  await flush();
  assert.equal(resp.ok, false);
  assert.match(resp.error, /no remote control/i);
  assert.equal(h.calls.length, 0, "不发起 daemon RPC");
});

//------------------------------------------------------------------------------
// 失败不报告接管成功
//------------------------------------------------------------------------------

test("DLC-005 RPC error 时 daemonRpc 抛错，sendToDaemon 向上传播不报告成功", async () => {
  const h = createHarness({
    fetchImpl: async () => ({
      ok: true,
      json: async () => ({ error: { code: -32601, message: "Method not found" } }),
    }),
  });

  await assert.rejects(
    () => h.t.daemonRpc("http://x", "sec", "falcon.task.create", [[]]),
    /Method not found/,
  );
  // sendToDaemon 不吞掉 RPC 错误：throw 由上层（下载拦截/消息处理器）的 try/catch 收口，
  // 从而不会报告接管成功。
  await assert.rejects(
    () => h.t.sendToDaemon(DAEMON_SETTINGS, { url: "http://x/a" }),
    /Method not found/,
  );
});

test("DLC-005 非字符串 gid（null）不报告创建成功", async () => {
  const h = createHarness({
    fetchImpl: async () => ({ ok: true, json: async () => ({ result: null }) }),
  });
  const ok = await h.t.sendToDaemon(DAEMON_SETTINGS, { url: "http://x/a" });
  assert.equal(ok, false);
});

test("DLC-005 sendUrlToFalcon 在 daemon 失败时回 ok:false 并带错误原因", async () => {
  const h = createHarness({
    stored: { sendTarget: "daemon", daemonUrl: "http://x", daemonSecret: "sec" },
    fetchImpl: async () => ({
      ok: true,
      json: async () => ({ error: { code: -32000, message: "engine down" } }),
    }),
  });
  const handler = h.listeners.onMessage;
  let resp;
  handler({ type: "sendUrlToFalcon", url: "https://example.com/a.zip" }, {}, (r) => (resp = r));
  await flush();
  assert.equal(resp.ok, false, "失败不得报告接管成功");
  assert.match(resp.error, /engine down/);
});

test("DLC-005 批量接管只统计成功的原生创建，失败项计入错误", async () => {
  let n = 0;
  const h = createHarness({
    stored: { sendTarget: "daemon", daemonUrl: "http://x", daemonSecret: "sec" },
    fetchImpl: async () => {
      n += 1;
      if (n === 2) {
        return { ok: true, json: async () => ({ error: { code: -1, message: "second fails" } }) };
      }
      return { ok: true, json: async () => ({ result: `gid-${n}` }) };
    },
  });
  const handler = h.listeners.onMessage;
  let resp;
  handler(
    { type: "sendUrlsToFalcon", urls: ["http://x/a", "http://x/b", "http://x/c"] },
    {},
    (r) => (resp = r),
  );
  await flush();
  assert.equal(resp.ok, true, "至少一个成功即整体成功");
  assert.equal(resp.sent, 2, "仅两个成功被计数");
  assert.match(resp.error, /second fails/);
  assert.ok(
    h.calls.every((c) => !String(c.body.method).startsWith("aria2.")),
    "所有请求均使用原生方法",
  );
});

async function batchMessage(h, urls) {
  let response;
  h.listeners.onMessage(
    { type: "sendUrlsToFalcon", urls, referrer: "https://a.example/page?secret=private" },
    {}, (value) => { response = value; });
  await flush();
  return response;
}

test("DLX-002 desktop submits once, waits for user confirmation and never forwards secrets", async () => {
  const h = createHarness({
    stored: { sendTarget: "desktop" },
    fetchImpl: async () => ({ status: 202, json: async () => ({ ok: true, pending: true }) }),
  });
  const response = await batchMessage(h, ["https://a.example/a", "https://a.example/a",
    "file:///a", "https://name:pass@a.example/b", "https://b.example/b"]);
  assert.equal(h.calls.length, 1);
  assert.match(h.calls[0].url, /\/v1\/add-batch$/);
  assert.deepEqual(h.calls[0].body, { urls: ["https://a.example/a", "https://b.example/b"] });
  assert.equal(response.sent, 2);
  assert.deepEqual(Array.from(response.results, row => row.status),
    ["pending", "duplicate", "invalid", "invalid", "pending"]);
});

test("DLX-002 daemon returns ordered per-item receipts without replaying duplicates", async () => {
  const h = createHarness({
    stored: { sendTarget: "daemon", daemonUrl: "http://x" },
    fetchImpl: async (_url, _init, body) => ({
      ok: true, json: async () => ({ result: "gid-" + body.params[0][0].split("/").pop() })
    }),
  });
  const urls = ["a","b","a","c","d","e","b","f","g"].map(s => "https://a.example/" + s);
  urls.splice(4, 0, "invalid");
  const response = await batchMessage(h, urls);
  assert.equal(response.sent, 7);
  assert.equal(h.calls.length, 7);
  assert.equal(response.results.length, 10);
  response.results.forEach((row, index) => assert.equal(row.index, index));
  assert.equal(response.results[2].duplicateOf, 0);
  assert.equal(response.results[4].status, "invalid");
  assert.equal(response.results[7].duplicateOf, 1);
  assert.equal(response.results[9].id, "gid-g");
  assert.ok(h.calls.every(c => c.body.params[1].referer === "https://a.example/page"));
});

test("DLX-002 distinguishes an explicit rejection from a lost receipt", async () => {
  const h = createHarness({
    stored: { sendTarget: "daemon", daemonUrl: "http://x" },
    fetchImpl: async (_url, _init, body) => {
      if (body.params[0][0].endsWith("first")) throw new Error("lost reply");
      return { ok: true, json: async () => ({ error: { code: -1, message: "not available" } }) };
    },
  });
  const response = await batchMessage(h, ["https://b.example/first", "https://b.example/second"]);
  assert.equal(response.ok, false);
  assert.equal(response.results[0].status, "unknown");
  assert.equal(response.results[1].status, "failed");
  assert.ok(h.calls.every(c => !("referer" in c.body.params[1])));
});

test("DLX-002 never falls back to multiple single-item popups on a busy or old desktop", async () => {
  for (const [status, expected] of [[409, "busy"], [404, "upgrade"], [413, "large"], [500, "unknown"]]) {
    const h = createHarness({stored: {sendTarget:"desktop"}, fetchImpl:async () => ({status})});
    const response = await batchMessage(h, ["https://a.example/a", "https://a.example/b"]);
    assert.equal(h.calls.length, 1);
    assert.equal(response.sent, 0);
    assert.ok(response.results.every(row => row.status === expected));
  }
});
