# 阻断官方网络后的独立初始化与自有源下载（SDK-007）

## 1. 策略与实现

`CapabilityNetworkPolicy`（`<falcon/capability_query.hpp>`）在 `CapabilityPolicy` 的 `InstancePolicy` 层增加主机白名单检查：

```cpp
struct CapabilityNetworkPolicy {
    bool block_official_network = false;
    std::set<std::string> allowed_hosts;  // 大小写不敏感精确主机名
};
```

当 `block_official_network=true` 时，`authorize_task_url()` 在任务准入阶段提取 URL 主机名（支持 userinfo、端口、大小写归一化），只允许 `allowed_hosts` 中的主机；其余主机返回 `CapabilityDecision{allowed=false, denied_by=InstancePolicy, reason_code="official_network_blocked"}`，并抛出 `CapabilityDeniedException`。拒绝发生在协议处理器解析与 socket 创建之前，因此不会向官方端点发起任何连接或更新请求。

引擎本身不依赖官方网络即可初始化：自带 HTTP/HTTPS 处理器注册与本地预算/调度，任务只指向自有主机（例如 `127.0.0.1` 或企业自建源）即可完成下载。

## 2. 验证记录（2026-12-29）

* `libs/core/tests/unit/capability_query_test.cpp`：新增 `NetworkPolicyBlocksHostsOutsideAllowlist`；
* `libs/protocols/tests/unit/sdk007_official_network_blocked_test.cpp`：本机 `ScriptedHttpServer` 提供 64 KiB+37 字节自有源，配置 `block_official_network=true`、`allowed_hosts={"127.0.0.1"}` 后：
  * `https://api.falcon.example/update.json`、`http://tracker.example.invalid/announce`、`http://localhost:9/self-owned.bin` 均被准入拒绝且原因码为 `official_network_blocked`；
  * `http://127.0.0.1:<port>/self-owned.bin` 完成任务，落盘字节与响应体逐字节一致；
  * 另验证 `HTTPS://User:Pass@API.Example.COM:8443/a` 主机归一化为 `api.example.com`。
* 2/2 新增测试通过；`falcon_core_tests` 492/492；`falcon_http_tests` 165 通过、2 跳过、1 disabled（0 失败）。

## 3. 边界

该测试验证 SDK 层面的官方网络阻断与自有源下载；进程级防火墙/出站流量抓包未在本机执行，因此不断言系统级零数据包。
