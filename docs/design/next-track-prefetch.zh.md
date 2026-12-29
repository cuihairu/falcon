# MED-021 下一首预加载与切歌后过期读取释放

## 目标与边界

在播放队列中只预加载当前曲目之后的一首，并以有界的 MED-014 缓存配额记账；切歌或替换队列时提升代次、释放所有过期预加载读取与配额，并丢弃在途的过期取块结果，保证旧曲目不会在切换后继续占用缓存容量。实现位于 `<falcon/media/next_track_prefetch.hpp>` 与 `libs/media/src/next_track_prefetch.cpp`。本组件通过注入 `FetchFn` 获取预加载字节，不绑定具体播放器、编解码器或网络栈。

## 契约

* `PrefetchTrack{track_id, content_id, content_version, offset, bytes}`、`NextTrackPrefetchCoordinator(FetchFn, MediaQuotaManager&, max_prefetch_bytes)`。
* `set_queue(tracks)` 要求队列非空、曲目 ID 唯一且 `content_id`/`bytes` 有效；替换队列时递增 `generation_` 并以新队首为当前曲目，释放全部旧预加载与配额。
* `select_current(track_id)` 切换到队列中的另一首曲目时递增 `generation_`，调用 `release_stale_locked()` 释放除新当前曲目外全部 `prefetched_` 条目及对应 `prefetch:<track>` 配额，并把旧在途预加载的配额一并释放；切到已预加载曲目时保留其字节供 `take_prefetched()` 消费。
* `prefetch_next()` 仅针对 `active_index_ + 1` 的下一首：限制同刻一个在途预加载、拒绝超过 `max_prefetch_bytes` 的曲目（`prefetch_budget_exceeded`）、先向 `MediaQuotaManager` 预留 `prefetch:<track>` 配额（不足返回 `insufficient_space` 且零副作用），再调用注入 `FetchFn`。若取块期间代次变化或当前曲目已变为目标曲目，则丢弃结果、释放配额并记 `stale_fetch_discarded`；失败或长度不匹配同样释放配额并可重试；成功后字节进入 `prefetched_` 并保留配额所有权直到 `take_prefetched()` 把所有权转移给调用方。
* `stale_release_count()`、`discarded_fetch_count()` 与 `events()`（含 `prefetched`/`consumed`/`release_stale`/`discard_stale`/`prefetch_denied`/`prefetch_failed`）提供可核对证据。内部操作以互斥量保护，供宿主在播放控制线程与预加载线程并发调用。

## 验证

`libs/media/tests/unit/next_track_prefetch_test.cpp` 8 项 GTest（`MED-021` 标签，媒体开启构建）：

1. 仅预加载下一首，切歌后取出字节并转移配额所有权。
2. 连续预加载多首后切歌，释放全部过期读取与配额。
3. 在途取块期间切歌，丢弃过期结果且无配额泄漏。
4. 固定配额不足时明确 `insufficient_space` 且零副作用。
5. 队列/预算/未知曲目非法输入拒绝。
6. 预加载失败释放配额并允许重试。
7. 队列替换释放旧预加载读取。
8. 12 线程并发切歌与预加载后配额归零。

实测 Windows MSVC Ninja Release（`FALCON_ENABLE_MEDIA=ON`）：`ctest -L MED-021` 8/8；媒体标签联合 111/111 通过。

## 诚实边界

预加载字节的读取来源、播放器的实际解码与预读窗口由宿主注入与消费；配额所有权在 `take_prefetched()` 后转给调用方，宿主必须自行释放，否则该曲目配额会持续占用。
