# 协议开发

新协议可以只依赖 `Falcon::core`。使用内置协议时链接 `Falcon::download`。网盘动态插件的 ABI 另见[架构](./architecture)。

1. 实现 [ITransferProtocol](../api/plugins)，定义 URL 匹配和文件信息查询。让不支持的资源明确失败。
2. 实现 `create_session`，每次返回新的 `TransferSession`，保留任务 ID 与执行代次。
3. 在 `run` 中遵守取消谓词和写屏障，通过事件出口报告进度与终态。只声明实际支持的预算能力。
4. 在创建任务前调用 `engine.register_protocol(std::make_unique<MyProtocol>())`。使用裸引擎时不自动包含其他协议。
5. 验证正常完成、未知协议、空会话、暂停恢复、终态与旧代事件隔离。仓库中的 `libs/core/tests/unit/transfer_protocol_test.cpp` 提供内存协议样例。
