# falcon NAS 适配进度台账（DEMO-NAS / NAS-PORT）

2026-12-02：Docker 镜像线完成并真机验证。

## 已完成（本机 Docker 实测）
- `apps/daemon/docker/Dockerfile`：多段构建（builder bookworm-slim 装 cmake/ninja + ssl/sqlite/curl/json/expat；runtime 精简库 + 非 root falcon 用户 + /config /downloads 卷），EXPOSE 6800。
- `apps/daemon/docker/docker-compose.yml`：NAS 通用 Compose（强制 RPC secret、卷挂载、healthcheck）。
- `apps/daemon/docker/README.md`：六家 NAS（飞牛 fnOS/群晖 DSM/威联通 QTS/Unraid/TrueNAS SCALE/OMV）接入表 + 路线图。
- **镜像构建通过**（两轮修：builder 补 `libexpat1-dev`、runtime 补 `libexpat1`、产物路径 `/build/bin/falcon-daemon`）。
- **容器 RPC 实测通过**：`aria2.getVersion` → `0.1.0`；`aria2.addUri` → gid；任务 `status=complete`，HTTP 源真实拉取成功；容器内 `/config/tasks.db` 落库正常；日志干净。

## 发现的缺口（下一步修）
1. **`addUri` 的 `options.dir` 未生效**：指定 `dir=/downloads` 时文件仍落在进程 WORKDIR（容器内 `/config`）。aria2 兼容层要把 per-task `dir` 接进引擎落盘路径。这是 NAS 场景关键参数（下载卷分离）。
2. `--rpc-secret` 参数在 main.cpp 未接线确认（compose 已强制传参；需核 daemon 是否消费）。
3. 多架构：buildx amd64+arm64 nightly 发布未做。

## 状态
- 三件套已随 NAS-001 入库（2026-12-03）：Compose 构建上下文修正 `context: ../../` →
  `../../../`（少一级会把上下文解析到 `apps/`，Dockerfile 路径不存在）；
  `docker compose -f apps/daemon/docker/docker-compose.yml config` 解析到仓库根，
  compose build 实测通过。`dir` 缺口仍在（见上「发现的缺口」#1）。
- falcon CI：sqlite 双实例锁探针 + 多配置插件平铺修复已推送 `2dcd52e`（见 falcon todo CI 条目）。
