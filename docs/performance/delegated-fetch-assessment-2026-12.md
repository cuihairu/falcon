# 代取协作收益与降级评估（2026-12）

原始样本见 [CSV 报告](delegated-fetch-assessment-2026-12.csv)。该报告由 `ConnectsCollaborationBenchmarkTest.RecordsSharedIndependentAndAssistantOfflineScenarios` 生成；正确性回归由 `ConnectsCollaborationTest.AssistantFailureCompletesLocallyFromLedger` 覆盖。

## 方法

- 在同进程内用两个配置作用域身份模拟目标端与助手：目标端是请求方，助手仅在显式授予 `kFileTransfer` 后通过 `DelegatedFetchAuthority` 领取区间。目标文件固定为 8 MiB 确定性字节模式，按 64 KiB 片段提交。
- 四条路径：本机独立完成、共享出口协作、独立出口协作、助手中途失效。每条路径都真实走一遍 `FetchLease` 领取、`DelegatedFetchResultCommitter` 片段提交与 `FetchProgressLedger` 持久化区间记录；助手失效路径只提交前半段，随后由目标端根据 `missing_ranges` 补取剩余区间。
- 时间采用固定速率模型而非墙上时钟：源站出口 16 MiB/s，助手到目标的回传通道 64 MiB/s。共享出口下目标端与助手共用同一 16 MiB/s 瓶颈；独立出口下各有一条 16 MiB/s。回传开销按 128 B 租约元数据 + 每片段 32 B 头部计入。
- 目标端有效吞吐 = 8 MiB ÷（源站取数时间 + 回传时间）。回传开销 = 回传字节数 - 有效代取负载字节数。每条路径最终字节与源一致，且全文件没有未持久化区间。

## 结果

| 路径 | 出口 | 本机取数 | 助手取数 | 回传开销 | 目标端有效吞吐 | 相对本机 |
|---|---|---:|---:|---:|---:|---:|
| 本机独立完成 | 单设备 | 8 MiB | 0 | 0 B | 16.00 MiB/s | 基准 |
| 共享出口协作 | 共享 16 MiB/s | 4 MiB | 4 MiB | 2,176 B | 14.22 MiB/s | -11.1% |
| 独立出口协作 | 各 16 MiB/s | 4 MiB | 4 MiB | 2,176 B | 25.60 MiB/s | +60.0% |
| 助手中途失效 | 独立 + 回退 | 6 MiB | 2 MiB | 1,152 B | 19.69 MiB/s | +23.1% |

共享与独立出口的回传开销均为 2,176 B（128 B 租约元数据 + 64 × 32 B 片段头），占 4 MiB 回传负载约 0.052%。助手失效路径只回传 2 MiB，开销 1,152 B，占回传负载约 0.055%。

## 解读

- 共享出口没有协作收益：两条取数流共用同一 16 MiB/s 瓶颈，总时间仍为 8 MiB ÷ 16 MiB/s，叠加回传后有效吞吐反而低于本机独立完成。结论是同出口下不应因“有助手在线”就分派新租约。
- 独立出口有明显收益：目标端和助手各取 4 MiB，源站取数时间减半；回传开销很小，目标端有效吞吐约为本机路径的 1.6 倍。支持在确认出口独立时启用协作。
- 助手中途失效后，目标端只补取账本中未持久化的 2 MiB，没有重取助手已提交的 2 MiB；有效吞吐仍高于本机路径。降级路径不会把一次助手故障变成整文件重下。

## 限制与复现

这是固定速率的模拟评估，不是公网吞吐承诺：它刻画出口拓扑和回传开销对策略边界的影响，不覆盖真实链路时延、运营商整形、跨设备磁盘性能或同时在线设备数。计时基准默认 opt-in，普通测试只运行正确性回归。显式运行：

```bash
FALCON_RUN_COLLABORATION_BENCHMARK=1 \
  cmake -E chdir "C:/Users/cui/Workspaces/falcon" \
  "C:/Users/cui/Workspaces/falcon/build-msvc/bin/Debug/falconnects_collaboration_tests.exe" \
  --gtest_filter=ConnectsCollaborationBenchmarkTest.*
```

本次验证环境为 Windows / VS2026 Debug；DLC-094 默认测试 2/2（1 通过、1 opt-in 跳过），显式运行评估 1/1 通过并写出 CSV。
