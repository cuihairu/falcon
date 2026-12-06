# Design: NAT 穿透评估（P2SP NAT，路线 A/B 落地前再评估）

> Status: 评估完成（2026-12-06）。结论：路线 A/B 维持拒绝；STUN 不独立引入；
> 阶段 3 若触发 NAT 直连，按 §6 顺序以既有 DDC 打洞栈为骨架落地。
> Scope: libs/protocols/net（PunchSession / PortMapper）、apps/swarmd
> （rdv 状态与 relay 面）、[p2sp-network.md](../developer/p2sp-network.md)
> §4/§5 的选型结论是否因 2026-12 新事实而动摇。
> 上位设计：[p2sp-network.md](../developer/p2sp-network.md) §3（发现选型
> D3/D4）、§4（路线 A/B 拒绝记录）、§5（NAT 现状 2026-09 快照）；
> [device-direct-connection.md](device-direct-connection.md)（DDC 打洞/信
> 令/通道栈）。
> 触发：todo「NAT/防火墙穿透评估」——路线 A（公共 BT DHT 桥接）/路线 B
> （Falcon 私有 DHT）落地前补一轮评估（STUN/打洞或 UPnP 映射；纯 DHT
> 公告对 NAT 后节点不可达）。

## 1. 结论速览

| 问题 | 结论 | 依据 |
|------|------|------|
| 路线 A（公共 BT DHT 桥接）是否翻案 | **否，维持拒绝** | §4.1 |
| 路线 B（Falcon 私有 DHT）是否翻案 | **否，维持拒绝** | §4.2 |
| 是否引入独立 STUN 客户端 | **否**（rdv 观测面 + punch 统计替代） | §5 |
| 打洞/映射栈改变了什么 | 打洞数据面 + 网关映射 + 认证信令已在位且跨机实证；NAT 后「可达性」从结构性失败变为「多数锥形 NAT 可解、对称 NAT 走 relay」 | §3 |
| 阶段 3 最小增量路径 | rdv 观测地址列 → UDP 网关映射 → PunchSession 接线 → relay 兜底 | §6 |

「纯 DHT 公告对 NAT 后节点不可达」这一触发理由在打洞栈落地后仍然成立：
DHT 只能提供候选地址，不能提供打洞信令与探测——信令仍要靠 Rendezvous/relay
（DDC-003a 已实证），探测靠 PunchSession（DDC-002 已实证）。因此「为 NAT
可达性而引入 DHT」的收益面为零，本评估维持既有拒绝。

## 2. 基线：2026-09 快照（p2sp-network.md §5）

§5 的记录（2026-09）是本评估的对照基线，当时五项事实：

1. NAT 穿透在阶段 1 明确未做；
2. 全仓无本机网络接口枚举设施（getifaddrs/SIOCGIFADDR/GetAdaptersAddresses
   零命中）——候选地址只能来自配置注入与自报；
3. STUN 零基础（无 client、无 server、无 RFC 5389 数据结构）；
4. 打洞仅有 `PeerPunch` 模拟 NAT / 本机回环证据，无跨机实证；
5. 端口映射面为零（PortMapper 尚未引入）。

## 3. 2026-12 现状盘点（代码实证）

### 3.1 已在位（相对 §5 快照的增量）

| 能力 | 锚点 | 实证状态 |
|------|------|---------|
| 打洞原语 PunchSession（同时开、有界探测、候选清洗） | `libs/protocols/net/peer_punch.hpp`（PunchConfig：6 轮 × 3 探测 / 250ms / 8s 硬顶） | 跨机真实验收（DDC-002，2026-12-06：两台异机经真 relay 信令收敛 kDirect；失败有超时） |
| 网关端口映射 PortMapper（UPnP IGD → NAT-PMP 回退序） | `libs/protocols/net/port_mapper.hpp` | 单元级（假 IGD 接内存 NAT 布：映射候选是唯一通路仍收敛 kDirect；租约 RAII 清理） |
| 映射接进打洞候选 `map_local_port_for_punch()` | `peer_punch.hpp`（DDC-002a） | 单元级；**真网关/真设备验收挂起** |
| 受认证信令 RelaySignalingChannel（FPN1C 候选互换） | apps/swarmd/client（DDC-003a） | 模块级 + e2e（信令走 relay × 数据走直连同测互证；死端点指数退避） |
| relay 会话面（身份绑定 + 会话密钥） | SwarmRelayClient / swarmd relay 端点（DDC-003） | 会话面在位；**密文转发未接通** |

### 3.2 仍然为零（与 §5 快照一致）

- 本机接口枚举：getifaddrs / SIOCGIFADDR / GetAdaptersAddresses 在
  libs/protocols/src/net、apps/swarmd/src、libs/core/src 全部零命中
  （2026-12-06 grep 复核）。多网卡机器的 LAN 候选发现仍是缺口。
- STUN：零实现，无任何 RFC 5389/8489 结构。

### 3.3 观测面新事实（§5 快照不存在的事实）

rdv 注册走 TCP 连接，服务端在连接上**天然可见**节点的 NAT 映射源地址
（ip:port）。但 `SwarmPeer`（swarm_rdv_state.hpp）目前只存**自报**的
`advertise_addr`（+ `advertise_direct` 标志），观测到的源地址未落列——
即服务端看得见、没记下来。

价值分层（关键精度）：

- **IP 部分**：锥形 NAT 下，TCP 观测到的公网 IP 与 UDP 出射 IP 通常是同
  一个（按目标不分的映射），零成本获得「出射 IP 发现」——这正是 STUN 的
  第一项职能。
- **端口部分**：TCP 源端口 **不能** 预测 UDP 映射端口（不同 socket 独立
  映射；对称 NAT 每端点各映射一套）。UDP 端口预测只有从打洞用的那个 UDP
  socket 上发 STUN Binding Request 才能测得（§5）。
- **直接可用面**：TCP 观测地址可直接作 **TCP 直连候选**（P2SP HTTP 数据
  面是 HTTP/TCP——这条候选对数据面建连是精确值，不是预测值）。

## 4. 路线 A/B 再评估

### 4.1 路线 A（公共 BT DHT 桥接）：维持拒绝

§4 的四条拒绝理由逐条对照 2026-12 新事实：

1. **实现成本被现状推翻**——不变。DhtClient 的四块新面（announce 发送、
   token 流、入站应答、wire 修正）与打洞栈无关，一条都没少。
2. **公共暴露**——不变。打洞反而加重该条：可连通意味着第三方不只是
   「看到公告」，还能真的连进来。暴露面结论只有更差。
3. **NAT 失败（结构性）**——**缓解但不翻案**。打洞栈把「NAT 后节点公告
   必不可达」从结构性失败缓解为「多数锥形 NAT 可解」；但缓解者是
   PunchSession + relay 信令 + UPnP 映射，**不是 DHT**——公网 DHT 至今
   不能提供打洞信令，候选互换仍要走路由面。收益归因错了对象。
4. **公共 DHT 无治理**——不变。认证/限频/撤销仍无处落地。

且四条之外新增一条否定性判断：路线 A 能提供的候选地址质量（公网公告
ip:port）不优于自建 Rendezvous 观测面（§3.3，精确 TCP 候选 + IP 发现），
成本与风险不减、收益为零增量。**维持拒绝。**

### 4.2 路线 B（Falcon 私有 DHT）：维持拒绝

§4 的拒绝理由（私有圈个位数节点、多跳迭代纯增时延、bootstrap 又一常驻
服务、维护线程噪音流量）全部与 NAT 无关，打洞栈的存在不改变其中任何一
条。圈内 <20 节点时 Rendezvous 单面仍是「确定性、可治理、毫秒级」的最
优解。**维持拒绝。** DhtClient 继续只服务 BT 数据面，与发现面正交。

## 5. STUN 评估

STUN 的职能拆成两件事，分别裁决：

1. **出射地址观测**——rdv 观测面（§3.3）以零新增依赖覆盖 IP 部分；UDP
   端口部分需要真实 STUN，但该需求只在阶段 3 打洞接线时才产生，届时从
   punch socket 发 Binding Request 即可（实现一个 20 行的 client，不需要
   引库）。**现在不引入。**
2. **NAT 类型判定**（对称 NAT 检测）——对策略有指导价值（对称 NAT 直接
   放弃直连走 relay，省探测轮次），但 PunchSession 的探测循环本身就是粗
   粒度判定器：6 轮全败 + UPnP 映射也失败 ⇒ 按不可直连处理。工程增益
   （省 1.5s 探测）不抵引入公共 STUN 服务器依赖（可用性/隐私/运维）或
   自建 STUN（又一常驻服务，重蹈路线 B 的 bootstrap 之辙）。**不引入。**

附带决策：对称 NAT 场景的兜底是 relay（DDC-003），中继路径的可用性已由
DDC-003a 的退避重试面保障——「直连失败」是降级路径而非死路，这进一步
削弱了预判 NAT 类型的必要性。

## 6. 阶段 3 落地顺序建议（若触发）

按依赖与验收成本排序，每步独立可验收：

1. **rdv 观测地址列**：`SwarmPeer` 增 `observed_addr`（TCP 连接源地址，
   注册/心跳时刷新），query 结果带出。验收：NAT 后节点注册，query 返回
   映射地址 ≠ 自报地址。改动最小（state 一列 + wire 一字段），却是后续
   所有候选面的地基。
2. **UDP 网关映射**：`map_local_port_for_punch()` 已支持（DDC-002a，
   UDP、期望外部端口=本端口）；缺的是真网关验收与「映射候选进交换链」
   （归 DDC-003/004 批）。
3. **PunchSession 接线**：P2SP 传输会话建立前跑一次有界打洞（复用
   DDC-002 全套：候选归一化 / 探测节奏 / FPN1C 信令，信令走 DDC-003a
   relay 缝）。验收口径沿用 DDC-002：kDirect/kFailed 有界、路径可区分。
4. **relay 兜底**：DDC-003 密文转发接通后，直连失败自动落中继（直连恢
   复切回，直连优先语义不变）。

依赖红线：1 不依赖任何新外部设施；2/3 依赖真网关窗口（DDC-002a 剩项、
DDC-006 跨 NAT 真机）；4 依赖 DDC-003 接通。三件「待窗口」未清之前，
本评估不升级为实施计划。

## 7. 残余缺口清单

| 缺口 | 归属 | 性质 |
|------|------|------|
| UPnP/NAT-PMP 真网关验收 | DDC-002a | 待真 IGD 网关窗口 |
| 跨 NAT 真机验收（直连/阻断/路径比例） | DDC-006 | 待两台真设备跨网窗口 |
| relay 密文转发接通 | DDC-003 | 实现面（非评估面） |
| 本机接口枚举（多网卡 LAN 候选） | 未排期 | mDNS 同族的 LAN 加速层，不挡公网路径 |
| 对称 NAT 实测采样 | DDC-006 附带 | punch 失败统计的真实分布 |

## 8. 证据索引

- 打洞跨机验收：todo DDC-002 收口记录（acc-ddc-002.md + evidence/，
  2026-12-06）；候选互换经受认证信令缝（DDC-003a）。
- 映射单元级：todo DDC-002a（commit cccac37，假 IGD × 内存 NAT 布）。
- 零命中复核：`grep -rn "getifaddrs\|SIOCGIFADDR\|GetAdaptersAddresses"`
  与 STUN 于 libs/protocols/src/net、apps/swarmd/src、libs/core/src
  （2026-12-06）。
- 观测面事实：apps/swarmd/src/rdv/swarm_rdv_state.hpp（SwarmPeer 字段面）
  + swarm_rpc_server（register-per-IP 限频键即对端 IP——服务端可见性旁证）。
- 既有选型记录：p2sp-network.md §4（路线 A 四理由 / 路线 B 冷启动）、
  §5（2026-09 NAT 快照）。
