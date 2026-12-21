import { defineConfig } from "vitepress";

const repository = process.env.GITHUB_REPOSITORY ?? "";
const repositoryName = repository.split("/")[1] ?? "";
const isUserOrOrgPagesRepo = repositoryName.endsWith(".github.io");
const base =
  process.env.GITHUB_ACTIONS === "true" && repositoryName && !isUserOrOrgPagesRepo
    ? `/${repositoryName}/`
    : "/";

const englishNav = [
  { text: "Guide", link: "/guide/", activeMatch: "/guide/" },
  { text: "Protocols", link: "/protocols/", activeMatch: "/protocols/" },
  { text: "Cloud Drives", link: "/drives/", activeMatch: "/drives/" },
  { text: "API Reference", link: "/api/", activeMatch: "/api/" },
  { text: "Developer", link: "/developer/", activeMatch: "/developer/" },
  { text: "FAQ", link: "/faq", activeMatch: "^/faq" },
];

const chineseNav = [
  { text: "指南", link: "/zh/guide/", activeMatch: "/zh/guide/" },
  { text: "协议", link: "/zh/protocols/", activeMatch: "/zh/protocols/" },
  { text: "网盘插件", link: "/zh/drives/", activeMatch: "/zh/drives/" },
  { text: "API 参考", link: "/zh/api/", activeMatch: "/zh/api/" },
  { text: "开发者", link: "/zh/developer/", activeMatch: "/zh/developer/" },
  { text: "常见问题", link: "/zh/faq", activeMatch: "^/zh/faq" },
];

const englishSidebar = {
  "/guide/": [
    {
      text: "Getting Started",
      items: [
        { text: "Introduction", link: "/guide/" },
        { text: "Quick Start", link: "/guide/getting-started" },
        { text: "Installation", link: "/guide/installation" },
        { text: "Usage", link: "/guide/usage" },
        { text: "Config Effects", link: "/guide/config-effects" },
      ],
    },
  ],
  "/protocols/": [
    {
      text: "Protocol Support",
      items: [
        { text: "Overview", link: "/protocols/" },
        { text: "HTTP/HTTPS", link: "/protocols/http" },
        { text: "FTP", link: "/protocols/ftp" },
        { text: "BitTorrent", link: "/protocols/bittorrent" },
        { text: "Private Protocols", link: "/protocols/private" },
        { text: "Streaming", link: "/protocols/streaming" },
      ],
    },
  ],
  "/drives/": [
    {
      text: "Cloud Drive Plugins",
      items: [
        { text: "Overview", link: "/drives/" },
        { text: "Google Drive", link: "/drives/google-drive" },
        { text: "OneDrive and SharePoint", link: "/drives/onedrive" },
        { text: "Dropbox", link: "/drives/dropbox" },
        { text: "Yandex Disk", link: "/drives/yandex-disk" },
        { text: "MEGA", link: "/drives/mega" },
        { text: "pCloud", link: "/drives/pcloud" },
        { text: "Nextcloud", link: "/drives/nextcloud" },
      ],
    },
    {
      text: "Domestic Providers",
      items: [
        { text: "Baidu Netdisk", link: "/drives/baidu-netdisk" },
        { text: "Lanzou Cloud", link: "/drives/lanzou-cloud" },
        { text: "Aliyun Drive", link: "/drives/aliyun-drive" },
        { text: "Tencent Weiyun", link: "/drives/tencent-weiyun" },
        { text: "115 Cloud", link: "/drives/cloud-115" },
        { text: "Quark Drive", link: "/drives/quark-drive" },
        { text: "Tianyi Cloud", link: "/drives/tianyi-cloud" },
        { text: "PikPak", link: "/drives/pikpak" },
      ],
    },
  ],
  "/developer/": [
    {
      text: "Developer Guide",
      items: [
        { text: "Overview", link: "/developer/" },
        { text: "Architecture", link: "/developer/architecture" },
        { text: "Source-Layer Glossary", link: "/developer/glossary" },
        { text: "Coding Standards", link: "/developer/coding-standards" },
        { text: "Testing", link: "/developer/testing" },
        { text: "Plugin Development", link: "/developer/plugins" },
        { text: "P2SP Sharing Network", link: "/developer/p2sp-network" },
        { text: "MCP Server", link: "/developer/mcp-server" },
        { text: "vcpkg Packaging", link: "/developer/packaging" },
        { text: "Debugging", link: "/developer/debugging" },
        { text: "Release Process", link: "/developer/release" },
      ],
    },
  ],
  "/api/": [
    {
      text: "API Reference",
      items: [
        { text: "Overview", link: "/api/" },
        { text: "Core API", link: "/api/core" },
        { text: "Low-Level Utilities", link: "/api/low-level" },
        { text: "Plugin API", link: "/api/plugins" },
        { text: "Events API", link: "/api/events" },
      ],
    },
  ],
};

const chineseSidebar = {
  "/zh/guide/": [
    {
      text: "入门",
      items: [
        { text: "介绍", link: "/zh/guide/" },
        { text: "快速开始", link: "/zh/guide/getting-started" },
        { text: "安装", link: "/zh/guide/installation" },
        { text: "使用", link: "/zh/guide/usage" },
        { text: "配置效果", link: "/zh/guide/config-effects" },
      ],
    },
  ],
  "/zh/protocols/": [
    {
      text: "协议支持",
      items: [
        { text: "概览", link: "/zh/protocols/" },
        { text: "HTTP/HTTPS", link: "/zh/protocols/http" },
        { text: "FTP", link: "/zh/protocols/ftp" },
        { text: "BitTorrent", link: "/zh/protocols/bittorrent" },
        { text: "私有协议", link: "/zh/protocols/private" },
        { text: "流媒体", link: "/zh/protocols/streaming" },
      ],
    },
  ],
  "/zh/drives/": [
    {
      text: "网盘插件",
      items: [
        { text: "概览", link: "/zh/drives/" },
        { text: "Google Drive", link: "/zh/drives/google-drive" },
        { text: "OneDrive 与 SharePoint", link: "/zh/drives/onedrive" },
        { text: "Dropbox", link: "/zh/drives/dropbox" },
        { text: "Yandex Disk", link: "/zh/drives/yandex-disk" },
        { text: "MEGA", link: "/zh/drives/mega" },
        { text: "pCloud", link: "/zh/drives/pcloud" },
        { text: "Nextcloud", link: "/zh/drives/nextcloud" },
      ],
    },
    {
      text: "国内网盘",
      items: [
        { text: "百度网盘", link: "/zh/drives/baidu-netdisk" },
        { text: "蓝奏云", link: "/zh/drives/lanzou-cloud" },
        { text: "阿里云盘", link: "/zh/drives/aliyun-drive" },
        { text: "腾讯微云", link: "/zh/drives/tencent-weiyun" },
        { text: "115 网盘", link: "/zh/drives/cloud-115" },
        { text: "夸克网盘", link: "/zh/drives/quark-drive" },
        { text: "天翼云盘", link: "/zh/drives/tianyi-cloud" },
        { text: "PikPak", link: "/zh/drives/pikpak" },
      ],
    },
  ],
  "/zh/developer/": [
    {
      text: "开发者指南",
      items: [
        { text: "概览", link: "/zh/developer/" },
        { text: "架构", link: "/zh/developer/architecture" },
        { text: "源码分层术语表", link: "/zh/developer/glossary" },
        { text: "编码规范", link: "/zh/developer/coding-standards" },
        { text: "测试", link: "/zh/developer/testing" },
        { text: "插件开发", link: "/zh/developer/plugins" },
        { text: "P2SP 共享网络", link: "/zh/developer/p2sp-network" },
        { text: "MCP Server", link: "/zh/developer/mcp-server" },
        { text: "vcpkg 打包", link: "/zh/developer/packaging" },
        { text: "调试", link: "/zh/developer/debugging" },
        { text: "发布流程", link: "/zh/developer/release" },
      ],
    },
  ],
  "/zh/api/": [
    {
      text: "API 参考",
      items: [
        { text: "概览", link: "/zh/api/" },
        { text: "核心 API", link: "/zh/api/core" },
        { text: "底层工具", link: "/zh/api/low-level" },
        { text: "插件 API", link: "/zh/api/plugins" },
        { text: "事件 API", link: "/zh/api/events" },
      ],
    },
  ],
};

// Locale boot script: prefer a stored manual choice; otherwise infer from the
// browser language. Injected in <head> so the redirect happens before paint.
const localeScript = `
(function () {
  var KEY = 'falcon-docs-locale';
  var BASE = ${JSON.stringify(base)};

  function stripBase(p) {
    if (BASE !== '/' && p.indexOf(BASE) === 0) return p.slice(BASE.length - 1);
    return p;
  }
  function localeOf(p) {
    p = stripBase(p);
    return (p === '/zh' || p.indexOf('/zh/') === 0) ? 'zh' : 'en';
  }
  function relOf(p) {
    p = stripBase(p);
    if (p === '/zh') return '/';
    if (p.indexOf('/zh/') === 0) return p.slice(3);
    return p;
  }
  function getChoice() {
    try { return window.localStorage.getItem(KEY); } catch (e) { return null; }
  }
  function setChoice(v) {
    try { window.localStorage.setItem(KEY, v); } catch (e) {}
  }

  // 1) No manual choice yet -> infer from the browser language.
  if (!getChoice()) {
    var langs = (navigator.languages && navigator.languages.length)
      ? navigator.languages
      : [navigator.language || ''];
    var wantZh = false;
    for (var i = 0; i < langs.length; i++) {
      if (/^zh(?:[-_]|$)/i.test(langs[i])) { wantZh = true; break; }
    }
    if (wantZh && localeOf(location.pathname) === 'en') {
      var rel = relOf(location.pathname);
      var root = BASE === '/' ? '/zh' : BASE.replace(/\\/$/, '') + '/zh';
      location.replace(root + (rel === '/' ? '/' : rel) + location.search + location.hash);
      return;
    }
  }

  // 2) Remember an explicit language switch made through the locale menu.
  document.addEventListener('click', function (e) {
    var a = e.target && e.target.closest ? e.target.closest('a') : null;
    if (!a) return;
    var href = a.getAttribute('href') || '';
    if (href.charAt(0) !== '/' || href.indexOf('//') === 0) return;
    var current = localeOf(location.pathname);
    var target = localeOf(href);
    if (target !== current) setChoice(target);
  }, false);
})();
`;

export default defineConfig({
  title: "Falcon Downloader",
  description: "A modern, cross-platform C++ download solution",
  base,
  cleanUrls: true,
  lastUpdated: true,
  outDir: ".vitepress/dist",
  srcExclude: ["README.md", "zh/README.md", "design/**"],
  markdown: {
    lineNumbers: true,
    theme: { light: "github-light", dark: "github-dark" },
  },
  locales: {
    root: {
      label: "English",
      lang: "en-US",
      title: "Falcon Downloader",
      description: "A modern, cross-platform C++ download solution",
      themeConfig: {
        nav: englishNav,
        sidebar: englishSidebar,
        footer: {
          message: "Released under the Apache 2.0 License",
          copyright: "Copyright © 2025-present Falcon Team",
        },
        outline: { level: [2, 3], label: "On this page" },
        docFooter: { prev: "Previous page", next: "Next page" },
        lastUpdated: { text: "Last updated" },
      },
    },
    zh: {
      label: "简体中文",
      lang: "zh-CN",
      link: "/zh/",
      title: "Falcon 下载器",
      description: "现代化、跨平台的 C++ 下载解决方案",
      themeConfig: {
        nav: chineseNav,
        sidebar: chineseSidebar,
        footer: {
          message: "基于 Apache 2.0 许可证发布",
          copyright: "Copyright © 2025-present Falcon Team",
        },
        outline: { level: [2, 3], label: "本页目录" },
        docFooter: { prev: "上一页", next: "下一页" },
        lastUpdated: { text: "最后更新" },
      },
    },
  },
  themeConfig: {
    siteTitle: "Falcon Downloader",
    logo: "/logo.svg",
    editLink: {
      pattern: "https://github.com/cuihairu/falcon/edit/main/docs/:path",
      text: "Edit this page on GitHub",
    },
    socialLinks: [
      { icon: "github", link: "https://github.com/cuihairu/falcon" },
    ],
    search: {
      provider: "local",
    },
  },
  head: [
    ["script", {}, localeScript],
    ["link", { rel: "icon", type: "image/svg+xml", href: `${base}favicon.svg` }],
    ["meta", { name: "theme-color", content: "#f97316" }],
    ["meta", { property: "og:type", content: "website" }],
    ["meta", { property: "og:locale", content: "en" }],
    ["meta", { property: "og:title", content: "Falcon Downloader" }],
    ["meta", { property: "og:site_name", content: "Falcon Downloader" }],
    [
      "meta",
      {
        property: "og:description",
        content: "A modern, cross-platform C++ download solution",
      },
    ],
  ],
});
