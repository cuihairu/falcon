# 全局升级指令 · 设计（2026-12-03 用户立项）

日期：2026-12-03。用户令：一道指令把新版本同步到所有节点/客户端；节点间互传 vs 各自从源下载的取舍；跨 OS 统一编排。

## 0. 现状（实证）

- 桌面端（Linux x64/arm64、macOS arm64、Windows x64）：nightly CI 四平台包+SHA256SUMS（nightly-build.yml matrix）；启动时 check_updates_on_startup → UpdateChecker 托盘提示 → 用户手动去 GitHub——只提示不升级。
- NAS daemon：docker compose 镜像（linux/amd64+arm64），零升级机制。
- swarmd：PEM 身份+签名通告（swarm_protocol.hpp），通告无版本字段；节点间已有 HTTP/WS Range 数据面（swarm_data_service.cpp）。

## 1. 模式定论：pull 信任 + P2P 搬运（TUF 子集）

两模式对比结论：节点间 P2P 互传做「信任通道」= 每个 peer 成为潜在分发者，验证漏洞即全局 RCE；做「字节搬运」则作恶最多 DoS 不能 RCE。
**定稿：中心元数据 + 客户端自选下载源**——
- 一道全局指令 = 发布方离线根钥签发 Release Manifest：版本号单调递增、过期时间、每平台 artifact（SHA-256+长度+URL）、minCompatibleClientVersion、灰度参数、critical 标记。
- 客户端验证链：内嵌根公钥 → 验 manifest 签名 → 逐 artifact 对 SHA-256。
- 下载源自选：优先 GitHub Releases/CDN；不可达/限流时切 swarm peers 的 HTTP Range 分块拉取（P2P 只是带宽优化）——分块落盘前先验 SHA-256。
- 安全红线：私钥只在签名机/CI Secret（永不上分发服务器）；客户端只信签名不信服务器；版本号只涨不跌（防 rollback attack，TUF spec）；先验签后解析；manifest 过期机制防冻结。

## 2. 签名：Ed25519（minisign 格式）

- 离线根钥签 manifest；trusted_comment 绑版本/时间元数据；不用 TUF 四角色全家桶（对当前规模过重），实现其子集（root+targets+轻量 timestamp）。
- Docker 镜像侧：cosign 按 digest 签名（tag 可漂移，digest-pinned 部署防 TOCTOU）。
- 不学 Squirrel.Windows（SHA1 无签名清单——弱模型）。

## 3. 跨平台统一：一个策略层 + 多个应用器（tailscale clientupdate 模式）

同一 manifest，各端换「应用器」：
① 桌面 Qt：Linux 原地替换+服务重启；Windows NSIS/MSI 静默升级（app-<version> 目录切换）；macOS Sparkle 2 EdDSA appcast 或自更新 .app 原子替换
② NAS daemon：容器不可变——升级=拉新镜像（digest-pinned）+compose 滚动重建（Watchtower 四步语义），禁止容器内自更新
③ swarmd 节点：旁路下载→验签→rename 原子替换→受控重启；失败保留旧版（systemd ExecStartPre 校验兜底）

## 4. 灰度与回滚

- 三层灰度（全编码在签名 manifest 里，客户端可独立验证）：①通道 stable/canary（K3s channel 语义）②百分比+粘性 cohort（节点公钥哈希 %100 < percent，Sparkle phasedRollout 语义）③标签/批次（KubeEdge NodeUpgradeJob labelSelector+concurrency 语义）
- 客户端回滚：保留上一已验证版本（A/B 目录+软链），新版启动健康检查（进程+端口+版本上报）不过自动切回
- 发布端回滚：不降版本号——签发更高版本号指向旧 artifact
- 失败率阈值：超限暂停推进（Docker Swarm update-max-failure-ratio 语义）
- critical 更新跳过灰度（Sparkle 逃生门语义）

## 5. 分期

- M1：swarm 通告加版本字段 + 桌面端启动检查改走签名 manifest（EdDSA 验签）
- M2：daemon/swarmd 拉 manifest + verify + 原子替换 + 自动回滚
- M3：灰度通道（canary/百分比/批次）
- M4：swarm peers P2P 分块下载（带宽优化，字节搬运不背书信任）

## 6. 证据

Sparkle EdDSA: https://sparkle-project.org/documentation | TUF spec: https://theupdateframework.github.io/specification/latest/ | Uptane 双仓库: https://uptane.org/papers/V1.2.0_uptane_deploy.html | K3s upgrade-controller: https://docs.k3s.io/upgrades/automated | KubeEdge NodeUpgradeJob: https://kubeedge.io/docs/setup/upgrade/ | Docker Swarm rolling: https://docs.docker.com/engine/swarm/services | Mender A/B: https://mender.io/engineers/how-mender-works | tailscale clientupdate: https://github.com/tailscale/tailscale/blob/main/clientupdate/clientupdate.go | cosign digest: https://github.com/sigstore/cosign/blob/main/doc/cosign_sign.md | minisign: https://github.com/aead/minisign
