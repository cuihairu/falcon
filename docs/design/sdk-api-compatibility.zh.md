# 公共 SDK API 兼容规则（SDK-010）

适用范围：`<falcon/...>` 公共 C++ 下载 API（与 `SDK-001` 的公共头白名单一致）。内部实现头（`falcon/detail/`、`*_impl.hpp`）与守护进程/RPC 接口不受本规则约束。

## 1. 兼容等级

| 变更 | 是否允许 | 说明 |
|---|---|---|
| 新增头文件、类、函数重载、枚举值、可选默认参数 | ✅ 允许 | 只允许追加，不得改变已有声明的签名 |
| 新增 `[[nodiscard]]` 等属性 | ✅ 允许 | 归一化基线时剥离属性，避免误报 |
| 删除或重命名已发布声明/头文件 | ❌ 禁止 | 基线按头文件逐条比对，任何缺失即失败 |
| 修改已有函数返回类型、参数列表、`const`/`noexcept` | ❌ 禁止 | 视为签名破坏；需要新语义时提供新重载 |
| 删除或重命名 `enum class` 枚举常量 | ❌ 禁止 | 按枚举常量名纳入基线 |
| 修改已有符号的语义或默认行为 | ⚠ 需版本升级与迁移说明 | 静态基线无法覆盖，需在评审与发布说明中记录 |

ABI 兼容（结构体布局、虚函数表顺序、C ABI）另由版本发布流程保证；本检查覆盖源码级 API 表面与历史调用示例的编译回归。

## 2. 基线机制

`scripts/verify_sdk_api_compatibility.py` 从 `libs/core/include/falcon/*.hpp` 与 `libs/download/include/falcon/*.hpp` 抽取规范化符号集：

* 先剥离注释与 `[[...]]` 属性，再按行提取函数/方法声明，归一化空白为单空格，记为 `decl:<声明>`；
* 提取 `enum class` 的枚举常量名，记为 `enum:<名称>`；
* 结果写入 `docs/design/sdk-api-baseline.json`（`schema_version: 1`），覆盖 36 个头文件、343 个符号，其中包括 `create_download_engine()` 两个重载。

校验时只检查基线中的符号是否仍存在于当前公共头（允许新增），任何删除或签名变更都会以非零码失败并列出前 5 个缺失符号。

## 3. 历史调用示例回归

脚本对以下历史示例做语法编译（`cl /std:c++17 /utf-8 /EHsc /Zs` 或 `g++ -std=c++17 -fsyntax-only`），仅依赖安装后的公共头树，不链接源码树目标：

* `examples/simple_download.cpp`
* `examples/test_http_download.cpp`
* `examples/aria2_style_download.cpp`

`--compile-examples <prefix>` 直接检查安装前缀；`--compile-examples-from-source <repo>` 将已安装头目录镜像到临时前缀后检查，使 CTest 无需预先运行安装即可复现回归。

## 4. 命令与 CTest

```bash
python3 scripts/verify_sdk_api_compatibility.py --self-test
python3 scripts/verify_sdk_api_compatibility.py --generate-baseline . \
    --output docs/design/sdk-api-baseline.json
python3 scripts/verify_sdk_api_compatibility.py --check-baseline . \
    --baseline docs/design/sdk-api-baseline.json
python3 scripts/verify_sdk_api_compatibility.py --compile-examples <install-prefix>
python3 scripts/verify_sdk_api_compatibility.py --compile-examples-from-source .
```

CTest 注册三项：`SDK-010.ApiCompatibilitySelfTest`、`SDK-010.ApiBaselineClean`、`SDK-010.LegacyExamplesCompile`。

## 5. 验证记录（2026-12-29）

* 脚本自测：allow 2/2，forbid 3/3（删除方法、签名变更、删除枚举值），并额外校验 `[[nodiscard]]` 属性剥离；
* 基线检查：36 个头文件、343 个符号，clean；
* 历史示例编译：针对 `sdk-lite` 安装前缀 3/3；针对源码头镜像前缀 3/3；
* 与 `SDK-001.PublicHeaderSelfTest`、`SDK-001.PublicHeaderBoundaryClean` 及既有 SDK/MOB/PLUGCAT/UI-RD 守卫一并回归通过。
