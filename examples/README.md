# Falcon C++ 示例

[示例构建定义](CMakeLists.txt)提供三个可执行目标。从仓库根目录执行以下命令，运行时按生成器选择 `bin` 或 `bin/Release`。

```sh
cmake -S . -B build-examples -DFALCON_BUILD_EXAMPLES=ON -DFALCON_BUILD_DESKTOP=OFF
cmake --build build-examples --config Release --target simple_download test_http_download aria2_style_download
```

- [simple_download](simple_download.cpp) 接收一个 URL，演示注册内置协议、启动任务和监听事件。
- [test_http_download](test_http_download.cpp) 演示 HTTP 下载路径。
- [aria2_style_download](aria2_style_download.cpp) 使用 Falcon 的 C++ 库，名称指示例风格。外部控制以 [Falcon 原生 JSON-RPC](../docs/design/rpc-contracts.md) 为准。

这些示例直接链接 core 和 protocols 并显式注册处理器。新项目建议参考[独立下载 SDK 消费工程](../libs/download/tests/consumer/)，链接 `Falcon::download` 并调用 `falcon::create_download_engine()`。
