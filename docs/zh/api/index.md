# API 参考

链接 `Falcon::download`，使用默认工厂创建引擎。以下示例接收 URL 作为第一个参数。

```cpp
#include <falcon/download.hpp>

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    auto engine = falcon::create_download_engine();
    if (!engine->is_url_supported(argv[1])) return 3;
    auto task = engine->add_task(argv[1]);
    if (!task || !engine->start_task(task->id())) return 4;
    task->wait();
    return task->status() == falcon::TaskStatus::Completed ? 0 : 1;
}
```

独立安装使用 `find_package(FalconDownload CONFIG REQUIRED)`，整体安装使用 `find_package(Falcon CONFIG REQUIRED)`。直接构造核心引擎时需要自行注册协议。

[核心](./core) · [协议](./plugins) · [事件](./events) · [底层接口](./low-level)
