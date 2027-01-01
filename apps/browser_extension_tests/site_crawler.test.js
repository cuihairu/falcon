// SNIFF-007: bounded site crawling policy and batch-page integration.
"use strict";

const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const { test } = require("node:test");
const assert = require("node:assert/strict");

const EXT_DIR = path.resolve(__dirname, "..", "browser_extension");
const CORE_JS = fs.readFileSync(path.join(EXT_DIR, "batch", "site_crawler_core.js"), "utf8");
const API_JS = fs.readFileSync(path.join(EXT_DIR, "api.js"), "utf8");
const BATCH_JS = fs.readFileSync(path.join(EXT_DIR, "batch", "batch.js"), "utf8");

function loadCore() {
  const sandbox = { URL, AbortController, console };
  const ctx = vm.createContext(sandbox);
  vm.runInContext(CORE_JS, ctx, { filename: "site_crawler_core.js" });
  return ctx.FalconSiteCrawlerCore;
}

function htmlResponse(body) {
  return {
    ok: true,
    status: 200,
    headers: { get: (name) => (String(name).toLowerCase() === "content-type" ? "text/html; charset=utf-8" : "") },
    text: async () => body,
  };
}

function notFound() {
  return {
    ok: false,
    status: 404,
    headers: { get: () => "" },
    text: async () => "",
  };
}

function fakeFetch(pages) {
  return async (url) => Object.prototype.hasOwnProperty.call(pages, url) ? htmlResponse(pages[url]) : notFound();
}

function has(list, value) {
  return list.some((item) => item === value || item.url === value);
}

test("SNIFF-007 站点抓取遵守范围、深度、类型与数量限制", async () => {
  const core = loadCore();
  const pages = {
    "https://site.example/index.html": [
      '<a href="/a.html">A</a>',
      '<a href="/clip.mp4">clip</a>',
      '<a href="https://other.example/x.mp4">x</a>',
      '<a href="https://site.example/index.html">loop</a>',
    ].join(""),
    "https://site.example/a.html": '<a href="/deep.mp4">deep</a>',
  };
  const result = await core.crawlSite("https://site.example/index.html", {
    maxDepth: 1,
    maxCount: 1,
    types: ["mp4"],
    includeSubdomains: false,
  }, { fetch: fakeFetch(pages) });

  assert.equal(result.cancelled, false);
  assert.equal(result.truncated, true);
  assert.equal(result.results.length, 1);
  assert.equal(result.results[0].url, "https://site.example/clip.mp4");
  assert.equal(result.results[0].text, "clip");
  assert.equal(has(result.visited, "https://site.example/a.html"), true);
  assert.equal(has(result.visited, "https://other.example/x.mp4"), false);
  assert.equal(has(result.visited, "https://site.example/deep.mp4"), false);
});

test("SNIFF-007 循环链接只访问一次，子域按路径前缀纳入范围", async () => {
  const core = loadCore();
  const pages = {
    "https://site.example/dir/index.html": [
      '<a href="/dir/next.html">Next</a>',
      '<a href="/dir/index.html">Self</a>',
      '<a href="/outside.mp4">Outside</a>',
    ].join(""),
    "https://site.example/dir/next.html": [
      '<a href="/dir/index.html">Back</a>',
      '<a href="https://cdn.site.example/dir/v.mp4">CDN</a>',
    ].join(""),
  };
  const result = await core.crawlSite("https://site.example/dir/index.html", {
    maxDepth: 2,
    maxCount: 10,
    types: ["mp4"],
  }, { fetch: fakeFetch(pages) });

  assert.equal(result.results.length, 1);
  assert.equal(result.results[0].url, "https://cdn.site.example/dir/v.mp4");
  assert.equal(result.visited.filter((url) => url === "https://site.example/dir/index.html").length, 1);
  assert.equal(result.visited.filter((url) => url === "https://site.example/dir/next.html").length, 1);
  assert.equal(has(result.visited, "https://site.example/outside.mp4"), false);
});

test("SNIFF-007 中途取消保留已收集链接", async () => {
  const core = loadCore();
  const controller = new AbortController();
  let calls = 0;
  const fetchImpl = async (url, init) => {
    calls += 1;
    if (calls === 1) {
      return htmlResponse('<a href="/a.mp4">A</a><a href="/page.html">Page</a>');
    }
    controller.abort(new Error("user-cancel"));
    throw new Error("aborted");
  };

  const result = await core.crawlSite("https://site.example/index.html", {
    maxDepth: 2,
    maxCount: 10,
    types: ["mp4"],
    signal: controller.signal,
  }, { fetch: fetchImpl });

  assert.equal(result.cancelled, true);
  assert.equal(result.reason, "user-cancel");
  assert.equal(result.results.length, 1);
  assert.equal(result.results[0].url, "https://site.example/a.mp4");
});

function makeDomElement(tag) {
  const element = {
    tagName: String(tag).toUpperCase(),
    className: "",
    textContent: "",
    value: "",
    checked: false,
    disabled: false,
    placeholder: "",
    dataset: {},
    setAttribute(key, value) { this[key] = value; },
    children: [],
    listeners: {},
    append(...nodes) {
      for (const node of nodes) this.appendChild(node);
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
    fire(type) { for (const fn of this.listeners[type] || []) fn({}); },
  };
  return element;
}

test("SNIFF-007 批量页提供站点抓取入口并把结果并入列表", async () => {
  const ids = [
    "title", "sourceTab", "filter", "selectAll", "selectNone", "countInfo", "linkList",
    "statusText", "sendStatus", "send", "crawlScopeLabel", "crawlScope", "crawlDepthLabel",
    "crawlDepth", "crawlMaxLabel", "crawlMax", "crawlTypesLabel", "crawlTypes", "crawlStart",
    "crawlCancel", "group", "retry",
  ];
  const byId = {};
  for (const id of ids) byId[id] = makeDomElement("div");
  byId.crawlScope.value = "https://site.example/index.html";
  byId.crawlDepth.value = "1";
  byId.crawlMax.value = "10";
  byId.crawlTypes.value = "mp4";
  byId.crawlCancel.disabled = true;

  const document = { getElementById: (id) => byId[id], createElement: makeDomElement };
  const api = {
    i18n: { getMessage: (key) => key },
    tabs: { get: async () => ({ id: 1, url: "https://site.example/index.html" }) },
    scripting: { executeScript: async () => [{ result: [] }] },
    runtime: {
      getURL: (p) => p,
      sendMessage: async (msg) => {
        assert.equal(msg.urls.length, 1);
        assert.equal(msg.urls[0], "https://site.example/clip.mp4");
        return { ok: true, sent: 1, results: [{ index: 0, status: "created", id: "42" }] };
      },
    },
  };
  const sandbox = {
    document,
    api,
    browser: api,
    location: { search: "?tabId=1" },
    Option: function(text, value) { this.textContent = text; this.value = value; },
    URLSearchParams,
    URL,
    AbortController,
    console,
    fetch: fakeFetch({
      "https://site.example/index.html": '<a href="/clip.mp4">clip</a>',
    }),
  };
  const ctx = vm.createContext(sandbox);
  vm.runInContext(CORE_JS, ctx, { filename: "site_crawler_core.js" });
  vm.runInContext(API_JS, ctx, { filename: "api.js" });
  vm.runInContext(BATCH_JS + ";globalThis.__t = { startCrawl, cancelCrawl };", ctx, { filename: "batch.js" });
  await new Promise((resolve) => setImmediate(resolve));

  assert.equal(byId.crawlStart.textContent, "crawlStart");
  assert.equal(byId.crawlCancel.disabled, true);
  await ctx.__t.startCrawl();

  assert.equal(byId.statusText.textContent, "crawlDone");
  assert.equal(byId.linkList.children.length, 1);
  assert.equal(byId.send.disabled, true, "nothing selected yet");
  byId.selectAll.fire("click");
  assert.equal(byId.send.disabled, false);
  byId.send.fire("click");
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(byId.sendStatus.textContent, "batchSent 1/1");
  assert.equal(byId.linkList.children[0].children[2].textContent, "batchState_created #42");
  byId.selectAll.fire("click");
  assert.equal(byId.send.disabled, true, "created rows cannot be sent again");
  assert.equal(byId.crawlStart.disabled, false);
  assert.equal(byId.crawlCancel.disabled, true);
});
