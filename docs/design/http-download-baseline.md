# HTTP 下载执行路径基线

由 `falcon_integration_tests` 的 `DownloadBaselineTest.RecordsThreeHttpExecutionPaths` 在本机回环 HTTP 源测得。运行命令：

```powershell
ctest --test-dir build/rpc-native -L "^DLC-002$" --no-tests=error --output-on-failure
```

测试固定负载为 `17 MiB + 137 bytes`，SHA-256 为
`8f3c9f25bc6c9d96d2b0d167cd37cb7001de484440f53e081b3e54e9314b16ff`。三个任务都使用
`timeout_seconds=20`、`resume_enabled=true`、`min_segment_size=64 KiB`，输出逐字节相同，
并由下载前已知的 SHA-256 校验。耗时从 `start_task` 到任务进入完成态；请求数包含 HEAD、
GET、Range 和来源探测。`request_body_bytes` 是测试源成功写出的响应体字节数，不含 HTTP
头部。结果 CSV 由测试写入构建目录
`build/rpc-native/libs/protocols/tests/http-download-baseline.csv`。

| 路径 | 连接上限 | 多源开关 | 耗时 | HTTP 请求数 | 响应体字节 | 主源字节 | 镜像字节 | 输出 SHA-256 |
|---|---:|---:|---:|---:|---:|---:|---:|---|
| 单连接 | 1 | 关闭 | 42 ms | 2 | 17,825,929 | 17,825,929 | 0 | 与固定负载一致 |
| 单源分段 | 4 | 关闭 | 1,104 ms | 5 | 17,825,929 | 17,825,929 | 0 | 与固定负载一致 |
| 多源分片 | 4 | 开启 | 912 ms | 6 | 18,350,217 | 17,039,360 | 1,310,857 | 与固定负载一致 |

这组数字是单轮本机回环测量，只用于后续重构前后同环境对照，不代表广域网吞吐表现；
重复运行会覆盖构建目录中的 CSV，耗时会受本机调度和缓存影响。
多源路径额外读取约 512 KiB，来自来源探测；分片数据由主源和镜像共同提供。
