# 开发者工具下载加速调研与实施方案

**2026-12-27 · 可行性调研与设计草案 · Falcon 基线 `ca0e8d74`**

**建议先解决两个问题。** 开发者第一次装依赖时，选到可用、同步及时的镜像。团队和 CI 反复装相同依赖时，让同一份已验证的文件只回源一次。首批覆盖 pip、npm、APT 和 vcpkg。容器镜像先接入已有仓库代理。跨镜像分块和私有 P2SP 需要额外的完整性、权限和收益验证。

下文依据工具官方文档、项目维护者资料和 Falcon 源码整理。支持分级表示接入可行性和建议投入顺序，尚未交付相应适配器，未实测任何镜像速度。市场产品按代表性选取，未做价格、份额或商业版本排名。

## 1. 判断哪些场景值得做

| 使用场景 | 主要等待环节 | 建议优先做 | 如何判断有效 |
|---|---|---|---|
| 个人开发机首次安装大 wheel、工具链或 SDK | 远端延迟、吞吐、连接中断 | 等价镜像优选、续传 | 对比同一版本冷下载耗时及失败率 |
| npm 项目有大量小依赖 | 元数据往返、重复获取小文件 | 本机原生缓存优先，按需增加团队只读代理和并发请求合并 | 比较冷客户端与热代理组合下的请求数和安装总耗时 |
| 多个临时 CI 执行器同时装依赖 | 相同文件被多次拉取 | 内网缓存或现有仓库代理，按可信摘要去重 | 测量上游流量和并发任务完成时间 |
| 多台 Linux 机器更新软件 | 索引同步、重复下载 deb/rpm | 选择同步正常的同发行版镜像，保留安全更新源 | 验证索引时效、签名结果和实际包版本 |
| 容器集群拉相同基础镜像 | 大镜像层集中回源 | 先用 OCI 仓库代理，再评估集群分发 | 测量首次与重复拉取、上游出口流量 |
| 构建主要耗时在编译、解压或安装脚本 | 本地 CPU、磁盘、脚本 | 先定位瓶颈，交给构建缓存或包管理器处理 | 分开记录下载耗时与端到端耗时 |

[pip](https://pip.pypa.io/en/stable/topics/caching/) 和 [npm](https://docs.npmjs.com/cli/v11/commands/npm-cache/) 已经有本机缓存。评测必须包含原生热缓存，否则容易高估收益。Falcon 的主要机会在首次跨区域取包、全新环境重建和跨机器复用。

## 2. 生态支持矩阵

**首批**准备原型与对照测试。**后续**有公开接入点，待首批证明收益。**协作**建议复用已有仓库或专用代理。**暂缓**限于专项研究。表中链接对应各自的原生配置或协议。

### 语言与系统包管理

| 生态 / 工具 | 分级 | Falcon 可以做什么 | 必须保留的边界 |
|---|---|---|---|
| [pip](https://pip.pypa.io/en/stable/cli/pip_install/) / [PyPI Simple](https://packaging.python.org/en/latest/specifications/simple-repository-api/) | 首批 | 对一个受信索引选择等价镜像，优先缓存锁定的 wheel | 索引链接可指向其他主机。保留平台标签、撤回标识、文件摘要和 Python 版本要求 |
| [uv](https://docs.astral.sh/uv/concepts/indexes/) / [Poetry](https://python-poetry.org/docs/repositories/) | 后续 | 复用 Python 制品缓存，分别生成索引建议 | 保留 uv 的 first-index 语义及 Poetry 指定源和优先级 |
| [npm](https://docs.npmjs.com/cli/v11/using-npm/registry/) | 首批 | 公开 registry 健康检查，固定 tarball 的只读缓存和并发合并 | scope、锁文件固定 URL、私有令牌及发布入口不变 |
| [pnpm](https://pnpm.io/settings) / [Yarn](https://yarnpkg.com/configuration/yarnrc) / [Bun](https://bun.sh/docs/pm/scopes-registries) | 后续 | 复用公共 npm 元数据和 tarball 适配层 | 分别测试 registry、scope、锁文件和本地缓存，不能用 npm 测试代替 |
| [APT](https://manpages.debian.org/stable/apt/sources.list.5.en.html) | 首批 | 按发行版、发行代号、组件与架构筛选镜像，内网复用 deb | 安全更新、签名密钥范围、索引有效期及 By-Hash 由 APT 管理 |
| [DNF](https://dnf.readthedocs.io/en/latest/conf_ref.html) / RPM | 后续 | 读取 metalink 或 mirrorlist，复用固定 RPM 文件 | 保留发行版本、架构、元数据和包签名策略 |
| [Homebrew](https://docs.brew.sh/Manpage) | 后续 | 从公开的 bottle 镜像入口验证预编译包下载 | 区分 bottle、清单和其他源码资产，保留原生回退规则 |
| [Conda](https://docs.conda.io/projects/conda/en/latest/user-guide/configuration/mirroring.html) | 后续 | 按 channel 和平台子目录镜像，缓存大包 | 保留 channel 顺序、repodata 更新及各源使用条款 |
| [Cargo](https://doc.rust-lang.org/cargo/reference/source-replacement.html) | 后续 | 等价源替换，缓存固定版本的 crate | 新源不能增加原源没有的包。按[索引中的 dl](https://doc.rust-lang.org/cargo/reference/registry-index.html) 解析下载地址 |
| [Go Modules](https://go.dev/ref/mod) | 后续 | 兼容 GOPROXY 版本化文件读取 | 保留校验数据库、私有路径排除和逗号与竖线的不同回退规则 |
| [Composer](https://getcomposer.org/doc/articles/repository-priorities.md) / [Bundler](https://manpages.debian.org/trixie/ruby-bundler/bundle-config.1.en.html) | 后续 | 分别评估 dist 压缩包缓存和 gem 镜像 | 保留 Composer 权威仓库规则及 Bundler 的源特定回退 |
| [Dart pub / Flutter](https://docs.flutter.dev/community/china) | 后续 | 将包源与 Flutter SDK 二进制源分别测速 | 分别处理 PUB_HOSTED_URL 和 FLUTTER_STORAGE_BASE_URL |
| [WinGet](https://learn.microsoft.com/en-us/windows/package-manager/winget/source) / [Nix](https://nix.dev/manual/nix/stable/command-ref/conf-file.html) | 暂缓 | 先评估固定安装包与可信二进制缓存 | WinGet 源目录和安装器位置不同，Nix 使用独立的 substituter 信任配置 |

### 构建、制品仓库与大文件

| 生态 / 工具 | 分级 | 接入点与限制 |
|---|---|---|
| [vcpkg](https://learn.microsoft.com/en-us/vcpkg/users/assetcaching) | 首批 | 对接源资产缓存的 SHA-512 键，先只读。编译后的二进制包缓存单独评估 |
| [CMake ExternalProject](https://cmake.org/cmake/help/latest/module/ExternalProject.html) / [Bazel](https://bazel.build/rules/lib/repo/http) | 后续 | 适配声明了 URL_HASH、sha256 或 integrity 的固定归档，复用工具自身的候选 URL 与缓存，不改构建图 |
| [Maven](https://maven.apache.org/guides/mini/guide-mirror-settings.html) / [Gradle](https://docs.gradle.org/current/userguide/dependency_caching.html) | 协作 | 让 Maven mirrorOf 或 Gradle 指向既有代理。保留仓库绑定，动态版本、SNAPSHOT、插件和依赖分别处理 |
| [NuGet](https://learn.microsoft.com/en-us/nuget/api/service-index) / .NET | 协作 | 使用 v3 服务索引及其资源端点，遵守 [Package Source Mapping](https://learn.microsoft.com/en-us/nuget/consume-packages/package-source-mapping)，不合并私有与公共源 |
| [Conan 2](https://docs.conan.io/2/reference/commands/remote.html) | 协作 | 复用配置的 remote，保留权限、配方与二进制选择，避免用文件名判断可互换性 |
| [Docker Engine](https://docs.docker.com/docker-hub/image-library/mirror/) / [containerd](https://github.com/containerd/containerd/blob/main/docs/hosts.md) | 协作 | Docker Hub mirror 有明确范围。containerd 区分拉取和解析权限。由受信仓库解析标签，再按 [OCI 摘要](https://github.com/opencontainers/distribution-spec/blob/main/spec.md) 复用内容层 |
| [Git LFS](https://github.com/git-lfs/git-lfs/blob/main/docs/api/batch.md) / [Hugging Face Hub](https://huggingface.co/docs/huggingface_hub/en/guides/manage-cache) | 暂缓 | 只研究获得授权的固定大对象。保留 LFS 批量接口授权和 Hub 原生分块缓存，短期签名 URL 不入共享目录 |

## 3. 市面上有哪些方案可以配合

| 工具 | 已覆盖的场景 | 对 Falcon 的建议 |
|---|---|---|
| [Nexus Repository](https://help.sonatype.com/en/repository-manager-feature-matrix.html)、[JFrog Artifactory](https://docs.jfrog.com/artifactory/docs/remote-repositories) | 多生态仓库代理、远程制品按需缓存，具体格式随版本和部署而异 | 企业已有仓库时将其作为受信上游，先做命中率与链路诊断，不另建依赖解析器 |
| [devpi](https://pypi.org/project/devpi-server/)、[Verdaccio](https://verdaccio.org/docs/uplinks/) | Python 镜像与 npm 上游代理 | 分别作为 pip 和 npm 热缓存对照，验证额外一层代理是否有收益 |
| [Apt-Cacher NG](https://packages.debian.org/stable/apt-cacher-ng) | 多台机器共用 APT 缓存 | 优先提供现有缓存接入或健康检查，HTTPS 隧道只转发时不能复用正文 |
| [Harbor Proxy Cache](https://goharbor.io/docs/main/administration/configure-proxy-cache/) | 通过代理项目复用上游容器镜像 | 由 Harbor 保留仓库权限与清单管理。先验证代理项目前缀和部署配置 |
| [Dragonfly](https://d7y.io/docs/) | 集群内按任务调度节点协同拉取文件和镜像 | 作为多节点分发基准。单机或小团队先测中心缓存，出口仍重复拥塞时再测试 P2SP |

首批镜像候选示例可从 [TUNA PyPI](https://mirrors.tuna.tsinghua.edu.cn/help/pypi/)、[TUNA Debian](https://mirrors.tuna.tsinghua.edu.cn/help/debian/) 和 [npmmirror](https://registry.npmmirror.com/) 的公开说明或服务信息建立。示例只用于演示候选登记，每个候选需用户批准、满足仓库使用条款并通过同步检查。不内置永久“最快源”。

## 4. 实施边界

```text
包管理器负责版本解析、凭据、签名、安装和自己的缓存
  ├─ L1 读取镜像建议，仅在本次命令或独立测试配置中选择已批准的源
  └─ L2 可选只读适配器 → 来源与权限检查 → 命中已验证缓存
                                           └─ 未命中 → 合并相同请求
                                                      → 单源或 L3 等价镜像
                                                      → 暂存、验整包、发布
                                                      → L4 可选私有节点复用
```

**入口。** 建议先做独立的源诊断工具，Desktop 插件和 CLI 共用结果。用户选择生态、允许的来源与测试样本，工具输出候选源、跳过原因、采样结果及临时配置。以后按需在 Daemon 或 NAS 上增加只读缓存。无需为诊断工具运行私有网络、登录或开启入站端口。

**镜像筛选。** 先检查来源白名单、仓库范围、版本、目标平台、元数据时效和校验依据。再按实际文件首字节时间、可用吞吐、失败率和近期观测排序。只探测批准的公开样本，设置超时、并发上限和冷却期，尊重限流。索引同步落后、摘要冲突或跳转到未批准的域名时剔除该候选。不能只根据 ping 或首页响应选源。

**适配器契约。** 建议为每个生态拆分只读的环境识别、候选枚举、等价性检查、临时配置生成和还原。Falcon 不自动修改全局配置，不将额外仓库并入依赖搜索，不替用户添加信任根。已有企业代理、私有 scope 或锁文件指定地址优先。只接受已配置仓库的读取请求，不代理发布、登录、审计上报或任意地址。

**缓存。** 元数据按原仓库、路径和表示形式分开存放，遵守 [HTTP 缓存规则](https://www.rfc-editor.org/rfc/rfc9111.html) 及仓库时效约束，尊重 no-store、private、Vary 和重验证。制品键至少包含隔离域、仓库、摘要算法、摘要和表示形式。先校验访问权限再查缓存。临时文件与完成记录分开，校验通过才原子发布。进程重启后清理未提交对象。首版不共享鉴权请求、私有包、短期签名地址或无可信强摘要的响应。

**摘要来源。** 普通代理无法自动读取项目本地锁文件，也看不到 URL 的 fragment。可信摘要只能从宿主显式传入的锁定清单、经验证的仓库索引或原生资产接口取得。没有对应证据时，限于原源读取和客户端原有校验，不从其他镜像拼接。保留原有 HTTPS、签名、有效期和锁文件检查，禁止将凭据转发给候选镜像。

**与现有代码的关系。** [下载选项](../../libs/core/include/falcon/download_options.hpp#L73) 与[多源入口](../../libs/protocols/include/falcon/pull/segmented_puller.hpp#L11) 以整文件 SHA-256 为主。[文件摘要工具](../../libs/protocols/include/falcon/protocols/file_hash.hpp#L28) 虽有 SHA-512 枚举，仍需为 npm SRI 和 vcpkg 补算法、编码和来源映射测试。不能将 SHA-512 字符串塞进 expected_sha256。首期不改引擎，后续通过适配器接入。

**多源和共享。** 只有已知长度、可稳定按范围读取、字节表示一致且具有可信强摘要的大制品才考虑多源。整包摘要不足以证明每块正确，多源临时文件完整核验前不交付安装。若为满足该条件必须先下载整包，应计入首次等待时间。只有授权可再分发的已验文件才可进入[私有 Swarm](sdk-platform.zh.md)，下载、公告和上传分别控制。

## 5. 首批四个原型怎么验证

使用独立测试目录、临时配置与公开样本。先在无凭据的干净环境验证，记录工具版本和目标平台。以下是测试计划，不会修改开发机或 CI 的现行配置。

| 原型 | 首次验证 | 重点失败场景 | 回退方式 |
|---|---|---|---|
| pip | 选择包含完整依赖哈希的锁定样本，在隔离环境用 `pip download --require-hashes --only-binary=:all:` 分别指定一个受信索引和一个候选镜像。核对 wheel 名称、版本、平台和摘要 | 镜像缺指定版本、文件指向其他域、哈希不符。禁止把 `--extra-index-url` 当顺序备用源，pip 会综合所有候选选择版本 | 取消单次索引覆盖，按原配置重试相同锁定集合，保持[哈希检查](https://pip.pypa.io/en/stable/topics/secure-installs/) |
| npm | 用公开依赖的临时工程和固定 [package-lock.json](https://docs.npmjs.com/cli/v11/configuring-npm/package-lock-json/)，比较单次 registry 覆盖下的 `npm ci --ignore-scripts --no-audit`。记录实际 tarball 主机、版本树与 integrity | 自定义 registry 固定在锁文件中、私有 scope、跨域重定向、只有旧摘要。无法证明等价则跳过，遵守 [npmrc 凭据范围](https://docs.npmjs.com/cli/v11/configuring-npm/npmrc/) | 移除本次覆盖，丢弃临时工程。原始锁文件不得变化 |
| APT | 在一次性 Debian 环境中使用独立 sources、索引与归档目录。固定发行版、架构和包版本，分别运行更新与仅下载。记录 InRelease 版本、Packages 摘要及 deb 校验结果 | 索引落后、签名错误、过期、By-Hash 不一致、包已下架。失败由 APT 明确报告，不能关闭 [apt-secure](https://manpages.debian.org/stable/apt/apt-secure.8.en.html) | 保留原始源与密钥配置，销毁测试环境。HTTP 代理只在[指定源范围](https://manpages.debian.org/stable/apt/apt-transport-http.1.en.html)启用 |
| vcpkg | 用 [Falcon 的清单](../../vcpkg.json) 和固定的 vcpkg 版本选择一份已知 SHA-512 的源码归档。在测试进程配置只读资产源，分别测命中、未命中和重复构建 | 缓存缺失、摘要不符、同名新版本。原工具必须拒绝错误字节。区分源资产复用与编译缓存命中 | 恢复原进程环境，在空下载目录复测原始来源。不得把临时缓存发布成公共镜像 |

优先复用[本项目的构建流程](../../.github/workflows/cmake-multi-platform.yml)作为 APT 和 vcpkg 的样本。npm 另选包含大量小包的固定依赖树，避免用单个很小的工程推断收益。

## 6. 评测和推进条件

每次仅改变一个因素。使用同一平台、工具版本、网络和依赖集合交错运行。记录每轮失败，保留原始数据。建议每种条件先做 5 轮探索，样本少时仅报告各次结果和中位数，扩大样本后再评估尾延迟。真实镜像试验控制频率，故障模拟使用本地固定源。

| 组别 | 客户端 | 上游路径 | 回答的问题 |
|---|---|---|---|
| A | 冷缓存 | 用户原有源 | 第一次真实安装耗时多少 |
| B | 冷缓存 | 单个获准的优选镜像 | 换源本身是否有效 |
| C | 原生热缓存 | 用户原有源 | 现有工具已经省下多少 |
| D | 全新客户端 | 团队缓存冷启动，随后热命中 | 新机器是否受益，首个用户多等多久 |
| E | 多台全新客户端并发 | 原源、现有代理、Falcon 分别测试 | 同一制品是否只回源一次，是否出现排队 |

分别记录依赖解析、制品下载、安装总耗时、失败率、上游字节、命中字节、缓存占用与实际下载主机。出口节省率按相同工作负载下的上游字节差除以基线字节计算，基线为零时不计算。日志仅保留经过脱敏的来源标识和统计，不保存私有路径、令牌或请求正文。

| 阶段 | 交付件 | 进入下一阶段的依据 |
|---|---|---|
| L1 镜像诊断 | pip、npm、APT 的健康报告和单次配置建议，vcpkg 资产基线 | 版本、来源边界和校验结果全部一致。仅在有可重复收益的场景推荐换源 |
| L2 只读缓存 | 先做 vcpkg 固定资产的独立样例，再验证 Python 大包与 npm 并发合并。APT 优先复用现有代理 | 冷客户端重复安装显著减少回源量。对照原生缓存和成熟代理，若无增益就只提供配置与诊断 |
| L3 大文件多源 | 选择一个来源可验证的大文件对比单源、换源与并发分块 | 计算总耗时须含探测、校验及失败重试。若受限于本地带宽或校验开销则保留单源 |
| L4 私有 P2SP | 在自有或明确允许再分发的样本上比较中心缓存与节点协作 | 仅当中心出口已成为瓶颈且分发确有收益时考虑上线。跨租户、撤销、拒绝上传和错误文件场景全部通过 |

**立即停止推荐的条件**包括改变依赖解析结果、将私有包信息发往其他源、需要降低客户端信任要求、错误字节进入共享缓存，或无法恢复用户原有配置。任何阶段均不因源站不可用而自动扩大访问范围。

## 7. 与其他设计的关系

- [分布式能力第三章](distributed-capabilities.zh.md) 保留产品探索入口，本文细化工具选择、适配边界和评测方法。
- [SDK 平台化](sdk-platform.zh.md) 提供按需装配、实例隔离和可选私有网络。源诊断不要求安装媒体或节点模块。
- [媒体与分块缓存](media-streaming.zh.md) 可共享底层读取、预算与缓存能力。包管理器通常只有整包摘要，媒体的提前交付策略不能直接移植。
