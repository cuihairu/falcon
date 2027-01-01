function i18n(key, vars) {
  const message = api.i18n.getMessage(key) || key;
  return message.replace(/\{(\w+)\}/g, (token, name) =>
    vars && Object.prototype.hasOwnProperty.call(vars, name) ? String(vars[name]) : token
  );
}

const MAX_LINKS = 500;

let allLinks = [];
let sourceTabId = null;
let sourceTabUrl = "";
let crawlController = null;

/** 从目标 tab 提取全部 http(s) 链接（去重，附链接文本） */
async function collectLinks(tabId) {
  const results = await api.scripting.executeScript({
    target: { tabId },
    func: (maxLinks) => {
      const seen = new Map();
      for (const a of document.querySelectorAll("a[href]")) {
        if (seen.size >= maxLinks) break;
        try {
          const u = new URL(a.href, location.href);
          if (u.protocol !== "http:" && u.protocol !== "https:") continue;
          const text = (a.textContent || "").trim().replace(/\s+/g, " ").slice(0, 100);
          const name = decodeURIComponent(u.pathname.split("/").filter(Boolean).pop() || "");
          if (!seen.has(u.href)) {
            seen.set(u.href, { url: u.href, text: text || name || u.hostname });
          }
        } catch {
          // Malformed href — skip.
        }
      }
      return [...seen.values()];
    },
    args: [MAX_LINKS],
  });
  const first = Array.isArray(results) ? results[0] : null;
  return first && Array.isArray(first.result) ? first.result : [];
}

let sending = false;
const group = document.getElementById("group");

function preview(link) {
  let name = "";
  try {
    const leaf = new URL(link.url).pathname.split("/").pop();
    name = decodeURIComponent(leaf || "download");
  } catch { name = "download"; }
  const ext = name.match(/\.([a-z0-9]{1,10})$/i);
  return { name, type: ext ? ext[1].toUpperCase() : i18n("batchOther") };
}

function matchesFilter(link) {
  const needle = document.getElementById("filter").value.trim().toLowerCase();
  const { name, type } = preview(link);
  return (!group.value || group.value === type) &&
    (!needle || [name, link.text, link.url].join("\n").toLowerCase().includes(needle));
}

function selectable(link) {
  return !link.status || ["failed", "busy", "unsupported", "large", "upgrade"].includes(link.status);
}

function applyFilter() {
  const listEl = document.getElementById("linkList");
  listEl.replaceChildren();
  const selection = group.value;
  const types = [...new Set(allLinks.map(link => preview(link).type))].sort();
  group.replaceChildren(new Option(i18n("batchAllTypes"), ""), ...types.map(t => new Option(t, t)));
  if (types.includes(selection)) group.value = selection;
  let visible = 0;
  let checked = 0;
  let retry = 0;
  for (const link of allLinks) {
    if (!matchesFilter(link)) continue;
    visible++;
    const label = document.createElement("label");
    label.className = "linkItem";
    const box = document.createElement("input");
    box.type = "checkbox";
    box.checked = !!link.checked && selectable(link);
    box.disabled = sending || !selectable(link);
    box.addEventListener("change", () => {
      link.checked = box.checked;
      updateCount();
    });
    const main = document.createElement("span");
    main.className = "linkMain";
    const text = document.createElement("span");
    text.className = "linkText";
    text.textContent = link.text;
    const path = document.createElement("span");
    path.className = "linkUrl";
    const { name, type } = preview(link);
    path.textContent = type + "  ·  " + i18n("batchTarget") + "/" + name;
    const url = document.createElement("span");
    url.className = "linkUrl";
    url.textContent = link.url;
    main.append(text, path, url);
    label.append(box, main);
    if (link.status) {
      const badge = document.createElement("span");
      badge.className = "linkResult";
      badge.textContent = i18n("batchState_" + link.status) + (link.id ? " #" + link.id : "");
      label.append(badge);
    }
    listEl.appendChild(label);
    if (box.checked) checked++;
    if (link.status && selectable(link)) retry++;
  }
  document.getElementById("countInfo").textContent = checked + " / " + visible;
  document.getElementById("send").disabled = sending || !checked;
  document.getElementById("retry").disabled = sending || !retry;
}

function updateCount() {
  const boxes = document.querySelectorAll("#linkList input");
  const checked = Array.from(boxes).filter(box => box.checked).length;
  document.getElementById("countInfo").textContent = checked + " / " + boxes.length;
  document.getElementById("send").disabled = sending || !checked;
}

function setAll(checked) {
  for (const link of allLinks) {
    if (matchesFilter(link) && selectable(link)) link.checked = checked;
  }
  applyFilter();
}

async function sendSelected(retryOnly) {
  if (sending) return;
  const entries = allLinks.filter(link => matchesFilter(link) && selectable(link) &&
    (retryOnly ? link.status : link.checked));
  if (!entries.length) return;
  const status = document.getElementById("sendStatus");
  if (entries.length > MAX_LINKS) {
    status.textContent = i18n("batchState_large");
    return;
  }
  sending = true;
  status.textContent = i18n("batchSending");
  applyFilter();
  let response;
  try {
    response = await api.runtime.sendMessage({
      type: "sendUrlsToFalcon",
      urls: entries.map(link => link.url),
      referrer: sourceTabUrl,
    });
  } catch { /* A missing response cannot be replayed safely. */ }
  entries.forEach((link, index) => {
    const row = response?.results?.[index];
    link.status = row?.index === index ? row.status : "unknown";
    link.id = row?.id;
    link.checked = false;
  });
  status.textContent = i18n("batchSent") + " " + (response?.sent || 0) + "/" + entries.length;
  sending = false;
  applyFilter();
}

function crawlEligibleUrl(value) {
  try {
    const url = new URL(String(value || "").trim());
    return url.protocol === "http:" || url.protocol === "https:";
  } catch {
    return false;
  }
}

function crawlOptions() {
  const types = document.getElementById("crawlTypes").value;
  return {
    maxDepth: Number(document.getElementById("crawlDepth").value),
    maxCount: Number(document.getElementById("crawlMax").value),
    types: types.split(/[\s,]+/).map((item) => item.trim().toLowerCase().replace(/^\./, "")).filter(Boolean),
  };
}

async function startCrawl() {
  const scopeInput = document.getElementById("crawlScope");
  const scope = scopeInput.value.trim() || sourceTabUrl;
  if (!crawlEligibleUrl(scope)) {
    document.getElementById("statusText").textContent = i18n("crawlInvalid");
    return;
  }

  const controller = typeof AbortController === "function" ? new AbortController() : null;
  crawlController = controller;
  const startBtn = document.getElementById("crawlStart");
  const cancelBtn = document.getElementById("crawlCancel");
  startBtn.disabled = true;
  cancelBtn.disabled = !controller;
  document.getElementById("statusText").textContent = i18n("crawlRunning");

  try {
    const result = await FalconSiteCrawlerCore.crawlSite(scope, {
      ...crawlOptions(),
      signal: controller ? controller.signal : undefined,
    }, { fetch: (url, init) => fetch(url, init) });

    const existing = new Set(allLinks.map((link) => link.url));
    const added = result.results
      .map((item) => ({ url: item.url, text: item.text || item.url, checked: false }))
      .filter((item) => !existing.has(item.url));
    allLinks = allLinks.concat(added);
    applyFilter();

    document.getElementById("statusText").textContent = result.cancelled
      ? i18n("crawlCancelled")
      : i18n("crawlDone", { count: String(added.length) });
  } catch (e) {
    document.getElementById("statusText").textContent =
      `${i18n("failed")}: ${String((e && e.message) || e)}`;
  } finally {
    crawlController = null;
    startBtn.disabled = false;
    cancelBtn.disabled = true;
  }
}

function cancelCrawl() {
  if (crawlController) crawlController.abort();
}

async function main() {
  group.setAttribute("aria-label", i18n("batchAllTypes"));
  document.getElementById("retry").textContent = i18n("batchRetry");
  document.getElementById("title").textContent = i18n("batchTitle");
  document.getElementById("filter").placeholder = i18n("batchFilterPlaceholder");
  document.getElementById("selectAll").textContent = i18n("batchSelectAll");
  document.getElementById("selectNone").textContent = i18n("batchClear");
  document.getElementById("send").textContent = i18n("batchSend");

  const params = new URLSearchParams(location.search);
  const raw = params.get("tabId");
  sourceTabId = raw !== null && raw !== "" ? Number(raw) : null;

  const statusEl = document.getElementById("statusText");
  const sendBtn = document.getElementById("send");

  document.getElementById("crawlScopeLabel").textContent = i18n("crawlScopeLabel");
  document.getElementById("crawlDepthLabel").textContent = i18n("crawlDepthLabel");
  document.getElementById("crawlMaxLabel").textContent = i18n("crawlMaxLabel");
  document.getElementById("crawlTypesLabel").textContent = i18n("crawlTypesLabel");
  document.getElementById("crawlStart").textContent = i18n("crawlStart");
  document.getElementById("crawlCancel").textContent = i18n("crawlCancel");
  document.getElementById("crawlStart").addEventListener("click", () => { void startCrawl(); });
  document.getElementById("crawlCancel").addEventListener("click", cancelCrawl);

  document.getElementById("filter").addEventListener("input", applyFilter);
  document.getElementById("selectAll").addEventListener("click", () => setAll(true));
  document.getElementById("selectNone").addEventListener("click", () => setAll(false));

  sendBtn.addEventListener("click", () => { void sendSelected(false); });
  document.getElementById("retry").addEventListener("click", () => { void sendSelected(true); });
  group.addEventListener("change", applyFilter);

  if (sourceTabId === null || !Number.isFinite(sourceTabId)) {
    statusEl.textContent = i18n("batchEmpty");
    sendBtn.disabled = true;
    document.getElementById("sourceTab").textContent = "-";
    return;
  }

  try {
    const tab = await api.tabs.get(sourceTabId);
    sourceTabUrl = (tab && tab.url) || "";
  } catch {
    // Tab may be gone; proceed with empty referrer.
  }
  document.getElementById("sourceTab").textContent = sourceTabUrl || "-";
  document.getElementById("crawlScope").value = sourceTabUrl;

  statusEl.textContent = i18n("batchLoading");
  try {
    allLinks = await collectLinks(sourceTabId);
  } catch (e) {
    allLinks = [];
    statusEl.textContent = `${i18n("failed")}: ${String((e && e.message) || e)}`;
    sendBtn.disabled = true;
    return;
  }

  statusEl.textContent = allLinks.length ? "" : i18n("batchEmpty");
  applyFilter();
}

main();
