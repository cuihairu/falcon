// SNIFF-005: 资源面板筛选、多选与重试的纯逻辑，供弹窗与 Node 测试共用。
(function (global) {
  "use strict";

  const FILTERS = ["all", "video", "audio", "hls", "dash", "image", "subtitle", "document"];

  function matchesFilter(item, filter) {
    if (!filter || filter === "all") return true;
    const kind = String(item && item.kind || "").toLowerCase();
    if (FILTERS.includes(kind)) return kind === filter;
    if (filter === "media") return kind === "video" || kind === "audio";
    return false;
  }

  function filterItems(items, filter, query) {
    const list = Array.isArray(items) ? items : [];
    const needle = String(query || "").trim().toLowerCase();
    return list.filter((item) => {
      if (!matchesFilter(item, filter)) return false;
      if (!needle) return true;
      const haystack = [item.filename, item.label, item.url, item.mime]
        .filter(Boolean)
        .join(" ")
        .toLowerCase();
      return haystack.includes(needle);
    });
  }

  function toggleSelection(selection, id, checked) {
    const next = new Set(selection instanceof Set ? selection : []);
    if (checked) next.add(id);
    else next.delete(id);
    return next;
  }

  function summarizeSendResults(results) {
    const succeeded = [];
    const failed = [];
    for (const result of Array.isArray(results) ? results : []) {
      if (!result) continue;
      if (result.ok) succeeded.push(result.id);
      else failed.push(result.id);
    }
    return { succeeded, failed };
  }

  function applySendResults(selection, failed, results) {
    const summary = summarizeSendResults(results);
    const nextSelection = new Set(selection instanceof Set ? selection : []);
    const nextFailed = new Set(failed instanceof Set ? failed : []);
    for (const id of summary.succeeded) {
      nextSelection.delete(id);
      nextFailed.delete(id);
    }
    for (const id of summary.failed) nextFailed.add(id);
    return { selection: nextSelection, failed: nextFailed, summary };
  }

  global.FalconResourcePanelCore = {
    FILTERS,
    matchesFilter,
    filterItems,
    toggleSelection,
    summarizeSendResults,
    applySendResults,
  };
})(typeof globalThis !== "undefined" ? globalThis : this);
