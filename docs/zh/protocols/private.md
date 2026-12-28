# 私有协议

根构建默认启用迅雷、QQ 旋风和快车。包装链接解码后交给对应的传输协议，实际下载依赖原始地址可用。电驴与 HLS/DASH 默认关闭。

## 支持范围

| 协议 | 常见 scheme | 默认构建 | 下载状态 |
|------|------|------|------|
| 迅雷 | `thunder://`、`thunderxl://` | 开启 | `thunder://` 经典链接（Base64 `AA..ZZ`）：已在 CLI/daemon/桌面三入口验收，签名 URL 参数逐字节穿透；`thunderxl://` 复杂私有载荷明确报「不支持」 |
| QQ 旋风 | `qqlink://`、`qqdl://` | 开启 | 包装链接已通过本地源验证 |
| 快车 | `flashget://`、`fg://` | 开启 | 包装链接已通过本地源验证 |
| 电驴 | `ed2k://` | 关闭 | 支持文件链接的 peer 和网页源路径，取决于可用来源 |
| HLS/DASH | `.m3u8` / `.mpd` 播放列表链接 | 关闭 | 有清单下载实现，范围见[流媒体协议](streaming.md) |

如果你希望在当前构建中启用它们，需要在配置阶段显式打开对应开关：

```bash
cmake -B build -S . \
  -DFALCON_ENABLE_THUNDER=ON \
  -DFALCON_ENABLE_QQDL=ON \
  -DFALCON_ENABLE_FLASHGET=ON \
  -DFALCON_ENABLE_ED2K=ON \
  -DFALCON_ENABLE_HLS=ON
```

## 命令行示例

```bash
# 迅雷
falcon-cli "thunder://QUFodHRwOi8vZXhhbXBsZS5jb20vZmlsZS56aXAuWg=="

# QQ 旋风
falcon-cli "qqlink://aHR0cDovL2V4YW1wbGUuY29tL3ZpZGVvLm1wNA=="

# 快车
falcon-cli "fg://aHR0cDovL2V4YW1wbGUuY29tL2ZpbGUuemlw"

# ED2K
falcon-cli "ed2k://file|example.zip|1048576|A1B2C3D4E5F6789012345678901234AB|/"
```

## C++ API

对调用方来说，私有协议的入口仍然是统一的 `add_task()`：

```cpp
#include <falcon/download.hpp>

int main() {
    auto engine = falcon::create_download_engine();

    auto task = engine->add_task(
        "thunder://QUFodHRwOi8vZXhhbXBsZS5jb20vZmlsZS56aXAuWg=="
    );

    if (!task) {
        return 1;
    }

    engine->start_task(task->id());
    task->wait();
    return 0;
}
```

## 编码说明

### 迅雷

- `thunder://` 常见格式是原始 URL 外包 `AA` / `ZZ` 后再做 Base64。该经典形态已通过验收：经共用入口提交（CLI 参数、daemon `falcon.task.create`、桌面添加对话框 / `falcon://add` 深链）的包装链接会按解码后的内层 URL 逐字节下载。
- `thunderxl://` 常见格式是直接对原始 URL 做 Base64；复杂私有载荷会明确报「不支持」，不做半截猜测解析。
- 真实网页有时会在链接后附加客户端指纹（`thunder://…==/xxxx/pa00100`、`?xxxx` 或尾部 `/`）；当前严格 Base64 解码会拒收这些后缀形态。

### QQ 旋风

- 常见为 `qqlink://BASE64`
- 也可能出现 `qqlink://GID|文件名`

### 快车

- 常见为 `fg://BASE64`
- 也可能出现 `flashget://...`

### HLS/DASH

- `.m3u8`（HLS）与 `.mpd`（DASH）播放列表链接：插件按段逐个下载后合并。
- 播放列表内的段地址多为相对路径，按播放列表所在 URL 解析。

## 注意事项

- 私有协议本质上通常只是对原始 URL 的包装，不会凭空提升源站带宽。
- 如果插件未编译启用，`DownloadEngine::is_url_supported()` 会返回 `false`。
- 私有协议站点常常还依赖 cookie、签名或时效 token，单纯解码出 URL 不一定足够。
