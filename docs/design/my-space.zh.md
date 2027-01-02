# 我的空间（跨设备资源空间）—— 设计草稿

**状态：规划中（deferred，todo `SPACE-001`）**。本文记录一组成形中的设计决定：一个不依赖账号系统的「我的空间」抽象——把下载/传输到的资源放进一个带安全等级的分布式空间，多设备自动补齐副本，云盘可作为安全节点。第一个落地场景是 iPhone 照片备份与多设备互通。

> **定位**：这是**应用层候选**，不是下载引擎/公共 SDK 的核心。`Falcon::download`（core+protocols）与移动 SDK 边界保持不变；空间相关领域模型不进入 `libs/core`（见第 10 节）。

## 1. 为什么

- 多设备用户想知道「一份存储的安全级别」：同样的目录，有的是 RAID 5、有的是 RAID 1、有的是 RAID 0/单盘——冗余能力完全不同。
- 常见场景：iPhone 照片备份，桌面/NAS/云盘/其它手机都能看到同一份照片；以及一般文件的多设备多份。
- 现状：Falcon 没有磁盘阵列探测，也没有副本/备份能力（只有 F09 设备组 + 一次性文件传送）。已有基础件足够组装（见第 9 节）。

## 2. 概念模型

- **空间（Space）**：用户视角的逻辑位置。不是物理目录，也不跟随账号系统；它是一个**策略对象**（安全等级、故障域规则）+ 一组**节点（Node）** + 条目/副本台账。
- **节点（Node）**：存储提供方（见第 3 节）。每个节点声明能力、容量、在线/网络/电量策略。
- **条目（Item）**：内容寻址（sha256）的资源；**副本（Replica）**：`{node, path, state, verified_at}`。
- **故障域（Failure Domain）**：同一物理盘 / 同一 RAID 阵列 / 同一云盘账号各算一个域；副本必须跨域。

## 3. 存储节点

| 节点 | 说明 | 能力 |
|---|---|---|
| 本机磁盘 | 带 RAID/文件系统探测（第 6 节），故障域由阵列决定 | 读/写/可作副本 |
| 已配对设备 | F09 设备组的成员设备；新增能力 `kSpaceRead` / `kSpaceReplica` / `kSpaceManage`（家庭共享另加 `kSpaceShare`），走既有 `PermissionHub` 授权与撤销 | 读/存副本 |
| NAS daemon | 常驻节点，提供本地存储；设备阵列探测由 daemon 上报 | 读/存副本 |
| 云盘 | 网盘/对象存储插件（`libs/drives`）；**只存端到端加密的密文**；凭据只留执行设备；默认关闭，需用户显式选为安全节点 | 异地/最后一份副本 |

手机（iPhone/Android）通常是**摄取节点**，不作为长期可靠的安全副本（换机、卸载、存储满）。

## 4. 安全等级

**目标态（用户设置）** 与 **实际态（由台账 + 探测合成）** 分开：

| 等级 | 目标 | 故障域要求 |
|---|---|---|
| L1 | 1 份 | — |
| L2 | 2 份 | 落在不同故障域（不同盘/阵列/设备；云盘账号算一个域） |
| L3 | 3 份 | ≥2 个不同设备/阵列 + 至少 1 个异地节点（云盘或另一处 NAS） |

- 本机 RAID 冗余只抵**本机盘故障**，不算跨设备第二份（整机丢失时仍是一份）。
- 实际态：`满足 / 降级（节点离线、副本被删、认证失效）/ 未知`；节点状态区分 `auth_expired / quota_exceeded / rate_limited`。
- UI 示例：「当前下载目录：RAID 0 / 单盘，无冗余；建议备份到『书房 NAS』」「RAID 5 正常，且已有副本（MacBook）」。

## 5. 分布式元数据（不跟随账号系统）

- **空间标识**：由创建设备公钥 + 随机数派生（或用 F09 设备组的 `group_id`）；空间是「设备组里的策略对象」。
- **元数据内容**：策略、节点表、条目/副本台账、密钥包裹、墓碑、`(generation, revision)` 单调序号 + 哈希链。
- **存放**：每个成员节点本地持久化一份全量副本；**没有中心空间服务器**。成员间经设备组直连/Relay 密文同步（沿用 `external_task_link` 的单调序 / DICTSYNC 的时钟 + 墓碑合并模式），新设备入组后从任一成员拉全量。
- **账号系统**：可选、非必需。沿用 F09「跨设备独立于账号」与 `account-service.md` 的零知识口径——即使绑定也只存按设备公钥包装的密文（如可选的密钥恢复材料），不存空间元数据、文件名、哈希、策略明文；默认关闭。
- **策略变更**由空间创建者（owner 设备）签名；放置是幂等目标（达到 N 份、不同故障域），多节点同时补副本不冲突，按内容哈希去重。
- **删除/修改**：写墓碑、延迟清理（等节点确认或过期），不能一端删就全删；改名/移动按内容哈希识别。

## 6. 安全级别的探测（用库，不调命令）

探测输入只影响**本机节点**的故障域属性；网络挂载（SMB/NFS/WebDAV/S3/SFTP）客户端不可见，只能由执行设备侧的 daemon 探测后经配对 RPC 上报。

| 平台 | 推荐库/接口 | 拿到什么 |
|---|---|---|
| Linux（fnOS/OMV/TrueNAS/OpenWrt…） | `libmount` + `libudev` + `libblkid` | 目录 → 挂载点 → 源设备 → 文件系统类型 |
| Linux md RAID | 内核 sysfs `/sys/block/md*/md/{level,degraded}`，经 `/sys/class/block/*/slaves` 穿过 LVM/dm；或 `libstoragemgmt`（LGPL-2.1，mdraid/hwraid/SMI-S/ONTAP 插件） | raid0/1/4/5/6/10、降级 |
| btrfs | `libbtrfsutil` 或 `BTRFS_IOC_FS_INFO`/chunk ioctl | single/dup/raid0/raid1/raid1c3/raid10/raid5/raid6 |
| ZFS | `libzfs` / `libzfs_core` | mirror / raidz1-3 / 降级 |
| 磁盘健康 | `libatasmart`（ATA）、`libnvme` | SMART 健康、介质错误 |
| Windows | Storage Management API（WMI：`MSFT_StoragePool`/`MSFT_VirtualDisk`/`MSFT_PhysicalDisk`/`MSFT_Disk`/`MSFT_Volume`）+ `IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS` | 卷→盘、Storage Spaces；硬件 RAID 多为 `Unknown` |
| macOS | DiskArbitration + IOKit（APFS 容器/Fusion/AppleRAID） | 卷→介质；软件 RAID 有限 → `Unknown` |

- 厂商特例：Synology SHR 底层是 mdadm + LVM（sysfs 可读 md 层）；Unraid parity 无开放库，判 `Unknown`。
- 权限：SMART/部分 ioctl 需 raw device；探测失败一律 `Unknown`，不阻塞下载。

## 7. 加密与口令（可不设，但必须支持）

**始终有数据密钥（DEK），口令只是包裹 DEK 的方式之一**——无口令 → 有口令不改数据格式、不重加密数据。

- **DEK**：每空间（或每条目）随机 256-bit，副本内容用 AES-256-GCM 加密（端到端；云盘只存密文）。
- **KEK 包裹**两类并存：
  - **设备密钥包裹**：每个成员设备用自己的密钥各持一份 DEK 包裹（X25519 包装 + HKDF + AES-GCM，参考 `account-service.md` A10 / `group_key_crypto`）。
  - **可选口令包裹**：`KEK = KDF(口令, salt, Argon2id 优先；PBKDF2-HMAC-SHA256 兜底)`；DEK 被 KEK 包裹后存空间元数据。**口令不落盘、不进日志**；只存 KDF 参数 + salt + 包裹密文。
  - **一次性恢复码**（建议默认生成）：可解包 DEK 的离线材料。
- **首次创建**：必须让用户明确选「设口令 / 不设口令」；不设时提示「硬盘/云盘副本依赖设备密钥，全部设备丢失则不可恢复」。
- **改密码**：解出 DEK → 用新 KEK 重包 → 写一条新包裹记录（revision+1）同步给成员；不重加密数据。知道旧口令，或任持有设备密钥的成员设备在本机确认身份后均可改。
- **忘记密码**：

| 情况 | 结果 |
|---|---|
| 还有任一成员设备（有设备密钥包裹） | 可恢复：用设备密钥解包 → 重设新口令 |
| 有一次性恢复码 | 可恢复：恢复码解包 → 重设口令/拉新设备 |
| 既无成员设备也无恢复码（或显式选择"仅口令"空间） | **不可恢复**（E2EE 无后门；创建时强提示） |

- **撤销/丢设备**：从包裹列表删除该设备条目 + 撤销 F09 能力；**轮换 DEK**（新版本给剩余设备重包；新数据用新版本，旧数据后台渐进重加密或仅新写入用新版本）。改密本身不等于轮换 DEK。
- 手机端不同步口令：已解锁的执行设备经配对会话授权读取，或手机本机输入口令解锁。

## 8. 多设备协商与副本落盘

1. **加入**：F09 配对/设备组邀请 → 用户授予空间能力 → 成员设备把 DEK 重包给新设备公钥并写入空间元数据（或新设备输入口令解包）。
2. **放置**：按内容 sha256 + 策略算出候选节点（去重、避开同故障域）→ 持有者/确定性算法生成计划。
3. **接受/拒绝**：节点因空间不足/离线/计费/电量拒绝 → 回退下一候选；接受写台账。
4. **传输与落盘**：设备直连（LAN/Relay 密文）或云盘上传 → **接收端用 `core` 的 durable 写路径落盘（临时文件 → 写 → fsync → 原子 rename → 目录 fsync）后再回 ACK** → 台账标 `verified`。ACK 早于 fsync 会让台账撒谎。
5. **离线/撤销**：离线节点标 `unknown` 显示降级；撤销能力停止新副本并允许按墓碑清理。

现有 fsync/持久化原语在 `libs/core`（`OutputCommitter`、`PositionedOutput::flush_durable`），connects 只负责传输与权限，不承载 fsync（见第 9 节）。

## 9. 与现有模块的映射

| 需要 | 已有（复用） |
|---|---|
| 传输/会话/预算/事件 | `libs/core`、`libs/scheduler`、`libs/download`（C++/C ABI） |
| 落盘持久化/崩溃恢复 | `core`：`OutputCommitter`（`.falcon.commit` intent + fsync + 原子 rename）、`PositionedOutput::flush_durable` |
| 台账/单调序 | `task_checkpoint` 的 `(generation, revision)`、`external_task_link`、`host_task_store` |
| 内容标识/去重 | sha256 契约（`expected_sha256`、`file_hash`） |
| 设备组/配对/通道/权限 | `libs/connects` F09（`DeviceGrant`/`PermissionHub`、直连/Relay）、`swarmd` |
| 加密原语/口令 | `group_key_crypto`（X25519→HKDF→AES-256-GCM）、`core` `PasswordManager`（PBKDF2-HMAC-SHA256 210k） |
| 云盘/对象存储节点 | `libs/drives` 插件 C ABI、`libs/storage` |
| 媒体索引/缩略图 | `media_index` / `media_catalog` |

**缺的（要搭的 space 层）**：Space 模型/策略、副本台账与放置/协商调度、同步合并（时钟+墓碑）、去重索引、副本校验/修复、云盘密文节点适配、DEK/KEK 信封与口令/恢复码、RAID 探测库、照片摄取（PhotoKit/MediaStore）、手机端只读 UI。

## 10. 与项目定位的边界

项目定位是「可嵌入的数据传输/下载引擎 + SDK」，`core` 与 `Falcon::download` 的最小链接闭包只允许 core + protocols + 系统库，`scripts/check_sdk_dependency_direction.py` / `verify_sdk_public_headers.py` 守卫 `download` 不依赖 connects、connects 不依赖 core。

- **空间领域模型不进 `libs/core`**；建议新建 `Falcon::space`（依赖 core 复用原语，上层组合 connects / drives / media），或放应用层服务。
- 平台存储探测放 `libs/storage` 或独立宿主探测库，不进 core。
- 「我的空间」是**基于 Falcon 传输/互联能力的应用候选**，不写入引擎/SDK 的定位；立项前先收口 ARCH 复审、SDK 公共契约、移动端验证与覆盖率门禁。

## 11. 第一个落地场景：iPhone 照片备份 + 多设备互通

- **摄取**：iOS PhotoKit 只读库增量发现（asset 标识 + 修改时间；HEIC/JPEG、Live Photo 成对，编辑版算新内容）→ sha256 去重 → 上传；后台传输走 URLSession background session（MOB-015）；Android 用 MediaStore + WorkManager（MOB-014）。
- **安全等级**：照片默认 L2/L3；手机是来源，不是长期副本——「至少一份不在手机上」。
- **多设备互通**：同一份空间索引（时间线、相册、收藏、删除墓碑），就近取副本（LAN 直连/Relay/云节点）；缩略图优先、原图流式（复用媒体层 Range/流式）。
- **云盘**：客户端加密后上传密文块 + 加密清单；凭据只在执行设备。
- **iOS 约束**：PhotoKit 部分授权（Limited Photos）要处理；后台受限、App 不常驻；手机存储/卸载/换机不能当唯一副本；EXIF/GPS 等元数据遵守隐私策略，默认不上公共发现网络、不公告明文哈希（`resource-provider-protocol.zh.md` 首版边界）。
- 片库/手机读片库的设计边界见 [mobile-media-library.zh.md](mobile-media-library.zh.md)。

## 12. 落地切片（后续立项时）

1. **M1**：单机「我的空间」模型（本地节点 + 一个云盘节点）：DEK/KEK + 口令/恢复码、安全等级目标/实际显示、手动备份到云盘。
2. **M2**：设备组多副本：`kSpaceReplica` 能力 + 放置/协商 + LAN/Relay 副本 + 台账（自动补齐到目标等级）。
3. **M3**：RAID/文件系统探测库（Linux 先行）+ 降级告警。
4. **M4**：照片摄取与手机端只读/备份（复用 M2 通道）。

## 13. 待定决策

- 安全等级档位（L1/L2/L3 还是可配置副本数 + 故障域规则）；本地 RAID 能否抵一份。
- 云盘是否强制端到端加密、允许哪些云盘、配额/限速策略。
- 自动放置还是手动触发；DEK 轮换后的旧数据重加密策略（后台 vs 仅新写入）。
- 口令/恢复码默认策略；是否允许「仅口令」空间（放弃设备密钥包裹）。
- 空间元数据的冲突合并细节（谁可写、签名链、离线收敛）。

## 14. 依据

- [整体架构与产品愿景](architecture.zh.md)（定位与模块边界）、[下载库分层](download-libraries.zh.md)
- [设备组、配对与连接状态 F09](function-plans/03-devices.zh.md)、[账号服务](account-service.md)（零知识/密钥包装）
- [片库与元数据刮削](media-library.zh.md)、[手机端访问片库审核](mobile-media-library.zh.md)
- [资源提供协议](resource-provider-protocol.zh.md)（私人备份本地加密、不公告明文哈希的边界）
- `scripts/check_sdk_dependency_direction.py`（SDK 依赖方向守卫）、`libs/core/src/output_committer.cpp`（durable 提交）
