# 变更记录归档（CLAUDE.md changelog archive）

各 `CLAUDE.md` 顶部「变更记录 (Changelog)」的历史条目归档在这里，按**月**分文件。

## 为什么搬出来

`CLAUDE.md` 每个会话全文常驻 agent 上下文，而 Claude Code 对单个指令文件的警戒线是 **40,000 字符**
（200k 窗口下的下限）：根目录文件超限只是每个会话白耗上下文；**子目录**文件超限则只加载前 40k——
变更记录排在文件最前面，后面的模块职责、对外接口等正文会被整段截掉。

2026-11-30 迁出前的体积：根目录 `CLAUDE.md` 241k 字符（变更记录占 224k）、`apps/daemon` 48k、
`apps/desktop` 42k。

## 目录规则

归档路径 = `changelog/` + `<CLAUDE.md 所在目录>/` + `<YYYY-MM>.md`。迁出时的快照：

| CLAUDE.md | 归档位置 | 范围 | 条目 |
|---|---|---|---|
| `CLAUDE.md`（根目录） | `changelog/<YYYY-MM>.md` | 2025-12 ～ 2026-11 | 144 |
| `apps/daemon/CLAUDE.md` | `changelog/apps/daemon/<YYYY-MM>.md` | 2025-12 ～ 2026-10 | 25 |
| `apps/desktop/CLAUDE.md` | `changelog/apps/desktop/<YYYY-MM>.md` | 2026-09 ～ 2026-11 | 27 |

其余子包（`libs/core`、`apps/cli`、`apps/swarmd`、协议插件）体量未超限，变更记录暂留各自
`CLAUDE.md`；任一 `CLAUDE.md` 超过 32k 就该迁出（见下文）。

每个归档文件内的条目按原文件先后排列，正文逐字保留。条目里提到的「CLAUDE.md 变更记录」
「根 CLAUDE.md 同日条目」等表述，均指本目录。

## 写新条目

1. 写进**当月**归档文件的**顶部**（第一个 `### ` 之前）。当月文件不存在就新建，文件头
   （标题 + 两行引用说明）照抄既有月文件。
2. 格式不变：`### YYYY-MM-DD - 标题`，下面接要点 bullet，条目之间空一行。
3. 不往 `CLAUDE.md` 里写条目——那里的「变更记录」段只留指针。

查历史：`grep -rn "<关键词>" changelog/`，或按大致日期直接读对应月份文件。

## 迁出与自检

```bash
# 把一份 CLAUDE.md 的变更记录迁进归档（逐条校验落盘后才改写 CLAUDE.md，原段留指针）
python3 scripts/archive_claude_changelog.py apps/daemon/CLAUDE.md

# 全部 CLAUDE.md 是否都在警戒线内；任一 FAIL 退出码 1（提交前 / CI 均可调用）
python3 scripts/archive_claude_changelog.py --check
```
