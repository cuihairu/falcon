# Design: Swarm Relay Forwarding（DDC-003，公网 Relay 密文转发）

> Status: 阶段实现中（本文是 F-DDC-003 的实现规格）。
> Scope: 两端设备经 falcon-swarmd 建立中继会话并交换密文；swarmd 只见
> 路由元数据（会话 ID + 身份指纹），永不接触明文与会话密钥。
> 上位设计：[device-direct-connection.md](device-direct-connection.md) §2
> ——「Signaling and encrypted forwarding can share a deployment, with
> separate authorization」；直连优先、relay 兜底、直连恢复自动切回。
> 不在本单范围：DDC-002b（libdatachannel 加密数据通道）、DDC-004
> （SPAKE2 配对）——本设计的端到端密钥是**已配对设备**之间的密钥协商，
> 配对本身由 DDC-004 另行接通。

## 1. 部署与端口形态

与信令共享同一 swarmd 监听（同一端口），数据面走同端口 WS 路径
`/v1/relay`（`ws://host:port/v1/relay`），信令面维持 `/jsonrpc` 不变。
准入分层（DDC「separate authorization」的落点）：

| 面 | 准入 |
|---|---|
| WS 升级（/v1/relay） | Bearer server_token（与 /jsonrpc 同一道部署级门） |
| 连接绑定（IDENT 帧） | Ed25519 签名 + node_id==fingerprint(pubkey) + 节点在 rdv 注册态有活跃会话（防匿名白嫖带宽） |
| 会话动作（OPEN/ACCEPT） | 各自 Ed25519 签名 + 角色校验 + 目标在线 |
| 数据帧（DATA） | 会话状态机 + 帧上限 + 按会话限速（默认不限，可配） |

## 2. 帧格式（长度前缀 + 会话 ID + 载荷）

每条 WS 二进制消息承载恰好一个 RelayFrame：

```
u32be total_len   —— 本帧 total_len 字段之后的总字节数（含自身后全部）
u8    type        —— 帧类型
u16be sid_len     —— 会话 ID 字节长度
...   sid         —— 会话 ID（UTF-8，如 "s-<hex32>"）
...   payload     —— 类型相关载荷
```

类型表：

| type | 方向 | 载荷 | 语义 |
|---|---|---|---|
| 0x01 IDENT | 端→服 | JSON `{node_id, pubkey, nonce, sig}` | 绑定连接 ↔ 身份；sig = `signing_payload("falcon.swarm.relayIdent", nonce, sha256(canonical({node_id})))`，复用 §8.1 签名机制 |
| 0x02 OPEN | 发起端→服 | JSON `{to, eph_pub, nonce, sig}` | 请求开中继会话；eph_pub = 临时 X25519 公钥（hex 64）；sig 覆盖 canonical(`{to, eph_pub, nonce}`) |
| 0x03 OFFER | 服→接受端 | JSON `{sid, from, from_pub, eph_pub, nonce, sig}` | 转交发起端的签名材料（服务端原样转发，不改一字） |
| 0x04 ACCEPT | 接受端→服 | JSON `{sid, eph_pub, nonce, sig}` | 同意并附自己的临时 X25519 公钥 |
| 0x05 OPENED | 服→两端 | 对发起端 `{sid, to, to_pub, eph_pub, nonce, sig}` + 对接受端 `{sid}` | 会话 ACTIVE；发起端据此拿到接受端签名材料 |
| 0x06 DATA | 双端 | 密文（AEAD 密文+tag，见 §3） | 转发载荷；服务端只读 sid 做路由 |
| 0x07 CLOSE | 双向 | JSON `{sid, reason}` | 会话拆除（reason: closed/congestion/idle/rejected/badframe） |

签名方法常量：`falcon.swarm.relayIdent / relayOpen / relayAccept`，nonce
槽位语义与 announce 同形（无逐次挑战，帧内自带 nonce）。服务端验签用
payload 里的 pubkey（指纹自洽门），注册态校验用 rdv 节点表。

## 3. 端到端密钥（服务端零知识）

两端各有 Ed25519 身份（DDC §3 endpoint key；本阶段测试用
SwarmCrypto::generate_keypair 现造）。密钥协商走**签名临时 ECDH**：

1. 发起端生成临时 X25519 密钥对，`eph_pub` 附签名进 OPEN；接受端同构
   进 ACCEPT。
2. 双方各自校验对端 `fingerprint(pubkey) == 预期 node_id` + Ed25519
   验签（OPENED/OFFER 携带对端材料）。
3. `ikm = X25519(自己 eph_priv, 对端 eph_pub)`；
   `key = HKDF-SHA256(ikm, salt=sha256(min(id_a,id_b)||max(id_a,id_b)),
   info="falcon/relay/v1", L=32)` → AES-256-GCM 会话密钥。

临时私钥两端各持己方一份，**服务端只见两个公钥**——由 X25519 困难性
保证 swarmd 无法推导会话密钥。X25519/Ed25519 分离（§3 endpoint key 与
签名密钥分离的 DDC 语义在此保持：relay 材料不污染长期身份的用途面）。

每帧加密：`nonce = 4B 方向标签（0x01=发起→接受 / 0x02=反向）|| u64be
计数器`，计数器每方向从 0 单调递增；DATA 线载荷 = `ct||tag16`。TCP 有序
保证计数器连续：接收端计数不符 → 会话拆除（完整性守卫）。错误密钥 =
GCM 校验失败 → 同一拆除路径。

## 4. 背压与慢消费策略（明文写定）

**同步无队列转发 + 有界写超时 + 拥塞拆除**——不丢帧：

- 服务端转发 DATA 是同步 send：A 的连接线程把帧写入 B 的 fd（在
  relay 状态锁外执行），不设服务端侧缓冲队列。慢消费端的 TCP 背压沿
  A→server→B 的两级 socket 自然回传给发送端——这是语义正确的背压：
  中继载荷是计数器连续的 AEAD 流，丢帧破坏流语义，「丢弃」不成立，
  「有界阻塞 + 超限拆除」替代之。
- 会话 fd 设 `SO_SNDTIMEO`（默认 10s，可配）：写超时 → 该会话按
  congestion 拆除（CLOSE 双向 + 计数器 `congestion_teardowns`）。
- 帧大小上限（默认 256 KiB）：超限帧即拒（CLOSE badframe），无队列
  可积压。
- 会话并发上限（默认 256）：超限 OPEN 拒绝。
- 按会话限速（DATA 帧/秒，双向合计；默认 0=不限，可配）——防滥用
  旋钮，形态与 rdv 既有 SwarmRateLimiter 同源。

## 5. 心跳与超时清理

- 传输层活性：WS ping/pong（既有机器）；客户端每 30s 发 WS ping。
- 会话空闲超时（默认 120s，可配；DATA 帧刷新 last_activity）：
  sweep 周期扫描 → 双向 CLOSE "idle" + 计数 `idle_reclaims`。
- PENDING 会话（OPEN 已受理、ACCEPT 未达）过期（默认 60s）→ 静默
  回收 + 计数。要求目标节点已持 IDENT 绑定的 relay 连接才受理 OPEN
  （否则即拒 `target offline`）——无 pending-offer 队列，状态最薄。

## 6. 可观测

- JSON-RPC `falcon.swarm.relayStatus`（Bearer 门，信令面方法）：
  `{active, total_opened, total_closed, bytes_a2b, bytes_b2a,
  congestion_teardowns, idle_reclaims, auth_rejections,
  sessions:[{sid, initiator, acceptor, state, bytes_a2b, bytes_b2a,
  idle_ms}]}`。
- 日志：会话 open（双方指纹）/ ACTIVE / close（reason + 字节数）。
- 明文红线：swarmd 进程地址空间与日志不出现中继明文——e2e 以
  /proc/<pid> 堆扫描钉住（POSIX 子进程可读）。

## 7. 与直连候选共存（DDC-003 验收口径）

客户端侧最小通道选择器（`SwarmDeviceChannel`，DDC-002b 落地后的真实
传输接入缝）：对端地址 + 可选直连 UDP 端 + relay 会话。策略：

- 发送优先直连（直连探活 = UDP 心跳回声，30s 周期）；
- 直连探活连续失败（模拟 NAT drop）→ 切 relay：`open_session` +
  密文走中继；
- 直连恢复（探活成功）→ 自动切回直连 + 关闭 relay 会话；
- relay 会话随即空闲 → 服务端按 §5 回收（验收③的「空闲会话被回收」
  由服务端计数器钉住）。

直连通道本身是 UDP 数据报回声（PeerPunch 模拟 NAT 证据的同款形态，
非 DDC-002 的真实打洞）——真实 ICE/DTLS 传输由 DDC-002b 换入，
选择器接口即替换缝。

## 8. 模块落位（apps/swarmd，CMake 目标既有）

| 文件 | 职责 |
|---|---|
| `src/common/swarm_crypto.{hpp,cpp}` | +X25519 keypair/derive、HKDF-SHA256、AES-256-GCM seal/open |
| `src/common/swarm_relay_proto.{hpp,cpp}` | 帧编解码（类型常量/长度前缀/sid 携带）+ 控制帧 JSON 形状 + 签名方法常量 + nonce 组装 |
| `src/rdv/swarm_relay_state.{hpp,cpp}` | 会话表（PENDING/ACTIVE）+ 绑定表 + 计数器 + 注入 now 的超时清扫 + 限速；无 socket |
| `src/rdv/swarm_relay_endpoint.{hpp,cpp}` | /v1/relay WS 收帧循环 + 路由转发（锁外 send + SO_SNDTIMEO）+ CLOSE 派发 |
| `src/rdv/swarm_rpc_handlers.{hpp,cpp}` | `falcon.swarm.relayStatus` 形状门 |
| `src/rdv/swarm_rpc_server.{hpp,cpp}` | /v1/relay 升级分支 + sweep 联动 + endpoint 装配 |
| `src/client/swarm_relay_client.{hpp,cpp}` | 节点侧：IDENT/OPEN/ACCEPT 状态机 + 加解密 + 回调收帧 |
| `src/client/swarm_device_channel.{hpp,cpp}` | 直连/relay 选择器（§7 策略） |
| `tests/swarm_relay_*` | unit（codec/crypto/state）+ loopback（双客户端进程内）+ e2e（真二进制 + 双进程 + 堆扫描）+ `swarm_relay_peer` 辅助进程 |

## 9. 配置面（swarm.json "relay" 节 + CLI 同名参数）

| 键 | 默认 | 语义 |
|---|---|---|
| relay.max_sessions | 256 | 会话并发上限 |
| relay.idle_timeout_s | 120 | DATA 空闲回收 |
| relay.offer_ttl_s | 60 | PENDING 过期 |
| relay.max_frame_bytes | 262144 | 单帧上限 |
| relay.send_timeout_s | 10 | 转发写超时（拥塞拆除阈值） |
| relay.rate_frames_per_sec | 0 | 按会话 DATA 限速；0=不限 |

## 10. 验收映射（todo DDC-003 三条）

1. 阻断直连仍可交换：e2e 真二进制 swarmd + 测试进程端 A + 辅助进程端
   B；直连置 drop → 消息经 relay 双向到达；swarmd 堆/日志扫描无明文。
2. 错密钥/未签名被拒：篡改密文（GCM 失败拆会话）、IDENT/OPEN/ACCEPT
   缺签名或错签名 → 拒 + auth_rejections 计数。
3. 直连恢复自动切回：恢复探活 → 通道切直连 + CLOSE relay → 空闲超时
   后 relayStatus.active 归零。
4. 集成测试入 CI：unit/loopback/e2e 四 target 全数进 ctest（e2e
   POSIX-only 既有约定，Windows 编译面由其余目标覆盖）。
