# 设计：Falcon 账号服务（falcon-accountd，ACC-SRV-000）

> 本文记录 C++ / Drogon 账号服务的接口与实现设计。产品行为以[首版核心设计](core-v1.zh.md)为准。
> 设备接口只处理显式账号绑定。账号服务不接管设备组成员、配对、同步或 NAS 权限。登录会话不构成绑定。
> 功能契约：[05-social.zh.md](function-plans/05-social.zh.md)（F16 账号、F17 好友、F18 分享组）。
> 范围行：todo.md ACC-SRV-000..006。客户端只消费 §3 的 REST 面（桌面/移动共用，
> 移动侧见 [mobile-android-plan.zh.md](mobile-android-plan.zh.md)），本文不新增客户端协议。
> 部署参照物：`apps/swarmd`（自托管单 binary 的仓内先例）。

## 0. 决策总览

| # | 决策 | 拍板依据 |
|---|---|---|
| A1 | C++17，Drogon（vcpkg 端口 `drogon`），单 binary `falcon-accountd`，落位 `apps/accountd/` | 用户令 2026-12-08（最高依据）；仓根 `CMakeLists.txt:20` 已定 C++17，不为单服务分叉标准 |
| A2 | Drogon ORM：生产 PostgreSQL，开发/CI 回落 sqlite3 | ORM 双方言承担差异；CI 保持自包含零外网（§6） |
| A3 | JSON 全链 nlohmann_json（已在 `vcpkg.json`），不用 Drogon 内置 jsoncpp 助手 | 单一 JSON 库：桌面/移动客户端与共享代码均用 nlohmann_json；controller 层自行 parse/serialize body，避免双库并存 |
| A4 | JWT 自实现于 OpenSSL EVP：HS256 与 RS256 双实现，**默认 RS256** | 多实例/多验证方下 HS256 须把签名密钥分发给每个验证方，攻击面随实例数扩大；RS256 验证侧只需公钥。自实现先例：`apps/swarmd/src/common/swarm_crypto.cpp`（Ed25519 自研零第三方 JWT 库） |
| A5 | 邮件通道 = libcurl SMTP（`smtps://`），`MailSender` 接缝注入 | curl 已在依赖树且支持 SMTP+STARTTLS+AUTH（零新依赖，与 swarmd「零新增依赖」惯例一致）；测试注入内存假件 |
| A6 | 部署形态 = 自托管单 binary + 反代 TLS 终结 | 与 falcon-swarmd 同形态：一键自架、无平台运营方（p2sp-network.md §7.1 同论证） |
| A7 | 公网注册默认关闭，配置显式开启 | 对齐 swarm「默认关」产品红线（p2sp-network.md §9.5）；F16 明文「普通下载可在未登录、退出或账号服务不可用时使用」——注册开放是可选能力不是默认 |
| A8 | Falcon ID = `FLCN-` + 5+5 Crockford Base32（50 bit 随机，插入查重） | F16 原型「FLCN-…」；与设备显示码 `device_display_code`（`libs/protocols/include/falcon/protocols/net/device_id.hpp:161`）同族观感 |
| A9 | 设备绑定登记双公钥（Ed25519 签名身份 + X25519 协商密钥），服务端只存公钥与指纹 | 设备私钥不出设备（F16「设备各自保管私钥」）；X25519 侧为组密钥包装所需（A10） |
| A10 | 分组密钥服务端零知识：只存「按设备 X25519 公钥包装」的密文副本，不存明文组密钥 | 与 swarmd「index-and-leave、不经手内容」的既定服务角色一致（p2sp-network.md §7.2）；包装算法复用 swarm relay 密钥族（[swarm-relay-forwarding.md](swarm-relay-forwarding.md) §3：X25519 → HKDF-SHA256 → AES-256-GCM） |
| A11 | 鉴权中间件每请求查 `sessions.revoked_at`，踢会话即全局失效 | F16/验收行要求「注销会话后需要重新登录」「踢除即失效」；自托管规模每请求一次索引查询成本可忽略。JWT 过期只作兜底，不承担失效语义 |

## 1. 技术栈定案

| 项 | 定案 | 说明与依据 |
|---|---|---|
| 语言/标准 | C++17 | 仓内统一标准；本服务不引入 C++20 特性，避免客户端侧（仍 17）出现双标准 |
| HTTP 框架 | Drogon（vcpkg 端口 `drogon`，`find_package(Drogon)`） | 用户令指定。Drogon 自带 ORM、WebSocket、内嵌运行（测试用，§6） |
| ORM | Drogon ORM（drogon_ctl 生成 model/迁移） | 生产 PostgreSQL、开发/测试 sqlite3，方言差异由 ORM 承担；DDL 以 PostgreSQL 方言书写（§2），sqlite3 由 ORM 映射 |
| JSON | nlohmann_json（依赖树既有） | controller 拿原始 body 自己 `nlohmann::json::parse`，响应自己 `dump()`；不消费 Drogon 的 jsoncpp 视图（A3） |
| JWT | OpenSSL EVP 自实现：HMAC-SHA256（HS256）+ RS256（RSA-PKCS1-SHA256）双实现，配置选择，默认 RS256 | 算法白名单硬编码——`alg` 头取值不在 `{HS256, RS256}` 内的 token 一律拒（含 `alg=none`）；claims：`sub`（用户 id）、`fid`（falcon_id）、`sid`（会话 id）、`iat`、`exp`、`jti` |
| 令牌寿命 | access 15 min；refresh 256 bit 随机、旋转式（每次刷新换新，检测重放即撤销全会话） | access 短效限制泄露窗口；refresh 旋转是 OWASP 既定做法；重放检测的失效半径与「注销即失效」一致 |
| 邮件 | libcurl SMTP 客户端封装为 `MailSender` 接口；生产配置 `smtps://` URL，测试注入内存假件 | A5；验证码邮件正文模板内置（含「检查垃圾邮件」提示文案，对应 F16 页面提示） |
| 服务形态 | 单 binary `falcon-accountd`，`apps/accountd/`，配置 `accountd.json`（CLI > 文件 > 默认值，daemon.json 既有约定，p2sp-network.md §10.1） | 职责独立：账号是常驻权威数据面，生命周期与 daemon/桌面解耦（swarmd §7.1 三分离同论证） |
| CMake 守卫 | `FALCON_BUILD_ACCOUNTD`（默认 ON），缺 Drogon 时 warning + skip（形态同 `apps/swarmd/CMakeLists.txt` 守卫链） | 守卫只保护未装依赖的本地环境；CI 两腿必须真编本目标（§6 M0），守卫不是 CI 豁免 |

**多实例与 RS256（A4 展开）**：单实例自托管用 HS256 也成立，但一旦横向扩实例，或引入第二个验证方（ foresee：ACC-SRV-006 的 daemon 授权门若直接验账号 JWT），HS256 要求共享签名密钥，任何一实例被攻破即全体失守；RS256 下私钥只驻留签发实例，验证方持有公钥即可。两算法同一套 EVP 代码，切换只是配置——成本不构成理由，默认 RS256。

**限频实现（§4 前置说明）**：V1 用进程内滑动窗口计数器（内存）。多实例部署时限频按实例独立生效——已知的形态限制，写入部署文档披露；不为限频引入共享存储（自托管单实例是声明形态，与 A6 一致）。

## 2. 数据模型

迁移走 Drogon ORM（`drogon_ctl create model`）。以下为 PostgreSQL 方言 DDL（权威形态）；
sqlite3 开发回落由 ORM 映射（`BIGSERIAL`→`INTEGER PRIMARY KEY AUTOINCREMENT`、`BYTEA`→`BLOB`、`TIMESTAMPTZ`→`TEXT`）。
邮箱归一化（trim + 小写）在应用层做，不依赖 `CITEXT`，保证双方言行为一致。

```sql
CREATE TABLE users (
  id             BIGSERIAL PRIMARY KEY,
  falcon_id      TEXT UNIQUE NOT NULL,          -- 'FLCN-XXXXX-XXXXX'（A8）
  email          TEXT UNIQUE NOT NULL,          -- 应用层已归一化
  email_verified BOOLEAN NOT NULL DEFAULT FALSE,
  nickname       TEXT NOT NULL DEFAULT '',
  avatar         BYTEA,                         -- ≤256KB，content_type 见下
  avatar_type    TEXT,                          -- image/png | image/jpeg | image/webp
  friend_list_version BIGINT NOT NULL DEFAULT 0, -- 好友面多端同步游标（§3 F17）
  created_at     TIMESTAMPTZ NOT NULL DEFAULT now(),
  updated_at     TIMESTAMPTZ NOT NULL DEFAULT now()
);

CREATE TABLE email_verifications (
  id          BIGSERIAL PRIMARY KEY,
  email       TEXT NOT NULL,
  purpose     TEXT NOT NULL,        -- register | login | change_email_old | change_email_new
  code_hash   TEXT NOT NULL,        -- sha256(code + 盐)（6 位数字码必须限尝试次数，见 §4）
  salt        TEXT NOT NULL,
  attempts    INT NOT NULL DEFAULT 0,          -- 失败 5 次即作废（§4）
  expires_at  TIMESTAMPTZ NOT NULL,            -- 默认 10 分钟
  used_at     TIMESTAMPTZ,                     -- 非空即已消费（单次语义）
  request_ip  TEXT NOT NULL,
  created_at  TIMESTAMPTZ NOT NULL DEFAULT now()
);
CREATE INDEX idx_verif_email_purpose ON email_verifications (email, purpose, created_at);

CREATE TABLE sessions (
  id                BIGSERIAL PRIMARY KEY,
  user_id           BIGINT NOT NULL REFERENCES users(id),
  refresh_hash      TEXT UNIQUE NOT NULL,   -- sha256(refresh_token)；旋转时 UPDATE 本行
  device_id         BIGINT REFERENCES devices(id),  -- 设备绑定前可空
  user_agent        TEXT NOT NULL DEFAULT '',
  ip                TEXT NOT NULL DEFAULT '',
  created_at        TIMESTAMPTZ NOT NULL DEFAULT now(),
  last_seen_at      TIMESTAMPTZ NOT NULL DEFAULT now(),
  expires_at        TIMESTAMPTZ NOT NULL,              -- refresh 绝对寿命 30 天
  revoked_at        TIMESTAMPTZ,                        -- 非空即失效（踢除/注销，A11）
  rotated_from      BIGINT REFERENCES sessions(id)      -- 旋转链（重放检测）
);

CREATE TABLE devices (
  id            BIGSERIAL PRIMARY KEY,
  user_id       BIGINT NOT NULL REFERENCES users(id),
  signing_pub   BYTEA NOT NULL,        -- Ed25519 公钥（32B，device_id.hpp DeviceIdentity 同形）
  x25519_pub    BYTEA NOT NULL,        -- 密钥协商公钥（组密钥包装用，A9/A10）
  fingerprint   TEXT NOT NULL,         -- sha256(signing_pub) hex 前 32 字符
  name          TEXT NOT NULL DEFAULT '',
  state         TEXT NOT NULL,         -- pending | bound | revoked
  requested_ip  TEXT NOT NULL DEFAULT '',
  created_at    TIMESTAMPTZ NOT NULL DEFAULT now(),
  confirmed_at  TIMESTAMPTZ,
  UNIQUE (user_id, fingerprint)
);

CREATE TABLE friendships (
  id           BIGSERIAL PRIMARY KEY,
  requester_id BIGINT NOT NULL REFERENCES users(id),
  addressee_id BIGINT NOT NULL REFERENCES users(id),
  status       TEXT NOT NULL,          -- pending | accepted | ignored
  version      BIGINT NOT NULL DEFAULT 0,   -- 每次状态变更 +1（F17「两边共享同一关系版本」）
  created_at   TIMESTAMPTZ NOT NULL DEFAULT now(),
  updated_at   TIMESTAMPTZ NOT NULL DEFAULT now(),
  UNIQUE (requester_id, addressee_id)
);

CREATE TABLE share_groups (
  id                 BIGSERIAL PRIMARY KEY,
  name               TEXT NOT NULL,
  owner_id           BIGINT NOT NULL REFERENCES users(id),
  permission_version BIGINT NOT NULL DEFAULT 1,  -- 成员/权限变更 +1（F18 权限版本）
  key_version        BIGINT NOT NULL DEFAULT 0,  -- 当前组密钥版本
  created_at         TIMESTAMPTZ NOT NULL DEFAULT now()
);

CREATE TABLE group_members (
  group_id         BIGINT NOT NULL REFERENCES share_groups(id),
  user_id          BIGINT NOT NULL REFERENCES users(id),
  role             TEXT NOT NULL,      -- owner | member（F18：前期只两角色）
  state            TEXT NOT NULL,      -- invited | active | revoked
  key_version_seen BIGINT NOT NULL DEFAULT 0,  -- 客户端已取到的密钥版本（「正在更新权限」判据）
  updated_at       TIMESTAMPTZ NOT NULL DEFAULT now(),
  PRIMARY KEY (group_id, user_id)
);

CREATE TABLE group_permissions (             -- F18：每种共享数据单独授权
  group_id BIGINT NOT NULL REFERENCES share_groups(id),
  kind     TEXT NOT NULL,        -- files | downloads | dictionary（对齐 F18 原型三项）
  allowed  BOOLEAN NOT NULL DEFAULT FALSE,
  PRIMARY KEY (group_id, kind)
);

CREATE TABLE group_keys (                    -- 密钥轮换版本化（F18）
  group_id    BIGINT NOT NULL REFERENCES share_groups(id),
  key_version BIGINT NOT NULL,
  created_by  BIGINT NOT NULL REFERENCES users(id),
  created_at  TIMESTAMPTZ NOT NULL DEFAULT now(),
  PRIMARY KEY (group_id, key_version)
);

CREATE TABLE group_key_rotation_leases (     -- 每个 pending epoch 只有一个 owner 设备 leader
  group_id    BIGINT NOT NULL,
  key_version BIGINT NOT NULL,
  device_id   BIGINT NOT NULL REFERENCES devices(id),
  created_at  TIMESTAMPTZ NOT NULL DEFAULT now(),
  PRIMARY KEY (group_id, key_version),
  FOREIGN KEY (group_id, key_version) REFERENCES group_keys(group_id, key_version)
);

CREATE TABLE group_key_wraps (               -- 服务端只存密文（A10）：明文组密钥不过服务端
  group_id    BIGINT NOT NULL,
  key_version BIGINT NOT NULL,
  device_id   BIGINT NOT NULL REFERENCES devices(id),
  wrapped_key BYTEA NOT NULL,      -- X25519+HKDF+AES-256-GCM 包装（relay §3 同族）
  PRIMARY KEY (group_id, key_version, device_id),
  FOREIGN KEY (group_id, key_version) REFERENCES group_keys(group_id, key_version)
);
```

关系完整性说明：`devices` 撤销（`state='revoked'`）不删行——历史 `group_key_wraps` 保留可审计「曾分发过哪版密钥给哪台设备」，读取面（`GET /groups/{id}/keys/current`）按 `state='bound'` 过滤。

## 3. API 契约（REST /api/v1/*）

**通用形态**：鉴权 `Authorization: Bearer <access JWT>`；错误统一信封
`{"error": {"code": "<标识>", "message": "<人读文本>"}}`，HTTP 状态码并列。
错误码全集：`invalid_request`(400)、`invalid_code`/`code_expired`/`code_attempts_exhausted`(400)、
`unauthorized`(401)、`token_expired`(401)、`forbidden`(403)、`registration_closed`(403)、
`device_not_confirmed`(403)、`not_found`(404，泛化——不区分「不存在」与「无权见」)、
`email_occupied`(409)、`friend_state`(409)、`group_forbidden`(403)、
`no_key_recipients`/`incomplete_key_wraps`(409)、
`rate_limited`(429，附 `Retry-After` 头)。

### 3.1 认证（M1）

| Method + Path | 请求 → 响应 | 错误码 |
|---|---|---|
| POST /api/v1/auth/code | `{email, purpose}` → `202 {"sent": true}`；**已知/未知邮箱响应逐字节相同**（§4 防枚举） | `rate_limited`、`registration_closed`（purpose=register 且注册面关） |
| POST /api/v1/auth/verify-code | `{email, code, purpose}` → `200 {"access_token": "...", "expires_in": 900, "refresh_token": "...", "user": {"falcon_id": "FLCN-…", "email": "…", "nickname": "…", "email_verified": true}}` | `invalid_code`、`code_expired`、`code_attempts_exhausted`、`rate_limited` |
| POST /api/v1/auth/logout | 无 body → `204`；撤销当前会话 | `unauthorized` |
| POST /api/v1/auth/email-change/request | `{new_email}` → `202 {"sent": true}`；先向**原邮箱**发 `change_email_old` 码，原邮箱验过后再向新邮箱发 `change_email_new` 码 | `rate_limited` |
| POST /api/v1/auth/email-change/confirm | `{old_code, new_code}` → `200 {"falcon_id": "FLCN-…", "email": "<新邮箱>"}`；**falcon_id 不变**（F16：换邮箱保留 ID、资料和设备） | `invalid_code`、`code_expired`、`email_occupied`（新邮箱已被占用 → 保持原绑定，F16 明文） |

`verify-code` 语义：`purpose=register` 时邮箱已存在且已验证 → **登录同一账号**（F16「重复登录不会新建账号」）；不存在 → 建号并分配 falcon_id。两种结果响应形状相同——邮箱存在性只有在验证码（邮箱控制权）验过之后才可观测，这就是防枚举的落点。`purpose=login` 对未注册邮箱：code 请求同样回 `202` 且真实发信（正文告知该邮箱未注册——收件人是控制该邮箱的人，API 层零信息差），`verify-code` 回与错码相同的 `invalid_code`。

### 3.2 会话（M1）

| Method + Path | 请求 → 响应 | 错误码 |
|---|---|---|
| POST /api/v1/auth/refresh | `{refresh_token}` → `200 {"access_token", "expires_in", "refresh_token"}`（refresh 旋转，既单次有效） | `unauthorized`（已旋转/已撤销/过期）；重放已旋转 token → 撤销旋转链上全会话（失窃检测） |
| GET /api/v1/sessions | → `200 {"sessions": [{"id", "device": {"id","name"} \| null, "created_at", "last_seen_at", "current": true}, ...]}` | `unauthorized` |
| DELETE /api/v1/sessions/{id} | → `204`；踢除任意会话含当前（踢当前 = 注销） | `unauthorized`、`not_found` |

### 3.3 设备（M2，F16 契约）

新设备绑定流：设备端（未登录，持有本机 Ed25519 身份，`device_id.hpp` 的 `derive_device_identity`）提交绑定请求 → 已登录会话确认 → 设备入列。

| Method + Path | 请求 → 响应 | 错误码 |
|---|---|---|
| POST /api/v1/devices/bind-requests | （设备端，无鉴权）`{falcon_id, signing_pub, x25519_pub, name, display_code}` → `202 {"request_id", "state": "pending"}`；按 IP 与 falcon_id 双维限频 | `not_found`（falcon_id 不存在——与限频同样泛化，不助枚举）、`rate_limited`、`conflict`（同指纹重复 pending → 幂等返回原请求） |
| GET /api/v1/devices | （鉴权）→ `200 {"devices": [{"id","name","fingerprint","x25519_pub","state","confirmed_at"}], "pending": [{"id","display_code","name","x25519_pub","requested_at"}]}`；公钥为 base64url | `unauthorized` |
| POST /api/v1/devices/{id}/confirm | （鉴权，**必须来自已登录会话**——F16「已登录用户在『我的设备』确认绑定」）→ `200 {"id","state":"bound"}` | `not_found`、`forbidden` |
| DELETE /api/v1/devices/{id} | （鉴权）→ `204`；`state='revoked'`，即时失去代表账号服务的权限（F16） | `unauthorized`、`not_found` |
| POST /api/v1/devices/challenge | （设备端）`{fingerprint}` → `200 {"nonce", "expires_at"}` | `not_found`、`rate_limited` |
| POST /api/v1/devices/attest | （设备端）`{fingerprint, nonce, sig}`（Ed25519 签 `sha256(nonce)`）→ `200 {"state":"bound","user_falcon_id"}` 或 `403` | `not_found`、`forbidden`（`state!='bound'`——**解绑即失权**的直接落点，ACC-SRV-006 的 daemon 门消费此判定）、`rate_limited` |
| POST /api/v1/devices/lookup | （服务间，`X-Falcon-Service-Token`）+ `{fingerprint}` → `200 {"state":"bound","user_falcon_id"}` | `403`（令牌缺失/错误；或 `state!='bound'`）、`404 not_found`、`rate_limited` |

**daemon 门（ACC-SRV-006）为何走 lookup 而非 attest**：daemon 验 `X-Falcon-Device` 的签名声明时，声明签名面向设备自己取的 challenge nonce，而 challenge 按指纹单条、attest 一次消费——daemon 若为判定 bound 再向账号服务取 challenge，会覆盖设备那枚 nonce，attest 必然 `nonce invalid`。attest 是「设备向账号服务自证」的协议，不提供「第三方只凭指纹查归属」的能力；因此服务间判定用 lookup（令牌门控、默认关闭：`device.lookup_token` 为空即 403）。daemon 先本地验签（公钥↔指纹↔签名互绑、同一 nonce 只认一次），再按指纹查 lookup：非 bound 结论按指纹负缓存 30s（解绑 → daemon 失权上限 30s）。lookup 的 `403` 是「令牌错 ∪ 有记录但未在服务」的并集，daemon 无法区分，按**无结论**处理（不缓存、不放行）：令牌/部署配置错不会把边缘节点误判为失权 30s，代价是未 bound 设备每次试门都会触达一次 lookup（按 IP 限频兜底）。

challenge/attest 就是 swarm 注册挑战（p2sp-network.md §8.2）的账号域同构：证明「持有该指纹对应私钥」，服务端从不接收私钥（A9）。

### 3.4 资料（M2，F16 权威数据面）

| Method + Path | 请求 → 响应 | 错误码 |
|---|---|---|
| GET /api/v1/profile | → `200 {"falcon_id","email","email_verified","nickname","avatar_url"}` | `unauthorized` |
| PUT /api/v1/profile | `{nickname}` → `200 {"nickname"}` | `unauthorized`、`invalid_request`（长度上限 64） |
| PUT /api/v1/profile/avatar | 原始图片字节（Content-Type 限 png/jpeg/webp，≤256KB）→ `200 {"avatar_url"}` | `unauthorized`、`invalid_request` |
| GET /api/v1/profile/avatar | → `200 <字节>`（`ETag = sha256(avatar)`，支持 304） | `unauthorized`、`not_found` |

客户端缓存语义（F16 表格）：昵称/头像客户端可缓存供离线展示，账号服务为权威来源——服务端不做推送，客户端登录/前台时拉取比对即可，本设计不引入同步协议。

### 3.5 好友（M3，F17）

| Method + Path | 请求 → 响应 | 错误码 |
|---|---|---|
| POST /api/v1/friends/requests | `{target_falcon_id}` → `201 {"request_id","state":"pending"}`；重复申请幂等返回原 pending | `not_found`、`friend_state`（已是好友/自己）、`rate_limited` |
| GET /api/v1/friends/requests | → `200 {"incoming": [{"id","from":{"falcon_id","nickname"},"created_at"}], "outgoing": [...]}` | `unauthorized` |
| POST /api/v1/friends/requests/{id}/accept | → `200 {"friend": {"falcon_id","nickname"}}`；双方 `friend_list_version` +1 | `not_found`、`friend_state`（非 pending） |
| POST /api/v1/friends/requests/{id}/ignore | → `204` | 同上 |
| DELETE /api/v1/friends/requests/{id} | （请求方撤回）→ `204` | 同上 |
| GET /api/v1/friends | → `200 {"version": <friend_list_version>, "friends": [{"falcon_id","nickname","online"}]}`；`online=true` 表示好友至少有一个未撤销、未过期会话在最近 5 分钟有过鉴权 API 活动；鉴权守卫按会话每分钟最多写入一次 `last_seen_at`。客户端按 version 轮询关系，presence 每次列表请求实时计算，不改变关系版本 | `unauthorized` |
| DELETE /api/v1/friends/{falcon_id} | → `204`；双向解除，version +1 | `not_found` |

好友直传的路由/投递不在本设计（F17 明文「资料存放和离线投递方式待单独设计」）；本服务只维护关系面。

### 3.6 分享组（M3，F18）

| Method + Path | 请求 → 响应 | 错误码 |
|---|---|---|
| POST /api/v1/groups | `{name}` → `201 {"id","name","role":"owner","permission_version":1,"key_version":0}`；创建者即 owner | `unauthorized` |
| GET /api/v1/groups | → `200 {"groups": [{"id","name","role","state","permission_version","key_version","key_version_seen","members"?,"permissions"?}]}`；本人 state 为 `invited` 或 `active`，owner/active 成员可见 `members:[{falcon_id,nickname,role,state,devices:[{id,name,fingerprint}]}]` 和 `permissions:{files,downloads,dictionary}`（未设置项为 `false`）；被邀者未接受前不返回成员/权限清单。`key_version_seen < key_version` 即客户端「正在更新权限」判据 | `unauthorized` |
| POST /api/v1/groups/{id}/members | （owner）`{falcon_id}` → `201 {"member": {"falcon_id","state":"invited"}}`；被邀者须为好友（F18 家庭场景先验，防止凭 ID 拉人） | `group_forbidden`（非 owner）、`not_found`、`friend_state` |
| POST /api/v1/groups/invitations/{id}/accept | （被邀者）→ `200 {"state":"active"}`；成员变更 → `permission_version` +1 | `not_found`、`friend_state` |
| DELETE /api/v1/groups/{id}/members/{falcon_id} | （owner）→ `204`；`state='revoked'` + `permission_version` +1；owner 不可移除自己 | `group_forbidden` |
| PUT /api/v1/groups/{id}/permissions | （owner）`{"files": true, "downloads": false, "dictionary": true}` → `200 {"permission_version"}`（每成员变更同样 +1） | `group_forbidden` |
| POST /api/v1/groups/{id}/keys | （owner）`{"device_id": <本机 bound 设备 ID>}`，**轮换第一步** → `201 {"key_version": N+1, "recipients": [{"device_id","x25519_pub"}...]}`——recipients 只含 **active 成员的 bound 设备**；每个 pending 版本有唯一 owner 设备 leader，同一设备可幂等恢复，另一台仍 bound 的 owner 设备得到 `409 key_rotation_in_progress`；原 leader 被撤销后，另一台 bound owner 设备可接管该版本 | `group_forbidden`、`no_key_recipients`、`key_rotation_in_progress`、`invalid_request` |
| POST /api/v1/groups/{id}/keys/{version}/wraps | （owner）`{"rotation_device_id": <leader ID>, "wraps": [{"device_id","wrapped_key"}]}` → `200 {"distributed": <n>, "effective": true|false}`；仅当前 bound leader 可上传；请求必须完整覆盖当前 recipient 且 device_id 不重复；每次写入与生效操作均再次校验 leader，防止已撤销 leader 的迟到请求覆盖接管者。`effective:false` 表示两阶段之间设备清单改变，客户端应重取 recipients 并复用同一组密钥重试 | `group_forbidden`、`invalid_request`、`incomplete_key_wraps`、`key_rotation_leader_changed` |
| GET /api/v1/groups/{id}/keys/current?device_id={id} | （成员）→ `200 {"device_id","key_version","wrapped_key"}`；显式 `device_id` 必须是本用户仍 bound 的设备，只回该设备密文。兼容旧客户端时省略参数回最小 id 的 bound 设备；revoked/外部设备/未覆盖返回 `403 group_forbidden` | `group_forbidden` |
| DELETE /api/v1/groups/{id} | （owner）→ `204` | `group_forbidden` |

密钥流转与服务器角色：明文组密钥只在成员设备内存中存在；服务器只搬运密文（A10）。成员变更 → 权限版本 +1 → owner 发起新 key_version → 新密文只包装给仍有权限的设备（F18「将密钥材料安全分发给仍有权限的设备」）——**旧成员被移除后拿不到新版本**，这就是撤销的密码学落地，不依赖服务器"追回"。

## 4. 安全边界

| 边界 | 定案 | 拍板依据 |
|---|---|---|
| 邮箱+IP 双维限频 | code 请求：每邮箱 1 次/60s、5 次/24h；每 IP 10 次/h。verify：每 IP 30 次/h。bind-requests：每 IP 5 次/h、每 falcon_id 5 次/h。超限 `429 + Retry-After`。计数器为接缝（`RateLimiter` 接口 + 注入时钟），测试可注入（仓内 `libs/core/include/falcon/detail/injection.hpp` 同惯例） | F16 明文「请求和校验按邮箱及来源限频」；注入式验收是 todo ACC-SRV-001 验收行明文要求 |
| 验证码强度 | 6 位数字，TTL 10 分钟，单次消费（`used_at`），绑定（email, purpose）二元组——A 用途的码不能验 B 用途；失败 5 次作废 | F16「验证码限时、单次使用，并与目标邮箱和用途绑定」逐条对应 |
| 防枚举 | code 请求对已知/未知邮箱响应逐字节相同（含时延整形：未知邮箱路径插入等长伪工作）；`not_found` 泛化不区分不存在/无权；邮箱存在性只在验证码验过（=邮箱控制权已证明）后才可观测（§3.1） | 6 位码 + 无限尝试 = 邮箱枚举 + 码爆破双漏洞；响应差分是经典枚举通道，必须从形状与时延两侧封死 |
| 设备私钥不出设备 | 服务端只存公钥 + 指纹（`devices` 表无任何私钥列）；设备认证走 challenge/attest（§3.3） | F16「设备各自保管私钥」；ddc §3「认证要求证明持有端点密钥」 |
| JWT 短效 + 刷新 | access 15 min；refresh 旋转 + 重放检测（§3.2） | 泄露窗口最小化；refresh 表支持审计旋转链 |
| 注销即失效 | A11：每请求查 `revoked_at`；踢会话/注销即时生效，不等 access 自然过期 | 验收行「注销会话后需要重新登录」的严格读法 |
| 公网注册默认关 | `registration_open=false`（默认），`POST /auth/code purpose=register` 回 `403 registration_closed`；已注册用户登录不受影响 | A7；自托管者显式开门是部署动作 |
| 凭据保管 | refresh_token 只回一次、服务端存 sha256；客户端侧保管是客户端义务（F16「会话凭据保存在本机安全存储」） | 服务端不存明文凭据；客户端安全存储由桌面/移动各自设计承担 |
| 无密码体系 | 不设口令，登录只走邮箱验证码 | F16「登录方式：使用邮箱和邮件验证码」定案；无口令即无口令泄露面 |

## 5. 部署形态

**配置** `accountd.json`（CLI > 文件 > 默认值）：

```jsonc
{
  "listen": "127.0.0.1:8340",            // 默认只听回环——TLS 交给反代
  "db": { "url": "postgresql://falcon:***@127.0.0.1:5432/falcon_account" },
  //                ↑ scheme 识别方言：postgresql:// → PG；其余按 sqlite3 文件路径
  "jwt": { "algorithm": "rs256",
           "private_key_file": "/etc/falcon/accountd/jwt_private.pem",   // 0600
           "public_key_file":  "/etc/falcon/accountd/jwt_public.pem" },
  "smtp": { "url": "smtps://mailer:***@smtp.example.com:465/",
            "from": "no-reply@example.com" },
  "registration_open": false,
  "verification": { "code_ttl_s": 600, "max_attempts": 5 },
  "rate_limit": { "code_per_email_per_hour": 5, "code_per_ip_per_hour": 10 }
}
```

**TLS**：Drogon 自带 TLS 可用但不推荐直出——证书轮续期交给反代（Caddy 自动 HTTPS 成本最低）：

```text
# Caddyfile（反代唯一必配项）
acc.example.com {
    reverse_proxy 127.0.0.1:8340
}
```

**compose 示例**（自托管最小面）：

```yaml
services:
  db:
    image: postgres:16
    environment:
      POSTGRES_DB: falcon_account
      POSTGRES_USER: falcon
      POSTGRES_PASSWORD_FILE: /run/secrets/pg_password
    volumes: [pgdata:/var/lib/postgresql/data]
  accountd:
    image: ghcr.io/cuihairu/falcon-accountd:latest
    volumes:
      - ./accountd.json:/etc/falcon/accountd.json:ro
      - ./jwt_private.pem:/etc/falcon/accountd/jwt_private.pem:ro
    ports:
      - "127.0.0.1:8340:8340"     # 只暴露给本机反代
    depends_on: [db]
volumes: { pgdata: {} }
```

迁移：启动时由 ORM 自动建表/补列（首启即就绪，无独立迁移步骤）。备份口径：PG 常规 dump 即可，`group_key_wraps` 是密文、泄露不等于组密钥泄露（A10）。

## 6. 分期与验收

测试总约定：gtest；服务进程内嵌启动（`app().addListener("127.0.0.1", 0)` + `app().getListeners()` 读回实际端口，Drogon ≥1.8.2；不可用时回退固定测试端口段绑定重试），或真实 binary 子进程听回环随机端口（`apps/swarmd/tests/swarm_rdv_loopback_test.cpp` 先例）；DB 一律 sqlite3 临时文件（每测例独立，CI 零 PG 依赖）；SMTP/时钟/限频全部接缝注入。自包含、无外网依赖，对齐仓内三平台测试惯例。

| 期 | 内容 | 对应 todo | 验收口径 |
|---|---|---|---|
| M0 | vcpkg.json 增 `drogon` 端口；CI Ubuntu 腿增 vcpkg 安装步（apt 无 drogon 包，形态对齐既有「Install libdatachannel (Linux)」步 `.github/workflows/cmake-multi-platform.yml:110`）；`apps/accountd/` 骨架 + `GET /v1/health` | — | CMake Build 矩阵三平台全绿且 accountd 目标**真编**（守卫链不豁免 CI）；既有 ctest 零回归 |
| M1 | 认证核心：code/verify-code、JWT 签发/刷新/旋转、sessions 列表/踢除、限频、防枚举整形 | ACC-SRV-001 | loopback：注册→登录→第二端登录→会话列表→踢除→被踢端 refresh 401 全链；限频注入（超限 429 + Retry-After）；防枚举探针（已知/未知邮箱 code 请求响应逐字节相同）；logout 即失效 |
| M2 | 设备绑定/确认/解绑 + challenge/attest + 资料面（含换邮箱保留 ID） | ACC-SRV-002、ACC-SRV-006 前置 | loopback：pending→已登录会话 confirm→bound→attest 通过；解绑后 attest 403（失权即验）；换邮箱后 falcon_id/资料/设备不变；avatar 上限与 ETag |
| M3 | 好友全流 + 分享组成员/权限/密钥轮换 | ACC-SRV-003 | loopback：F17 请求/接受/忽略/撤回/删除全状态机；F18 邀请→active→权限版本递增→密钥轮换只覆盖 active 成员 bound 设备→撤销设备取 current key 403；两组数据不可串用 |

M1 之后的每一期保持既有口径：新测试进 `apps/accountd/tests/`，ASan 全套零告警（对齐 swarm 套件惯例，p2sp-network.md §12）。

## 7. 明确不做

| 项 | 依据 |
|---|---|
| OAuth / 第三方登录 | F16 只定义邮箱验证码登录；第三方身份引入账号合并/注销责任面，与自托管定位冲突 |
| 手机号 | F16 契约只有邮箱；手机号引入运营商依赖与合规面 |
| 找回密码问题 | 无密码体系（§4），恢复只走邮箱验证码；F16 明文「原邮箱失效的恢复方式在正式开放更换前单独确定」——那是独立后续设计，不在本设计发明 |
| 多租户 | 自托管单用户群形态（A6）；租户隔离/计费/配额是平台形态，本服务不是平台 |
| 账号边界 | 用户、好友与设备绑定均不预留钱包字段。未来[激励与结算](incentives-future.zh.md)独立管理收款地址和资金签名权限 |
| 好友直传投递 / 组内容同步面 | F17/F18 明文「待单独设计」；本服务只管关系与密钥分发目录 |
| 社交面 WS 推送 | M3 用 version 轮询；推送通道等真实多端同步延迟成为问题时再立项 |

## 8. todo 行映射

| 行 | 由本文哪节承接 |
|---|---|
| ACC-SRV-000 | 全文（本设计即验收物：「含数据模型、API 契约、部署要求与分期切分」→ §2/§3/§5/§6） |
| ACC-SRV-001 | §6 M1 |
| ACC-SRV-002 / 006 | §6 M2（006 消费 §3.3 attest 判定） |
| ACC-SRV-003 | §6 M3 |
| ACC-SRV-004 / 005 | 桌面接线行，消费 §3 API 面，不在本文范围 |
