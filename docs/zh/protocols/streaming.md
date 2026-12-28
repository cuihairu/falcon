# HLS/DASH 流媒体协议

Falcon 代码库中包含 HLS 与 DASH 插件实现，流媒体能力目前更适合视作“可选协议插件能力”，而不是已经稳定公开的高层 API。

## 当前状态

| 协议 | 代码库状态 | 默认构建 |
|------|------|------|
| HLS | 有插件实现 | 关闭 |
| DASH | 有插件实现：MPD 解析、音视频选轨、fMP4 双轨封装 | 随 `FALCON_ENABLE_HLS` 一起启用 |

启用 HLS 插件示例：

```bash
cmake -B build -S . -DFALCON_ENABLE_HLS=ON
```

## 命令行示例

```bash
# HLS 播放列表
falcon-cli "https://example.com/playlist.m3u8" -o video.mp4

# 通过代理并附加头部
falcon-cli "https://example.com/playlist.m3u8" \
  --proxy http://proxy:8080 \
  --header "Authorization: Bearer TOKEN"
```

> 主播放列表（master.m3u8）解析与变体选择已实现于 HLS 会话；命令行尚未暴露画质开关，当前示例直接使用媒体播放列表。daemon JSON-RPC 与浏览器扩展可通过 `hls-quality` 选择 HLS 画质；DASH 使用下节的 `dash-video` / `dash-audio` 选轨。

```bash
# DASH MPD（点播）
falcon-cli "https://example.com/manifest.mpd" -o video.mp4
```

## daemon JSON-RPC

发送前可查询目标端真实能力：

```json
{"jsonrpc":"2.0","id":1,"method":"falcon.daemon.version","params":[]}
```

返回的 `mediaCapabilities.hlsMasterPlaylist`、`extensionlessHlsPlaylist`、`dashTrackSelection` 与 `extensionlessDashPlaylist` 均由当前二进制实际编译的协议处理器决定。创建 HLS 任务时可传：

```json
{
  "jsonrpc":"2.0","id":2,"method":"falcon.task.create",
  "params":[
    ["https://example.com/manifest?id=42"],
    {"protocol-hint":"hls","hls-quality":"worst"}
  ]
}
```

创建 DASH 任务时可传：

```json
{
  "jsonrpc":"2.0","id":3,"method":"falcon.task.create",
  "params":[
    ["https://example.com/manifest?id=9"],
    {"protocol-hint":"dash","dash-video":"best","dash-audio":"auto"}
  ]
}
```

`protocol-hint` 只用于无后缀清单分派，不改写请求 URL；`hls-quality` 支持 `auto`、`best`、`worst`、`WxH` 和从 0 开始的变体序号。`dash-video` / `dash-audio` 支持 `auto`、`best`、`worst` 或 MPD 中的 `Representation@id`；`auto` 与 `best` 都取最高带宽。`falcon.task.options` 会回显这些选项。

## C++ API

当前公共头文件没有把 `HlsOptions` / `DashOptions` 作为独立稳定 API 暴露出来；选轨字段放在统一的 `falcon::DownloadOptions`（`hls_quality`、`dash_video_quality`、`dash_audio_quality`）中。更保守的写法是使用统一下载入口：

```cpp
#include <falcon/download.hpp>
#include <falcon/download_options.hpp>

int main() {
    auto engine = falcon::create_download_engine();

    falcon::DownloadOptions options;
    options.output_filename = "video.mp4";
    options.headers["Authorization"] = "Bearer TOKEN";

    auto task = engine->add_task(
        "https://example.com/playlist.m3u8",
        options
    );

    if (!task) {
        return 1;
    }

    engine->start_task(task->id());
    task->wait();
    return 0;
}
```

## M3U8 示例

```txt
#EXTM3U
#EXT-X-VERSION:3
#EXT-X-TARGETDURATION:10
#EXTINF:9.9,
segment0.ts
#EXTINF:9.9,
segment1.ts
#EXTINF:9.9,
segment2.ts
#EXT-X-ENDLIST
```

## MPD 示例

```xml
<MPD duration="PT4S">
  <AdaptationSet contentType="video" mimeType="video/mp4" codecs="avc1.64001f">
    <SegmentTemplate initialization="video-init.mp4" media="video-$Number$.m4s"
                      duration="1" timescale="1" startNumber="1"/>
    <Representation id="v-low" bandwidth="1000000" resolution="640x360"/>
    <Representation id="v-high" bandwidth="3000000" resolution="1280x720"/>
  </AdaptationSet>
  <AdaptationSet contentType="audio" mimeType="audio/mp4" codecs="mp4a.40.2">
    <SegmentTemplate initialization="audio-init.mp4" media="audio-$Number$.m4s"
                      duration="1" timescale="1" startNumber="1"/>
    <Representation id="a-stereo" bandwidth="128000"/>
  </AdaptationSet>
</MPD>
```

DASH 插件直接合并 fMP4 fragment，不依赖 FFmpeg：重写 `trak`/`trex`/`tfhd` track ID，按 `tfdt` 时间线交织音视频，并拒绝绝对 sample offset 的片段。输出为结构性可播放 MP4；受保护内容、直播 MPD 与字幕轨不在本能力范围内。

## FFmpeg 说明

如果其他具体实现需要合并媒体段，通常会依赖 FFmpeg。是否需要、如何集成，以实际插件实现为准。

```bash
ffmpeg -version
```

## 边界说明

- HLS/DASH 页面目前更偏“能力说明”而不是最终公共 API 文档；DASH 仅覆盖非 DRM 的点播 MPD。
- 若后续这些协议的专属选项进入公共头文件，再适合补充 `quality`、`stream_index`、`audio_language` 等字段说明。
