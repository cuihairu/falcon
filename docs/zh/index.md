---
layout: home

hero:
  name: Falcon
  text: 现代化、跨平台的 C++ 资源传输引擎
  tagline: 统一承载 HTTP、FTP、SFTP、WebDAV、对象存储与 P2P 资源的下载与访问——以 CLI、Daemon、桌面端多形态交付
  image:
    src: /logo.svg
    alt: Falcon 徽标
  actions:
    - theme: brand
      text: 快速开始
      link: /zh/guide/getting-started
    - theme: alt
      text: 项目介绍
      link: /zh/guide/

features:
  - title: 多协议支持
    details: 根构建默认启用 HTTP/HTTPS、FTP、SFTP、WebDAV、Metalink、BitTorrent、迅雷、QQ 旋风和快车。ED2K 与 HLS/DASH 默认关闭。实际可用协议取决于构建依赖。
  - title: 事件驱动引擎
    details: 基于 C++17 事件驱动架构，支持多线程分块下载、断点续传和可配置并发控制。
  - title: 多入口形态
    details: 仓库内包含核心库、CLI、Daemon、桌面端和浏览器扩展，便于按场景组合使用。
  - title: 插件化
    details: 内置传输协议由 CMake 构建选项控制并编入 protocols 库。drives C ABI 属于独立的网盘插件边界，不是传输协议的通用运行时插件 ABI。
  - title: 易于集成
    details: 提供 libfalcon 核心库，可在其他 C++ 项目中复用下载能力。
  - title: 开源许可
    details: 基于 Apache 2.0 许可证发布。
---

主视图设计原型（warm console / cold utility）与桌面端实况截图（下载管理、
已完成列表、添加对话框、云存储、设置页）自动轮播——鼠标悬停暂停，
可用左右箭头、圆点或键盘方向键切换。

<ShowcaseCarousel />

> 更多界面截图（150 张：25 屏 × 三主题色 × 亮暗）见仓库
> [docs/public/design/ui-next/screens/](https://github.com/cuihairu/falcon/tree/main/docs/public/design/ui-next/screens)。

## 快速预览

### 安装

```bash
# 从源码构建
git clone https://github.com/cuihairu/falcon.git
cd falcon
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

当前文档以源码构建为主，不再假设 Homebrew、APT 或预编译安装包已经对外发布。

### 基本使用

```bash
# 下载单个文件
falcon-cli https://example.com/file.zip

# 多线程下载
falcon-cli https://example.com/large.zip -c 5

# 从文件批量读取 URL
falcon-cli -i urls.txt -j 3

# 通过代理下载
falcon-cli https://example.com/file.zip --proxy http://127.0.0.1:7890
```

### C++ API

链接 `Falcon::download`，使用默认工厂创建引擎。以下示例接收 URL 作为第一个参数。

```cpp
#include <falcon/download.hpp>

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    auto engine = falcon::create_download_engine();
    if (!engine->is_url_supported(argv[1])) return 3;
    auto task = engine->add_task(argv[1]);
    if (!task || !engine->start_task(task->id())) return 4;
    task->wait();
    return task->status() == falcon::TaskStatus::Completed ? 0 : 1;
}
```

## 项目结构

```text
Desktop (local), CLI, Daemon
    └── Falcon::download
        └── Falcon::protocols ──→ Falcon::core ──→ Falcon::scheduler
        └──────────────────────→ Falcon::core

Desktop (remote) → RPC client → Daemon → engine / SQLite
Device features  → Falcon::connects
```

[架构设计](./developer/architecture) · [协议与构建选项](./protocols/) · [C++ 接口](./api/)

## 贡献

欢迎贡献代码、报告问题或提出建议！

- [GitHub Issues](https://github.com/cuihairu/falcon/issues)
- [贡献指南](/zh/developer/)

## 许可证

Apache License 2.0
